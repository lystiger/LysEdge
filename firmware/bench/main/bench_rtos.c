#include "bench_suites.h"
#include "lysedge_proto.h"
#include "lysedge_stats.h"

#include "driver/gptimer.h"
#include "esp_cpu.h"
#include "esp_private/esp_clk.h"
#include "esp_rom_sys.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RTOS_ALARM_PERIOD_US      2000u   /* Exact 500.0 Hz per SPEC.md §4.4.5 */
#define RTOS_START_PHASE_OFFSET   373u    /* Non-harmonic phase offset vs 1000 Hz SysTick */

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

/* Zero-sleep tight saturation loop pinned STRICTLY to Core 1 only. */
static void core1_saturation_task(void *arg)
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
    }
    if (scratch) free(scratch);
    xSemaphoreGive(done);
    vTaskDelete(NULL);
}

static void read_idle_counters(uint32_t *idle0, uint32_t *idle1, uint32_t *total)
{
    *idle0 = 0;
    *idle1 = 0;
    *total = 0;
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && CONFIG_FREERTOS_USE_TRACE_FACILITY
    UBaseType_t n_tasks = uxTaskGetNumberOfTasks();
    TaskStatus_t *arr = (TaskStatus_t *)malloc((n_tasks + 6) * sizeof(TaskStatus_t));
    if (!arr) return;
    UBaseType_t got = uxTaskGetSystemState(arr, n_tasks + 6, total);
    for (UBaseType_t i = 0; i < got; i++) {
        if (strcmp(arr[i].pcTaskName, "IDLE0") == 0) *idle0 = arr[i].ulRunTimeCounter;
        else if (strcmp(arr[i].pcTaskName, "IDLE1") == 0) *idle1 = arr[i].ulRunTimeCounter;
    }
    free(arr);
#endif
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

    /* Create gptimer ON CORE 0 so ISR executes on Core 0 (same CCOUNT domain as task) */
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
        .alarm_count = RTOS_ALARM_PERIOD_US,
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };
    ESP_ERROR_CHECK(gptimer_set_alarm_action(gpt, &alarm));
    ESP_ERROR_CHECK(gptimer_enable(gpt));
    esp_rom_delay_us(RTOS_START_PHASE_OFFSET);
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

static void run_rtos_case(const char *mode, bool saturate_core1)
{
    const size_t warmup_n = 20;
    const size_t sample_n = 1000;
    double *samples = (double *)malloc(sample_n * sizeof(double));
    SemaphoreHandle_t load1_done = NULL;

    if (saturate_core1) {
        /* Unsubscribe IDLE1 from TWDT cleanly while Core 1 runs a 100% zero-sleep saturation loop */
        esp_task_wdt_config_t wcfg = {
            .timeout_ms = CONFIG_ESP_TASK_WDT_TIMEOUT_S * 1000u,
            .idle_core_mask = (1u << 0),
            .trigger_panic = false,
        };
        esp_task_wdt_reconfigure(&wcfg);

        s_load_stop = false;
        load1_done = xSemaphoreCreateBinary();
        xTaskCreatePinnedToCore(core1_saturation_task, "c1_sat", 4096, load1_done, 5, NULL, 1);
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    uint32_t i0_b = 0, i1_b = 0, tot_b = 0;
    read_idle_counters(&i0_b, &i1_b, &tot_b);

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

    uint32_t i0_a = 0, i1_a = 0, tot_a = 0;
    read_idle_counters(&i0_a, &i1_a, &tot_a);

    if (saturate_core1) {
        s_load_stop = true;
        xSemaphoreTake(load1_done, portMAX_DELAY);
        vSemaphoreDelete(load1_done);

        esp_task_wdt_config_t wcfg = {
            .timeout_ms = CONFIG_ESP_TASK_WDT_TIMEOUT_S * 1000u,
            .idle_core_mask = ((1u << portNUM_PROCESSORS) - 1u),
            .trigger_panic = false,
        };
        esp_task_wdt_reconfigure(&wcfg);
    }

    double dt = (tot_a > tot_b) ? (double)(tot_a - tot_b) : 1.0;
    double c0_busy = 100.0 * (1.0 - (double)(i0_a - i0_b) / dt);
    double c1_busy = 100.0 * (1.0 - (double)(i1_a - i1_b) / dt);
    if (c0_busy < 0.0) c0_busy = 0.0;
    if (c0_busy > 100.0) c0_busy = 100.0;
    if (c1_busy < 0.0) c1_busy = 0.0;
    if (c1_busy > 100.0) c1_busy = 100.0;

    lysedge_stats_t st;
    lysedge_compute_stats(samples, sample_n, warmup_n, &st);
    char *jst = lysedge_format_stats_with_samples_alloc(&st, samples, "us", 3);

    if (jst) {
        size_t out_cap = strlen(jst) + 560;
        char *out = (char *)malloc(out_cap);
        if (out) {
            snprintf(
                out, out_cap,
                "{\"suite\":\"rtos_latency\",\"mode\":\"%s\",\"trigger\":\"gptimer_500hz_isr_notify\","
                "\"alarm_period_us\":%u,\"alarm_hz\":500.0,\"start_phase_offset_us\":%u,"
                "\"load_cores\":%s,\"core0_busy_pct\":%.2f,\"core1_busy_pct\":%.2f,"
                "\"clock_domain\":\"core0_ccount_240mhz\",\"same_core_verified\":%s,"
                "\"same_core_matches\":%lu,\"total_events\":%u,\"latency_us\":%s}",
                mode, (unsigned)RTOS_ALARM_PERIOD_US, (unsigned)RTOS_START_PHASE_OFFSET,
                saturate_core1 ? "[1]" : "[]", c0_busy, c1_busy,
                (ba.same_core_matches == warmup_n + sample_n) ? "true" : "false",
                (unsigned long)ba.same_core_matches, (unsigned)(warmup_n + sample_n), jst);
            lysedge_emit("bench_result", "measured", out);
            free(out);
        }
        free(jst);
    }

    free(samples);
}

void bench_run_rtos_latency(void)
{
    run_rtos_case("idle", false);
    vTaskDelay(pdMS_TO_TICKS(50));
    run_rtos_case("core1_loaded", true);
}
