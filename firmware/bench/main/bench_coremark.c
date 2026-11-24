#include "bench_suites.h"
#include "coremark.h"
#include "lysedge_proto.h"

#include "esp_heap_caps.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Authentic EEMBC CoreMark known CRCs for 2K performance run (known_id = 3:
 * seed1=0, seed2=0, seed3=0x66, size=666 per algorithm -> seedcrc=0xe9f5). */
#define CM_KNOWN_SEEDCRC   0xe9f5u
#define CM_KNOWN_CRCLIST   0xe714u
#define CM_KNOWN_CRCMATRIX 0x1fd7u
#define CM_KNOWN_CRCSTATE  0x8e3au

typedef struct {
    core_results res;
    int core_id;
    SemaphoreHandle_t start_sem;
    SemaphoreHandle_t ready_sem;
    SemaphoreHandle_t done_sem;
    int64_t t_start_us;
    int64_t t_end_us;
} cm_worker_t;

static void cm_init_context(core_results *r, ee_u32 iterations)
{
    memset(r, 0, sizeof(*r));
    r->seed1 = 0;
    r->seed2 = 0;
    r->seed3 = 0x66;
    r->iterations = iterations;
    r->execs = ALL_ALGORITHMS_MASK;
    r->memblock[0] = portable_malloc(TOTAL_DATA_SIZE);
    r->size = TOTAL_DATA_SIZE / 3; /* 666 bytes per algorithm */
    r->memblock[1] = (char *)r->memblock[0];
    r->memblock[2] = (char *)r->memblock[0] + r->size;
    r->memblock[3] = (char *)r->memblock[0] + r->size * 2;
    r->list = core_list_init(r->size, r->memblock[1], r->seed1);
    core_init_matrix(r->size, r->memblock[2],
                     (ee_s32)r->seed1 | (((ee_s32)r->seed2) << 16), &r->mat);
    core_init_state(r->size, r->seed1, r->memblock[3]);
}

static void cm_free_context(core_results *r)
{
    if (r->memblock[0]) {
        portable_free(r->memblock[0]);
        r->memblock[0] = NULL;
    }
}

static ee_u16 cm_expected_crcfinal(ee_u32 iterations)
{
    core_results probe;
    cm_init_context(&probe, 1);
    ee_u16 c_pos = core_bench_list(&probe, 1);
    ee_u16 c_neg = core_bench_list(&probe, -1);
    cm_free_context(&probe);
    ee_u16 c = 0;
    for (ee_u32 i = 0; i < iterations; i++) {
        c = crcu16(c_pos, c);
        c = crcu16(c_neg, c);
    }
    return c;
}

static bool cm_verify_context(const core_results *r, ee_u16 expected_crcfinal, ee_u16 *out_seedcrc)
{
    ee_u16 sc = 0;
    sc = crc16(r->seed1, sc);
    sc = crc16(r->seed2, sc);
    sc = crc16(r->seed3, sc);
    sc = crc16((ee_s16)r->size, sc);
    *out_seedcrc = sc;
    return (sc == CM_KNOWN_SEEDCRC) &&
           (r->crclist == CM_KNOWN_CRCLIST) &&
           (r->crcmatrix == CM_KNOWN_CRCMATRIX) &&
           (r->crcstate == CM_KNOWN_CRCSTATE) &&
           (r->crc == expected_crcfinal) &&
           (r->crc != 0u) &&
           (check_data_types() == 0);
}

static void cm_worker_task(void *arg)
{
    cm_worker_t *w = (cm_worker_t *)arg;
    xSemaphoreGive(w->ready_sem);
    xSemaphoreTake(w->start_sem, portMAX_DELAY);
    w->t_start_us = esp_timer_get_time();
    iterate(&w->res);
    w->t_end_us = esp_timer_get_time();
    xSemaphoreGive(w->done_sem);
    vTaskDelete(NULL);
}

/* Reconfigure ESP-IDF Task WDT idle_core_mask cleanly so idle hooks never log
 * spurious "task not found" errors during uninterrupted >=10s CoreMark runs. */
static void configure_idle_wdt(bool enable_idle)
{
    esp_task_wdt_config_t cfg = {
        .timeout_ms = CONFIG_ESP_TASK_WDT_TIMEOUT_S * 1000u,
        .idle_core_mask = enable_idle ? ((1u << portNUM_PROCESSORS) - 1u) : 0u,
        .trigger_panic = false,
    };
    esp_task_wdt_reconfigure(&cfg);
}

static ee_u32 calibrate_iterations_for_11s(void)
{
    core_results probe;
    ee_u32 iters = 200;
    double secs = 0.0;
    configure_idle_wdt(false);
    while (secs < 1.0 && iters < 200000) {
        cm_init_context(&probe, iters);
        int64_t t0 = esp_timer_get_time();
        iterate(&probe);
        int64_t t1 = esp_timer_get_time();
        cm_free_context(&probe);
        secs = (double)(t1 - t0) / 1e6;
        if (secs < 1.0) iters *= 2;
    }
    configure_idle_wdt(true);
    /* Target ~11.2 seconds rounded up to nearest 500 so strictly >= 10.0 s inside every timed context */
    ee_u32 target = (ee_u32)((double)iters * (11.2 / (secs > 0.01 ? secs : 0.01)));
    target = ((target + 499u) / 500u) * 500u;
    if (target < 1000) target = 1000;
    return target;
}

static void run_coremark_mode(int num_cores, ee_u32 iters_per_core)
{
    cm_worker_t workers[2];
    memset(workers, 0, sizeof(workers));

    for (int i = 0; i < num_cores; i++) {
        workers[i].core_id = i;
        workers[i].start_sem = xSemaphoreCreateBinary();
        workers[i].ready_sem = xSemaphoreCreateBinary();
        workers[i].done_sem = xSemaphoreCreateBinary();
        cm_init_context(&workers[i].res, iters_per_core);
    }

    configure_idle_wdt(false);

    for (int i = 0; i < num_cores; i++) {
        char tname[16];
        snprintf(tname, sizeof(tname), "cm_c%d", i);
        xTaskCreatePinnedToCore(cm_worker_task, tname, 8192, &workers[i],
                                configMAX_PRIORITIES - 3, NULL, i);
        xSemaphoreTake(workers[i].ready_sem, portMAX_DELAY);
    }

    /* Temporarily raise launcher priority above workers so giving workers[0] on Core 0
     * cannot preempt the launcher before workers[1] on Core 1 is released. */
    UBaseType_t orig_prio = uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, configMAX_PRIORITIES - 2);

    /* Barrier start: release Core 1 first, then Core 0, and record common wall interval */
    int64_t wall_start = esp_timer_get_time();
    for (int i = num_cores - 1; i >= 0; i--) {
        xSemaphoreGive(workers[i].start_sem);
    }
    vTaskPrioritySet(NULL, orig_prio);
    for (int i = 0; i < num_cores; i++) {
        xSemaphoreTake(workers[i].done_sem, portMAX_DELAY);
    }
    int64_t wall_end = esp_timer_get_time();

    configure_idle_wdt(true);

    double wall_secs = (double)(wall_end - wall_start) / 1e6;
    uint64_t total_iters = (uint64_t)iters_per_core * (uint64_t)num_cores;
    double agg_score = (wall_secs > 0.0) ? ((double)total_iters / wall_secs) : 0.0;

    ee_u16 expected_crcfinal = cm_expected_crcfinal(iters_per_core);
    bool all_crc_ok = true;
    bool all_ctx_10s = true;
    char ctx_buf[768];
    size_t pos = 0;
    pos += snprintf(ctx_buf + pos, sizeof(ctx_buf) - pos, "[");
    for (int i = 0; i < num_cores; i++) {
        ee_u16 sc = 0;
        bool ok = cm_verify_context(&workers[i].res, expected_crcfinal, &sc);
        if (!ok) all_crc_ok = false;
        double c_secs = (double)(workers[i].t_end_us - workers[i].t_start_us) / 1e6;
        if (c_secs < 10.0) all_ctx_10s = false;
        double c_rate = (c_secs > 0.0) ? ((double)iters_per_core / c_secs) : 0.0;
        pos += snprintf(
            ctx_buf + pos, sizeof(ctx_buf) - pos,
            "%s{\"core\":%d,\"iterations\":%lu,\"elapsed_s\":%.4f,\"iter_per_sec\":%.3f,"
            "\"seedcrc\":\"0x%04x\",\"crclist\":\"0x%04x\",\"crcmatrix\":\"0x%04x\","
            "\"crcstate\":\"0x%04x\",\"crcfinal\":\"0x%04x\",\"expected_crcfinal\":\"0x%04x\","
            "\"crc_valid\":%s,\"elapsed_min_10s\":%s}",
            i == 0 ? "" : ",", i, (unsigned long)iters_per_core, c_secs, c_rate,
            sc, workers[i].res.crclist, workers[i].res.crcmatrix,
            workers[i].res.crcstate, workers[i].res.crc, expected_crcfinal,
            ok ? "true" : "false", (c_secs >= 10.0) ? "true" : "false");

        cm_free_context(&workers[i].res);
        vSemaphoreDelete(workers[i].start_sem);
        vSemaphoreDelete(workers[i].ready_sem);
        vSemaphoreDelete(workers[i].done_sem);
    }
    snprintf(ctx_buf + pos, sizeof(ctx_buf) - pos, "]");

    bool valid_10s = (wall_secs >= 10.0) && all_ctx_10s;
    bool passed = all_crc_ok && valid_10s;

    char out[1400];
    snprintf(
        out, sizeof(out),
        "{\"suite\":\"coremark\",\"mode\":\"%s\",\"num_cores\":%d,"
        "\"seeds\":[0,0,102],\"data_size_bytes\":%d,\"mem_placement\":\"internal_sram\","
        "\"wdt_mode\":\"esp_task_wdt_reconfigure_idle_mask_0\","
        "\"iterations_per_core\":%lu,\"total_iterations\":%llu,"
        "\"common_wall_s\":%.4f,\"coremark_per_sec\":%.3f,\"valid_min_10s\":%s,"
        "\"all_crc_valid\":%s,\"passed\":%s,\"contexts\":%s}",
        num_cores == 1 ? "1-core" : "2-core", num_cores, TOTAL_DATA_SIZE,
        (unsigned long)iters_per_core, (unsigned long long)total_iters,
        wall_secs, agg_score, valid_10s ? "true" : "false",
        all_crc_ok ? "true" : "false", passed ? "true" : "false", ctx_buf);

    lysedge_emit("bench_result", "measured", out);
}

void bench_run_coremark(void)
{
    ee_u32 iters = calibrate_iterations_for_11s();
    run_coremark_mode(1, iters);
    vTaskDelay(pdMS_TO_TICKS(100));
    run_coremark_mode(2, iters);
}
