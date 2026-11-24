#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void lysedge_hw_init(void);
float lysedge_hw_read_temp_c(void);
void lysedge_hw_set_wifi_state(const char *state);
void lysedge_hw_set_last_inference_ms(double ms, bool valid);

void lysedge_hw_emit_info(void);
void lysedge_hw_emit_telemetry(void);
bool lysedge_hw_run_psram_integrity(void);

#ifdef __cplusplus
}
#endif
