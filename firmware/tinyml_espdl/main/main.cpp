#include "cnn_model_layers.h"
#include "cnn_model_tflite.h"
#include "lysedge_hw.h"
#include "lysedge_proto.h"
#include "lysedge_stats.h"

#include "dl_model_context.hpp"
#include "dl_module_average_pool.hpp"
#include "dl_module_conv.hpp"
#include "dl_module_gemm.hpp"
#include "dl_module_max_pool.hpp"
#include "dl_tensor_base.hpp"

#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static int choose_symm_exp(float max_abs)
{
    if (max_abs <= 1e-9f) return -7;
    int e = (int)std::ceil(std::log2(max_abs / 127.0f));
    return e;
}

static int8_t quant_i8_pow2(float v, int exp)
{
    float s = std::ldexp(1.0f, -exp);
    int q = (int)std::lround(v * s);
    if (q < -128) q = -128;
    if (q > 127) q = 127;
    return (int8_t)q;
}

static int32_t quant_i32_pow2(float v, int exp)
{
    float s = std::ldexp(1.0f, -exp);
    return (int32_t)std::lround(v * s);
}

static void run_espdl_suite(const char *placement, uint32_t caps)
{
    size_t sram_b = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t psram_b = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);

    // Derive power-of-two symmetric exponents from exact trained CNN layer ranges.
    // ReLU layers in TFLite have zero_point=-128 -> real range [0, 255 * scale].
    // Output logits have zero_point=-26 -> max |real| = 153 * scale.
    int in_exp  = choose_symm_exp(1.0f);                   // -7 -> scale 1/128
    int c1_exp  = choose_symm_exp(255.0f * CNN_C1_SCALE);  // -5 -> scale 1/32
    int dw2_exp = choose_symm_exp(255.0f * CNN_DW2_SCALE); // -3 -> scale 1/8
    int pw3_exp = choose_symm_exp(255.0f * CNN_PW3_SCALE); // -3 -> scale 1/8
    int out_exp = choose_symm_exp(153.0f * CNN_OUT_SCALE); // -3 -> scale 1/8

    // Pack weights to exact ESP-DL v3 TIE728 S8 memory layouts:
    //   - Conv1 (OC=8 < 16 -> n_div_x=0, n_remainder=8): OHWI [OC, KH, KW, IC]
    //   - DWConv2 (C=8 < 16 -> c_remainder=8, group=8):  HWC  [KH, KW, 1, C]
    //   - PWConv3 (OC=16 -> n_div_x=1, n_remainder=0):   HWIO [1, 1, IC, 16]
    //   - FC/Gemm (OC=4 < 16 -> n_div_x=0, n_remainder=4): OI [OC, IC] with shape {1, 1, 16, 4}
    float max_w1 = 0.0f;
    for (int o = 0; o < 8; o++)
        for (int i = 0; i < 9; i++) {
            float v = std::fabs((float)cnn_conv1_w[o * 9 + i] * cnn_conv1_w_scales[o]);
            if (v > max_w1) max_w1 = v;
        }
    int w1_exp = choose_symm_exp(max_w1);
    int8_t w1_ohwi[8 * 3 * 3 * 1];
    int32_t b1_q[8];
    for (int o = 0; o < 8; o++) {
        b1_q[o] = quant_i32_pow2((float)cnn_conv1_b[o] * CNN_IN_SCALE * cnn_conv1_w_scales[o], in_exp + w1_exp);
        for (int ky = 0; ky < 3; ky++)
            for (int kx = 0; kx < 3; kx++) {
                float wf = (float)cnn_conv1_w[o * 9 + ky * 3 + kx] * cnn_conv1_w_scales[o];
                w1_ohwi[o * 9 + ky * 3 + kx] = quant_i8_pow2(wf, w1_exp);
            }
    }

    // DWConv2: TFLite [1,3,3,8] -> ESP-DL shape {3,3,1,8}, flat [KH, KW, C]
    float max_dw2 = 0.0f;
    for (int ky = 0; ky < 3; ky++)
        for (int kx = 0; kx < 3; kx++)
            for (int c = 0; c < 8; c++) {
                float v = std::fabs((float)cnn_dw2_w[(ky * 3 + kx) * 8 + c] * cnn_dw2_w_scales[c]);
                if (v > max_dw2) max_dw2 = v;
            }
    int w2_exp = choose_symm_exp(max_dw2);
    int8_t w2_hwc[3 * 3 * 8];
    int32_t b2_q[8];
    for (int c = 0; c < 8; c++) {
        b2_q[c] = quant_i32_pow2((float)cnn_dw2_b[c] * CNN_P1_SCALE * cnn_dw2_w_scales[c], c1_exp + w2_exp);
        for (int ky = 0; ky < 3; ky++)
            for (int kx = 0; kx < 3; kx++) {
                float wf = (float)cnn_dw2_w[(ky * 3 + kx) * 8 + c] * cnn_dw2_w_scales[c];
                w2_hwc[(ky * 3 + kx) * 8 + c] = quant_i8_pow2(wf, w2_exp);
            }
    }

    // PWConv3 (1x1): TFLite [16,1,1,8] -> ESP-DL aligned n_div_x=1 HWIO [1,1,8,16]
    float max_pw3 = 0.0f;
    for (int o = 0; o < 16; o++)
        for (int c = 0; c < 8; c++) {
            float v = std::fabs((float)cnn_pw3_w[o * 8 + c] * cnn_pw3_w_scales[o]);
            if (v > max_pw3) max_pw3 = v;
        }
    int w3_exp = choose_symm_exp(max_pw3);
    int8_t w3_hwio[1 * 1 * 8 * 16];
    int32_t b3_q[16];
    for (int o = 0; o < 16; o++) {
        b3_q[o] = quant_i32_pow2((float)cnn_pw3_b[o] * CNN_DW2_SCALE * cnn_pw3_w_scales[o], dw2_exp + w3_exp);
        for (int c = 0; c < 8; c++) {
            float wf = (float)cnn_pw3_w[o * 8 + c] * cnn_pw3_w_scales[o];
            w3_hwio[c * 16 + o] = quant_i8_pow2(wf, w3_exp);
        }
    }

    // FC/Gemm (OC=4 < 16 -> n_remainder=4): OI layout [4, 16] with shape {1, 1, 16, 4}
    float max_fc = 0.0f;
    for (int i = 0; i < 64; i++) {
        float v = std::fabs((float)cnn_fc_w[i] * cnn_fc_w_scale);
        if (v > max_fc) max_fc = v;
    }
    int wfc_exp = choose_symm_exp(max_fc);
    int8_t wfc_oi[4 * 16];
    int32_t bfc_q[4];
    for (int o = 0; o < 4; o++) {
        bfc_q[o] = quant_i32_pow2((float)cnn_fc_b[o] * CNN_AVG4_SCALE * cnn_fc_w_scale, pw3_exp + wfc_exp);
        for (int c = 0; c < 16; c++) {
            float wf = (float)cnn_fc_w[o * 16 + c] * cnn_fc_w_scale;
            wfc_oi[o * 16 + c] = quant_i8_pow2(wf, wfc_exp);
        }
    }

    // Build ModelContext with official ESP-DL v3 TensorBase & Module instances
    dl::ModelContext ctx;
    auto *t_in   = new dl::TensorBase({1, 16, 16, 1}, nullptr, in_exp,  dl::DATA_TYPE_INT8, true, caps);
    auto *t_c1   = new dl::TensorBase({1, 14, 14, 8}, nullptr, c1_exp,  dl::DATA_TYPE_INT8, true, caps);
    auto *t_p1   = new dl::TensorBase({1,  7,  7, 8}, nullptr, c1_exp,  dl::DATA_TYPE_INT8, true, caps);
    auto *t_dw2  = new dl::TensorBase({1,  5,  5, 8}, nullptr, dw2_exp, dl::DATA_TYPE_INT8, true, caps);
    auto *t_pw3  = new dl::TensorBase({1,  5,  5, 16}, nullptr, pw3_exp, dl::DATA_TYPE_INT8, true, caps);
    auto *t_avg4 = new dl::TensorBase({1,  1,  1, 16}, nullptr, pw3_exp, dl::DATA_TYPE_INT8, true, caps);
    auto *t_out  = new dl::TensorBase({1,  4}, nullptr, out_exp, dl::DATA_TYPE_INT8, true, caps);

    auto *p_w1  = new dl::TensorBase({3, 3, 1, 8},  w1_ohwi, w1_exp,  dl::DATA_TYPE_INT8,  true, caps);
    auto *p_b1  = new dl::TensorBase({8},           b1_q,    in_exp + w1_exp, dl::DATA_TYPE_INT32, true, caps);
    auto *p_w2  = new dl::TensorBase({3, 3, 1, 8},  w2_hwc,  w2_exp,  dl::DATA_TYPE_INT8,  true, caps);
    auto *p_b2  = new dl::TensorBase({8},           b2_q,    c1_exp + w2_exp, dl::DATA_TYPE_INT32, true, caps);
    auto *p_w3  = new dl::TensorBase({1, 1, 8, 16}, w3_hwio, w3_exp,  dl::DATA_TYPE_INT8,  true, caps);
    auto *p_b3  = new dl::TensorBase({16},          b3_q,    dw2_exp + w3_exp, dl::DATA_TYPE_INT32, true, caps);
    auto *p_wfc = new dl::TensorBase({1, 1, 16, 4}, wfc_oi,  wfc_exp, dl::DATA_TYPE_INT8,  true, caps);
    auto *p_bfc = new dl::TensorBase({4},           bfc_q,   pw3_exp + wfc_exp, dl::DATA_TYPE_INT32, true, caps);

    int idx_in   = ctx.add_tensor("in",   false, t_in);
    int idx_c1   = ctx.add_tensor("c1",   false, t_c1);
    int idx_p1   = ctx.add_tensor("p1",   false, t_p1);
    int idx_dw2  = ctx.add_tensor("dw2",  false, t_dw2);
    int idx_pw3  = ctx.add_tensor("pw3",  false, t_pw3);
    int idx_avg4 = ctx.add_tensor("avg4", false, t_avg4);
    int idx_out  = ctx.add_tensor("out",  false, t_out);

    int idx_w1  = ctx.add_tensor("w1",  true, p_w1);
    int idx_b1  = ctx.add_tensor("b1",  true, p_b1);
    int idx_w2  = ctx.add_tensor("w2",  true, p_w2);
    int idx_b2  = ctx.add_tensor("b2",  true, p_b2);
    int idx_w3  = ctx.add_tensor("w3",  true, p_w3);
    int idx_b3  = ctx.add_tensor("b3",  true, p_b3);
    int idx_wfc = ctx.add_tensor("wfc", true, p_wfc);
    int idx_bfc = ctx.add_tensor("bfc", true, p_bfc);

    dl::module::Conv m_c1(dl::ReLU, {0, 0, 0, 0}, {1, 1}, {1, 1}, "conv1", 1, dl::QUANT_TYPE_SYMM_8BIT);
    m_c1.m_inputs_index = {idx_in, idx_w1, idx_b1};
    m_c1.m_outputs_index = {idx_c1};

    dl::module::MaxPool m_p1("pool1", {2, 2}, {0, 0, 0, 0}, {2, 2}, dl::QUANT_TYPE_SYMM_8BIT);
    m_p1.m_inputs_index = {idx_c1};
    m_p1.m_outputs_index = {idx_p1};

    dl::module::Conv m_dw2(dl::ReLU, {0, 0, 0, 0}, {1, 1}, {1, 1}, "dwconv2", 8, dl::QUANT_TYPE_SYMM_8BIT);
    m_dw2.m_inputs_index = {idx_p1, idx_w2, idx_b2};
    m_dw2.m_outputs_index = {idx_dw2};

    dl::module::Conv m_pw3(dl::ReLU, {0, 0, 0, 0}, {1, 1}, {1, 1}, "pwconv3", 1, dl::QUANT_TYPE_SYMM_8BIT);
    m_pw3.m_inputs_index = {idx_dw2, idx_w3, idx_b3};
    m_pw3.m_outputs_index = {idx_pw3};

    dl::module::AveragePool m_avg4("avgpool4", {5, 5}, {0, 0, 0, 0}, {1, 1}, dl::QUANT_TYPE_SYMM_8BIT);
    m_avg4.m_inputs_index = {idx_pw3};
    m_avg4.m_outputs_index = {idx_avg4};

    dl::module::Gemm m_fc(dl::Linear, "fc_out", dl::QUANT_TYPE_SYMM_8BIT);
    m_fc.m_inputs_index = {idx_avg4, idx_wfc, idx_bfc};
    m_fc.m_outputs_index = {idx_out};

    auto forward_once = [&](int vec_idx) {
        // Re-quantize deterministic input vector from TFLite asymmetric INT8 -> ESP-DL symmetric INT8
        const int8_t *src = &lysedge_cnn_inputs[vec_idx * LYSEDGE_CNN_INPUT_LEN];
        int8_t *dst = (int8_t *)t_in->get_element_ptr();
        for (int i = 0; i < LYSEDGE_CNN_INPUT_LEN; i++) {
            float vf = ((float)src[i] - (float)CNN_IN_ZP) * CNN_IN_SCALE;
            dst[i] = quant_i8_pow2(vf, in_exp);
        }
        m_c1.forward(&ctx, dl::RUNTIME_MODE_SINGLE_CORE);
        m_p1.forward(&ctx, dl::RUNTIME_MODE_SINGLE_CORE);
        m_dw2.forward(&ctx, dl::RUNTIME_MODE_SINGLE_CORE);
        m_pw3.forward(&ctx, dl::RUNTIME_MODE_SINGLE_CORE);
        m_avg4.forward(&ctx, dl::RUNTIME_MODE_SINGLE_CORE);
        m_fc.forward(&ctx, dl::RUNTIME_MODE_SINGLE_CORE);
    };

    size_t sram_a = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t psram_a = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t sram_used = sram_b > sram_a ? sram_b - sram_a : 0;
    size_t psram_used = psram_b > psram_a ? psram_b - psram_a : 0;

    // 1. Evaluate all 20 deterministic test vectors
    char vec_buf[2400];
    size_t vpos = 0;
    vpos += snprintf(vec_buf + vpos, sizeof(vec_buf) - vpos, "[");
    int class_correct = 0;
    float out_scale_dl = std::ldexp(1.0f, out_exp);
    for (int v = 0; v < LYSEDGE_CNN_NUM_VECTORS; v++) {
        forward_once(v);
        const int8_t *o = (const int8_t *)t_out->get_element_ptr();
        int argmax = 0;
        for (int k = 1; k < 4; k++) if (o[k] > o[argmax]) argmax = k;
        if (v < 16 && argmax == lysedge_cnn_labels[v]) class_correct++;
        // Map ESP-DL symmetric dequantized logits into TFLite INT8 scale for direct comparability
        int q_equiv[4];
        for (int k = 0; k < 4; k++) {
            float fl = (float)o[k] * out_scale_dl;
            int q = (int)std::lround(fl / CNN_OUT_SCALE + (float)CNN_OUT_ZP);
            if (q < -128) q = -128;
            if (q > 127) q = 127;
            q_equiv[k] = q;
        }
        vpos += snprintf(vec_buf + vpos, sizeof(vec_buf) - vpos,
                         "%s{\"idx\":%d,\"logits_espdl_i8\":[%d,%d,%d,%d],\"logits_tflm_equiv\":[%d,%d,%d,%d],\"argmax\":%d}",
                         v == 0 ? "" : ",", v, o[0], o[1], o[2], o[3],
                         q_equiv[0], q_equiv[1], q_equiv[2], q_equiv[3], argmax);
    }
    snprintf(vec_buf + vpos, sizeof(vec_buf) - vpos, "]");

    // 2. Timed latency (excluding input requantization so runtime compute is measured cleanly; also pre-fill)
    const size_t warmup_n = 5;
    const size_t n = 50;
    double samples_us[50];
    for (size_t i = 0; i < warmup_n + n; i++) {
        int v = (int)(i % LYSEDGE_CNN_NUM_VECTORS);
        const int8_t *src = &lysedge_cnn_inputs[v * LYSEDGE_CNN_INPUT_LEN];
        int8_t *dst = (int8_t *)t_in->get_element_ptr();
        for (int k = 0; k < LYSEDGE_CNN_INPUT_LEN; k++) {
            dst[k] = quant_i8_pow2(((float)src[k] - (float)CNN_IN_ZP) * CNN_IN_SCALE, in_exp);
        }
        int64_t t0 = esp_timer_get_time();
        m_c1.forward(&ctx, dl::RUNTIME_MODE_SINGLE_CORE);
        m_p1.forward(&ctx, dl::RUNTIME_MODE_SINGLE_CORE);
        m_dw2.forward(&ctx, dl::RUNTIME_MODE_SINGLE_CORE);
        m_pw3.forward(&ctx, dl::RUNTIME_MODE_SINGLE_CORE);
        m_avg4.forward(&ctx, dl::RUNTIME_MODE_SINGLE_CORE);
        m_fc.forward(&ctx, dl::RUNTIME_MODE_SINGLE_CORE);
        int64_t t1 = esp_timer_get_time();
        if (i >= warmup_n) samples_us[i - warmup_n] = (double)(t1 - t0);
    }

    lysedge_stats_t st;
    lysedge_compute_stats(samples_us, n, warmup_n, &st);
    lysedge_hw_set_last_inference_ms(st.p50 / 1000.0, true);
    char jst[256];
    lysedge_format_stats_json(jst, sizeof(jst), &st, "us");

    char *out_j = (char *)malloc(3800);
    if (out_j) {
        snprintf(
            out_j, 3800,
            "{\"model\":\"lysedge_cnn_v1\",\"framework\":\"esp_dl_v3\","
            "\"variant\":\"symm_pow2_pie_s3_%s\",\"quant_scheme\":\"symmetric_pow2_int8\","
            "\"exponents\":{\"in\":%d,\"c1\":%d,\"dw2\":%d,\"pw3\":%d,\"out\":%d,\"w1\":%d,\"w2\":%d,\"w3\":%d,\"wfc\":%d},"
            "\"model_sha256\":\"%s\",\"vectors_sha256\":\"%s\","
            "\"class_16_correct\":%d,\"num_vectors\":%d,"
            "\"memory\":{\"sram_alloc_bytes\":%u,\"psram_alloc_bytes\":%u},"
            "\"latency_us\":%s,\"vectors\":%s}",
            placement, in_exp, c1_exp, dw2_exp, pw3_exp, out_exp, w1_exp, w2_exp, w3_exp, wfc_exp,
            LYSEDGE_CNN_MODEL_SHA256, LYSEDGE_CNN_VECTORS_SHA256,
            class_correct, LYSEDGE_CNN_NUM_VECTORS,
            (unsigned)sram_used, (unsigned)psram_used,
            jst, vec_buf);
        lysedge_emit("tinyml_result", "measured", out_j);
        free(out_j);
    }
}

static void run_all_espdl(void)
{
    lysedge_proto_new_run("espdl");
    lysedge_hw_emit_info();
    run_espdl_suite("sram", MALLOC_CAP_INTERNAL);
    run_espdl_suite("psram", MALLOC_CAP_SPIRAM);
    lysedge_hw_emit_telemetry();
    lysedge_emit("run_complete", "measured", "{\"command\":\"tinyml\",\"ok\":true}");
}

extern "C" void app_main(void)
{
    lysedge_proto_init("tinyml_espdl");
    lysedge_hw_init();

    usb_serial_jtag_driver_config_t usb_cfg = {
        .tx_buffer_size = 4096,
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
                    if (strcmp(line, "tinyml") == 0) run_all_espdl();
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
