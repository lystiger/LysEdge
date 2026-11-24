#include "lysedge_proto.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char s_boot_id[17] = "0000000000000000";
static char s_run_id[48] = "boot";
static char s_profile[32] = "unknown";
static uint32_t s_seq = 0;
static uint32_t s_run_counter = 0;
static SemaphoreHandle_t s_tx_mutex = NULL;

uint32_t lysedge_crc32_ieee(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

void lysedge_proto_init(const char *profile_name)
{
    if (!s_tx_mutex) {
        s_tx_mutex = xSemaphoreCreateMutex();
    }
    uint32_t r0 = esp_random();
    uint32_t r1 = esp_random();
    snprintf(s_boot_id, sizeof(s_boot_id), "%08lx%08lx", (unsigned long)r0, (unsigned long)r1);
    snprintf(s_profile, sizeof(s_profile), "%s", profile_name ? profile_name : "unknown");
    snprintf(s_run_id, sizeof(s_run_id), "%s-r0", s_boot_id);
    s_seq = 0;
    s_run_counter = 0;
}

void lysedge_proto_new_run(const char *run_tag)
{
    if (s_tx_mutex) xSemaphoreTake(s_tx_mutex, portMAX_DELAY);
    s_run_counter++;
    snprintf(s_run_id, sizeof(s_run_id), "%s-%s-%lu",
             s_boot_id, run_tag ? run_tag : "run", (unsigned long)s_run_counter);
    if (s_tx_mutex) xSemaphoreGive(s_tx_mutex);
}

const char *lysedge_proto_boot_id(void) { return s_boot_id; }
const char *lysedge_proto_run_id(void)  { return s_run_id; }
const char *lysedge_proto_profile(void) { return s_profile; }

void lysedge_emit(const char *type, const char *classification, const char *data_json)
{
    if (s_tx_mutex) xSemaphoreTake(s_tx_mutex, portMAX_DELAY);
    uint32_t seq = ++s_seq;
    int64_t ts_ms = esp_timer_get_time() / 1000;
    const char *payload = data_json ? data_json : "{}";
    size_t needed = strlen(payload) + 320;
    char *line = (char *)malloc(needed);
    if (line) {
        int len = snprintf(
            line, needed,
            "{\"schema\":\"lysedge.v1\",\"boot_id\":\"%s\",\"run_id\":\"%s\","
            "\"seq\":%lu,\"ts_ms\":%lld,\"type\":\"%s\",\"profile\":\"%s\","
            "\"classification\":\"%s\",\"data\":%s}",
            s_boot_id, s_run_id, (unsigned long)seq, (long long)ts_ms,
            type, s_profile, classification, payload);
        if (len > 0 && (size_t)len < needed) {
            uint32_t crc = lysedge_crc32_ieee((const uint8_t *)line, (size_t)len);
            fwrite("@LYSEDGE ", 1, 9, stdout);
            fwrite(line, 1, (size_t)len, stdout);
            fprintf(stdout, "|%08lx\n", (unsigned long)crc);
            fflush(stdout);
        }
        free(line);
    }
    if (s_tx_mutex) xSemaphoreGive(s_tx_mutex);
}
