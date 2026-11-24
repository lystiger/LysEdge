#include "bench_suites.h"
#include "lysedge_hw.h"
#include "lysedge_proto.h"
#include "lysedge_safety.h"

#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile bool s_telemetry_enabled = true;
static volatile bool s_bench_busy = false;

static void telemetry_task(void *arg)
{
    (void)arg;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (s_telemetry_enabled && !s_bench_busy) {
            lysedge_hw_emit_telemetry();
        }
    }
}

static void handle_command(const char *cmd)
{
    if (strcmp(cmd, "info") == 0) {
        lysedge_proto_new_run("info");
        lysedge_hw_emit_info();
        lysedge_emit("run_complete", "measured", "{\"command\":\"info\",\"ok\":true}");
    } else if (strcmp(cmd, "psram_test") == 0) {
        s_bench_busy = true;
        lysedge_proto_new_run("psram");
        bool ok = lysedge_hw_run_psram_integrity();
        lysedge_emit("run_complete", "measured", ok ? "{\"command\":\"psram_test\",\"ok\":true}" : "{\"command\":\"psram_test\",\"ok\":false}");
        s_bench_busy = false;
    } else if (strcmp(cmd, "bench coremark") == 0) {
        s_bench_busy = true;
        lysedge_proto_new_run("coremark");
        lysedge_hw_emit_info();
        bench_run_coremark();
        lysedge_emit("run_complete", "measured", "{\"command\":\"bench coremark\",\"ok\":true}");
        s_bench_busy = false;
    } else if (strcmp(cmd, "bench mem") == 0) {
        s_bench_busy = true;
        lysedge_proto_new_run("mem");
        lysedge_hw_emit_info();
        bench_run_memory_bandwidth();
        lysedge_emit("run_complete", "measured", "{\"command\":\"bench mem\",\"ok\":true}");
        s_bench_busy = false;
    } else if (strcmp(cmd, "bench alloc") == 0) {
        s_bench_busy = true;
        lysedge_proto_new_run("alloc");
        bench_run_allocator_fragmentation();
        lysedge_emit("run_complete", "measured", "{\"command\":\"bench alloc\",\"ok\":true}");
        s_bench_busy = false;
    } else if (strcmp(cmd, "bench gemm") == 0) {
        s_bench_busy = true;
        lysedge_proto_new_run("gemm");
        bench_run_gemm();
        lysedge_emit("run_complete", "measured", "{\"command\":\"bench gemm\",\"ok\":true}");
        s_bench_busy = false;
    } else if (strcmp(cmd, "bench rtos") == 0) {
        s_bench_busy = true;
        lysedge_proto_new_run("rtos");
        bench_run_rtos_latency();
        lysedge_emit("run_complete", "measured", "{\"command\":\"bench rtos\",\"ok\":true}");
        s_bench_busy = false;
    } else if (strcmp(cmd, "bench radio") == 0) {
        s_bench_busy = true;
        lysedge_proto_new_run("radio");
        bench_run_radio();
        lysedge_emit("run_complete", "measured", "{\"command\":\"bench radio\",\"ok\":true}");
        s_bench_busy = false;
    } else if (strncmp(cmd, "bench sustained", 15) == 0) {
        uint32_t sec = 120;
        if (cmd[15] == ' ') {
            long parsed = strtol(cmd + 16, NULL, 10);
            if (parsed >= 10 && parsed <= 600) sec = (uint32_t)parsed;
        }
        s_bench_busy = true;
        lysedge_proto_new_run("sustained");
        lysedge_hw_emit_info();
        bench_run_sustained(sec);
        lysedge_emit("run_complete", "measured", "{\"command\":\"bench sustained\",\"ok\":true}");
        s_bench_busy = false;
    } else if (strcmp(cmd, "transformer") == 0) {
        s_bench_busy = true;
        lysedge_proto_new_run("transformer");
        lysedge_hw_emit_info();
        bench_run_transformer();
        lysedge_emit("run_complete", "measured", "{\"command\":\"transformer\",\"ok\":true}");
        s_bench_busy = false;
    } else if (strcmp(cmd, "bench all") == 0) {
        s_bench_busy = true;
        lysedge_proto_new_run("all");
        lysedge_hw_emit_info();
        bool psram_ok = lysedge_hw_run_psram_integrity();
        bench_run_coremark();
        bench_run_memory_bandwidth();
        bench_run_allocator_fragmentation();
        bench_run_gemm();
        bench_run_rtos_latency();
        bench_run_transformer();
        bench_run_radio();
        char fin[128];
        snprintf(fin, sizeof(fin), "{\"command\":\"bench all\",\"psram_ok\":%s,\"ok\":true}",
                 psram_ok ? "true" : "false");
        lysedge_emit("run_complete", "measured", fin);
        s_bench_busy = false;
    } else if (strcmp(cmd, "telemetry on") == 0) {
        s_telemetry_enabled = true;
    } else if (strcmp(cmd, "telemetry off") == 0) {
        s_telemetry_enabled = false;
    } else if (strlen(cmd) > 0) {
        char ebuf[160];
        snprintf(ebuf, sizeof(ebuf), "{\"unknown_command\":\"%.64s\"}", cmd);
        lysedge_emit("error", "measured", ebuf);
    }
}

void app_main(void)
{
    lysedge_proto_init("bench");
    lysedge_hw_init();

    /* Configure non-blocking USB-Serial/JTAG RX while keeping stdout functional */
    usb_serial_jtag_driver_config_t usb_cfg = {
        .rx_buffer_size = 1024,
        .tx_buffer_size = 16384,
    };
    usb_serial_jtag_driver_install(&usb_cfg);
    usb_serial_jtag_vfs_use_driver();

    vTaskDelay(pdMS_TO_TICKS(500));
    lysedge_emit("boot", "measured", "{\"status\":\"ready\",\"commands\":\"info|psram_test|bench all|bench coremark|bench mem|bench alloc|bench gemm|bench rtos|bench radio|bench sustained [sec]|transformer\"}");
    lysedge_hw_emit_info();
    lysedge_hw_emit_telemetry();

    xTaskCreatePinnedToCore(telemetry_task, "telem", 4096, NULL, 2, NULL, 0);

    char line[128];
    size_t pos = 0;
    while (1) {
        uint8_t ch = 0;
        int n = usb_serial_jtag_read_bytes(&ch, 1, pdMS_TO_TICKS(100));
        if (n > 0) {
            if (ch == '\r' || ch == '\n') {
                if (pos > 0) {
                    line[pos] = '\0';
                    handle_command(line);
                    pos = 0;
                }
            } else if (pos + 1 < sizeof(line)) {
                line[pos++] = (char)ch;
            }
        }
    }
}
