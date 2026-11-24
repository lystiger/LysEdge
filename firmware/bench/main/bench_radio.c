#include "bench_suites.h"
#include "lysedge_hw.h"
#include "lysedge_proto.h"
#include "lysedge_stats.h"

#include "esp_event.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "nvs_flash.h"

#include "host/ble_hs.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool s_netif_inited = false;

static void ensure_nvs_and_netif(void)
{
    if (!s_netif_inited) {
        /* NEVER erase NVS: preserves Phase 0 RF PHY calibration in [0x9000, 0xe000) */
        esp_err_t err = nvs_flash_init();
        if (err != ESP_OK) {
            char msg[128];
            snprintf(msg, sizeof(msg), "{\"suite\":\"radio\",\"nvs_init_err\":\"0x%x\"}", (unsigned)err);
            lysedge_emit("error", "measured", msg);
        }
        esp_netif_init();
        esp_event_loop_create_default();
        s_netif_inited = true;
    }
}

/* ---- On-chip lwIP TCP & UDP loopback (127.0.0.1, explicitly non-OTA) ---- */
typedef struct {
    int port;
    size_t burst_bytes;
    int bursts;
    SemaphoreHandle_t ready;
    SemaphoreHandle_t done;
    bool ok;
} lwip_srv_arg_t;

static void tcp_loopback_srv(void *arg)
{
    lwip_srv_arg_t *a = (lwip_srv_arg_t *)arg;
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons((uint16_t)a->port),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 1) != 0) {
        a->ok = false;
        close(srv);
        xSemaphoreGive(a->ready);
        xSemaphoreGive(a->done);
        vTaskDelete(NULL);
        return;
    }
    a->ok = true;
    xSemaphoreGive(a->ready);

    int cli = accept(srv, NULL, NULL);
    if (cli >= 0) {
        uint8_t *rx = (uint8_t *)malloc(a->burst_bytes);
        if (rx) {
            for (int b = 0; b < a->bursts; b++) {
                size_t got = 0;
                while (got < a->burst_bytes) {
                    ssize_t r = recv(cli, rx + got, a->burst_bytes - got, 0);
                    if (r <= 0) break;
                    got += (size_t)r;
                }
                uint8_t ack = 0xA5;
                send(cli, &ack, 1, 0);
            }
            free(rx);
        }
        close(cli);
    }
    close(srv);
    xSemaphoreGive(a->done);
    vTaskDelete(NULL);
}

static void run_lwip_tcp_loopback(void)
{
    const size_t warmup_n = 3;
    const size_t n = 30;
    const size_t burst = 16384;
    lwip_srv_arg_t sa = {
        .port = 18081,
        .burst_bytes = burst,
        .bursts = (int)(warmup_n + n),
        .ready = xSemaphoreCreateBinary(),
        .done = xSemaphoreCreateBinary(),
        .ok = false,
    };
    xTaskCreatePinnedToCore(tcp_loopback_srv, "tcp_lo_srv", 4096, &sa, 6, NULL, 1);
    xSemaphoreTake(sa.ready, portMAX_DELAY);

    double *mbps = (double *)malloc(n * sizeof(double));
    double *lat_us = (double *)malloc(n * sizeof(double));
    size_t completed = 0;

    if (sa.ok) {
        int sock = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in dst = {
            .sin_family = AF_INET,
            .sin_port = htons((uint16_t)sa.port),
            .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
        };
        if (connect(sock, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
            uint8_t *tx = (uint8_t *)malloc(burst);
            memset(tx, 0x5A, burst);
            for (size_t i = 0; i < warmup_n + n; i++) {
                int64_t t0 = esp_timer_get_time();
                size_t sent = 0;
                while (sent < burst) {
                    ssize_t w = send(sock, tx + sent, burst - sent, 0);
                    if (w <= 0) break;
                    sent += (size_t)w;
                }
                uint8_t ack = 0;
                ssize_t r = recv(sock, &ack, 1, 0);
                int64_t t1 = esp_timer_get_time();
                if (sent == burst && r == 1 && i >= warmup_n) {
                    double dt_us = (double)(t1 - t0);
                    lat_us[completed] = dt_us;
                    mbps[completed] = (dt_us > 0.0) ? (((double)burst * 8.0) / dt_us) : 0.0;
                    completed++;
                }
            }
            free(tx);
        }
        close(sock);
    }
    xSemaphoreTake(sa.done, portMAX_DELAY);
    vSemaphoreDelete(sa.ready);
    vSemaphoreDelete(sa.done);

    lysedge_stats_t sm, sl;
    lysedge_compute_stats(mbps, completed, warmup_n, &sm);
    lysedge_compute_stats(lat_us, completed, warmup_n, &sl);
    char *jm = lysedge_format_stats_with_samples_alloc(&sm, mbps, "Mbps", 4);
    char *jl = lysedge_format_stats_with_samples_alloc(&sl, lat_us, "us", 1);

    if (jm && jl) {
        size_t cap = strlen(jm) + strlen(jl) + 320;
        char *out = (char *)malloc(cap);
        if (out) {
            snprintf(
                out, cap,
                "{\"suite\":\"wifi_lwip_loopback\",\"scope\":\"lwip_loopback_non_ota\",\"protocol\":\"tcp\","
                "\"burst_bytes\":%u,\"throughput_mbps\":%s,\"rtt_us\":%s}",
                (unsigned)burst, jm, jl);
            lysedge_emit("bench_result", "measured", out);
            free(out);
        }
    }
    free(jm);
    free(jl);
    free(mbps);
    free(lat_us);
}

static void udp_loopback_srv(void *arg)
{
    lwip_srv_arg_t *a = (lwip_srv_arg_t *)arg;
    int srv = socket(AF_INET, SOCK_DGRAM, 0);
    struct timeval tv = {.tv_sec = 2, .tv_usec = 0};
    setsockopt(srv, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons((uint16_t)a->port),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        a->ok = false;
        close(srv);
        xSemaphoreGive(a->ready);
        xSemaphoreGive(a->done);
        vTaskDelete(NULL);
        return;
    }
    a->ok = true;
    xSemaphoreGive(a->ready);

    uint8_t *rx = (uint8_t *)malloc(a->burst_bytes);
    if (rx) {
        for (int b = 0; b < a->bursts; b++) {
            struct sockaddr_in peer = {0};
            socklen_t plen = sizeof(peer);
            ssize_t r = recvfrom(srv, rx, a->burst_bytes, 0, (struct sockaddr *)&peer, &plen);
            if (r <= 0) break;
            uint8_t ack = 0x5A;
            sendto(srv, &ack, 1, 0, (struct sockaddr *)&peer, plen);
        }
        free(rx);
    }
    close(srv);
    xSemaphoreGive(a->done);
    vTaskDelete(NULL);
}

static void run_lwip_udp_loopback(void)
{
    const size_t warmup_n = 3;
    const size_t n = 30;
    const size_t dgram = 1472; /* standard IPv4 MTU-clean UDP payload */
    lwip_srv_arg_t sa = {
        .port = 18082,
        .burst_bytes = dgram,
        .bursts = (int)(warmup_n + n),
        .ready = xSemaphoreCreateBinary(),
        .done = xSemaphoreCreateBinary(),
        .ok = false,
    };
    xTaskCreatePinnedToCore(udp_loopback_srv, "udp_lo_srv", 4096, &sa, 6, NULL, 1);
    xSemaphoreTake(sa.ready, portMAX_DELAY);

    double *mbps = (double *)malloc(n * sizeof(double));
    double *lat_us = (double *)malloc(n * sizeof(double));
    size_t completed = 0;

    if (sa.ok) {
        int sock = socket(AF_INET, SOCK_DGRAM, 0);
        struct timeval tv = {.tv_sec = 1, .tv_usec = 0};
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        struct sockaddr_in dst = {
            .sin_family = AF_INET,
            .sin_port = htons((uint16_t)sa.port),
            .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
        };
        uint8_t *tx = (uint8_t *)malloc(dgram);
        memset(tx, 0xA5, dgram);
        for (size_t i = 0; i < warmup_n + n; i++) {
            int64_t t0 = esp_timer_get_time();
            ssize_t w = sendto(sock, tx, dgram, 0, (struct sockaddr *)&dst, sizeof(dst));
            uint8_t ack = 0;
            ssize_t r = recvfrom(sock, &ack, 1, 0, NULL, NULL);
            int64_t t1 = esp_timer_get_time();
            if (w == (ssize_t)dgram && r == 1 && i >= warmup_n) {
                double dt_us = (double)(t1 - t0);
                lat_us[completed] = dt_us;
                mbps[completed] = (dt_us > 0.0) ? (((double)dgram * 8.0) / dt_us) : 0.0;
                completed++;
            }
        }
        free(tx);
        close(sock);
    }
    xSemaphoreTake(sa.done, portMAX_DELAY);
    vSemaphoreDelete(sa.ready);
    vSemaphoreDelete(sa.done);

    lysedge_stats_t sm, sl;
    lysedge_compute_stats(mbps, completed, warmup_n, &sm);
    lysedge_compute_stats(lat_us, completed, warmup_n, &sl);
    char *jm = lysedge_format_stats_with_samples_alloc(&sm, mbps, "Mbps", 4);
    char *jl = lysedge_format_stats_with_samples_alloc(&sl, lat_us, "us", 1);

    if (jm && jl) {
        size_t cap = strlen(jm) + strlen(jl) + 320;
        char *out = (char *)malloc(cap);
        if (out) {
            snprintf(
                out, cap,
                "{\"suite\":\"wifi_lwip_loopback\",\"scope\":\"lwip_loopback_non_ota\",\"protocol\":\"udp\","
                "\"burst_bytes\":%u,\"throughput_mbps\":%s,\"rtt_us\":%s}",
                (unsigned)dgram, jm, jl);
            lysedge_emit("bench_result", "measured", out);
            free(out);
        }
    }
    free(jm);
    free(jl);
    free(mbps);
    free(lat_us);
}

static void run_wifi_bench(void)
{
    ensure_nvs_and_netif();

    esp_netif_t *sta_netif = esp_netif_create_default_wifi_sta();
    esp_netif_t *ap_netif = esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));

    wifi_config_t ap_cfg = {0};
    strcpy((char *)ap_cfg.ap.ssid, "LysEdge-S3-Bench");
    ap_cfg.ap.ssid_len = (uint8_t)strlen("LysEdge-S3-Bench");
    ap_cfg.ap.channel = 6;
    ap_cfg.ap.authmode = WIFI_AUTH_OPEN;
    ap_cfg.ap.max_connection = 1;
    ap_cfg.ap.beacon_interval = 100;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));

    int64_t t_ap0 = esp_timer_get_time();
    ESP_ERROR_CHECK(esp_wifi_start());
    int64_t t_ap1 = esp_timer_get_time();
    lysedge_hw_set_wifi_state("SOFTAP");

    uint8_t ap_mac[6] = {0};
    esp_wifi_get_mac(WIFI_IF_AP, ap_mac);
    int8_t tx_pwr_qdbm = 0;
    esp_wifi_get_max_tx_power(&tx_pwr_qdbm);

    char ap_json[384];
    snprintf(
        ap_json, sizeof(ap_json),
        "{\"suite\":\"wifi_softap\",\"scope\":\"ota_beacon_tx\",\"ssid\":\"LysEdge-S3-Bench\","
        "\"bssid\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"channel\":6,"
        "\"max_tx_power_dbm\":%.2f,\"start_latency_ms\":%.3f,\"beacon_hold_s\":8}",
        ap_mac[0], ap_mac[1], ap_mac[2], ap_mac[3], ap_mac[4], ap_mac[5],
        (double)tx_pwr_qdbm * 0.25, (double)(t_ap1 - t_ap0) / 1000.0);
    lysedge_emit("bench_result", "measured", ap_json);

    /* Run 5 real STA active scans (redacting all third-party SSIDs/BSSIDs for privacy) */
    const size_t n_scans = 5;
    double scan_ms[5] = {0};
    uint16_t ap_counts[5] = {0};
    int best_rssi = -127;
    uint32_t channel_mask = 0;

    wifi_scan_config_t scan_cfg = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0,
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };

    for (size_t i = 0; i < n_scans; i++) {
        int64_t s0 = esp_timer_get_time();
        esp_err_t err = esp_wifi_scan_start(&scan_cfg, true);
        int64_t s1 = esp_timer_get_time();
        scan_ms[i] = (double)(s1 - s0) / 1000.0;
        if (err == ESP_OK) {
            uint16_t cnt = 0;
            esp_wifi_scan_get_ap_num(&cnt);
            ap_counts[i] = cnt;
            uint16_t fetch = cnt > 32 ? 32 : cnt;
            if (fetch > 0) {
                wifi_ap_record_t *recs = (wifi_ap_record_t *)calloc(fetch, sizeof(wifi_ap_record_t));
                if (recs && esp_wifi_scan_get_ap_records(&fetch, recs) == ESP_OK) {
                    for (uint16_t k = 0; k < fetch; k++) {
                        if (recs[k].rssi > best_rssi) best_rssi = recs[k].rssi;
                        if (recs[k].primary >= 1 && recs[k].primary <= 14) {
                            channel_mask |= (1u << recs[k].primary);
                        }
                    }
                }
                free(recs);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(150));
    }

    int unique_channels = __builtin_popcount(channel_mask);
    double mean_aps = 0.0;
    for (size_t i = 0; i < n_scans; i++) mean_aps += ap_counts[i];
    mean_aps /= (double)n_scans;

    lysedge_stats_t s_scan;
    lysedge_compute_stats(scan_ms, n_scans, 0, &s_scan);
    char *jscan = lysedge_format_stats_with_samples_alloc(&s_scan, scan_ms, "ms", 3);
    if (jscan) {
        size_t cap = strlen(jscan) + 320;
        char *scan_out = (char *)malloc(cap);
        if (scan_out) {
            snprintf(
                scan_out, cap,
                "{\"suite\":\"wifi_sta_scan\",\"scope\":\"ota_active_scan\",\"third_party_ids_redacted\":true,"
                "\"mean_aps_found\":%.2f,\"unique_channels_seen\":%d,\"strongest_rssi_dbm\":%d,"
                "\"scan_latency_ms\":%s}",
                mean_aps, unique_channels, best_rssi, jscan);
            lysedge_emit("bench_result", "measured", scan_out);
            free(scan_out);
        }
        free(jscan);
    }

    /* Hold SoftAP beacon live for host scan window while running lwIP TCP + UDP loopback */
    run_lwip_tcp_loopback();
    run_lwip_udp_loopback();
    vTaskDelay(pdMS_TO_TICKS(6000));

    esp_wifi_stop();
    esp_wifi_deinit();
    esp_netif_destroy_default_wifi(sta_netif);
    esp_netif_destroy_default_wifi(ap_netif);
    lysedge_hw_set_wifi_state("IDLE");

    /* Honest UNPROVEN marker for host-to-ESP32 OTA TCP/UDP throughput */
    lysedge_emit(
        "bench_result", "unproven",
        "{\"suite\":\"wifi_ota_throughput\",\"scope\":\"ota_host_peer\","
        "\"reason\":\"host_wlp2s0_sole_uplink_preserved_non_disruptive\"}");
}

/* ---- NimBLE BLE Benchmark ---- */
static SemaphoreHandle_t s_ble_sync_sem = NULL;
static uint16_t s_gatt_val_handle = 0;

static int gatt_chr_access(uint16_t conn_handle, uint16_t attr_handle,
                           struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;
    static const uint8_t payload[20] = "LYSEDGE_S3_BLE_BENCH";
    return os_mbuf_append(ctxt->om, payload, sizeof(payload)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static const struct ble_gatt_svc_def s_gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x181A),
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = BLE_UUID16_DECLARE(0x2A6E),
                .access_cb = gatt_chr_access,
                .val_handle = &s_gatt_val_handle,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
            },
            {0},
        },
    },
    {0},
};

static void ble_on_sync(void)
{
    if (s_ble_sync_sem) xSemaphoreGive(s_ble_sync_sem);
}

static void nimble_host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void run_ble_bench(void)
{
    ensure_nvs_and_netif();
    s_ble_sync_sem = xSemaphoreCreateBinary();

    int64_t t0 = esp_timer_get_time();
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        char ebuf[160];
        snprintf(ebuf, sizeof(ebuf), "{\"suite\":\"ble_nimble\",\"error\":\"nimble_port_init_0x%x\"}", (unsigned)err);
        lysedge_emit("bench_result", "unproven", ebuf);
        vSemaphoreDelete(s_ble_sync_sem);
        s_ble_sync_sem = NULL;
        return;
    }
    ble_hs_cfg.sync_cb = ble_on_sync;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_gatts_count_cfg(s_gatt_svcs);
    ble_gatts_add_svcs(s_gatt_svcs);
    ble_svc_gap_device_name_set("LysEdge-S3-BLE");
    nimble_port_freertos_init(nimble_host_task);

    bool synced = (xSemaphoreTake(s_ble_sync_sem, pdMS_TO_TICKS(5000)) == pdTRUE);
    int64_t t1 = esp_timer_get_time();
    double init_ms = (double)(t1 - t0) / 1000.0;

    const size_t n_adv = 10;
    double adv_start_us[10] = {0};
    double adv_stop_us[10] = {0};
    size_t adv_ok = 0;

    if (synced) {
        struct ble_hs_adv_fields fields = {0};
        fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
        const char *name = "LysEdge-S3-BLE";
        fields.name = (const uint8_t *)name;
        fields.name_len = (uint8_t)strlen(name);
        fields.name_is_complete = 1;
        ble_gap_adv_set_fields(&fields);

        struct ble_gap_adv_params adv_params = {0};
        adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
        adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;

        for (size_t i = 0; i < n_adv; i++) {
            int64_t a0 = esp_timer_get_time();
            int rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER, &adv_params, NULL, NULL);
            int64_t a1 = esp_timer_get_time();
            vTaskDelay(pdMS_TO_TICKS(40));
            int64_t a2 = esp_timer_get_time();
            int rc2 = ble_gap_adv_stop();
            int64_t a3 = esp_timer_get_time();
            if (rc == 0 && rc2 == 0) {
                adv_start_us[adv_ok] = (double)(a1 - a0);
                adv_stop_us[adv_ok] = (double)(a3 - a2);
                adv_ok++;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }

        /* 1. Local 244B mbuf notification packet preparation */
        const size_t n_local = 100;
        double mb_us[100], chr_upd_us[100], notify_api_us[100];
        uint8_t payload[244];
        memset(payload, 0x3C, sizeof(payload));
        for (size_t i = 0; i < n_local; i++) {
            int64_t m0 = esp_timer_get_time();
            struct os_mbuf *om = ble_hs_mbuf_from_flat(payload, sizeof(payload));
            if (om) os_mbuf_free_chain(om);
            int64_t m1 = esp_timer_get_time();
            mb_us[i] = (double)(m1 - m0);
        }

        /* 2. Real NimBLE GATT notification dispatch APIs (non-OTA, 0 connected peers):
         *    - ble_gatts_chr_updated(val_handle): exercises GATT server CCCD scan/notify dispatch
         *    - ble_gatts_notify_custom(BLE_HS_CONN_HANDLE_NONE, val_handle, om):
         *      exercises ATT client notify path & consumes/frees om internally, returning BLE_HS_ENOTCONN */
        int last_notify_rc = 0;
        for (size_t i = 0; i < n_local; i++) {
            int64_t c0 = esp_timer_get_time();
            ble_gatts_chr_updated(s_gatt_val_handle);
            int64_t c1 = esp_timer_get_time();
            chr_upd_us[i] = (double)(c1 - c0);

            struct os_mbuf *om = ble_hs_mbuf_from_flat(payload, sizeof(payload));
            int64_t n0 = esp_timer_get_time();
            last_notify_rc = ble_gatts_notify_custom(BLE_HS_CONN_HANDLE_NONE, s_gatt_val_handle, om);
            int64_t n1 = esp_timer_get_time();
            notify_api_us[i] = (double)(n1 - n0);
        }

        lysedge_stats_t s_st, s_sp, s_mb, s_cu, s_nc;
        lysedge_compute_stats(adv_start_us, adv_ok, 0, &s_st);
        lysedge_compute_stats(adv_stop_us, adv_ok, 0, &s_sp);
        lysedge_compute_stats(mb_us, n_local, 0, &s_mb);
        lysedge_compute_stats(chr_upd_us, n_local, 0, &s_cu);
        lysedge_compute_stats(notify_api_us, n_local, 0, &s_nc);

        char *jst = lysedge_format_stats_with_samples_alloc(&s_st, adv_start_us, "us", 1);
        char *jsp = lysedge_format_stats_with_samples_alloc(&s_sp, adv_stop_us, "us", 1);
        char *jmb = lysedge_format_stats_with_samples_alloc(&s_mb, mb_us, "us", 1);
        char *jcu = lysedge_format_stats_with_samples_alloc(&s_cu, chr_upd_us, "us", 1);
        char *jnc = lysedge_format_stats_with_samples_alloc(&s_nc, notify_api_us, "us", 1);

        if (jst && jsp && jmb && jcu && jnc) {
            size_t cap = strlen(jst) + strlen(jsp) + strlen(jmb) + strlen(jcu) + strlen(jnc) + 600;
            char *out = (char *)malloc(cap);
            if (out) {
                snprintf(
                    out, cap,
                    "{\"suite\":\"ble_nimble\",\"scope\":\"local_stack_non_ota\","
                    "\"synced\":true,\"init_sync_ms\":%.3f,\"gatt_val_handle\":%u,"
                    "\"adv_cycles_ok\":%u,\"gatt_notify_custom_rc\":%d,"
                    "\"gatt_notify_custom_note\":\"BLE_HS_ENOTCONN_expected_with_no_connected_peer\","
                    "\"adv_start_us\":%s,\"adv_stop_us\":%s,"
                    "\"mbuf_244b_prep_us\":%s,\"gatt_chr_updated_us\":%s,\"gatt_notify_custom_us\":%s}",
                    init_ms, (unsigned)s_gatt_val_handle, (unsigned)adv_ok, last_notify_rc,
                    jst, jsp, jmb, jcu, jnc);
                lysedge_emit("bench_result", "measured", out);
                free(out);
            }
        }
        free(jst); free(jsp); free(jmb); free(jcu); free(jnc);
    }

    nimble_port_stop();
    nimble_port_deinit();
    vSemaphoreDelete(s_ble_sync_sem);
    s_ble_sync_sem = NULL;

    lysedge_emit(
        "bench_result", "unproven",
        "{\"suite\":\"ble_ota_gatt_throughput\",\"scope\":\"ota_host_peer\","
        "\"reason\":\"host_hci0_rfkill_soft_blocked_not_modified\"}");
}

void bench_run_radio(void)
{
    run_wifi_bench();
    vTaskDelay(pdMS_TO_TICKS(200));
    run_ble_bench();
}
