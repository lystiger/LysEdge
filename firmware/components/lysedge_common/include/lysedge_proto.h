#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void lysedge_proto_init(const char *profile_name);
void lysedge_proto_new_run(const char *run_tag);
const char *lysedge_proto_boot_id(void);
const char *lysedge_proto_run_id(void);
const char *lysedge_proto_profile(void);
uint32_t lysedge_crc32_ieee(const uint8_t *data, size_t len);

/* Emits a framed, CRC-32 protected @LYSEDGE lysedge.v1 JSONL record to stdout (USB-Serial/JTAG). */
void lysedge_emit(const char *type, const char *classification, const char *data_json);

#ifdef __cplusplus
}
#endif
