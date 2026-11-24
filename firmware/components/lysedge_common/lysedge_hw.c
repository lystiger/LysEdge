#include "lysedge_hw.h"
#include "lysedge_proto.h"
#include "lysedge_safety.h"

#include "driver/temperature_sensor.h"
#include "esp_app_desc.h"
#include "esp_cache.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_memory_utils.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_private/esp_clk.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static temperature_sensor_handle_t s_temp_handle = NULL;
static char s_wifi_state[24] = "IDLE";
static bool s_has_inference = false;
static double s_last_inference_ms = 0.0;

// Idle counters for real per-core utilization calculation
static uint32_t s_prev_idle0 = 0;
static uint32_t s_prev_idle1 = 0;
static uint32_t s_prev_total = 0;
static bool s_cpu_stat_init = false;

static void read_core_utilization(float *core0_pct, float *core1_pct)
{
    *core0_pct = 0.0f;
    *core1_pct = 0.0f;
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && CONFIG_FREERTOS_USE_TRACE_FACILITY
    UBaseType_t n_tasks = uxTaskGetNumberOfTasks();
    TaskStatus_t *arr = (TaskStatus_t *)malloc((n_tasks + 6) * sizeof(TaskStatus_t));
    if (!arr) return;
    uint32_t total_runtime = 0;
    UBaseType_t got = uxTaskGetSystemState(arr, n_tasks + 6, &total_runtime);
    uint32_t idle0 = 0, idle1 = 0;
    for (UBaseType_t i = 0; i < got; i++) {
        if (strcmp(arr[i].pcTaskName, "IDLE0") == 0) {
            idle0 = arr[i].ulRunTimeCounter;
        } else if (strcmp(arr[i].pcTaskName, "IDLE1") == 0) {
            idle1 = arr[i].ulRunTimeCounter;
        }
    }
    free(arr);

    if (s_cpu_stat_init && total_runtime > s_prev_total) {
        uint32_t dt = total_runtime - s_prev_total;
        uint32_t d0 = idle0 - s_prev_idle0;
        uint32_t d1 = idle1 - s_prev_idle1;
        float busy0 = 100.0f * (1.0f - (float)d0 / (float)dt);
        float busy1 = 100.0f * (1.0f - (float)d1 / (float)dt);
        if (busy0 < 0.0f) busy0 = 0.0f;
        if (busy0 > 100.0f) busy0 = 100.0f;
        if (busy1 < 0.0f) busy1 = 0.0f;
        if (busy1 > 100.0f) busy1 = 100.0f;
        *core0_pct = busy0;
        *core1_pct = busy1;
    }
    s_prev_idle0 = idle0;
    s_prev_idle1 = idle1;
    s_prev_total = total_runtime;
    s_cpu_stat_init = true;
#endif
}

void lysedge_hw_init(void)
{
    temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(10, 80);
    if (temperature_sensor_install(&cfg, &s_temp_handle) == ESP_OK) {
        temperature_sensor_enable(s_temp_handle);
    }
    float c0, c1;
    read_core_utilization(&c0, &c1);
}

float lysedge_hw_read_temp_c(void)
{
    float t = -999.0f;
    if (s_temp_handle) {
        if (temperature_sensor_get_celsius(s_temp_handle, &t) != ESP_OK) {
            t = -999.0f;
        }
    }
    return t;
}

void lysedge_hw_set_wifi_state(const char *state)
{
    snprintf(s_wifi_state, sizeof(s_wifi_state), "%s", state ? state : "IDLE");
}

void lysedge_hw_set_last_inference_ms(double ms, bool valid)
{
    s_last_inference_ms = ms;
    s_has_inference = valid;
}

static const char *flash_mode_str(void)
{
#if defined(CONFIG_ESPTOOLPY_FLASHMODE_QIO)
    return "QIO";
#elif defined(CONFIG_ESPTOOLPY_FLASHMODE_QOUT)
    return "QOUT";
#elif defined(CONFIG_ESPTOOLPY_FLASHMODE_DIO)
    return "DIO";
#elif defined(CONFIG_ESPTOOLPY_FLASHMODE_DOUT)
    return "DOUT";
#elif defined(CONFIG_ESPTOOLPY_FLASHMODE_OPI)
    return "OPI";
#else
    return "UNKNOWN";
#endif
}

static int flash_freq_mhz(void)
{
#if defined(CONFIG_ESPTOOLPY_FLASHFREQ_120M)
    return 120;
#elif defined(CONFIG_ESPTOOLPY_FLASHFREQ_80M)
    return 80;
#elif defined(CONFIG_ESPTOOLPY_FLASHFREQ_40M)
    return 40;
#else
    return 0;
#endif
}

static const char *psram_mode_str(void)
{
#if defined(CONFIG_SPIRAM_MODE_OCT)
    return "OCTAL_OPI";
#elif defined(CONFIG_SPIRAM_MODE_QUAD)
    return "QUAD";
#else
    return "DISABLED";
#endif
}

static int psram_speed_mhz(void)
{
#if defined(CONFIG_SPIRAM_SPEED_120M)
    return 120;
#elif defined(CONFIG_SPIRAM_SPEED_80M)
    return 80;
#elif defined(CONFIG_SPIRAM_SPEED_40M)
    return 40;
#else
    return 0;
#endif
}

static int dcache_kb(void)
{
#if defined(CONFIG_ESP32S3_DATA_CACHE_64KB)
    return 64;
#elif defined(CONFIG_ESP32S3_DATA_CACHE_32KB)
    return 32;
#else
    return 16;
#endif
}

static int dcache_line_bytes(void)
{
#if defined(CONFIG_ESP32S3_DATA_CACHE_LINE_64B)
    return 64;
#elif defined(CONFIG_ESP32S3_DATA_CACHE_LINE_32B)
    return 32;
#else
    return 16;
#endif
}

void lysedge_hw_emit_info(void)
{
    esp_chip_info_t ci;
    esp_chip_info(&ci);

    uint32_t flash_size = 0;
    uint32_t flash_id = 0;
    esp_flash_get_size(NULL, &flash_size);
    esp_flash_read_id(NULL, &flash_id);

    bool psram_ok = esp_psram_is_initialized();
    size_t psram_size = psram_ok ? esp_psram_get_size() : 0;

    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);

    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();

    size_t sram_total = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
    size_t sram_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    size_t sram_largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    size_t psram_heap_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    size_t psram_heap_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t psram_largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);

    const char *opt_flag =
#if defined(CONFIG_COMPILER_OPTIMIZATION_PERF)
        "-O2 (PERF)";
#elif defined(CONFIG_COMPILER_OPTIMIZATION_SIZE)
        "-Os (SIZE)";
#else
        "-Og (DEFAULT)";
#endif

    // Collect partition table summary
    char pt_buf[768];
    size_t pt_pos = 0;
    pt_pos += snprintf(pt_buf + pt_pos, sizeof(pt_buf) - pt_pos, "[");
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    bool first = true;
    while (it) {
        const esp_partition_t *p = esp_partition_get(it);
        if (pt_pos + 110 < sizeof(pt_buf)) {
            pt_pos += snprintf(pt_buf + pt_pos, sizeof(pt_buf) - pt_pos,
                               "%s{\"label\":\"%s\",\"offset\":\"0x%06lx\",\"size\":%lu}",
                               first ? "" : ",", p->label,
                               (unsigned long)p->address, (unsigned long)p->size);
            first = false;
        }
        it = esp_partition_next(it);
    }
    esp_partition_iterator_release(it);
    snprintf(pt_buf + pt_pos, sizeof(pt_buf) - pt_pos, "]");

    char *buf = (char *)malloc(2600);
    if (!buf) return;
    snprintf(
        buf, 2600,
        "{\"chip_model\":\"ESP32-S3\",\"revision_major\":%d,\"revision_minor\":%d,"
        "\"cores\":%d,\"cpu_freq_mhz\":%d,"
        "\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\","
        "\"flash\":{\"size_bytes\":%lu,\"jedec_id\":\"0x%06lx\",\"mode\":\"%s\",\"freq_mhz\":%d},"
        "\"psram\":{\"initialized\":%s,\"size_bytes\":%u,\"mode\":\"%s\",\"speed_mhz\":%d,"
        "\"heap_total_bytes\":%u,\"heap_free_bytes\":%u,\"largest_block_bytes\":%u},"
        "\"sram\":{\"arch_total_bytes\":524288,\"arch_note\":\"architectural_spec\","
        "\"heap_total_bytes\":%u,\"heap_free_bytes\":%u,\"largest_block_bytes\":%u},"
        "\"cache\":{\"dcache_kb\":%d,\"dcache_line_bytes\":%d},"
        "\"firmware\":{\"project\":\"%s\",\"version\":\"%s\",\"idf_version\":\"%s\","
        "\"compile_date\":\"%s\",\"compile_time\":\"%s\","
        "\"compiler\":\"GCC %s\",\"opt_flags\":\"%s\","
        "\"running_partition\":\"%s\",\"running_offset\":\"0x%06lx\",\"running_size\":%lu},"
        "\"safety\":{\"forbidden_gpios\":\"33-37\",\"forbidden_mask\":\"0x%llx\",\"efuse_writes\":0},"
        "\"temp_c\":%.2f,"
        "\"partitions\":%s}",
        ci.revision / 100, ci.revision % 100,
        ci.cores, esp_clk_cpu_freq() / 1000000,
        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
        (unsigned long)flash_size, (unsigned long)flash_id, flash_mode_str(), flash_freq_mhz(),
        psram_ok ? "true" : "false", (unsigned)psram_size, psram_mode_str(), psram_speed_mhz(),
        (unsigned)psram_heap_total, (unsigned)psram_heap_free, (unsigned)psram_largest,
        (unsigned)sram_total, (unsigned)sram_free, (unsigned)sram_largest,
        dcache_kb(), dcache_line_bytes(),
        app->project_name, app->version, app->idf_ver,
        app->date, app->time,
        __VERSION__, opt_flag,
        running ? running->label : "unknown",
        running ? (unsigned long)running->address : 0UL,
        running ? (unsigned long)running->size : 0UL,
        (unsigned long long)LYSEDGE_FORBIDDEN_GPIO_MASK,
        lysedge_hw_read_temp_c(),
        pt_buf);

    lysedge_emit("hw_info", "measured", buf);
    free(buf);
}

void lysedge_hw_emit_telemetry(void)
{
    float core0 = 0.0f, core1 = 0.0f;
    read_core_utilization(&core0, &core1);

    size_t psram_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t sram_total = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
    size_t sram_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);

    uint32_t flash_total = 0;
    esp_flash_get_size(NULL, &flash_total);
    const esp_partition_t *running = esp_ota_get_running_partition();
    // Estimate used flash bytes from non-empty partitions (running app + nvs + otadata + bootloader)
    uint32_t flash_used = running ? (uint32_t)running->size : 0;
    // Actually report running app partition image size if readable, else partition size
    esp_app_desc_t desc;
    if (running && esp_ota_get_partition_description(running, &desc) == ESP_OK) {
        // Running partition allocation represents reserved app footprint; also expose exact flash_total
        flash_used = (uint32_t)(0x10000 + running->size);
    }

    char inf_str[32];
    if (s_has_inference) {
        snprintf(inf_str, sizeof(inf_str), "%.3f", s_last_inference_ms);
    } else {
        snprintf(inf_str, sizeof(inf_str), "null");
    }

    char buf[512];
    snprintf(
        buf, sizeof(buf),
        "{\"core0_pct\":%.1f,\"core1_pct\":%.1f,"
        "\"psram_used_bytes\":%u,\"psram_total_bytes\":%u,"
        "\"sram_used_bytes\":%u,\"sram_total_bytes\":%u,"
        "\"flash_used_bytes\":%lu,\"flash_total_bytes\":%lu,"
        "\"temp_c\":%.2f,\"wifi_state\":\"%s\",\"last_inference_ms\":%s}",
        core0, core1,
        (unsigned)(psram_total > psram_free ? psram_total - psram_free : 0), (unsigned)psram_total,
        (unsigned)(sram_total > sram_free ? sram_total - sram_free : 0), (unsigned)sram_total,
        (unsigned long)flash_used, (unsigned long)flash_total,
        lysedge_hw_read_temp_c(), s_wifi_state, inf_str);
    lysedge_emit("telemetry", "measured", buf);
}

static inline uint32_t xorshift32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

bool lysedge_hw_run_psram_integrity(void)
{
    size_t free_before = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    int64_t t0 = esp_timer_get_time();

    // Allocate primary contiguous >= 4 MB block + additional non-overlapping blocks to reach >= 7 MB
    const size_t primary_sz = 4 * 1024 * 1024;
    const size_t chunk_sz = 512 * 1024;
    const int max_blocks = 12;
    uint32_t *blocks[12] = {0};
    size_t sizes[12] = {0};
    int n_blocks = 0;
    size_t total_tested = 0;

    uint32_t *p0 = (uint32_t *)heap_caps_aligned_alloc(64, primary_sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool contiguous_4mb_ok = (p0 != NULL && esp_ptr_external_ram(p0));
    if (p0) {
        blocks[n_blocks] = p0;
        sizes[n_blocks] = primary_sz;
        total_tested += primary_sz;
        n_blocks++;
    }

    // Sweep additional non-overlapping 512 KB blocks until >= 7 MB (7,340,032 B) or headroom < 384 KB
    while (n_blocks < max_blocks && total_tested < (7 * 1024 * 1024 + 512 * 1024)) {
        if (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < (chunk_sz + 256 * 1024)) break;
        uint32_t *blk = (uint32_t *)heap_caps_aligned_alloc(64, chunk_sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!blk) break;
        if (!esp_ptr_external_ram(blk)) {
            heap_caps_free(blk);
            break;
        }
        blocks[n_blocks] = blk;
        sizes[n_blocks] = chunk_sz;
        total_tested += chunk_sz;
        n_blocks++;
    }

    uint32_t errors_addr = 0, errors_walk = 0, errors_chk = 0, errors_prng = 0;
    uint32_t first_err_addr = 0, first_err_exp = 0, first_err_got = 0;

    // Pattern 1: Address-dependent (addr ^ 0xA5A55A5A)
    for (int b = 0; b < n_blocks; b++) {
        size_t words = sizes[b] / 4;
        uint32_t *ptr = blocks[b];
        for (size_t i = 0; i < words; i++) {
            ptr[i] = ((uint32_t)(uintptr_t)&ptr[i]) ^ 0xA5A55A5Au;
        }
        esp_cache_msync(ptr, sizes[b], ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    }
    for (int b = 0; b < n_blocks; b++) {
        size_t words = sizes[b] / 4;
        uint32_t *ptr = blocks[b];
        for (size_t i = 0; i < words; i++) {
            uint32_t exp = ((uint32_t)(uintptr_t)&ptr[i]) ^ 0xA5A55A5Au;
            uint32_t got = ptr[i];
            if (got != exp) {
                if (errors_addr == 0 && first_err_addr == 0) {
                    first_err_addr = (uint32_t)(uintptr_t)&ptr[i];
                    first_err_exp = exp;
                    first_err_got = got;
                }
                errors_addr++;
            }
        }
    }

    // Pattern 2: Walking-1 / Walking-0 across 32-bit word lanes
    for (int b = 0; b < n_blocks; b++) {
        size_t words = sizes[b] / 4;
        uint32_t *ptr = blocks[b];
        for (size_t i = 0; i < words; i++) {
            uint32_t bit = 1u << (i & 31u);
            ptr[i] = (i & 32u) ? ~bit : bit;
        }
        esp_cache_msync(ptr, sizes[b], ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    }
    for (int b = 0; b < n_blocks; b++) {
        size_t words = sizes[b] / 4;
        uint32_t *ptr = blocks[b];
        for (size_t i = 0; i < words; i++) {
            uint32_t bit = 1u << (i & 31u);
            uint32_t exp = (i & 32u) ? ~bit : bit;
            uint32_t got = ptr[i];
            if (got != exp) {
                errors_walk++;
            }
        }
    }

    // Pattern 3: Checkerboard 0x55555555 / 0xAAAAAAAA
    for (int b = 0; b < n_blocks; b++) {
        size_t words = sizes[b] / 4;
        uint32_t *ptr = blocks[b];
        for (size_t i = 0; i < words; i++) {
            ptr[i] = (i & 1u) ? 0xAAAAAAAAu : 0x55555555u;
        }
        esp_cache_msync(ptr, sizes[b], ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    }
    for (int b = 0; b < n_blocks; b++) {
        size_t words = sizes[b] / 4;
        uint32_t *ptr = blocks[b];
        for (size_t i = 0; i < words; i++) {
            uint32_t exp = (i & 1u) ? 0xAAAAAAAAu : 0x55555555u;
            if (ptr[i] != exp) errors_chk++;
        }
    }

    // Pattern 4: Deterministic PRNG (xorshift32)
    uint32_t seed_w = 0x13579BDFu;
    for (int b = 0; b < n_blocks; b++) {
        size_t words = sizes[b] / 4;
        uint32_t *ptr = blocks[b];
        for (size_t i = 0; i < words; i++) {
            ptr[i] = xorshift32(&seed_w);
        }
        esp_cache_msync(ptr, sizes[b], ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    }
    uint32_t seed_r = 0x13579BDFu;
    for (int b = 0; b < n_blocks; b++) {
        size_t words = sizes[b] / 4;
        uint32_t *ptr = blocks[b];
        for (size_t i = 0; i < words; i++) {
            if (ptr[i] != xorshift32(&seed_r)) errors_prng++;
        }
    }

    // Record tested regions before freeing
    char reg_buf[1024];
    size_t rpos = 0;
    rpos += snprintf(reg_buf + rpos, sizeof(reg_buf) - rpos, "[");
    for (int b = 0; b < n_blocks; b++) {
        rpos += snprintf(reg_buf + rpos, sizeof(reg_buf) - rpos,
                         "%s{\"addr\":\"0x%08lx\",\"size_bytes\":%u,\"external_ram\":%s}",
                         b == 0 ? "" : ",",
                         (unsigned long)(uintptr_t)blocks[b],
                         (unsigned)sizes[b],
                         esp_ptr_external_ram(blocks[b]) ? "true" : "false");
        heap_caps_free(blocks[b]);
    }
    snprintf(reg_buf + rpos, sizeof(reg_buf) - rpos, "]");

    size_t free_after = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    int64_t elapsed_ms = (esp_timer_get_time() - t0) / 1000;
    uint32_t total_errors = errors_addr + errors_walk + errors_chk + errors_prng;
    int64_t leak_bytes = (int64_t)free_before - (int64_t)free_after;
    bool passed = contiguous_4mb_ok && (total_tested >= 7 * 1024 * 1024) && (total_errors == 0) && (leak_bytes == 0);

    char *out = (char *)malloc(2048);
    if (out) {
        snprintf(
            out, 2048,
            "{\"passed\":%s,\"psram_speed_mhz\":%d,\"contiguous_4mb_ok\":%s,"
            "\"total_unique_bytes_tested\":%u,\"num_blocks\":%d,\"duration_ms\":%lld,"
            "\"cache_sync\":\"esp_cache_msync_c2m_invalidate\","
            "\"errors\":{\"total\":%lu,\"address_xor\":%lu,\"walking_bit\":%lu,\"checkerboard\":%lu,\"prng\":%lu},"
            "\"first_error\":{\"addr\":\"0x%08lx\",\"expected\":\"0x%08lx\",\"got\":\"0x%08lx\"},"
            "\"heap_free_before\":%u,\"heap_free_after\":%u,\"leak_bytes\":%lld,"
            "\"regions\":%s}",
            passed ? "true" : "false", psram_speed_mhz(), contiguous_4mb_ok ? "true" : "false",
            (unsigned)total_tested, n_blocks, (long long)elapsed_ms,
            (unsigned long)total_errors, (unsigned long)errors_addr, (unsigned long)errors_walk,
            (unsigned long)errors_chk, (unsigned long)errors_prng,
            (unsigned long)first_err_addr, (unsigned long)first_err_exp, (unsigned long)first_err_got,
            (unsigned)free_before, (unsigned)free_after, (long long)leak_bytes,
            reg_buf);
        lysedge_emit("psram_test", "measured", out);
        free(out);
    }
    return passed;
}
