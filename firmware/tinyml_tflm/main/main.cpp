#include "cnn_model_layers.h"
#include "cnn_model_tflite.h"
#include "lysedge_hw.h"
#include "lysedge_proto.h"
#include "lysedge_stats.h"

#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_nn.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/schema/schema_generated.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(CONFIG_NN_OPTIMIZED)
#define TFLM_PROFILE_NAME "tinyml_tflm_espnn"
#define TFLM_VARIANT_NAME "esp_nn_s3_pie_simd"
#else
#define TFLM_PROFILE_NAME "tinyml_tflm_ref"
#define TFLM_VARIANT_NAME "ansi_c_reference"
#endif

static void emit_direct_layer(const char *model_name, const char *dims,
                              int vectors_checked, int max_diff, int mismatches,
                              int sram_bytes, int scratch_bytes,
                              const double *t_ansi, const double *t_s3,
                              size_t n, size_t warmup_n)
{
    lysedge_stats_t sa, ss;
    lysedge_compute_stats(t_ansi, n, warmup_n, &sa);
    lysedge_compute_stats(t_s3, n, warmup_n, &ss);
    char *ja = lysedge_format_stats_with_samples_alloc(&sa, t_ansi, "us", 1);
    char *js = lysedge_format_stats_with_samples_alloc(&ss, t_s3, "us", 1);
    if (ja && js) {
        size_t cap = strlen(ja) + strlen(js) + 512;
        char *out_j = (char *)malloc(cap);
        if (out_j) {
            snprintf(
                out_j, cap,
                "{\"model\":\"%s\",\"framework\":\"esp-nn\",\"variant\":\"ansi_vs_s3_pie\","
                "\"dims\":\"%s\",\"vectors_checked\":%d,\"max_abs_diff\":%d,\"mismatches\":%d,\"verified\":%s,"
                "\"speedup_p50\":%.3f,\"memory\":{\"sram_alloc_bytes\":%d,\"scratch_bytes\":%d},"
                "\"ref_us\":%s,\"opt_us\":%s}",
                model_name, dims, vectors_checked, max_diff, mismatches,
                (max_diff == 0 && mismatches == 0 && vectors_checked == LYSEDGE_CNN_NUM_VECTORS) ? "true" : "false",
                (ss.p50 > 0) ? (sa.p50 / ss.p50) : 0.0,
                sram_bytes, scratch_bytes, ja, js);
            lysedge_emit("tinyml_result", "measured", out_j);
            free(out_j);
        }
    }
    free(ja);
    free(js);
}

static void run_direct_espnn_kernel_bench(void)
{
#if defined(CONFIG_NN_OPTIMIZED) && defined(CONFIG_IDF_TARGET_ESP32S3)
    const size_t warmup_n = 5;
    const size_t n = 50;

    // Shared per-vector intermediate tensors across ALL 20 frozen deterministic vectors
    int8_t *out_ansi = (int8_t *)heap_caps_aligned_alloc(16, 14 * 14 * 8, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    int8_t *out_s3   = (int8_t *)heap_caps_aligned_alloc(16, 14 * 14 * 8, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    int8_t *dw_inputs = (int8_t *)heap_caps_aligned_alloc(16, LYSEDGE_CNN_NUM_VECTORS * 7 * 7 * 8, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    int8_t *pw_inputs = (int8_t *)heap_caps_aligned_alloc(16, LYSEDGE_CNN_NUM_VECTORS * 5 * 5 * 8, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    int8_t *fc_inputs = (int8_t *)heap_caps_aligned_alloc(16, LYSEDGE_CNN_NUM_VECTORS * 16, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!out_ansi || !out_s3 || !dw_inputs || !pw_inputs || !fc_inputs) {
        if (out_ansi) heap_caps_free(out_ansi);
        if (out_s3) heap_caps_free(out_s3);
        if (dw_inputs) heap_caps_free(dw_inputs);
        if (pw_inputs) heap_caps_free(pw_inputs);
        if (fc_inputs) heap_caps_free(fc_inputs);
        lysedge_emit("tinyml_result", "unproven", "{\"model\":\"esp_nn_direct\",\"framework\":\"esp-nn\",\"error\":\"alloc_failed\"}");
        return;
    }

    double t_ansi[50], t_s3[50];

    // 1. Conv2D (16x16x1 -> 14x14x8, 3x3, valid, ReLU) — sweep ALL 20 vectors for exact ANSI vs S3 parity
    const data_dims_t c1_in  = {16, 16, 1, 1};
    const data_dims_t c1_flt = {3, 3, 1, 8};
    const data_dims_t c1_out = {14, 14, 8, 1};
    const conv_params_t c1_p = {
        .in_offset = -CNN_IN_ZP,
        .out_offset = CNN_C1_ZP,
        .stride = {1, 1},
        .padding = {0, 0},
        .dilation = {1, 1},
        .activation = {CNN_C1_ZP, 127},
    };
    quant_data_t c1_q = {.shift = (int32_t *)cnn_conv1_shift, .mult = (int32_t *)cnn_conv1_mult};
    int scratch_sz = esp_nn_get_conv_scratch_size_esp32s3(&c1_in, &c1_flt, &c1_out, &c1_p);
    void *scratch = scratch_sz > 0 ? heap_caps_aligned_alloc(16, scratch_sz, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) : NULL;
    if (scratch) esp_nn_set_conv_scratch_buf_esp32s3(scratch);

    int c1_max_diff = 0, c1_mis = 0;
    for (int v = 0; v < LYSEDGE_CNN_NUM_VECTORS; v++) {
        const int8_t *inp = &lysedge_cnn_inputs[v * LYSEDGE_CNN_INPUT_LEN];
        esp_nn_conv_s8_ansi(&c1_in, inp, &c1_flt, cnn_conv1_w, cnn_conv1_b, &c1_out, out_ansi, &c1_p, &c1_q);
        esp_nn_conv_s8_esp32s3(&c1_in, inp, &c1_flt, cnn_conv1_w, cnn_conv1_b, &c1_out, out_s3, &c1_p, &c1_q);
        for (int i = 0; i < 14 * 14 * 8; i++) {
            int d = abs((int)out_ansi[i] - (int)out_s3[i]);
            if (d > c1_max_diff) c1_max_diff = d;
            if (d != 0) c1_mis++;
        }
        esp_nn_max_pool_s8_ansi(out_s3, 14, 14, &dw_inputs[v * 7 * 7 * 8], 7, 7, 2, 2, 2, 2, 0, 0, -128, 127, 8);
    }
    for (size_t i = 0; i < warmup_n + n; i++) {
        const int8_t *inp = &lysedge_cnn_inputs[(i % LYSEDGE_CNN_NUM_VECTORS) * LYSEDGE_CNN_INPUT_LEN];
        int64_t a0 = esp_timer_get_time();
        esp_nn_conv_s8_ansi(&c1_in, inp, &c1_flt, cnn_conv1_w, cnn_conv1_b, &c1_out, out_ansi, &c1_p, &c1_q);
        int64_t a1 = esp_timer_get_time();
        int64_t s0 = esp_timer_get_time();
        esp_nn_conv_s8_esp32s3(&c1_in, inp, &c1_flt, cnn_conv1_w, cnn_conv1_b, &c1_out, out_s3, &c1_p, &c1_q);
        int64_t s1 = esp_timer_get_time();
        if (i >= warmup_n) {
            t_ansi[i - warmup_n] = (double)(a1 - a0);
            t_s3[i - warmup_n]   = (double)(s1 - s0);
        }
    }
    emit_direct_layer("esp_nn_direct_conv2d_3x3", "16x16x1->14x14x8",
                      LYSEDGE_CNN_NUM_VECTORS, c1_max_diff, c1_mis,
                      14 * 14 * 8 + scratch_sz, scratch_sz, t_ansi, t_s3, n, warmup_n);
    if (scratch) heap_caps_free(scratch);

    // 2. DepthwiseConv2D (7x7x8 -> 5x5x8, 3x3, valid, ReLU) — sweep ALL 20 vectors
    const data_dims_t dw_in_d  = {7, 7, 8, 1};
    const data_dims_t dw_flt_d = {3, 3, 8, 1};
    const data_dims_t dw_out_d = {5, 5, 8, 1};
    const dw_conv_params_t dw_p = {
        .in_offset = -CNN_P1_ZP,
        .out_offset = CNN_DW2_ZP,
        .ch_mult = 1,
        .stride = {1, 1},
        .padding = {0, 0},
        .dilation = {1, 1},
        .activation = {CNN_DW2_ZP, 127},
    };
    quant_data_t dw_q = {.shift = (int32_t *)cnn_dw2_shift, .mult = (int32_t *)cnn_dw2_mult};
    int dw_scr_sz = esp_nn_get_depthwise_conv_scratch_size_esp32s3(&dw_in_d, &dw_flt_d, &dw_out_d, &dw_p);
    void *dw_scr = dw_scr_sz > 0 ? heap_caps_aligned_alloc(16, dw_scr_sz, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) : NULL;
    if (dw_scr) esp_nn_set_depthwise_conv_scratch_buf_esp32s3(dw_scr);

    int dw_max = 0, dw_mis = 0;
    for (int v = 0; v < LYSEDGE_CNN_NUM_VECTORS; v++) {
        const int8_t *inp = &dw_inputs[v * 7 * 7 * 8];
        esp_nn_depthwise_conv_s8_ansi(&dw_in_d, inp, &dw_flt_d, cnn_dw2_w, cnn_dw2_b, &dw_out_d, out_ansi, &dw_p, &dw_q);
        esp_nn_depthwise_conv_s8_esp32s3(&dw_in_d, inp, &dw_flt_d, cnn_dw2_w, cnn_dw2_b, &dw_out_d, out_s3, &dw_p, &dw_q);
        for (int i = 0; i < 5 * 5 * 8; i++) {
            int d = abs((int)out_ansi[i] - (int)out_s3[i]);
            if (d > dw_max) dw_max = d;
            if (d != 0) dw_mis++;
        }
        memcpy(&pw_inputs[v * 5 * 5 * 8], out_s3, 5 * 5 * 8);
    }
    for (size_t i = 0; i < warmup_n + n; i++) {
        const int8_t *inp = &dw_inputs[(i % LYSEDGE_CNN_NUM_VECTORS) * 7 * 7 * 8];
        int64_t a0 = esp_timer_get_time();
        esp_nn_depthwise_conv_s8_ansi(&dw_in_d, inp, &dw_flt_d, cnn_dw2_w, cnn_dw2_b, &dw_out_d, out_ansi, &dw_p, &dw_q);
        int64_t a1 = esp_timer_get_time();
        int64_t s0 = esp_timer_get_time();
        esp_nn_depthwise_conv_s8_esp32s3(&dw_in_d, inp, &dw_flt_d, cnn_dw2_w, cnn_dw2_b, &dw_out_d, out_s3, &dw_p, &dw_q);
        int64_t s1 = esp_timer_get_time();
        if (i >= warmup_n) {
            t_ansi[i - warmup_n] = (double)(a1 - a0);
            t_s3[i - warmup_n]   = (double)(s1 - s0);
        }
    }
    emit_direct_layer("esp_nn_direct_dwconv2d_3x3", "7x7x8->5x5x8",
                      LYSEDGE_CNN_NUM_VECTORS, dw_max, dw_mis,
                      5 * 5 * 8 + dw_scr_sz, dw_scr_sz, t_ansi, t_s3, n, warmup_n);
    if (dw_scr) heap_caps_free(dw_scr);

    // 3. Pointwise Conv 1x1 (5x5x8 -> 5x5x16) — sweep ALL 20 vectors
    const data_dims_t pw_in_d  = {5, 5, 8, 1};
    const data_dims_t pw_flt_d = {1, 1, 8, 16};
    const data_dims_t pw_out_d = {5, 5, 16, 1};
    const conv_params_t pw_p = {
        .in_offset = -CNN_DW2_ZP,
        .out_offset = CNN_PW3_ZP,
        .stride = {1, 1},
        .padding = {0, 0},
        .dilation = {1, 1},
        .activation = {CNN_PW3_ZP, 127},
    };
    quant_data_t pw_q = {.shift = (int32_t *)cnn_pw3_shift, .mult = (int32_t *)cnn_pw3_mult};
    int pw_scr_sz = esp_nn_get_conv_scratch_size_esp32s3(&pw_in_d, &pw_flt_d, &pw_out_d, &pw_p);
    void *pw_scr = pw_scr_sz > 0 ? heap_caps_aligned_alloc(16, pw_scr_sz, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) : NULL;
    if (pw_scr) esp_nn_set_conv_scratch_buf_esp32s3(pw_scr);

    int pw_max = 0, pw_mis = 0;
    for (int v = 0; v < LYSEDGE_CNN_NUM_VECTORS; v++) {
        const int8_t *inp = &pw_inputs[v * 5 * 5 * 8];
        esp_nn_conv_s8_ansi(&pw_in_d, inp, &pw_flt_d, cnn_pw3_w, cnn_pw3_b, &pw_out_d, out_ansi, &pw_p, &pw_q);
        esp_nn_conv_s8_esp32s3(&pw_in_d, inp, &pw_flt_d, cnn_pw3_w, cnn_pw3_b, &pw_out_d, out_s3, &pw_p, &pw_q);
        for (int i = 0; i < 5 * 5 * 16; i++) {
            int d = abs((int)out_ansi[i] - (int)out_s3[i]);
            if (d > pw_max) pw_max = d;
            if (d != 0) pw_mis++;
        }
        esp_nn_avg_pool_s8_ansi(out_s3, 5, 5, &fc_inputs[v * 16], 1, 1, 1, 1, 5, 5, 0, 0, -128, 127, 16);
    }
    for (size_t i = 0; i < warmup_n + n; i++) {
        const int8_t *inp = &pw_inputs[(i % LYSEDGE_CNN_NUM_VECTORS) * 5 * 5 * 8];
        int64_t a0 = esp_timer_get_time();
        esp_nn_conv_s8_ansi(&pw_in_d, inp, &pw_flt_d, cnn_pw3_w, cnn_pw3_b, &pw_out_d, out_ansi, &pw_p, &pw_q);
        int64_t a1 = esp_timer_get_time();
        int64_t s0 = esp_timer_get_time();
        esp_nn_conv_s8_esp32s3(&pw_in_d, inp, &pw_flt_d, cnn_pw3_w, cnn_pw3_b, &pw_out_d, out_s3, &pw_p, &pw_q);
        int64_t s1 = esp_timer_get_time();
        if (i >= warmup_n) {
            t_ansi[i - warmup_n] = (double)(a1 - a0);
            t_s3[i - warmup_n]   = (double)(s1 - s0);
        }
    }
    emit_direct_layer("esp_nn_direct_pwconv1x1", "5x5x8->5x5x16",
                      LYSEDGE_CNN_NUM_VECTORS, pw_max, pw_mis,
                      5 * 5 * 16 + pw_scr_sz, pw_scr_sz, t_ansi, t_s3, n, warmup_n);
    if (pw_scr) heap_caps_free(pw_scr);

    // 4. FullyConnected (16 -> 4) — sweep ALL 20 vectors
    int8_t fc_a[4], fc_s[4];
    int fc_max = 0, fc_mis = 0;
    for (int v = 0; v < LYSEDGE_CNN_NUM_VECTORS; v++) {
        const int8_t *inp = &fc_inputs[v * 16];
        esp_nn_fully_connected_s8_ansi(inp, -CNN_AVG4_ZP, 16, cnn_fc_w, 0, cnn_fc_b, fc_a, 4, CNN_OUT_ZP, CNN_FC_SHIFT, CNN_FC_MULT, -128, 127);
        esp_nn_fully_connected_s8_esp32s3(inp, -CNN_AVG4_ZP, 16, cnn_fc_w, 0, cnn_fc_b, fc_s, 4, CNN_OUT_ZP, CNN_FC_SHIFT, CNN_FC_MULT, -128, 127);
        for (int i = 0; i < 4; i++) {
            int d = abs((int)fc_a[i] - (int)fc_s[i]);
            if (d > fc_max) fc_max = d;
            if (d != 0) fc_mis++;
        }
    }
    for (size_t i = 0; i < warmup_n + n; i++) {
        const int8_t *inp = &fc_inputs[(i % LYSEDGE_CNN_NUM_VECTORS) * 16];
        int64_t a0 = esp_timer_get_time();
        esp_nn_fully_connected_s8_ansi(inp, -CNN_AVG4_ZP, 16, cnn_fc_w, 0, cnn_fc_b, fc_a, 4, CNN_OUT_ZP, CNN_FC_SHIFT, CNN_FC_MULT, -128, 127);
        int64_t a1 = esp_timer_get_time();
        int64_t s0 = esp_timer_get_time();
        esp_nn_fully_connected_s8_esp32s3(inp, -CNN_AVG4_ZP, 16, cnn_fc_w, 0, cnn_fc_b, fc_s, 4, CNN_OUT_ZP, CNN_FC_SHIFT, CNN_FC_MULT, -128, 127);
        int64_t s1 = esp_timer_get_time();
        if (i >= warmup_n) {
            t_ansi[i - warmup_n] = (double)(a1 - a0);
            t_s3[i - warmup_n]   = (double)(s1 - s0);
        }
    }
    emit_direct_layer("esp_nn_direct_fc", "16->4",
                      LYSEDGE_CNN_NUM_VECTORS, fc_max, fc_mis,
                      32, 0, t_ansi, t_s3, n, warmup_n);

    heap_caps_free(fc_inputs);
    heap_caps_free(pw_inputs);
    heap_caps_free(dw_inputs);
    heap_caps_free(out_ansi);
    heap_caps_free(out_s3);
#endif
}

static void run_tflm_suite(const char *arena_placement, uint32_t caps)
{
    const size_t kArenaSize = 48 * 1024;
    uint8_t *arena = (uint8_t *)heap_caps_aligned_alloc(16, kArenaSize, caps | MALLOC_CAP_8BIT);
    if (!arena) {
        lysedge_emit("tinyml_result", "unproven", "{\"model\":\"lysedge_cnn_v1\",\"framework\":\"tflite_micro\",\"error\":\"arena_alloc_failed\"}");
        return;
    }

    const tflite::Model *model = tflite::GetModel(lysedge_cnn_tflite);
    tflite::MicroMutableOpResolver<12> resolver;
    resolver.AddConv2D();
    resolver.AddMaxPool2D();
    resolver.AddDepthwiseConv2D();
    resolver.AddAveragePool2D();
    resolver.AddShape();
    resolver.AddStridedSlice();
    resolver.AddPack();
    resolver.AddReshape();
    resolver.AddFullyConnected();
    resolver.AddQuantize();
    resolver.AddDequantize();

    bool ok = false;
    size_t arena_used = 0;
    int class_correct = 0;
    char vec_buf[1800];
    double samples_us[50];
    const size_t warmup_n = 5;
    const size_t n = 50;

    {
        tflite::MicroInterpreter interpreter(model, resolver, arena, kArenaSize);
        if (interpreter.AllocateTensors() == kTfLiteOk) {
            ok = true;
            TfLiteTensor *inp = interpreter.input(0);
            TfLiteTensor *out = interpreter.output(0);
            arena_used = interpreter.arena_used_bytes();

            size_t vpos = 0;
            vpos += snprintf(vec_buf + vpos, sizeof(vec_buf) - vpos, "[");
            for (int v = 0; v < LYSEDGE_CNN_NUM_VECTORS; v++) {
                memcpy(inp->data.int8, &lysedge_cnn_inputs[v * LYSEDGE_CNN_INPUT_LEN], LYSEDGE_CNN_INPUT_LEN);
                interpreter.Invoke();
                int8_t o0 = out->data.int8[0], o1 = out->data.int8[1], o2 = out->data.int8[2], o3 = out->data.int8[3];
                int argmax = 0;
                int8_t best = o0;
                if (o1 > best) { best = o1; argmax = 1; }
                if (o2 > best) { best = o2; argmax = 2; }
                if (o3 > best) { best = o3; argmax = 3; }
                if (v < 16 && argmax == lysedge_cnn_labels[v]) class_correct++;
                vpos += snprintf(vec_buf + vpos, sizeof(vec_buf) - vpos,
                                 "%s{\"idx\":%d,\"logits\":[%d,%d,%d,%d],\"argmax\":%d}",
                                 v == 0 ? "" : ",", v, o0, o1, o2, o3, argmax);
            }
            snprintf(vec_buf + vpos, sizeof(vec_buf) - vpos, "]");

            for (size_t i = 0; i < warmup_n + n; i++) {
                int v = (int)(i % LYSEDGE_CNN_NUM_VECTORS);
                memcpy(inp->data.int8, &lysedge_cnn_inputs[v * LYSEDGE_CNN_INPUT_LEN], LYSEDGE_CNN_INPUT_LEN);
                int64_t t0 = esp_timer_get_time();
                interpreter.Invoke();
                int64_t t1 = esp_timer_get_time();
                if (i >= warmup_n) samples_us[i - warmup_n] = (double)(t1 - t0);
            }
        }
    }

    if (!ok) {
        heap_caps_free(arena);
        lysedge_emit("tinyml_result", "unproven", "{\"model\":\"lysedge_cnn_v1\",\"framework\":\"tflite_micro\",\"error\":\"allocate_tensors_failed\"}");
        return;
    }

    lysedge_stats_t st;
    lysedge_compute_stats(samples_us, n, warmup_n, &st);
    lysedge_hw_set_last_inference_ms(st.p50 / 1000.0, true);
    char *jst = lysedge_format_stats_with_samples_alloc(&st, samples_us, "us", 1);

    bool is_ext = esp_ptr_external_ram(arena);
    if (jst) {
        size_t cap = strlen(jst) + strlen(vec_buf) + 900;
        char *out_j = (char *)malloc(cap);
        if (out_j) {
            snprintf(
                out_j, cap,
                "{\"model\":\"lysedge_cnn_v1\",\"framework\":\"tflite_micro\","
                "\"variant\":\"%s_%s\",\"arena_placement\":\"%s\",\"arena_external_ram\":%s,"
                "\"model_sha256\":\"%s\",\"vectors_sha256\":\"%s\",\"model_flatbuffer_bytes\":%d,"
                "\"class_16_correct\":%d,\"num_vectors\":%d,"
                "\"memory\":{\"arena_allocated_bytes\":%u,\"arena_used_bytes\":%u,"
                "\"sram_reserved_bytes\":%u,\"psram_reserved_bytes\":%u,"
                "\"sram_used_bytes\":%u,\"psram_used_bytes\":%u,"
                "\"sram_alloc_bytes\":%u,\"psram_alloc_bytes\":%u},"
                "\"latency_us\":%s,\"vectors\":%s}",
                TFLM_VARIANT_NAME, arena_placement, arena_placement,
                is_ext ? "true" : "false",
                LYSEDGE_CNN_MODEL_SHA256, LYSEDGE_CNN_VECTORS_SHA256, LYSEDGE_CNN_TFLITE_LEN,
                class_correct, LYSEDGE_CNN_NUM_VECTORS,
                (unsigned)kArenaSize, (unsigned)arena_used,
                is_ext ? 0u : (unsigned)kArenaSize,
                is_ext ? (unsigned)kArenaSize : 0u,
                is_ext ? 0u : (unsigned)arena_used,
                is_ext ? (unsigned)arena_used : 0u,
                is_ext ? 0u : (unsigned)kArenaSize,
                is_ext ? (unsigned)kArenaSize : 0u,
                jst, vec_buf);
            lysedge_emit("tinyml_result", "measured", out_j);
            free(out_j);
        }
        free(jst);
    }
    heap_caps_free(arena);
}

static void run_all_tinyml(void)
{
    lysedge_proto_new_run("tinyml");
    lysedge_hw_emit_info();
    run_direct_espnn_kernel_bench();
    run_tflm_suite("sram", MALLOC_CAP_INTERNAL);
    run_tflm_suite("psram", MALLOC_CAP_SPIRAM);
    lysedge_hw_emit_telemetry();
    lysedge_emit("run_complete", "measured", "{\"command\":\"tinyml\",\"ok\":true}");
}

extern "C" void app_main(void)
{
    lysedge_proto_init(TFLM_PROFILE_NAME);
    lysedge_hw_init();

    usb_serial_jtag_driver_config_t usb_cfg = {
        .tx_buffer_size = 16384,
        .rx_buffer_size = 1024,
    };
    usb_serial_jtag_driver_install(&usb_cfg);
    usb_serial_jtag_vfs_use_driver();

    vTaskDelay(pdMS_TO_TICKS(1000));
    lysedge_emit("boot", "measured", "{\"status\":\"ready\",\"commands\":\"tinyml|info\"}");

    char line[64];
    size_t pos = 0;
    while (1) {
        uint8_t ch = 0;
        int n = usb_serial_jtag_read_bytes(&ch, 1, pdMS_TO_TICKS(100));
        if (n > 0) {
            if (ch == '\r' || ch == '\n') {
                if (pos > 0) {
                    line[pos] = '\0';
                    if (strcmp(line, "tinyml") == 0) run_all_tinyml();
                    else if (strcmp(line, "info") == 0) {
                        lysedge_hw_emit_info();
                        lysedge_emit("run_complete", "measured", "{\"command\":\"info\",\"ok\":true}");
                    }
                    pos = 0;
                }
            } else if (pos + 1 < sizeof(line)) {
                line[pos++] = (char)ch;
            }
        }
    }
}
