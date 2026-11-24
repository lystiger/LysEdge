#include "bench_suites.h"
#include "lysedge_proto.h"
#include "lysedge_stats.h"

#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile uint32_t s_read_sink = 0;

static uint32_t seq_read_u32(const uint32_t *buf, size_t bytes)
{
    size_t n = bytes / 4;
    uint32_t acc0 = 0, acc1 = 0, acc2 = 0, acc3 = 0;
    size_t i = 0;
    for (; i + 3 < n; i += 4) {
        acc0 += buf[i];
        acc1 += buf[i + 1];
        acc2 += buf[i + 2];
        acc3 += buf[i + 3];
    }
    for (; i < n; i++) acc0 += buf[i];
    return acc0 + acc1 + acc2 + acc3;
}

static void seq_write_u32(uint32_t *buf, size_t bytes, uint32_t pattern)
{
    size_t n = bytes / 4;
    size_t i = 0;
    for (; i + 3 < n; i += 4) {
        buf[i]     = pattern;
        buf[i + 1] = pattern ^ 0x11111111u;
        buf[i + 2] = pattern ^ 0x22222222u;
        buf[i + 3] = pattern ^ 0x33333333u;
    }
    for (; i < n; i++) buf[i] = pattern;
}

static void run_single_region_bw(const char *region_name, size_t size_bytes, uint32_t caps, bool is_psram)
{
    const size_t warmup_n = 3;
    const size_t n = 30;
    uint32_t *buf = (uint32_t *)heap_caps_aligned_alloc(64, size_bytes, caps | MALLOC_CAP_8BIT);
    if (!buf) {
        char err[256];
        snprintf(err, sizeof(err),
                 "{\"suite\":\"mem_bandwidth\",\"region\":\"%s\",\"size_bytes\":%u,"
                 "\"allocated\":false,\"error\":\"allocation_failed\"}",
                 region_name, (unsigned)size_bytes);
        lysedge_emit("bench_result", "unproven", err);
        return;
    }
    bool actual_ext = esp_ptr_external_ram(buf);

    /* Initialize pattern once */
    seq_write_u32(buf, size_bytes, 0xA55A1234u);
    if (actual_ext) {
        esp_cache_msync(buf, size_bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    }

    double *r_mb = (double *)malloc(n * sizeof(double));
    double *wc_mb = (double *)malloc(n * sizeof(double));
    double *ws_mb = (double *)malloc(n * sizeof(double));

    /* 1. READ (decimal MB/s: bytes / 1e6 / dt_s) */
    uint32_t checksum = 0;
    for (size_t i = 0; i < warmup_n + n; i++) {
        if (actual_ext && size_bytes > 4096) {
            esp_cache_msync(buf, size_bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
        }
        int64_t t0 = esp_timer_get_time();
        uint32_t s = seq_read_u32(buf, size_bytes);
        int64_t t1 = esp_timer_get_time();
        s_read_sink = s;
        checksum = s;
        if (i >= warmup_n) {
            double dt_s = (double)(t1 - t0) / 1e6;
            r_mb[i - warmup_n] = (dt_s > 0.0) ? ((double)size_bytes / 1e6 / dt_s) : 0.0;
        }
    }

    /* 2. WRITE (cached only, decimal MB/s) */
    for (size_t i = 0; i < warmup_n + n; i++) {
        int64_t t0 = esp_timer_get_time();
        seq_write_u32(buf, size_bytes, (uint32_t)(0x1000u + i));
        int64_t t1 = esp_timer_get_time();
        if (i >= warmup_n) {
            double dt_s = (double)(t1 - t0) / 1e6;
            wc_mb[i - warmup_n] = (dt_s > 0.0) ? ((double)size_bytes / 1e6 / dt_s) : 0.0;
        }
    }

    /* 3. WRITE + CACHE SYNC (honest external writeback for PSRAM, decimal MB/s) */
    for (size_t i = 0; i < warmup_n + n; i++) {
        int64_t t0 = esp_timer_get_time();
        seq_write_u32(buf, size_bytes, (uint32_t)(0x2000u + i));
        if (actual_ext) {
            esp_cache_msync(buf, size_bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
        }
        int64_t t1 = esp_timer_get_time();
        if (i >= warmup_n) {
            double dt_s = (double)(t1 - t0) / 1e6;
            ws_mb[i - warmup_n] = (dt_s > 0.0) ? ((double)size_bytes / 1e6 / dt_s) : 0.0;
        }
    }

    lysedge_stats_t sr, swc, sws;
    lysedge_compute_stats(r_mb, n, warmup_n, &sr);
    lysedge_compute_stats(wc_mb, n, warmup_n, &swc);
    lysedge_compute_stats(ws_mb, n, warmup_n, &sws);

    char *jr = lysedge_format_stats_with_samples_alloc(&sr, r_mb, "MB/s", 4);
    char *jwc = lysedge_format_stats_with_samples_alloc(&swc, wc_mb, "MB/s", 4);
    char *jws = lysedge_format_stats_with_samples_alloc(&sws, ws_mb, "MB/s", 4);

    if (jr && jwc && jws) {
        size_t out_cap = strlen(jr) + strlen(jwc) + strlen(jws) + 640;
        char *out = (char *)malloc(out_cap);
        if (out) {
            snprintf(
                out, out_cap,
                "{\"suite\":\"mem_bandwidth\",\"op\":\"read_write\",\"region\":\"%s\","
                "\"size_bytes\":%u,\"byte_unit_divisor\":1000000,"
                "\"addr\":\"0x%08lx\",\"external_ram\":%s,\"expected_psram\":%s,"
                "\"alignment\":64,\"cache_treatment\":\"%s\",\"read_checksum\":\"0x%08lx\","
                "\"read_mb_s\":%s,\"write_cached_mb_s\":%s,\"write_sync_mb_s\":%s}",
                region_name, (unsigned)size_bytes, (unsigned long)(uintptr_t)buf,
                actual_ext ? "true" : "false", is_psram ? "true" : "false",
                actual_ext ? (size_bytes > 4096 ? "msync_invalidate_before_read_and_c2m_for_write_sync" : "hot_l1_cache_baseline")
                           : "internal_sram_direct",
                (unsigned long)checksum, jr, jwc, jws);
            lysedge_emit("bench_result", "measured", out);
            free(out);
        }
    }

    free(jr);
    free(jwc);
    free(jws);
    free(r_mb);
    free(wc_mb);
    free(ws_mb);
    heap_caps_free(buf);
}

static void run_copy_bw(const char *label, size_t size_bytes, uint32_t src_caps, uint32_t dst_caps)
{
    const size_t warmup_n = 3;
    const size_t n = 30;
    uint8_t *src = (uint8_t *)heap_caps_aligned_alloc(64, size_bytes, src_caps | MALLOC_CAP_8BIT);
    uint8_t *dst = (uint8_t *)heap_caps_aligned_alloc(64, size_bytes, dst_caps | MALLOC_CAP_8BIT);
    if (!src || !dst) {
        if (src) heap_caps_free(src);
        if (dst) heap_caps_free(dst);
        char err[256];
        snprintf(err, sizeof(err),
                 "{\"suite\":\"mem_bandwidth\",\"op\":\"copy\",\"label\":\"%s\","
                 "\"size_bytes\":%u,\"allocated\":false,\"error\":\"allocation_failed\"}",
                 label, (unsigned)size_bytes);
        lysedge_emit("bench_result", "unproven", err);
        return;
    }

    bool src_ext = esp_ptr_external_ram(src);
    bool dst_ext = esp_ptr_external_ram(dst);
    seq_write_u32((uint32_t *)src, size_bytes, 0xCAFEBABEu);
    memset(dst, 0, size_bytes);

    double *payload_mb = (double *)malloc(n * sizeof(double));
    double *bus_mb = (double *)malloc(n * sizeof(double));

    for (size_t i = 0; i < warmup_n + n; i++) {
        if (src_ext && size_bytes > 4096) {
            esp_cache_msync(src, size_bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
        }
        if (dst_ext && size_bytes > 4096) {
            esp_cache_msync(dst, size_bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
        }
        int64_t t0 = esp_timer_get_time();
        memcpy(dst, src, size_bytes);
        if (dst_ext) {
            esp_cache_msync(dst, size_bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
        }
        int64_t t1 = esp_timer_get_time();
        if (i >= warmup_n) {
            double dt_s = (double)(t1 - t0) / 1e6;
            double mb = (dt_s > 0.0) ? ((double)size_bytes / 1e6 / dt_s) : 0.0;
            payload_mb[i - warmup_n] = mb;
            bus_mb[i - warmup_n] = 2.0 * mb;
        }
    }

    /* Verify copy integrity outside timing */
    bool copy_ok = (memcmp(src, dst, size_bytes) == 0);

    lysedge_stats_t sp, sb;
    lysedge_compute_stats(payload_mb, n, warmup_n, &sp);
    lysedge_compute_stats(bus_mb, n, warmup_n, &sb);

    char *jp = lysedge_format_stats_with_samples_alloc(&sp, payload_mb, "MB/s", 4);
    char *jb = lysedge_format_stats_with_samples_alloc(&sb, bus_mb, "MB/s", 4);

    if (jp && jb) {
        size_t out_cap = strlen(jp) + strlen(jb) + 640;
        char *out = (char *)malloc(out_cap);
        if (out) {
            snprintf(
                out, out_cap,
                "{\"suite\":\"mem_bandwidth\",\"op\":\"copy\",\"label\":\"%s\",\"size_bytes\":%u,"
                "\"byte_unit_divisor\":1000000,"
                "\"src_addr\":\"0x%08lx\",\"src_external\":%s,\"dst_addr\":\"0x%08lx\",\"dst_external\":%s,"
                "\"verify_match\":%s,\"payload_convention\":\"buf_size/1e6/dt\",\"bus_convention\":\"2*buf_size/1e6/dt\","
                "\"payload_mb_s\":%s,\"bus_traffic_mb_s\":%s}",
                label, (unsigned)size_bytes,
                (unsigned long)(uintptr_t)src, src_ext ? "true" : "false",
                (unsigned long)(uintptr_t)dst, dst_ext ? "true" : "false",
                copy_ok ? "true" : "false", jp, jb);
            lysedge_emit("bench_result", "measured", out);
            free(out);
        }
    }

    free(jp);
    free(jb);
    free(payload_mb);
    free(bus_mb);
    heap_caps_free(src);
    heap_caps_free(dst);
}

void bench_run_memory_bandwidth(void)
{
    /* Hot-cache / small baseline */
    run_single_region_bw("psram_4k_cache_baseline", 4 * 1024, MALLOC_CAP_SPIRAM, true);
    /* Internal SRAM */
    run_single_region_bw("sram_64k", 64 * 1024, MALLOC_CAP_INTERNAL, false);
    run_single_region_bw("sram_128k", 128 * 1024, MALLOC_CAP_INTERNAL, false);
    /* External OPI PSRAM (strictly > 64KB D-cache with explicit cache msync) */
    run_single_region_bw("psram_256k", 256 * 1024, MALLOC_CAP_SPIRAM, true);
    run_single_region_bw("psram_1m", 1024 * 1024, MALLOC_CAP_SPIRAM, true);
    run_single_region_bw("psram_4m", 4 * 1024 * 1024, MALLOC_CAP_SPIRAM, true);

    /* Explicit endpoint copy matrix */
    run_copy_bw("sram_to_sram_64k", 64 * 1024, MALLOC_CAP_INTERNAL, MALLOC_CAP_INTERNAL);
    run_copy_bw("psram_to_psram_256k", 256 * 1024, MALLOC_CAP_SPIRAM, MALLOC_CAP_SPIRAM);
    run_copy_bw("psram_to_psram_1m", 1024 * 1024, MALLOC_CAP_SPIRAM, MALLOC_CAP_SPIRAM);
    run_copy_bw("psram_to_psram_2m", 2 * 1024 * 1024, MALLOC_CAP_SPIRAM, MALLOC_CAP_SPIRAM);
    run_copy_bw("sram_to_psram_64k", 64 * 1024, MALLOC_CAP_INTERNAL, MALLOC_CAP_SPIRAM);
    run_copy_bw("psram_to_sram_64k", 64 * 1024, MALLOC_CAP_SPIRAM, MALLOC_CAP_INTERNAL);
}

static void run_alloc_latency(const char *region, uint32_t caps, size_t blk_size)
{
    const size_t warmup_n = 10;
    const size_t n = 200;
    double *alloc_us = (double *)malloc(n * sizeof(double));
    double *free_us = (double *)malloc(n * sizeof(double));
    size_t before = heap_caps_get_free_size(caps);
    size_t failures = 0;

    for (size_t i = 0; i < warmup_n + n; i++) {
        int64_t t0 = esp_timer_get_time();
        void *p = heap_caps_malloc(blk_size, caps | MALLOC_CAP_8BIT);
        int64_t t1 = esp_timer_get_time();
        if (!p) {
            failures++;
            if (i >= warmup_n) {
                alloc_us[i - warmup_n] = 0.0;
                free_us[i - warmup_n] = 0.0;
            }
            continue;
        }
        ((volatile uint8_t *)p)[0] = (uint8_t)i;
        int64_t t2 = esp_timer_get_time();
        heap_caps_free(p);
        int64_t t3 = esp_timer_get_time();
        if (i >= warmup_n) {
            alloc_us[i - warmup_n] = (double)(t1 - t0);
            free_us[i - warmup_n] = (double)(t3 - t2);
        }
    }
    size_t after = heap_caps_get_free_size(caps);

    lysedge_stats_t sa, sf;
    lysedge_compute_stats(alloc_us, n, warmup_n, &sa);
    lysedge_compute_stats(free_us, n, warmup_n, &sf);
    char *ja = lysedge_format_stats_with_samples_alloc(&sa, alloc_us, "us", 1);
    char *jf = lysedge_format_stats_with_samples_alloc(&sf, free_us, "us", 1);

    if (ja && jf) {
        size_t out_cap = strlen(ja) + strlen(jf) + 420;
        char *out = (char *)malloc(out_cap);
        if (out) {
            snprintf(
                out, out_cap,
                "{\"suite\":\"alloc_latency\",\"region\":\"%s\",\"block_bytes\":%u,"
                "\"failures\":%u,\"free_before\":%u,\"free_after\":%u,\"leak_bytes\":%lld,"
                "\"malloc_us\":%s,\"free_us\":%s}",
                region, (unsigned)blk_size, (unsigned)failures,
                (unsigned)before, (unsigned)after, (long long)((int64_t)before - (int64_t)after),
                ja, jf);
            lysedge_emit("bench_result", "measured", out);
            free(out);
        }
    }

    free(ja);
    free(jf);
    free(alloc_us);
    free(free_us);
}

static void run_frag_stress(const char *region, uint32_t caps, size_t blk_size, size_t count)
{
    /* Allocate pointer table in opposite/general heap so it doesn't distort target region */
    void **ptrs = (void **)calloc(count, sizeof(void *));
    size_t free_before = heap_caps_get_free_size(caps);
    size_t largest_before = heap_caps_get_largest_free_block(caps);

    size_t allocated = 0;
    for (size_t i = 0; i < count; i++) {
        ptrs[i] = heap_caps_malloc(blk_size, caps | MALLOC_CAP_8BIT);
        if (!ptrs[i]) break;
        memset(ptrs[i], (int)(i & 0xFF), 16);
        allocated++;
    }
    /* Free odd-indexed blocks to induce checkerboard fragmentation */
    for (size_t i = 1; i < allocated; i += 2) {
        heap_caps_free(ptrs[i]);
        ptrs[i] = NULL;
    }
    size_t free_frag = heap_caps_get_free_size(caps);
    size_t largest_frag = heap_caps_get_largest_free_block(caps);
    double frag_ratio = (free_frag > 0) ? ((double)largest_frag / (double)free_frag) : 0.0;

    /* Release remaining even blocks */
    for (size_t i = 0; i < allocated; i += 2) {
        if (ptrs[i]) {
            heap_caps_free(ptrs[i]);
            ptrs[i] = NULL;
        }
    }
    size_t free_after = heap_caps_get_free_size(caps);
    size_t largest_after = heap_caps_get_largest_free_block(caps);
    int64_t leak = (int64_t)free_before - (int64_t)free_after;

    char out[700];
    snprintf(
        out, sizeof(out),
        "{\"suite\":\"alloc_fragmentation\",\"region\":\"%s\",\"block_bytes\":%u,"
        "\"requested_blocks\":%u,\"allocated_blocks\":%u,"
        "\"free_before\":%u,\"largest_before\":%u,"
        "\"free_fragmented\":%u,\"largest_fragmented\":%u,\"largest_to_free_ratio_fragmented\":%.4f,"
        "\"free_after\":%u,\"largest_after\":%u,\"leak_bytes\":%lld}",
        region, (unsigned)blk_size, (unsigned)count, (unsigned)allocated,
        (unsigned)free_before, (unsigned)largest_before,
        (unsigned)free_frag, (unsigned)largest_frag, frag_ratio,
        (unsigned)free_after, (unsigned)largest_after, (long long)leak);
    lysedge_emit("bench_result", "measured", out);
    free(ptrs);
}

void bench_run_allocator_fragmentation(void)
{
    const size_t sizes[3] = {64, 4096, 65536};
    for (int i = 0; i < 3; i++) {
        run_alloc_latency("sram", MALLOC_CAP_INTERNAL, sizes[i]);
        run_alloc_latency("psram", MALLOC_CAP_SPIRAM, sizes[i]);
    }
    run_frag_stress("sram", MALLOC_CAP_INTERNAL, 1024, 120);
    run_frag_stress("psram", MALLOC_CAP_SPIRAM, 16384, 384);
}
