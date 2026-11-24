#include "bench_suites.h"
#include "lysedge_proto.h"
#include "lysedge_stats.h"

#include "dspm_mult.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Scalar FP32 GEMM: C[M x N] = A[M x K] * B[K x N] ---- */
static void gemm_f32_scalar(const float *A, const float *B, float *C, int M, int N, int K)
{
    for (int i = 0; i < M; i++) {
        for (int j = 0; j < N; j++) {
            float acc = 0.0f;
            const float *arow = &A[i * K];
            for (int k = 0; k < K; k++) {
                acc += arow[k] * B[k * N + j];
            }
            C[i * N + j] = acc;
        }
    }
}

/* ---- ESP32-S3 PIE 128-bit SIMD INT8 dot product (16 MACs/instruction) ---- */
static inline int32_t dotprod_s8_pie_s3(const int8_t *a, const int8_t *b, int len)
{
    int32_t sum = 0;
    int chunks = len >> 4;
    if (chunks > 0) {
        const int8_t *pa = a;
        const int8_t *pb = b;
        int cnt = chunks;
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
        a = pa;
        b = pb;
    }
    int rem = len & 15;
    for (int i = 0; i < rem; i++) {
        sum += (int32_t)a[i] * (int32_t)b[i];
    }
    return sum;
}

static void run_fp32_gemm_case(int N, const char *placement, uint32_t caps)
{
    const size_t warmup_n = 3;
    const size_t iters = 30;
    size_t mat_bytes = (size_t)N * (size_t)N * sizeof(float);

    /* Keep A, B, and active output C strictly in target placement (`caps`) during BOTH timed loops.
     * Stage reference output in PSRAM between ref and opt runs so even 128x128 FP32 (3x64KB=192KB)
     * executes completely inside internal SRAM without exhausting internal heap. */
    float *A = (float *)heap_caps_aligned_alloc(16, mat_bytes, caps | MALLOC_CAP_8BIT);
    float *B = (float *)heap_caps_aligned_alloc(16, mat_bytes, caps | MALLOC_CAP_8BIT);
    float *C = (float *)heap_caps_aligned_alloc(16, mat_bytes, caps | MALLOC_CAP_8BIT);
    float *C_ref_save = (float *)heap_caps_aligned_alloc(16, mat_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    if (!A || !B || !C || !C_ref_save) {
        if (A) heap_caps_free(A);
        if (B) heap_caps_free(B);
        if (C) heap_caps_free(C);
        if (C_ref_save) heap_caps_free(C_ref_save);
        char err[256];
        snprintf(err, sizeof(err),
                 "{\"suite\":\"gemm\",\"dtype\":\"fp32\",\"dim\":%d,\"placement\":\"%s\","
                 "\"allocated\":false,\"error\":\"allocation_failed\"}",
                 N, placement);
        lysedge_emit("bench_result", "unproven", err);
        return;
    }

    uint32_t seed = 0x12345678u + (uint32_t)N;
    uint32_t st = seed;
    for (int i = 0; i < N * N; i++) {
        st = st * 1664525u + 1013904223u;
        A[i] = ((float)((int32_t)(st >> 16) - 32768)) / 32768.0f;
        st = st * 1664525u + 1013904223u;
        B[i] = ((float)((int32_t)(st >> 16) - 32768)) / 32768.0f;
    }

    double *ref_us = (double *)malloc(iters * sizeof(double));
    double *opt_us = (double *)malloc(iters * sizeof(double));

    for (size_t i = 0; i < warmup_n + iters; i++) {
        int64_t t0 = esp_timer_get_time();
        gemm_f32_scalar(A, B, C, N, N, N);
        int64_t t1 = esp_timer_get_time();
        if (i >= warmup_n) ref_us[i - warmup_n] = (double)(t1 - t0);
        vTaskDelay(1);
    }
    memcpy(C_ref_save, C, mat_bytes);
    uint32_t ref_crc = lysedge_crc32_ieee((const uint8_t *)C, mat_bytes);

    memset(C, 0, mat_bytes);
    for (size_t i = 0; i < warmup_n + iters; i++) {
        int64_t t0 = esp_timer_get_time();
        dspm_mult_f32_aes3(A, B, C, N, N, N);
        int64_t t1 = esp_timer_get_time();
        if (i >= warmup_n) opt_us[i - warmup_n] = (double)(t1 - t0);
        vTaskDelay(1);
    }
    uint32_t opt_crc = lysedge_crc32_ieee((const uint8_t *)C, mat_bytes);

    double max_err = 0.0;
    for (int i = 0; i < N * N; i++) {
        double d = fabs((double)C_ref_save[i] - (double)C[i]);
        if (d > max_err) max_err = d;
    }

    lysedge_stats_t sref, sopt;
    lysedge_compute_stats(ref_us, iters, warmup_n, &sref);
    lysedge_compute_stats(opt_us, iters, warmup_n, &sopt);
    double ops = 2.0 * (double)N * (double)N * (double)N;
    double ref_mflops = (sref.p50 > 0.0) ? (ops / sref.p50) : 0.0;
    double opt_mflops = (sopt.p50 > 0.0) ? (ops / sopt.p50) : 0.0;
    double speedup = (sopt.p50 > 0.0) ? (sref.p50 / sopt.p50) : 0.0;

    char *jref = lysedge_format_stats_with_samples_alloc(&sref, ref_us, "us", 1);
    char *jopt = lysedge_format_stats_with_samples_alloc(&sopt, opt_us, "us", 1);

    if (jref && jopt) {
        size_t out_cap = strlen(jref) + strlen(jopt) + 700;
        char *out = (char *)malloc(out_cap);
        if (out) {
            snprintf(
                out, out_cap,
                "{\"suite\":\"gemm\",\"dtype\":\"fp32\",\"dim\":%d,\"placement\":\"%s\","
                "\"external_ram\":%s,\"seed\":\"0x%08lx\",\"prng\":\"lcg_1664525_1013904223\","
                "\"ref_crc32\":\"0x%08lx\",\"opt_crc32\":\"0x%08lx\","
                "\"kernel_ref\":\"scalar_c_o2\",\"kernel_opt\":\"dspm_mult_f32_aes3\","
                "\"max_abs_err\":%.7f,\"verified\":%s,"
                "\"ref_mops_p50\":%.3f,\"opt_mops_p50\":%.3f,\"speedup_p50\":%.3f,"
                "\"ref_us\":%s,\"opt_us\":%s}",
                N, placement, esp_ptr_external_ram(A) ? "true" : "false",
                (unsigned long)seed, (unsigned long)ref_crc, (unsigned long)opt_crc,
                max_err, (max_err <= 1e-4) ? "true" : "false",
                ref_mflops, opt_mflops, speedup, jref, jopt);
            lysedge_emit("bench_result", "measured", out);
            free(out);
        }
    }

    free(jref);
    free(jopt);
    free(ref_us);
    free(opt_us);
    heap_caps_free(A);
    heap_caps_free(B);
    heap_caps_free(C);
    heap_caps_free(C_ref_save);
}

static void run_int8_gemm_case(int N, const char *placement, uint32_t caps)
{
    const size_t warmup_n = 3;
    const size_t iters = 30;
    int stride = (N + 15) & ~15;
    size_t ab_bytes = (size_t)N * (size_t)stride;
    size_t c_bytes = (size_t)N * (size_t)N * sizeof(int32_t);

    int8_t *A = (int8_t *)heap_caps_aligned_alloc(16, ab_bytes, caps | MALLOC_CAP_8BIT);
    int8_t *B_T = (int8_t *)heap_caps_aligned_alloc(16, ab_bytes, caps | MALLOC_CAP_8BIT);
    int32_t *C = (int32_t *)heap_caps_aligned_alloc(16, c_bytes, caps | MALLOC_CAP_8BIT);
    int32_t *C_ref_save = (int32_t *)heap_caps_aligned_alloc(16, c_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    if (!A || !B_T || !C || !C_ref_save) {
        if (A) heap_caps_free(A);
        if (B_T) heap_caps_free(B_T);
        if (C) heap_caps_free(C);
        if (C_ref_save) heap_caps_free(C_ref_save);
        char err[256];
        snprintf(err, sizeof(err),
                 "{\"suite\":\"gemm\",\"dtype\":\"int8_acc32\",\"dim\":%d,\"placement\":\"%s\","
                 "\"allocated\":false,\"error\":\"allocation_failed\"}",
                 N, placement);
        lysedge_emit("bench_result", "unproven", err);
        return;
    }
    memset(A, 0, ab_bytes);
    memset(B_T, 0, ab_bytes);

    uint32_t seed = 0x87654321u + (uint32_t)N;
    uint32_t st = seed;
    for (int i = 0; i < N; i++) {
        for (int k = 0; k < N; k++) {
            st = st * 1664525u + 1013904223u;
            if (i == 0 && k < 8) {
                A[i * stride + k] = (k & 1) ? 127 : -128;
                B_T[i * stride + k] = (k & 1) ? -128 : 127;
            } else {
                A[i * stride + k] = (int8_t)((st >> 24) & 0xFF);
                st = st * 1664525u + 1013904223u;
                B_T[i * stride + k] = (int8_t)((st >> 24) & 0xFF);
            }
        }
    }

    double *ref_us = (double *)malloc(iters * sizeof(double));
    double *opt_us = (double *)malloc(iters * sizeof(double));

    for (size_t it = 0; it < warmup_n + iters; it++) {
        int64_t t0 = esp_timer_get_time();
        for (int i = 0; i < N; i++) {
            const int8_t *ar = &A[i * stride];
            for (int j = 0; j < N; j++) {
                const int8_t *br = &B_T[j * stride];
                int32_t acc = 0;
                for (int k = 0; k < N; k++) acc += (int32_t)ar[k] * (int32_t)br[k];
                C[i * N + j] = acc;
            }
        }
        int64_t t1 = esp_timer_get_time();
        if (it >= warmup_n) ref_us[it - warmup_n] = (double)(t1 - t0);
        vTaskDelay(1);
    }
    memcpy(C_ref_save, C, c_bytes);
    uint32_t ref_crc = lysedge_crc32_ieee((const uint8_t *)C, c_bytes);

    memset(C, 0, c_bytes);
    for (size_t it = 0; it < warmup_n + iters; it++) {
        int64_t t0 = esp_timer_get_time();
        for (int i = 0; i < N; i++) {
            const int8_t *ar = &A[i * stride];
            for (int j = 0; j < N; j++) {
                const int8_t *br = &B_T[j * stride];
                C[i * N + j] = dotprod_s8_pie_s3(ar, br, N);
            }
        }
        int64_t t1 = esp_timer_get_time();
        if (it >= warmup_n) opt_us[it - warmup_n] = (double)(t1 - t0);
        vTaskDelay(1);
    }
    uint32_t opt_crc = lysedge_crc32_ieee((const uint8_t *)C, c_bytes);

    int32_t max_err = 0;
    int mismatches = 0;
    for (int i = 0; i < N * N; i++) {
        int32_t d = abs(C_ref_save[i] - C[i]);
        if (d > max_err) max_err = d;
        if (d != 0) mismatches++;
    }

    lysedge_stats_t sref, sopt;
    lysedge_compute_stats(ref_us, iters, warmup_n, &sref);
    lysedge_compute_stats(opt_us, iters, warmup_n, &sopt);
    double ops = 2.0 * (double)N * (double)N * (double)N;
    double ref_mops = (sref.p50 > 0.0) ? (ops / sref.p50) : 0.0;
    double opt_mops = (sopt.p50 > 0.0) ? (ops / sopt.p50) : 0.0;
    double speedup = (sopt.p50 > 0.0) ? (sref.p50 / sopt.p50) : 0.0;

    char *jref = lysedge_format_stats_with_samples_alloc(&sref, ref_us, "us", 1);
    char *jopt = lysedge_format_stats_with_samples_alloc(&sopt, opt_us, "us", 1);

    if (jref && jopt) {
        size_t out_cap = strlen(jref) + strlen(jopt) + 720;
        char *out = (char *)malloc(out_cap);
        if (out) {
            snprintf(
                out, out_cap,
                "{\"suite\":\"gemm\",\"dtype\":\"int8_acc32\",\"dim\":%d,\"row_stride\":%d,\"placement\":\"%s\","
                "\"external_ram\":%s,\"seed\":\"0x%08lx\",\"prng\":\"lcg_1664525_1013904223\","
                "\"ref_crc32\":\"0x%08lx\",\"opt_crc32\":\"0x%08lx\","
                "\"kernel_ref\":\"scalar_c_o2\",\"kernel_opt\":\"pie_s3_ee_vmulas_s8_accx\","
                "\"max_abs_err\":%ld,\"mismatches\":%d,\"verified\":%s,"
                "\"ref_mops_p50\":%.3f,\"opt_mops_p50\":%.3f,\"speedup_p50\":%.3f,"
                "\"ref_us\":%s,\"opt_us\":%s}",
                N, stride, placement, esp_ptr_external_ram(A) ? "true" : "false",
                (unsigned long)seed, (unsigned long)ref_crc, (unsigned long)opt_crc,
                (long)max_err, mismatches, (max_err == 0 && mismatches == 0) ? "true" : "false",
                ref_mops, opt_mops, speedup, jref, jopt);
            lysedge_emit("bench_result", "measured", out);
            free(out);
        }
    }

    free(jref);
    free(jopt);
    free(ref_us);
    free(opt_us);
    heap_caps_free(A);
    heap_caps_free(B_T);
    heap_caps_free(C);
    heap_caps_free(C_ref_save);
}

void bench_run_gemm(void)
{
    run_fp32_gemm_case(32, "sram", MALLOC_CAP_INTERNAL);
    run_fp32_gemm_case(64, "sram", MALLOC_CAP_INTERNAL);
    run_fp32_gemm_case(128, "sram", MALLOC_CAP_INTERNAL);
    run_fp32_gemm_case(128, "psram", MALLOC_CAP_SPIRAM);

    run_int8_gemm_case(32, "sram", MALLOC_CAP_INTERNAL);
    run_int8_gemm_case(37, "sram_tail_test", MALLOC_CAP_INTERNAL);
    run_int8_gemm_case(64, "sram", MALLOC_CAP_INTERNAL);
    run_int8_gemm_case(128, "sram", MALLOC_CAP_INTERNAL);
    run_int8_gemm_case(128, "psram", MALLOC_CAP_SPIRAM);
}
