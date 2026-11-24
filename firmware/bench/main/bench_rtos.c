#include "bench_suites.h"
#include "lysedge_proto.h"
#include "lysedge_stats.h"

#include "driver/gptimer.h"
#include "esp_cpu.h"
#include "esp_private/esp_clk.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdio.h>
#include <stdlib.h>

typedef struct {
    TaskHandle_t waiter;
    volatile uint32_t isr_ccount;
    volatile uint32_t isr_core;
} rtos_isr_ctx_t;

static bool IRAM_ATTR rtos_timer_isr_cb(gptimer_handle_t timer,
                                        const gptimer_alarm_event_data_t *edata,
                                        void *user_ctx)
{
    (void)timer;
    (void)edata;
    rtos_isr_ctx_t *ctx = (rtos_isr_ctx_t *)user_ctx;
    BaseType_t hp_woken = pdFALSE;
    ctx->isr_core = (uint32_t)xPortGetCoreID();
    ctx->isr_ccount = esp_cpu_get_cycle_count();
    vTaskNotifyGiveFromISR(ctx->waiter, &hp_woken);
    return hp_woken == pdTRUE;
}

static volatile bool s_load_stop = false;
static volatile uint32_t s_load_sink = 0;

static void bg_load_task(void *arg)
{
    SemaphoreHandle_t done = (SemaphoreHandle_t)arg;
    uint32_t acc = 0x12345678u;
    uint32_t *scratch = (uint32_t *)malloc(16384);
    while (!s_load_stop) {
        for (int i = 0; i < 4096; i++) {
            acc = acc * 1664525u + 1013904223u;
            if (scratch) scratch[i] = acc;
        }
        s_load_sink = acc;
        vTaskDelay(1);
    }
    if (scratch) free(scratch);
    xSemaphoreGive(done);
    vTaskDelete(NULL);
}

typedef struct {
    const char *mode_name;
    size_t warmup_n;
    size_t sample_n;
    double *samples_us;
    uint32_t same_core_matches;
    SemaphoreHandle_t done_sem;
} rtos_bench_arg_t;

static void rtos_measure_core0_task(void *arg)
{
    rtos_bench_arg_t *ba = (rtos_bench_arg_t *)arg;
    rtos_isr_ctx_t ctx = {
        .waiter = xTaskGetCurrentTaskHandle(),
        .isr_ccount = 0,
        .isr_core = 0,
    };

    /* Create gptimer ON CORE 0 so ISR executes on Core 0 (same CCOUNT domain as task!) */
    gptimer_handle_t gpt = NULL;
    gptimer_config_t cfg = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = 1000000, /* 1 MHz */
    };
    ESP_ERROR_CHECK(gptimer_new_timer(&cfg, &gpt));

    gptimer_event_callbacks_t cbs = {
        .on_alarm = rtos_timer_isr_cb,
    };
    ESP_ERROR_CHECK(gptimer_register_event_callbacks(gpt, &cbs, &ctx));

    gptimer_alarm_config_t alarm = {
        .alarm_count = 1777, /* 562.7 Hz prime period (non-harmonic with 1000 Hz SysTick!) */
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };
    ESP_ERROR_CHECK(gptimer_set_alarm_action(gpt, &alarm));
    ESP_ERROR_CHECK(gptimer_enable(gpt));
    ESP_ERROR_CHECK(gptimer_start(gpt));

    double cycles_per_us = (double)esp_clk_cpu_freq() / 1e6;
    ba->same_core_matches = 0;

    for (size_t i = 0; i < ba->warmup_n + ba->sample_n; i++) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        uint32_t t_now = esp_cpu_get_cycle_count();
        uint32_t dt_cycles = t_now - ctx.isr_ccount;
        if (ctx.isr_core == (uint32_t)xPortGetCoreID()) {
            ba->same_core_matches++;
        }
        if (i >= ba->warmup_n) {
            ba->samples_us[i - ba->warmup_n] = (double)dt_cycles / cycles_per_us;
        }
    }

    ESP_ERROR_CHECK(gptimer_stop(gpt));
    ESP_ERROR_CHECK(gptimer_disable(gpt));
    ESP_ERROR_CHECK(gptimer_del_timer(gpt));

    xSemaphoreGive(ba->done_sem);
    vTaskDelete(NULL);
}

static void run_rtos_case(const char *mode, bool with_load)
{
    const size_t warmup_n = 20;
    const size_t sample_n = 1000;
    double *samples = (double *)malloc(sample_n * sizeof(double));
    SemaphoreHandle_t load0_done = NULL, load1_done = NULL;

    if (with_load) {
        s_load_stop = false;
        load0_done = xSemaphoreCreateBinary();
        load1_done = xSemaphoreCreateBinary();
        /* Lower-priority load on BOTH Core 0 (causes real context preemption + cache pressure) & Core 1 */
        xTaskCreatePinnedToCore(bg_load_task, "c0_load", 4096, load0_done, 5, NULL, 0);
        xTaskCreatePinnedToCore(bg_load_task, "c1_load", 4096, load1_done, 5, NULL, 1);
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    rtos_bench_arg_t ba = {
        .mode_name = mode,
        .warmup_n = warmup_n,
        .sample_n = sample_n,
        .samples_us = samples,
        .same_core_matches = 0,
        .done_sem = xSemaphoreCreateBinary(),
    };

    xTaskCreatePinnedToCore(rtos_measure_core0_task, "rtos_c0", 4096, &ba,
                            configMAX_PRIORITIES - 2, NULL, 0);
    xSemaphoreTake(ba.done_sem, portMAX_DELAY);
    vSemaphoreDelete(ba.done_sem);

    if (with_load) {
        s_load_stop = true;
        xSemaphoreTake(load0_done, portMAX_DELAY);
        xSemaphoreTake(load1_done, portMAX_DELAY);
        vSemaphoreDelete(load0_done);
        vSemaphoreDelete(load1_done);
    }

    lysedge_stats_t st;
    lysedge_compute_stats(samples, sample_n, warmup_n, &st);
    char jst[256];
    lysedge_format_stats_json(jst, sizeof(jst), &st, "us");

    char out[768];
    snprintf(
        out, sizeof(out),
        "{\"suite\":\"rtos_latency\",\"mode\":\"%s\",\"trigger\":\"gptimer_500hz_isr_notify\","
        "\"clock_domain\":\"core0_ccount_240mhz\",\"same_core_verified\":%s,"
        "\"same_core_matches\":%lu,\"total_events\":%u,\"latency_us\":%s}",
        mode, (ba.same_core_matches == warmup_n + sample_n) ? "true" : "false",
        (unsigned long)ba.same_core_matches, (unsigned)(warmup_n + sample_n), jst);
    lysedge_emit("bench_result", "measured", out);

    free(samples);
}

void bench_run_rtos_latency(void)
{
    run_rtos_case("idle", false);
    vTaskDelay(pdMS_TO_TICKS(50));
    run_rtos_case("core1_loaded", true);
}
