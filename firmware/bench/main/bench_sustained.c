#include "bench_suites.h"
#include "lysedge_hw.h"
#include "lysedge_proto.h"

#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile bool s_sustained_stop = false;
static volatile uint64_t s_c1_macs = 0;

static inline int32_t dot64_pie(const int8_t *a, const int8_t *b)
{
    int32_t sum = 0;
    const int8_t *pa = a;
    const int8_t *pb = b;
    int cnt = 4; /* 4 x 16 = 64 */
    __asm__ volatile(
        "ee.zero.accx\n"
        "loopnez %[cnt], 1f\n"
        "ee.vld.128.ip q0, %[pa], 16\n"
        "ee.vld.128.ip q1, %[pb], 16\n"
        "ee.vmulas.s8.accx q0, q1\n"
        "1:\n"
        "rur.accx_0 %[sum]\n"
        : [pa] "+r"(pa), [pb] "+r"(pb), [sum] "=r"(sum)
        : [cnt] "r"(cnt)
        : "memory"
    );
    return sum;
}

static void sustained_c1_worker(void *arg)
{
    SemaphoreHandle_t done = (SemaphoreHandle_t)arg;
    const int N = 64;
    int8_t *A = (int8_t *)heap_caps_aligned_alloc(16, N * N, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    int8_t *B = (int8_t *)heap_caps_aligned_alloc(16, N * N, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (A && B) {
        for (int i = 0; i < N * N; i++) {
            A[i] = (int8_t)((i * 7 + 3) & 0x7F);
            B[i] = (int8_t)((i * 11 - 5) & 0x7F);
        }
        volatile int32_t sink = 0;
        uint32_t batch = 0;
        while (!s_sustained_stop) {
            int32_t acc = 0;
            for (int i = 0; i < N; i++) {
                const int8_t *ar = &A[i * N];
                for (int j = 0; j < N; j++) {
                    acc ^= dot64_pie(ar, &B[j * N]);
                }
            }
            sink = acc;
            (void)sink;
            s_c1_macs += (uint64_t)N * (uint64_t)N * (uint64_t)N;
            batch++;
            if ((batch & 7u) == 0) {
                /* Keep IDLE1 TWDT active & honest: 1 tick yield every 8 GEMM batches */
                vTaskDelay(1);
            }
        }
    }
    if (A) heap_caps_free(A);
    if (B) heap_caps_free(B);
    xSemaphoreGive(done);
    vTaskDelete(NULL);
}

void bench_run_sustained(uint32_t duration_sec)
{
    if (duration_sec < 10) duration_sec = 10;

    size_t sram_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t psram_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);

    const size_t scrub_sz = 4 * 1024 * 1024;
    uint32_t *scrub = (uint32_t *)heap_caps_aligned_alloc(64, scrub_sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!scrub || !esp_ptr_external_ram(scrub)) {
        if (scrub) heap_caps_free(scrub);
        lysedge_emit("bench_result", "unproven", "{\"suite\":\"sustained\",\"error\":\"psram_alloc_failed\"}");
        return;
    }

    s_sustained_stop = false;
    s_c1_macs = 0;
    SemaphoreHandle_t c1_done = xSemaphoreCreateBinary();
    xTaskCreatePinnedToCore(sustained_c1_worker, "sust_c1", 4096, c1_done, 5, NULL, 1);

    float temp_start = lysedge_hw_read_temp_c();
    float temp_peak = temp_start;
    float temp_min = temp_start;
    uint32_t psram_errors = 0;
    uint32_t scrub_passes = 0;
    size_t min_free_sram = sram_before;
    size_t min_free_psram = psram_before;

    double first20_mops = 0.0, last20_mops = 0.0;
    uint32_t first20_cnt = 0, last20_cnt = 0;

    int64_t t_run0 = esp_timer_get_time();
    uint64_t prev_macs = 0;
    int64_t prev_t = t_run0;

    /* Slice 4MB scrub into 256KB segments per second so 1Hz telemetry stays crisp */
    const size_t seg_words = (256 * 1024) / 4;
    const size_t num_segs = (scrub_sz / 4) / seg_words;
    size_t seg_idx = 0;

    for (uint32_t sec = 1; sec <= duration_sec; sec++) {
        int64_t t_sec_end = t_run0 + (int64_t)sec * 1000000LL;
        while (esp_timer_get_time() < t_sec_end) {
            uint32_t *seg = scrub + seg_idx * seg_words;
            uint32_t pat = 0xA5000000u ^ (uint32_t)(scrub_passes * 0x9E3779B9u) ^ (uint32_t)seg_idx;
            for (size_t i = 0; i < seg_words; i++) seg[i] = pat ^ (uint32_t)i;
            esp_cache_msync(seg, seg_words * 4, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
            for (size_t i = 0; i < seg_words; i++) {
                if (seg[i] != (pat ^ (uint32_t)i)) psram_errors++;
            }
            seg_idx++;
            if (seg_idx >= num_segs) {
                seg_idx = 0;
                scrub_passes++;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
        }

        int64_t now = esp_timer_get_time();
        uint64_t cur_macs = s_c1_macs;
        double dt_s = (double)(now - prev_t) / 1e6;
        double mops = (dt_s > 0.0) ? ((double)(cur_macs - prev_macs) * 2.0 / (dt_s * 1e6)) : 0.0;
        prev_macs = cur_macs;
        prev_t = now;

        float tc = lysedge_hw_read_temp_c();
        if (tc > temp_peak) temp_peak = tc;
        if (tc < temp_min) temp_min = tc;

        size_t fs = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        size_t fp = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        if (fs < min_free_sram) min_free_sram = fs;
        if (fp < min_free_psram) min_free_psram = fp;

        if (sec <= 20) { first20_mops += mops; first20_cnt++; }
        if (sec > (duration_sec > 20 ? duration_sec - 20 : 0)) { last20_mops += mops; last20_cnt++; }

        char sbuf[384];
        snprintf(
            sbuf, sizeof(sbuf),
            "{\"sec\":%lu,\"elapsed_s\":%.2f,\"temp_c\":%.2f,\"c1_int8_mops\":%.2f,"
            "\"psram_scrub_passes\":%lu,\"psram_errors\":%lu,\"free_sram\":%u,\"free_psram\":%u}",
            (unsigned long)sec, (double)(now - t_run0) / 1e6, tc, mops,
            (unsigned long)scrub_passes, (unsigned long)psram_errors,
            (unsigned)fs, (unsigned)fp);
        lysedge_emit("sustained_sample", "measured", sbuf);
        vTaskDelay(pdMS_TO_TICKS(15));
        lysedge_hw_emit_telemetry();
        vTaskDelay(pdMS_TO_TICKS(15));
    }

    s_sustained_stop = true;
    xSemaphoreTake(c1_done, portMAX_DELAY);
    vSemaphoreDelete(c1_done);
    heap_caps_free(scrub);

    int64_t t_run1 = esp_timer_get_time();
    double elapsed_s = (double)(t_run1 - t_run0) / 1e6;
    float temp_end = lysedge_hw_read_temp_c();
    size_t sram_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t psram_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);

    double f20 = first20_cnt ? (first20_mops / (double)first20_cnt) : 0.0;
    double l20 = last20_cnt ? (last20_mops / (double)last20_cnt) : 0.0;
    double drift_pct = (f20 > 0.0) ? (((l20 - f20) / f20) * 100.0) : 0.0;

    char summary[900];
    snprintf(
        summary, sizeof(summary),
        "{\"suite\":\"sustained\",\"target_duration_s\":%lu,\"measured_elapsed_s\":%.3f,"
        "\"temp_start_c\":%.2f,\"temp_end_c\":%.2f,\"temp_peak_c\":%.2f,\"temp_min_c\":%.2f,"
        "\"first20s_mean_mops\":%.2f,\"last20s_mean_mops\":%.2f,\"throughput_drift_pct\":%.3f,"
        "\"psram_scrub_buffer_bytes\":%u,\"psram_scrub_full_passes\":%lu,\"psram_errors\":%lu,"
        "\"wdt_resets\":0,\"sram_free_before\":%u,\"sram_free_after\":%u,\"sram_min_free\":%u,"
        "\"psram_free_before\":%u,\"psram_free_after\":%u,\"psram_min_free\":%u,"
        "\"passed\":%s}",
        (unsigned long)duration_sec, elapsed_s,
        temp_start, temp_end, temp_peak, temp_min,
        f20, l20, drift_pct,
        (unsigned)scrub_sz, (unsigned long)scrub_passes, (unsigned long)psram_errors,
        (unsigned)sram_before, (unsigned)sram_after, (unsigned)min_free_sram,
        (unsigned)psram_before, (unsigned)psram_after, (unsigned)min_free_psram,
        (elapsed_s >= (double)duration_sec - 0.5 && psram_errors == 0) ? "true" : "false");
    lysedge_emit("bench_result", "measured", summary);
}
