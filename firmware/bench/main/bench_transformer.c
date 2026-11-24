#include "bench_suites.h"
#include "lysedge_hw.h"
#include "lysedge_proto.h"
#include "lysedge_stats.h"
#include "transformer_model.h"

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "mbedtls/sha256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    double qkv_us;
    double attn_us;
    double out_proj_us;
    double ln1_us;
    double ffn_us;
    double ln2_us;
    double total_us;
} tf_stage_us_t;

static inline int8_t clamp_i8(int32_t v)
{
    if (v < -128) return -128;
    if (v > 127) return 127;
    return (int8_t)v;
}

static inline int8_t rshift_round_sat_i8(int32_t acc, int shift)
{
    int32_t half = (shift > 0) ? (1 << (shift - 1)) : 0;
    int32_t val = (acc + half) >> shift;
    return clamp_i8(val);
}

static uint32_t int_isqrt_u32(uint32_t n)
{
    if (n == 0) return 0;
    uint32_t bit = 1u << 30;
    while (bit > n) bit >>= 2;
    uint32_t res = 0;
    while (bit != 0) {
        if (n >= res + bit) {
            n -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

static uint32_t int_layernorm_row(const int8_t *row, const int8_t *gamma, const int8_t *beta, int8_t *out)
{
    int32_t s = 0;
    for (int j = 0; j < LYSEDGE_TF_D_MODEL; j++) s += (int32_t)row[j];
    int32_t mean = s / LYSEDGE_TF_D_MODEL;
    uint32_t var_sum = 0;
    int32_t diff[LYSEDGE_TF_D_MODEL];
    for (int j = 0; j < LYSEDGE_TF_D_MODEL; j++) {
        diff[j] = (int32_t)row[j] - mean;
        var_sum += (uint32_t)(diff[j] * diff[j]);
    }
    uint32_t std_q4 = int_isqrt_u32(var_sum * 8u + 16u);
    if (std_q4 < 4u) std_q4 = 4u;
    for (int j = 0; j < LYSEDGE_TF_D_MODEL; j++) {
        int32_t norm = (diff[j] * 128) / (int32_t)std_q4;
        int32_t scaled = (norm * (int32_t)gamma[j]) >> 7;
        out[j] = clamp_i8(scaled + (int32_t)beta[j]);
    }
    return var_sum;
}

static inline int32_t dot_s8_scalar(const int8_t *a, const int8_t *b, int len)
{
    int32_t acc = 0;
    for (int k = 0; k < len; k++) acc += (int32_t)a[k] * (int32_t)b[k];
    return acc;
}

/* ESP32-S3 PIE 128-bit SIMD INT8 dot product (len must be multiple of 16, 16-byte aligned) */
static inline int32_t dot_s8_pie_aligned(const int8_t *a, const int8_t *b, int len)
{
    int32_t sum = 0;
    int cnt = len >> 4;
    const int8_t *pa = a;
    const int8_t *pb = b;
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

static void linear_i8(const int8_t *X, const int8_t *W, const int32_t *b,
                      int8_t *Y, int rows, int in_dim, int out_dim, int shift, bool use_simd)
{
    for (int t = 0; t < rows; t++) {
        const int8_t *xrow = &X[t * in_dim];
        int8_t *yrow = &Y[t * out_dim];
        for (int o = 0; o < out_dim; o++) {
            const int8_t *wrow = &W[o * in_dim];
            int32_t acc = use_simd ? dot_s8_pie_aligned(xrow, wrow, in_dim)
                                   : dot_s8_scalar(xrow, wrow, in_dim);
            acc += b[o];
            yrow[o] = rshift_round_sat_i8(acc, shift);
        }
    }
}

typedef struct {
    int8_t __attribute__((aligned(16))) Q[LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL];
    int8_t __attribute__((aligned(16))) K[LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL];
    int8_t __attribute__((aligned(16))) V[LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL];
    int8_t __attribute__((aligned(16))) attn_out[LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL];
    int8_t __attribute__((aligned(16))) proj_o[LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL];
    int8_t __attribute__((aligned(16))) res[LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL];
    int8_t __attribute__((aligned(16))) ln1[LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL];
    int8_t __attribute__((aligned(16))) ff1[LYSEDGE_TF_SEQ * LYSEDGE_TF_D_FF];
    int8_t __attribute__((aligned(16))) ff2[LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL];
    int32_t scores[LYSEDGE_TF_SEQ * LYSEDGE_TF_SEQ];
    int32_t probs[LYSEDGE_TF_SEQ * LYSEDGE_TF_SEQ];
} tf_workspace_t;

static void transformer_forward(const int8_t *X, int8_t *out, tf_workspace_t *ws,
                                bool use_simd, tf_stage_us_t *st,
                                int *ln1_zero_var_rows, int *ln2_zero_var_rows)
{
    int64_t t0 = esp_timer_get_time();
    linear_i8(X, tf_Wq, tf_bq, ws->Q, LYSEDGE_TF_SEQ, LYSEDGE_TF_D_MODEL, LYSEDGE_TF_D_MODEL, 9, use_simd);
    linear_i8(X, tf_Wk, tf_bk, ws->K, LYSEDGE_TF_SEQ, LYSEDGE_TF_D_MODEL, LYSEDGE_TF_D_MODEL, 9, use_simd);
    linear_i8(X, tf_Wv, tf_bv, ws->V, LYSEDGE_TF_SEQ, LYSEDGE_TF_D_MODEL, LYSEDGE_TF_D_MODEL, 9, use_simd);
    int64_t t1 = esp_timer_get_time();

    for (int h = 0; h < LYSEDGE_TF_N_HEADS; h++) {
        int c0 = h * LYSEDGE_TF_D_HEAD;
        for (int t = 0; t < LYSEDGE_TF_SEQ; t++) {
            const int8_t *qh = &ws->Q[t * LYSEDGE_TF_D_MODEL + c0];
            int32_t smax = -2147483647;
            for (int j = 0; j < LYSEDGE_TF_SEQ; j++) {
                const int8_t *kh = &ws->K[j * LYSEDGE_TF_D_MODEL + c0];
                int32_t dot = use_simd ? dot_s8_pie_aligned(qh, kh, LYSEDGE_TF_D_HEAD)
                                       : dot_s8_scalar(qh, kh, LYSEDGE_TF_D_HEAD);
                int32_t sc = dot >> 8;
                ws->scores[t * LYSEDGE_TF_SEQ + j] = sc;
                if (sc > smax) smax = sc;
            }
            int32_t esum = 0;
            int32_t exps[LYSEDGE_TF_SEQ];
            for (int j = 0; j < LYSEDGE_TF_SEQ; j++) {
                int32_t d = smax - ws->scores[t * LYSEDGE_TF_SEQ + j];
                if (d < 0) d = 0;
                else if (d > 255) d = 255;
                exps[j] = (int32_t)tf_softmax_exp_lut[d];
                esum += exps[j];
            }
            if (esum <= 0) esum = 1;
            for (int j = 0; j < LYSEDGE_TF_SEQ; j++) {
                ws->probs[t * LYSEDGE_TF_SEQ + j] = (exps[j] * 256) / esum;
            }
        }
        for (int t = 0; t < LYSEDGE_TF_SEQ; t++) {
            for (int d = 0; d < LYSEDGE_TF_D_HEAD; d++) {
                int32_t acc = 0;
                for (int j = 0; j < LYSEDGE_TF_SEQ; j++) {
                    acc += ws->probs[t * LYSEDGE_TF_SEQ + j] * (int32_t)ws->V[j * LYSEDGE_TF_D_MODEL + c0 + d];
                }
                ws->attn_out[t * LYSEDGE_TF_D_MODEL + c0 + d] = clamp_i8((acc + 128) >> 8);
            }
        }
    }
    int64_t t2 = esp_timer_get_time();

    linear_i8(ws->attn_out, tf_Wo, tf_bo, ws->proj_o, LYSEDGE_TF_SEQ, LYSEDGE_TF_D_MODEL, LYSEDGE_TF_D_MODEL, 9, use_simd);
    int64_t t3 = esp_timer_get_time();

    for (int i = 0; i < LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL; i++) {
        ws->res[i] = clamp_i8((int32_t)X[i] + (int32_t)ws->proj_o[i]);
    }
    int z1 = 0;
    for (int t = 0; t < LYSEDGE_TF_SEQ; t++) {
        if (int_layernorm_row(&ws->res[t * LYSEDGE_TF_D_MODEL], tf_ln1_g, tf_ln1_b, &ws->ln1[t * LYSEDGE_TF_D_MODEL]) == 0u) {
            z1++;
        }
    }
    int64_t t4 = esp_timer_get_time();

    linear_i8(ws->ln1, tf_W1, tf_b1, ws->ff1, LYSEDGE_TF_SEQ, LYSEDGE_TF_D_MODEL, LYSEDGE_TF_D_FF, 9, use_simd);
    for (int i = 0; i < LYSEDGE_TF_SEQ * LYSEDGE_TF_D_FF; i++) {
        if (ws->ff1[i] < 0) ws->ff1[i] = 0;
    }
    linear_i8(ws->ff1, tf_W2, tf_b2, ws->ff2, LYSEDGE_TF_SEQ, LYSEDGE_TF_D_FF, LYSEDGE_TF_D_MODEL, 10, use_simd);
    int64_t t5 = esp_timer_get_time();

    for (int i = 0; i < LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL; i++) {
        ws->res[i] = clamp_i8((int32_t)ws->ln1[i] + (int32_t)ws->ff2[i]);
    }
    int z2 = 0;
    for (int t = 0; t < LYSEDGE_TF_SEQ; t++) {
        if (int_layernorm_row(&ws->res[t * LYSEDGE_TF_D_MODEL], tf_ln2_g, tf_ln2_b, &out[t * LYSEDGE_TF_D_MODEL]) == 0u) {
            z2++;
        }
    }
    int64_t t6 = esp_timer_get_time();

    if (ln1_zero_var_rows) *ln1_zero_var_rows = z1;
    if (ln2_zero_var_rows) *ln2_zero_var_rows = z2;

    if (st) {
        st->qkv_us = (double)(t1 - t0);
        st->attn_us = (double)(t2 - t1);
        st->out_proj_us = (double)(t3 - t2);
        st->ln1_us = (double)(t4 - t3);
        st->ffn_us = (double)(t5 - t4);
        st->ln2_us = (double)(t6 - t5);
        st->total_us = (double)(t6 - t0);
    }
}

static void sha256_hex(const uint8_t *data, size_t len, char out_hex[65])
{
    uint8_t digest[32];
    mbedtls_sha256(data, len, digest, 0);
    for (int i = 0; i < 32; i++) {
        snprintf(out_hex + i * 2, 3, "%02x", digest[i]);
    }
    out_hex[64] = '\0';
}

static char *format_stage_stats_bundle(const double *qkv, const double *attn, const double *outp,
                                       const double *ln1, const double *ffn, const double *ln2,
                                       size_t n, size_t warmup_n)
{
    lysedge_stats_t s_qkv, s_attn, s_outp, s_ln1, s_ffn, s_ln2;
    lysedge_compute_stats(qkv, n, warmup_n, &s_qkv);
    lysedge_compute_stats(attn, n, warmup_n, &s_attn);
    lysedge_compute_stats(outp, n, warmup_n, &s_outp);
    lysedge_compute_stats(ln1, n, warmup_n, &s_ln1);
    lysedge_compute_stats(ffn, n, warmup_n, &s_ffn);
    lysedge_compute_stats(ln2, n, warmup_n, &s_ln2);

    char *j_qkv  = lysedge_format_stats_with_samples_alloc(&s_qkv, qkv, "us", 1);
    char *j_attn = lysedge_format_stats_with_samples_alloc(&s_attn, attn, "us", 1);
    char *j_outp = lysedge_format_stats_with_samples_alloc(&s_outp, outp, "us", 1);
    char *j_ln1  = lysedge_format_stats_with_samples_alloc(&s_ln1, ln1, "us", 1);
    char *j_ffn  = lysedge_format_stats_with_samples_alloc(&s_ffn, ffn, "us", 1);
    char *j_ln2  = lysedge_format_stats_with_samples_alloc(&s_ln2, ln2, "us", 1);

    char *bundle = NULL;
    if (j_qkv && j_attn && j_outp && j_ln1 && j_ffn && j_ln2) {
        size_t cap = strlen(j_qkv) + strlen(j_attn) + strlen(j_outp) +
                     strlen(j_ln1) + strlen(j_ffn) + strlen(j_ln2) + 160;
        bundle = (char *)malloc(cap);
        if (bundle) {
            snprintf(bundle, cap,
                     "{\"qkv\":%s,\"attn_softmax\":%s,\"out_proj\":%s,\"ln1\":%s,\"ffn\":%s,\"ln2\":%s}",
                     j_qkv, j_attn, j_outp, j_ln1, j_ffn, j_ln2);
        }
    }
    free(j_qkv); free(j_attn); free(j_outp); free(j_ln1); free(j_ffn); free(j_ln2);
    return bundle;
}

void bench_run_transformer(void)
{
    size_t sram_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    tf_workspace_t *ws = (tf_workspace_t *)heap_caps_aligned_alloc(
        16, sizeof(tf_workspace_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    int8_t *out_ref = (int8_t *)heap_caps_aligned_alloc(16, LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    int8_t *out_simd = (int8_t *)heap_caps_aligned_alloc(16, LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t sram_after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t sram_used = (sram_before > sram_after) ? (sram_before - sram_after) : sizeof(tf_workspace_t);

    if (!ws || !out_ref || !out_simd) {
        if (ws) heap_caps_free(ws);
        if (out_ref) heap_caps_free(out_ref);
        if (out_simd) heap_caps_free(out_simd);
        lysedge_emit("tinyml_result", "unproven", "{\"model\":\"mini_transformer_int8\",\"error\":\"alloc_failed\"}");
        return;
    }

    /* 1. Verify ALL 10 deterministic test vectors (scalar vs PIE SIMD) & emit SHA-256 + zero-var counts */
    int total_mismatches = 0;
    int max_abs_diff = 0;
    int z_ln1_vec8 = 0, z_ln2_vec8 = 0;
    char vec_json[2400];
    size_t vpos = 0;
    vpos += snprintf(vec_json + vpos, sizeof(vec_json) - vpos, "[");

    for (int v = 0; v < LYSEDGE_TF_NUM_VECS; v++) {
        const int8_t *inp = &tf_test_inputs[v * LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL];
        int z1 = 0, z2 = 0;
        transformer_forward(inp, out_ref, ws, false, NULL, NULL, NULL);
        transformer_forward(inp, out_simd, ws, true, NULL, &z1, &z2);
        if (v == 8) {
            z_ln1_vec8 = z1;
            z_ln2_vec8 = z2;
        }
        int vmax = 0, vmis = 0;
        for (int i = 0; i < LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL; i++) {
            int d = abs((int)out_ref[i] - (int)out_simd[i]);
            if (d > vmax) vmax = d;
            if (d != 0) vmis++;
        }
        if (vmax > max_abs_diff) max_abs_diff = vmax;
        total_mismatches += vmis;
        char h_simd[65];
        sha256_hex((const uint8_t *)out_simd, LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL, h_simd);
        vpos += snprintf(
            vec_json + vpos, sizeof(vec_json) - vpos,
            "%s{\"idx\":%d,\"out_sha256\":\"%s\",\"simd_match\":%s,\"max_diff\":%d,"
            "\"ln1_zero_var_rows\":%d,\"ln2_zero_var_rows\":%d}",
            v == 0 ? "" : ",", v, h_simd, (vmis == 0) ? "true" : "false", vmax, z1, z2);
    }
    snprintf(vec_json + vpos, sizeof(vec_json) - vpos, "]");

    /* 2. Timed latency benchmark: warmup_n=5, n=50 whole-block + full per-stage distributions */
    const size_t warmup_n = 5;
    const size_t n = 50;
    double *ref_us = (double *)malloc(n * sizeof(double));
    double *simd_us = (double *)malloc(n * sizeof(double));
    double *r_qkv = (double *)malloc(n * sizeof(double));
    double *r_attn = (double *)malloc(n * sizeof(double));
    double *r_outp = (double *)malloc(n * sizeof(double));
    double *r_ln1 = (double *)malloc(n * sizeof(double));
    double *r_ffn = (double *)malloc(n * sizeof(double));
    double *r_ln2 = (double *)malloc(n * sizeof(double));
    double *s_qkv = (double *)malloc(n * sizeof(double));
    double *s_attn = (double *)malloc(n * sizeof(double));
    double *s_outp = (double *)malloc(n * sizeof(double));
    double *s_ln1 = (double *)malloc(n * sizeof(double));
    double *s_ffn = (double *)malloc(n * sizeof(double));
    double *s_ln2 = (double *)malloc(n * sizeof(double));

    double ref_sum[6] = {0}, simd_sum[6] = {0};

    for (size_t i = 0; i < warmup_n + n; i++) {
        const int8_t *inp = &tf_test_inputs[(i % LYSEDGE_TF_NUM_VECS) * LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL];
        tf_stage_us_t s;
        transformer_forward(inp, out_ref, ws, false, &s, NULL, NULL);
        if (i >= warmup_n) {
            size_t k = i - warmup_n;
            ref_us[k] = s.total_us;
            r_qkv[k] = s.qkv_us; r_attn[k] = s.attn_us; r_outp[k] = s.out_proj_us;
            r_ln1[k] = s.ln1_us; r_ffn[k] = s.ffn_us; r_ln2[k] = s.ln2_us;
            ref_sum[0] += s.qkv_us; ref_sum[1] += s.attn_us; ref_sum[2] += s.out_proj_us;
            ref_sum[3] += s.ln1_us; ref_sum[4] += s.ffn_us; ref_sum[5] += s.ln2_us;
        }
    }

    for (size_t i = 0; i < warmup_n + n; i++) {
        const int8_t *inp = &tf_test_inputs[(i % LYSEDGE_TF_NUM_VECS) * LYSEDGE_TF_SEQ * LYSEDGE_TF_D_MODEL];
        tf_stage_us_t s;
        transformer_forward(inp, out_simd, ws, true, &s, NULL, NULL);
        if (i >= warmup_n) {
            size_t k = i - warmup_n;
            simd_us[k] = s.total_us;
            s_qkv[k] = s.qkv_us; s_attn[k] = s.attn_us; s_outp[k] = s.out_proj_us;
            s_ln1[k] = s.ln1_us; s_ffn[k] = s.ffn_us; s_ln2[k] = s.ln2_us;
            simd_sum[0] += s.qkv_us; simd_sum[1] += s.attn_us; simd_sum[2] += s.out_proj_us;
            simd_sum[3] += s.ln1_us; simd_sum[4] += s.ffn_us; simd_sum[5] += s.ln2_us;
        }
    }

    lysedge_stats_t sr, ss;
    lysedge_compute_stats(ref_us, n, warmup_n, &sr);
    lysedge_compute_stats(simd_us, n, warmup_n, &ss);
    double speedup = (ss.p50 > 0.0) ? (sr.p50 / ss.p50) : 0.0;
    lysedge_hw_set_last_inference_ms(ss.p50 / 1000.0, true);

    char *jr = lysedge_format_stats_with_samples_alloc(&sr, ref_us, "us", 1);
    char *js = lysedge_format_stats_with_samples_alloc(&ss, simd_us, "us", 1);
    char *j_st_ref = format_stage_stats_bundle(r_qkv, r_attn, r_outp, r_ln1, r_ffn, r_ln2, n, warmup_n);
    char *j_st_simd = format_stage_stats_bundle(s_qkv, s_attn, s_outp, s_ln1, s_ffn, s_ln2, n, warmup_n);

    if (jr && js && j_st_ref && j_st_simd) {
        size_t out_cap = strlen(jr) + strlen(js) + strlen(j_st_ref) + strlen(j_st_simd) + strlen(vec_json) + 1200;
        char *out = (char *)malloc(out_cap);
        if (out) {
            snprintf(
                out, out_cap,
                "{\"model\":\"mini_transformer_int8\",\"framework\":\"custom_int8_pie_s3\","
                "\"arch\":{\"seq_len\":%d,\"d_model\":%d,\"n_heads\":%d,\"d_head\":%d,\"d_ff\":%d,\"layers\":1},"
                "\"weights_sha256\":\"%s\",\"vectors_sha256\":\"%s\","
                "\"num_vectors\":%d,\"scalar_vs_simd_max_diff\":%d,\"scalar_vs_simd_mismatches\":%d,"
                "\"zero_var_fixture\":{\"idx\":8,\"ln1_zero_var_rows\":%d,\"ln2_zero_var_rows\":%d},"
                "\"memory\":{\"workspace_struct_bytes\":%u,\"sram_alloc_bytes\":%u,\"psram_alloc_bytes\":0,\"weights_rodata_bytes\":9216},"
                "\"speedup_whole_block_p50\":%.3f,"
                "\"scalar_us\":%s,\"simd_us\":%s,"
                "\"stage_mean_us_scalar\":{\"qkv\":%.1f,\"attn_softmax\":%.1f,\"out_proj\":%.1f,\"ln1\":%.1f,\"ffn\":%.1f,\"ln2\":%.1f},"
                "\"stage_mean_us_simd\":{\"qkv\":%.1f,\"attn_softmax\":%.1f,\"out_proj\":%.1f,\"ln1\":%.1f,\"ffn\":%.1f,\"ln2\":%.1f},"
                "\"stage_stats_us_scalar\":%s,"
                "\"stage_stats_us_simd\":%s,"
                "\"vectors\":%s}",
                LYSEDGE_TF_SEQ, LYSEDGE_TF_D_MODEL, LYSEDGE_TF_N_HEADS, LYSEDGE_TF_D_HEAD, LYSEDGE_TF_D_FF,
                LYSEDGE_TF_WEIGHTS_SHA256, LYSEDGE_TF_VECTORS_SHA256,
                LYSEDGE_TF_NUM_VECS, max_abs_diff, total_mismatches,
                z_ln1_vec8, z_ln2_vec8,
                (unsigned)sizeof(tf_workspace_t), (unsigned)sram_used,
                speedup, jr, js,
                ref_sum[0] / n, ref_sum[1] / n, ref_sum[2] / n,
                ref_sum[3] / n, ref_sum[4] / n, ref_sum[5] / n,
                simd_sum[0] / n, simd_sum[1] / n, simd_sum[2] / n,
                simd_sum[3] / n, simd_sum[4] / n, simd_sum[5] / n,
                j_st_ref, j_st_simd,
                vec_json);
            lysedge_emit("tinyml_result", "measured", out);
            free(out);
        }
    }

    /* Emit clearly labeled ESTIMATED scaling study (never mixed into measured record) */
    double base_ms = ss.p50 / 1000.0;
    char est[512];
    snprintf(
        est, sizeof(est),
        "{\"model\":\"mini_transformer_scaling_study\",\"basis\":\"measured_16x32_simd_p50_ms_%.3f\","
        "\"extrapolations\":["
        "{\"config\":\"1L seq=32 d=64 h=4 dff=128\",\"est_weights_kb\":33.0,\"est_latency_ms\":%.2f,\"fits_sram\":true},"
        "{\"config\":\"2L seq=64 d=64 h=4 dff=128\",\"est_weights_kb\":66.0,\"est_latency_ms\":%.2f,\"fits_sram\":true},"
        "{\"config\":\"4L seq=128 d=128 h=4 dff=256\",\"est_weights_kb\":528.0,\"est_latency_ms\":%.2f,\"fits_sram\":false,\"needs_psram\":true}"
        "]}",
        base_ms, base_ms * 8.0, base_ms * 36.0, base_ms * 288.0);
    lysedge_emit("tinyml_scaling", "estimated", est);

    free(jr); free(js); free(j_st_ref); free(j_st_simd);
    free(ref_us); free(simd_us);
    free(r_qkv); free(r_attn); free(r_outp); free(r_ln1); free(r_ffn); free(r_ln2);
    free(s_qkv); free(s_attn); free(s_outp); free(s_ln1); free(s_ffn); free(s_ln2);
    heap_caps_free(ws);
    heap_caps_free(out_ref);
    heap_caps_free(out_simd);
}
