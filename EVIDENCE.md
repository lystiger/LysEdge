# LysEdge — Hardware, Systems, TinyML, and Dashboard Evidence Report

**Date:** 2026-11-24  
**Target Hardware:** Physical ESP32-S3 (QFN56) revision `v0.2`, MAC `10:20:ba:44:a0:ec`, USB Serial/JTAG `/dev/ttyACM0` (`303a:1001`, serial `10:20:BA:44:A0:EC`)  
**Repository:** `/home/lystiger/Projects/products/LysEdge` (branch `feat/lysedge-v1`)  
**Specification:** [SPEC.md](SPEC.md) (and `/home/lystiger/Projects/agent-stack/LysStack/projects/lysedge/SPEC.md`)  
**Immutable Phase 0 Backup Vault:** `/home/lystiger/Backups/lysedge/`

---

## 1. Provenance, Toolchain, Clocks, and Memory Placement

Every hardware result in this document was collected directly from the connected ESP32-S3 over native USB-Serial/JTAG using CRC-32-verified `@LYSEDGE` `lysedge.v1` JSONL frames. Measured, estimated, theoretical, and unproven values are strictly separated throughout.

| Parameter | Value | Classification | Source |
|---|---|---|---|
| SoC | ESP32-S3 (QFN56) rev `v0.2`, 2× Xtensa LX7 @ `240 MHz` | Measured | `hw_info` (`results/raw/phase1_2_bench_all.jsonl`) |
| Flash | `16,777,216 B` (16 MB) Winbond JEDEC `0xef4018`, `QIO 80 MHz` | Measured | `hw_info` + boot log (`Enabling QIO for flash chip WinBond`) |
| PSRAM | `8,388,608 B` (8 MB) embedded `AP_3v3`, `OCTAL_OPI 80 MHz` | Measured | `hw_info` (no lower-clock fallback) |
| Internal SRAM (architectural) | `524,288 B` (512 KB) | Theoretical / Spec | ESP32-S3 datasheet (`hw_info.sram.arch_total_bytes`) |
| Internal SRAM (runtime allocatable heap) | `324,115 B` (`bench`), `400,923 B` (`tinyml_tflm_espnn`), `400,971 B` (`tinyml_tflm_ref`), `386,923 B` (`tinyml_espdl`) | Measured | `hw_info.sram.heap_total_bytes` |
| Data Cache | `64 KB`, `64 B` line size (`CONFIG_ESP32S3_DATA_CACHE_64KB=y`) | Measured | `hw_info.cache` |
| Firmware Toolchain | Docker `espressif/idf:v5.5.3` (`sha256:8ccd4d2ce413889c6c2bba57e986c670302094efb91c913c6091152e317a7805`) | Measured | `scripts/build.sh` |
| Compiler & Flags | `xtensa-esp-elf-gcc (crosstool-NG esp-14.2.0_20251107) 14.2.0`, `-O2` (`CONFIG_COMPILER_OPTIMIZATION_PERF=y`) | Measured | Build logs + `hw_info.firmware` |
| Host Flasher | `esptool v5.7.0` (`uvx --from esptool`) | Measured | `scripts/flash.sh` |
| Partition Table (16 MB) | `nvs` `0x009000` (20 KB), `otadata` `0x00e000` (8 KB), `app0` `0x010000` (4 MB), `app1` `0x410000` (4 MB), `storage` `0x810000` (~7.875 MB), `coredump` `0xff0000` (64 KB) | Measured | `hw_info.partitions`, `firmware/partitions.csv` |
| Statistics Method | Linear interpolation `R-7` percentiles (`p50/p95/p99`) + sample stddev (`ddof=1`) | Spec / Verified | `firmware/components/lysedge_common/src/lysedge_stats.c` |

### Firmware Profile Binary Sizes (`app0` partition = `4,194,304 B`)

| Profile | Binary Path (built in Docker) | Size (bytes) | Flash Usage | Key Configuration |
|---|---|---|---|---|
| `bench` | `firmware/bench/build/lysedge_bench.bin` | `983,056` (`960.0 KB`) | 23.4% of `app0` | `esp-dsp`, CoreMark, Wi-Fi, NimBLE, Mini Transformer |
| `tinyml_tflm_espnn` | `firmware/tinyml_tflm/build_espnn/lysedge_tinyml_tflm.bin` | `362,544` (`354.0 KB`) | 8.6% of `app0` | `esp-tflite-micro` + `esp-nn` (`CONFIG_NN_OPTIMIZED=y`) |
| `tinyml_tflm_ref` | `firmware/tinyml_tflm/build_ref/lysedge_tinyml_tflm.bin` | `321,264` (`313.7 KB`) | 7.7% of `app0` | `esp-tflite-micro` pure scalar (`CONFIG_NN_ANSI_C=y`) |
| `tinyml_espdl` | `firmware/tinyml_espdl/build/lysedge_tinyml_espdl.bin` | `684,768` (`668.7 KB`) | 16.3% of `app0` | Official `espressif/esp-dl` `3.3.15` (TIE728 S3 PIE) |

### Raw Benchmark JSONL SHA-256 Manifest

| File | Valid `@LYSEDGE` Frames | CRC Errors | Seq Gaps | SHA-256 |
|---|---|---|---|---|
| `results/raw/phase1_2_bench_all.jsonl` | 46 | 0 | 0 | `eee5ca418527ae937be82ffbb14cfed7fce9b8f722e938b8d64e92ac8ac82d78` |
| `results/raw/phase2_sustained_120s.jsonl` | 235 (120/120 `sustained_sample`) | 0 | 11* | `f4f6950a58b014ecd333f1afbd28f473b9666093bac559f5e9379ea62ac3667f` |
| `results/raw/phase3_tflm_espnn.jsonl` | 10 | 0 | 0 | `6b01c69dc0a0b8226026d55d57f67f8d2bf220d1cdbf5ffdfd1c1bd6e0463d14` |
| `results/raw/phase3_tflm_ref.jsonl` | 6 | 0 | 0 | `e81007916bbd3a54d1a72ae663804ddf5abaf6174d46596b7b1b1a97d0433c76` |
| `results/raw/phase3_espdl.jsonl` | 6 | 0 | 0 | `8cbbae14c24572b8b15975d6280aa2e1771f9bf96f65141fe3b91beec1ca36b1` |

*\*Note on `phase2_sustained_120s.jsonl` sequence gaps: all `120/120` 1 Hz `sustained_sample` frames (`t=1..120s`) and the closing `bench_result(sustained)` + `run_complete` frames arrived with zero CRC errors under constant `boot_id = 4d21e5dc6ce5165e`; 11 concurrent background `telemetry` frames emitted by the secondary telemetry task were dropped/skipped under 100% dual-core saturation and are truthfully exposed by the collector's sequence-gap counter.*

---

## 2. Phase 0 — Safety, Backup, and Zero-eFuse-Write Verification

1. **Immutable 16 MB Backup (`0444`):** `/home/lystiger/Backups/lysedge/esp32s3_1020ba44a0ec_16mb_2026-11-24.bin` (`16,777,216 B`)
   - SHA-256: `971f83537c45d7fdd34eb9b05d388171f4647ff19a1075595246a933bfc05bd1`
   - MD5: `a0186cd57406190276a06bb34898d8d3`
   - Verified via dual independent full 16 MB readback (`cmp -s` identical) and on-chip `esptool verify-flash --flash-mode keep --flash-freq keep --flash-size keep` (matched).
2. **Preserved Original Slices (`0444`):** `bootloader_orig_0x0000.bin`, `partitions_orig_0x8000.bin`, `nvs_orig_0x9000.bin` (SHA-256 `01cc924a2d325cb40ddc6b76ef746d6153577bc40fd2fc8861ecc76f333cec0d`), `otadata_orig_0xe000.bin`, `app0_orig_0x10000.bin`, `efuse_and_probe_2026-11-24.txt`, `audit_metadata_2026-11-24.json`.
3. **Sector-Level Preflight & Immediate Post-Flash NVS Preservation:**
   - Every flash ran through `scripts/flash_preflight.py`, verifying backup SHA-256, connected device MAC `10:20:ba:44:a0:ec`, and exact 4 KB sector ranges (`bootloader` `[0x000000, 0x006000)`, `partition-table` `[0x008000, 0x009000)`, `app` `[0x010000, ...)` — strictly disjoint from `nvs` `[0x009000, 0x00e000)` and `otadata` `[0x00e000, 0x010000)`).
   - Synthetic overlapping manifests (bootloader overflowing into `0x9000` and NVS overwrite attempt) were verified rejected by `flash_preflight.py` (exercised in `verify_all.py` negative controls).
   - Immediate post-flash readback of `[0x9000, 0xe000)` before Wi-Fi runtime writes matched `nvs_orig_0x9000.bin` byte-for-byte (`01cc924a2d325cb40ddc6b76ef746d6153577bc40fd2fc8861ecc76f333cec0d`).
4. **Zero eFuse Modifications:** Post-project read-only `espefuse --chip esp32s3 -p /dev/ttyACM0 summary` (`evidence/efuse_post_2026-11-24.txt`) compared line-for-line against Phase 0 `efuse_and_probe_2026-11-24.txt` (`187` eFuse table lines): **`0` diff lines** (`evidence/efuse_diff_2026-11-24.txt` = `ZERO_EFUSE_DIFF`).
5. **GPIO33–37 & Unidentified Carrier Ban:** Enforced via `LYSEDGE_FORBIDDEN_GPIO_MASK` (`0x3e00000000`) in `firmware/components/lysedge_common/include/lysedge_safety.h` and static source scans in both `scripts/build.sh` and holdout `verify_all.py` (`0` hits). No display, touch, I2C, or external SPI GPIOs were touched.

---

## 3. Phase 1 — Hardware Discovery & PSRAM Integrity

Source: `results/raw/phase1_2_bench_all.jsonl` (`hw_info`, `psram_test`).

- **PSRAM Clock & Mode:** `80 MHz OCTAL_OPI`, `8,388,608 B` initialized (`heap_free_before = 8,386,072 B`, `largest_block = 8,257,536 B`).
- **Unique External Bytes Tested:** **`7,864,320 B` (`7.50 MB`)** across 8 non-overlapping external PSRAM allocations (`esp_ptr_external_ram == true` verified on every block), including a **`4,194,304 B` (4.00 MB) contiguous buffer** at `0x3c0e0a00` plus seven `524,288 B` blocks (`0x3c4e0a40..0x3c7e0bc0`).
- **Cache Sync Procedure:** Explicit `esp_cache_msync(..., ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE)` between write and readback phases for every pattern.
- **Patterns Tested:** Address-XOR (`addr ^ 0xA5A55A5A`), Walking-1/Walking-0, Checkerboard (`0x55555555`/`0xAAAAAAAA`), and Deterministic PRNG (`xorshift32`).
- **Result:** **`passed = true`**, **`0` errors across all 4 patterns**, duration `1,165 ms`, `heap_free_after = 8,386,072 B` (**`0 B` leak**).

---

## 4. Phase 2 — Systems Benchmarks (Measured on Physical Silicon)

### 4.1 CoreMark (Authentic EEMBC C Source, Valid CRCs, `>= 10.0 s` Timed Loop)

| Mode | Cores | Iterations | Common Wall (s) | CoreMark (it/s) | Scaling | Per-Context CRCs (`seed/list/mat/state/final`) | Status |
|---|---|---|---|---|---|---|---|
| 1-core | 1 (Core 0) | `6,493` | `11.1992` | **`579.775`** | `1.00x` | `0xe9f5 / 0xe714 / 0x1fd7 / 0x8e3a / 0xaac5` | PASS (`measured`) |
| 2-core | 2 (Core 0+1) | `12,986` (`6,493`×2) | `13.9113` | **`933.485`** | **`1.61x`** | Both cores `0xe9f5 / 0xe714 / 0x1fd7 / 0x8e3a / 0xaac5` | PASS (`measured`) |

*Note: 2-core scaling (`1.61x` rather than `2.0x`) reflects shared instruction/data flash-cache and internal bus contention on dual-core ESP32-S3 with CoreMark code executing from XIP QIO flash.*

### 4.2 SRAM and PSRAM Bandwidth (`n = 30`, `warmup_n = 3`, 64-byte aligned)

| Region / Operation | Size | Cache Treatment | Read p50 (MB/s) | Write Cached p50 (MB/s) | Write Sync p50 (MB/s) | Min / Max (Read or Payload) | Stddev |
|---|---|---|---|---|---|---|---|
| `psram_4k_cache_baseline` | 4 KB | Hot L1 D-cache baseline | `355.11` | `651.04` | `72.34` | `355.11 / 390.63` | `17.03` |
| `sram_64k` | 64 KB | Internal SRAM direct | `403.23` | `726.74` | `726.74` | `388.20 / 405.84` | `5.60` |
| `sram_128k` | 128 KB | Internal SRAM direct | **`405.84`** | **`726.74`** | **`726.74`** | `398.09 / 405.84` | `3.64` |
| `psram_256k` | 256 KB | `msync` inv before read; `C2M` for `write_sync` | `82.29` | `46.28` | `45.67` | `82.13 / 82.29` | `0.04` |
| `psram_1m` | 1 MB | `msync` inv before read; `C2M` for `write_sync` | `82.30` | `46.26` | `46.11` | `82.26 / 82.31` | `0.01` |
| `psram_4m` | 4 MB | `msync` inv before read; `C2M` for `write_sync` | **`82.30`** | `46.27` | **`46.23`** | `82.28 / 82.31` | `0.01` |

| Copy Path | Size | Payload p50 (`size/dt`, MB/s) | Bus Traffic p50 (`2*size/dt`, MB/s) | p95 / p99 Payload | Min / Max Payload | Stddev | Checksum Verified |
|---|---|---|---|---|---|---|---|
| `sram_to_sram_64k` | 64 KB | **`363.37`** | `726.74` | `365.50 / 365.50` | `351.12 / 365.50` | `5.14` | `true` |
| `psram_to_psram_256k` | 256 KB | `29.86` | `59.72` | `29.87 / 29.87` | `24.58 / 29.87` | `0.96` | `true` |
| `psram_to_psram_1m` | 1 MB | `29.96` | `59.93` | `29.96 / 29.97` | `29.95 / 29.97` | `0.004` | `true` |
| `psram_to_psram_2m` | 2 MB | **`29.98`** | `59.96` | `29.98 / 29.98` | `29.97 / 29.98` | `0.002` | `true` |
| `sram_to_psram_64k` | 64 KB | `43.55` | `87.11` | `43.58 / 43.61` | `43.37 / 43.61` | `0.09` | `true` |
| `psram_to_sram_64k` | 64 KB | `82.02` | `164.04` | `82.67 / 82.67` | `82.02 / 82.67` | `0.27` | `true` |

### 4.3 Allocator Latency (`n = 200`, `warmup_n = 10`) & Fragmentation

| Region | Block Size | `malloc` p50 / p95 / p99 (us) | `malloc` Min / Max / Stddev (us) | `free` p50 / p99 (us) | Leak (B) |
|---|---|---|---|---|---|
| SRAM | 64 B | `4.0 / 5.0 / 5.0` | `4.0 / 5.0 / 0.31` | `3.0 / 4.05` | `0` |
| PSRAM | 64 B | `4.0 / 4.0 / 4.0` | `3.0 / 4.0 / 0.34` | `3.0 / 4.05` | `0` |
| SRAM | 4 KB | `4.0 / 5.0 / 5.0` | `4.0 / 5.0 / 0.23` | `3.0 / 4.05` | `0` |
| PSRAM | 4 KB | `4.0 / 4.0 / 4.0` | `3.0 / 4.0 / 0.18` | `3.0 / 4.06` | `0` |
| SRAM | 64 KB | `6.0 / 6.0 / 6.06` | `5.0 / 13.0 / 0.85` | `3.0 / 4.0` | `0` |
| PSRAM | 64 KB | `4.0 / 4.0 / 4.0` | `3.0 / 11.0 / 0.54` | `3.0 / 4.0` | `0` |

- **Fragmentation (checkerboard 50% release):**
  - SRAM (`120 × 1 KB`): `free_before = 242,731 B`, `largest_before = 188,416 B` → fragmented `largest/free = 77,824 / 181,051 = 0.4298` → `free_after = 242,731 B`, `largest_after = 188,416 B` (**`0 B` leak**).
  - PSRAM (`384 × 16 KB`): `free_before = 8,386,072 B`, `largest_before = 8,257,536 B` → fragmented `largest/free = 2,097,152 / 5,239,576 = 0.4003` → `free_after = 8,386,072 B`, `largest_after = 8,257,536 B` (**`0 B` leak**).

### 4.4 FP32 & INT8 GEMM (Scalar C `-O2` vs ESP-DSP / ESP32-S3 PIE SIMD, `n = 30`)

| Dtype | Dim | Placement | Optimized Kernel | Scalar p50 (us) | Opt p50 / p95 / p99 (us) | Opt Min / Max / Stddev (us) | Speedup | Opt MOPS | Max Err / Mismatches |
|---|---|---|---|---|---|---|---|---|---|
| `fp32` | 32×32 | SRAM | `dspm_mult_f32_aes3` | `1,174.0` | `194.0 / 200.0 / 200.0` | `194.0 / 200.0 / 2.18` | **`6.05x`** | `337.8` | `0.0` |
| `fp32` | 64×64 | SRAM | `dspm_mult_f32_aes3` | `9,086.0` | `1,499.5 / 1,503.0 / 1,503.0` | `1,496.0 / 1,503.0 / 2.85` | **`6.06x`** | `349.6` | `0.0` |
| `fp32` | 128×128 | PSRAM | `dspm_mult_f32_aes3` | `121,303.5` | `30,666.0 / 30,670.0 / 30,672.1` | `30,660.0 / 30,673.0 / 3.71` | **`3.96x`** | `136.8` | `0.0` |
| `int8_acc32` | 32×32 | SRAM | `ee.vmulas.s8.accx` | `1,181.0` | `122.0 / 127.0 / 127.7` | `121.0 / 128.0 / 2.01` | **`9.68x`** | `537.2` | `0` / `0` |
| `int8_acc32` | 37×37 (tail) | SRAM | `ee.vmulas.s8.accx` | `1,809.0` | `396.0 / 401.0 / 401.0` | `395.0 / 401.0 / 2.85` | **`4.57x`** | `255.8` | `0` / `0` |
| `int8_acc32` | 64×64 | SRAM | `ee.vmulas.s8.accx` | `9,107.5` | `615.0 / 616.0 / 616.0` | `609.0 / 616.0 / 3.07` | **`14.81x`** | `852.5` | `0` / `0` |
| `int8_acc32` | 128×128 | SRAM | `ee.vmulas.s8.accx` | `71,570.0` | `3,528.0 / 3,529.0 / 3,529.0` | `3,523.0 / 3,529.0 / 2.93` | **`20.29x`** | **`1,188.9`** | `0` / `0` |
| `int8_acc32` | 128×128 | PSRAM | `ee.vmulas.s8.accx` | `71,789.0` | `4,123.5 / 4,163.0 / 4,165.1` | `4,011.0 / 4,166.0 / 59.94` | **`17.41x`** | `1,017.2` | `0` / `0` |

### 4.5 FreeRTOS Scheduling Latency & Jitter (`gptimer` prime `1777 us` ISR → Core 0 Task, `n = 1000`, `warmup_n = 20`)

Measured using same-core Xtensa `CCOUNT` at `240 MHz` (`4.167 ns` resolution), `same_core_verified = true` (`1020/1020` events on Core 0):

| Mode | Min (us) | p50 (us) | p95 (us) | p99 (us) | Max (us) | Mean (us) | Stddev (us) |
|---|---|---|---|---|---|---|---|
| `idle` | `6.56` | `6.56` | `6.56` | `10.16` | `12.45` | `6.63` | `0.55` |
| `core1_loaded` (dual-core background load) | `6.56` | `6.56` | `6.57` | `10.80` | `13.84` | `6.67` | `0.73` |

### 4.6 Wi-Fi & BLE Radio Performance (Strictly Non-Disruptive)

- **Host Network Preservation Proof:** `evidence/radio_host_pre.json` (`11:38:19Z`) and `evidence/radio_host_post.json` (`11:39:40Z`) confirm default route (`default via 192.168.0.1 dev wlp2s0 ... src 192.168.0.7`), `wlp2s0` uplink identity (private SSID redacted, matching SHA-256 prefix `1fd9589802818433`), and `rfkill` (`hci0` soft-blocked: `yes`) remained completely unchanged.

| Suite | Scope | Classification | Measured Result / Reason |
|---|---|---|---|
| `wifi_softap` | `ota_beacon_tx` | **Measured** | Started `LysEdge-S3-Bench` (BSSID `10:20:ba:44:a0:ed`, ch 6, `20.0 dBm`) in `35.80 ms`; fresh host `nmcli dev wifi list --rescan yes` (driver-triggered active scan, non-disruptive) at `2026-11-24T11:39:35Z` observed `10:20:BA:44:A0:ED:LysEdge-S3-Bench:6:2437 MHz:92` (`evidence/radio_softap_beacon.json`, 17 third-party APs redacted). |
| `wifi_sta_scan` | `ota_active_scan` | **Measured** | `n = 5` scans, `p50 = 2,900.01 ms`, `p99 = 2,900.64 ms`, `stddev = 0.29 ms`, mean `9.2` APs across `6` channels, strongest `-52 dBm` (third-party SSIDs/BSSIDs redacted). |
| `wifi_lwip_loopback` | `lwip_loopback_non_ota` | **Measured** | On-chip TCP loopback (`16 KB` burst, `n = 30`): `p50 = 30.55 Mbps`, `p95 = 31.04`, `p99 = 31.15`, `min/max = 27.06/31.19 Mbps`, `stddev = 0.72 Mbps`; RTT `p50 = 4,291 us`. Explicitly non-OTA. |
| `wifi_ota_throughput` | `ota_host_peer` | **UNPROVEN** | `host_wlp2s0_sole_uplink_preserved_non_disruptive` (no secondary WLAN peer attached; host uplink must not be dropped). |
| `ble_nimble` | `local_stack_and_adv_tx` | **Measured** | NimBLE init+sync `5.77 ms`; adv start (`n = 10`) `p50 = 332.0 / p99 = 461.5 / max = 471.0 us` (`stddev = 48.1 us`); adv stop `p50 = 260.5 / max = 306.0 us`; 244 B mbuf prep (`n = 100`) `p50 = 9.0 / p99 = 9.26 us`. |
| `ble_ota_gatt_throughput` | `ota_host_peer` | **UNPROVEN** | `host_hci0_rfkill_soft_blocked_not_modified` (no unblocked BLE peer attached). |

### 4.7 Sustained Dual-Core Stability (`>= 120 s` Continuous Run)

Source: `results/raw/phase2_sustained_120s.jsonl` (`boot_id = 4d21e5dc6ce5165e`, invariant across all 120 samples).

- **Duration:** `120.013 s` device timer (`121.17 s` host wall clock).
- **Temperature:** `39.9 °C` start → `52.9 °C` end/peak (`+13.0 °C` rise, zero thermal throttling).
- **Compute Throughput (Core 1 INT8 PIE GEMM):** first 20 s mean `838.41 MOPS`, last 20 s mean `838.31 MOPS` (**`-0.013%` drift**).
- **PSRAM Scrubbing (Core 0, 4 MB buffer):** **`570` full passes (`2.28 GB`)**, **`0` errors**.
- **Stability & Memory:** **`0` watchdog resets**, `sram_free` `243,215 → 243,215 B` (`0 B` leak), `psram_free` `8,386,072 → 8,386,072 B` (`0 B` leak).

---

## 5. Phase 3 — TinyML & Miniature Transformer Evaluation

### 5.1 Frozen INT8 CNN (`lysedge_cnn_v1`) Across `esp-nn`, `esp-tflite-micro`, and `esp-dl`

- **Frozen Model:** `Input(1,16,16,1) → Conv2D(3x3,8,ReLU) → MaxPool(2x2) → DWConv2D(3x3,8,ReLU) → PWConv(1x1,16,ReLU) → AvgPool(5x5) → FC(16→4)` (`6,360 B` `.tflite`, SHA-256 `ff311cd9e63366b82e63328a32ec479a2c901c914f4e4edd407c0b403430b413`).
- **Frozen Deterministic Vectors:** `20` vectors (`16` class patterns + `4` boundary/all-min/all-max/saturation, SHA-256 `aff54293215225a63faa46c6c07882ad82fee3f56701ee6a666e5f74894c90e1`).

#### Direct `esp-nn` Kernel Comparison (ANSI-C vs ESP32-S3 PIE SIMD, `n = 50`, `warmup_n = 5`)

| Layer | Shape | ANSI p50 (us) | S3 PIE p50 / p95 / p99 (us) | Speedup | Max Diff / Mismatches |
|---|---|---|---|---|---|
| `esp_nn_direct_conv2d_3x3` | `16x16x1 → 14x14x8` | `2,787.0` | `982.0 / 983.0 / 983.0` | **`2.84x`** | `0` / `0` |
| `esp_nn_direct_dwconv2d_3x3` | `7x7x8 → 5x5x8` | `238.0` | `48.0 / 48.6 / 54.0` | **`4.96x`** | `0` / `0` |
| `esp_nn_direct_pwconv1x1` | `5x5x8 → 5x5x16` | `400.0` | `62.0 / 65.8 / 68.5` | **`6.45x`** | `0` / `0` |
| `esp_nn_direct_fc` | `16 → 4` | `5.0` | `3.0 / 3.0 / 3.0` | **`1.67x`** | `0` / `0` |

#### End-to-End Runtime Comparison (`n = 50`, `warmup_n = 5`, all 20 deterministic vectors)

| Framework & Variant | Flash Size | RAM Footprint (SRAM / PSRAM) | p50 (us) | p95 / p99 (us) | Min / Max / Stddev (us) | Speedup vs TFLM Ref | Oracle Parity |
|---|---|---|---|---|---|---|---|
| `tflite_micro` ANSI-C ref (SRAM) | `321,264 B` | `3,772 B` SRAM / `0 B` PSRAM | `3,675.0` | `3,676.0 / 3,677.0` | `3,669 / 3,678 / 2.86` | `1.00x` | **`0` max err** vs `tf.lite`, `20/20` argmax, `16/16` class |
| `tflite_micro` ANSI-C ref (PSRAM) | `321,264 B` | `0 B` SRAM / `3,772 B` PSRAM | `3,674.0` | `3,675.0 / 3,675.0` | `3,667 / 3,675 / 2.88` | `1.00x` | **`0` max err** vs `tf.lite`, `20/20` argmax, `16/16` class |
| `tflite_micro` + `esp-nn` PIE (SRAM) | `362,544 B` | `4,108 B` SRAM / `0 B` PSRAM | **`1,506.0`** | `1,511.0 / 1,513.0` | `1,495 / 1,514 / 3.04` | **`2.44x`** | **`0` max err** vs `tf.lite`, `20/20` argmax, `16/16` class |
| `tflite_micro` + `esp-nn` PIE (PSRAM) | `362,544 B` | `0 B` SRAM / `4,108 B` PSRAM | **`1,506.0`** | `1,509.6 / 1,512.0` | `1,493 / 1,513 / 2.85` | **`2.44x`** | **`0` max err** vs `tf.lite`, `20/20` argmax, `16/16` class |
| `esp_dl_v3` TIE728 PIE (SRAM) | `684,768 B` | `5,364 B` SRAM / `1,020 B` PSRAM | `1,761.5` | `1,766.0 / 1,767.5` | `1,755 / 1,768 / 3.27` | **`2.09x`** | **`0` max err** vs independent Python pow2 ref; `20/20` argmax & `16/16` class vs TFLM* |
| `esp_dl_v3` TIE728 PIE (PSRAM) | `684,768 B` | `1,844 B` SRAM / `4,920 B` PSRAM | `1,771.0` | `1,773.0 / 1,773.5` | `1,768 / 1,774 / 1.36` | **`2.08x`** | **`0` max err** vs independent Python pow2 ref; `20/20` argmax & `16/16` class vs TFLM* |

*\*Quantization note for `esp_dl_v3`: On ESP32-S3 (`CONFIG_PIE_V1_BOOST`), ESP-DL v3 disables per-channel quantization (`dl_base_conv_args.hpp:404`, only supported on ESP32-P4 `CONFIG_PIE_V2_BOOST`) and requires per-tensor symmetric power-of-two shifts (`exponents: in=-6, c1=-5, dw2=-3, pw3=-3, out=-3, w1..wfc=-7`). Requantizing TFLite's per-channel affine weights (`3.36x` per-channel scale spread) into ESP-DL's per-tensor power-of-two scheme preserves `16/16` classification accuracy and `20/20` argmax parity across all boundary vectors while introducing up to `40` LSB dequantized logit difference on extreme saturated boundary vector 19 (vs `0` LSB error on all `80/80` logits against the independent Python symmetric power-of-two integer reference verified in `verify_all.py`). Note also that TFLM SRAM vs PSRAM arena latency is identical (`1,506 us`) because the `4.1 KB` working set stays resident in the `64 KB` L1 D-cache.*

### 5.2 Miniature INT8 Transformer Encoder Block (Separate Investigation)

- **Architecture:** `1 layer, seq_len = 16, d_model = 32, n_heads = 2 (d_head = 16), d_ff = 64` (full Q/K/V/O linear projections, scaled dot-product attention + fixed-point softmax LUT, residual + integer LayerNorm ×2, 2-layer INT8 FFN with ReLU).
- **Frozen SHA-256:** weights `ae8b873b54d68b97043f1c610dd7bce0574ea446f8ce2743c583fbc3f2f8fd0f` (`9,216 B` rodata), vectors `b23c557ea5d4d83a82b6bc8631a1ac1f6b08a97a7377b0605202e901968fe31f`.
- **Correctness (`10` vectors incl. equal-logit, dominant-logit, zero-variance LayerNorm, INT8 saturation):**
  - Scalar C vs ESP32-S3 PIE SIMD: **`0` max abs diff, `0` mismatches**.
  - Independent Python integer oracle (`transformer_oracle.json`): **`10/10` exact bit-for-bit SHA-256 match**.
- **Measured Whole-Block Latency (`n = 50`, `warmup_n = 5`, `8,204 B` SRAM, `0 B` PSRAM):**
  - Scalar reference: `p50 = 6,003.0 us`, `p95 = 6,004.6`, `p99 = 6,012.1`, `min/max = 6,000 / 6,018 us`, `stddev = 2.49 us`.
  - ESP32-S3 PIE SIMD: **`p50 = 1,450.0 us`**, `p95 = 1,455.6`, `p99 = 1,457.0`, `min/max = 1,445 / 1,458 us`, `stddev = 3.30 us` (**`4.14x` whole-block speedup**).
- **Measured Per-Stage Mean Breakdown (us):**

| Stage | Scalar Mean (us) | PIE SIMD Mean (us) | Stage Speedup | Share of SIMD Total |
|---|---|---|---|---|
| Q/K/V Projections | `1,876.9` | `268.9` | `6.98x` | 18.5% |
| Attention + Fixed-Point Softmax | `797.1` | `533.0` | `1.50x` | **36.7%** |
| Output Projection | `628.8` | `90.0` | `6.99x` | 6.2% |
| LayerNorm 1 | `125.0` | `125.6` | `1.00x` | 8.7% |
| FFN (2-layer + ReLU) | `2,448.6` | `308.5` | `7.94x` | 21.3% |
| LayerNorm 2 | `126.9` | `125.5` | `1.01x` | 8.6% |

- **Transformer Scaling Study (`classification: "estimated"` — NOT measured on hardware):**
  Based linearly/quadratically on measured `16×32` SIMD (`1.450 ms`):
  - `1L seq=32 d=64 h=4 dff=128`: est. `33.0 KB` weights, `~11.6 ms` (`fits_sram: true`, **Estimated**).
  - `2L seq=64 d=64 h=4 dff=128`: est. `66.0 KB` weights, `~52.2 ms` (`fits_sram: true`, **Estimated**).
  - `4L seq=128 d=128 h=4 dff=256`: est. `528.0 KB` weights, `~417.6 ms` (`fits_sram: false`, requires PSRAM, **Estimated**).

---

## 6. Phase 4 — Host Dashboard Verification

- **Automated Unit, Collector Fault Corpus, SQLite, and Security Tests (`pytest dashboard/tests -v`):** **`3/3 PASSED`** (`0.53 s`):
  - `test_crc_and_fault_corpus`: verifies CRC mismatch rejection, malformed UTF-8/JSON recovery, `>64 KB` line bounding, partial/reconnected boot separation, and incomplete run marking (`complete=0` until `run_complete`).
  - `test_uint32_seq_wrap_and_live_stale_offline`: verifies `0xFFFFFFFF → 0` wrap without spurious gap and `<5 s ONLINE` / `5–15 s STALE` / `>15 s OFFLINE` transitions.
  - `test_idempotent_reimport_and_loopback_security`: verifies duplicate import deduplication (no inflated `n`), `127.0.0.1` IPv4-only listener, forged `Host` (`403`), cross-site `Origin` (`403`), zero CORS headers, `415` on bad content-type, and `413` on `>16 MB` body.
- **Headless Chromium UI, Contrast, Socket & Responsive Layout Audit (`verify_dashboard_ui.py` → `evidence/ui/ui_verify_report.json`):**
  - Socket binding (`ss -ltn`): single IPv4 listener `127.0.0.1:<port>` ONLY (zero wildcard `0.0.0.0` or IPv6 listeners).
  - Palette tokens (`screenesp32.png` anchor) WCAG AAA contrast on `#101418`: `#D6DEE7` = **`13.62:1`**, `#69C7B0` = **`9.16:1`**, `#94A3B8` = **`7.21:1`** (all `>= 7.0:1`).
  - CDP viewport overflow check:
    - Desktop `1440px`: `innerWidth = 1440, clientWidth = 1440, scrollWidth = 1440` (`0px` overflow), screenshot `evidence/ui/dashboard_1440.png` visually inspected.
    - Mobile `375px`: `innerWidth = 375, clientWidth = 375, scrollWidth = 375` (`0px` overflow), screenshot `evidence/ui/dashboard_375.png` visually inspected.
  - DOM assertions: `LYSEDGE / S3` bezel title, `led-offline` (never `led-online`) on historical replay, `badge-unproven` & `badge-measured` pills rendered, CoreMark & TinyML tables populated.

---

## 7. Acceptance Criteria Traceability Matrix (`AC-01`..`AC-18`)

| AC | Requirement Summary | Verification Evidence | Outcome |
|---|---|---|---|
| **AC-01** | Immutable 16 MB backup + SHA-256 + dual readback + `verify-flash --flash-size keep` | `/home/lystiger/Backups/lysedge/*`, `verify_all.py:phase0_backup` | Measured / PASS |
| **AC-02** | Zero eFuse writes + sector preflight + MAC check + zero GPIO33–37/display probing | `evidence/efuse_diff_2026-11-24.txt` (`ZERO_EFUSE_DIFF`), `verify_all.py:static_safety` & `negative_controls`, NVS SHA-256 `01cc924a...` | Measured / PASS |
| **AC-03** | ESP-IDF `v5.5.3` Docker build for 16 MB QIO 80 MHz + 8 MB OPI PSRAM 80 MHz + 240 MHz + USB-Serial/JTAG | `scripts/build.sh`, `hw_info` across all 4 profiles | Measured / PASS |
| **AC-04** | Arch vs heap SRAM distinction + `>= 4 MB` contiguous & `>= 7 MB` unique PSRAM sweep (`0` err, `0` leak) | `results/raw/phase1_2_bench_all.jsonl` (`7.50 MB` tested, `0` errors, `0 B` leak), `verify_all.py:phase1_hw_psram` | Measured / PASS |
| **AC-05** | Authentic EEMBC CoreMark 1-core & 2-core (`>= 10.0 s`, valid CRCs, barrier common wall) | `579.77` / `933.49 it/s` (`11.20 s` / `13.91 s`), `verify_all.py:phase2_coremark` | Measured / PASS |
| **AC-06** | SRAM/PSRAM read, write (cached+sync), copy (payload+bus) BW (`n >= 30`) | 12 BW records in `phase1_2_bench_all.jsonl`, `verify_all.py:phase2_memory_bw` | Measured / PASS |
| **AC-07** | Allocator latency (`n >= 200`) & fragmentation ratio (SRAM & PSRAM, `0` leak) | 6 alloc + 2 frag records, `verify_all.py:phase2_alloc_frag` | Measured / PASS |
| **AC-08** | FP32 & INT8 GEMM scalar vs SIMD/DSP with numerical equivalence & tail test (`dim=37`) | 8 GEMM records (`0.0` FP32 err, `0` INT8 mismatches, `20.29x`), `verify_all.py:phase2_gemm` | Measured / PASS |
| **AC-09** | FreeRTOS `gptimer` ISR-to-task latency (`n = 1000`, same-core `CCOUNT`, idle & loaded) | `idle` `p50 6.56 / p99 10.16 / max 12.45 us`; `loaded` `p50 6.56 / p99 10.80 / max 13.84 us`, `verify_all.py:phase2_rtos` | Measured / PASS |
| **AC-10** | Non-disruptive Wi-Fi & BLE + fresh SoftAP beacon + redacted IDs + honest `UNPROVEN` OTA | `evidence/radio_*.json`, `phase1_2_bench_all.jsonl`, `verify_all.py:phase2_radio` | Measured (OTA: UNPROVEN by design) |
| **AC-11** | Sustained `>= 120 s` dual-core stress (`boot_id` invariant, `0` PSRAM err, `0` WDT) | `results/raw/phase2_sustained_120s.jsonl` (`120.013 s`, `570` passes, `0` err, `-0.013%` drift), `verify_all.py:phase2_sustained` | Measured / PASS |
| **AC-12** | Frozen INT8 CNN across `esp-nn`, `tflite_micro` (ref vs PIE), and `esp_dl_v3` (20 vectors, `n = 50`) | `results/raw/phase3_*.jsonl`, `verify_all.py:phase3_tinyml_cnn_oracle` | Measured / PASS |
| **AC-13** | Frozen Miniature INT8 Transformer (10 vectors, `0` diff vs Python oracle, stage breakdown, est. scaling) | `results/raw/phase1_2_bench_all.jsonl`, `verify_all.py:phase3_transformer_oracle` | Measured / PASS |
| **AC-14** | Valid CRC-32, `boot_id`, `run_id`, `seq`, toolchain/clock/cache metadata, `classification` | `verify_all.py:jsonl_framing_crc` (`303/303` frames valid, `0` CRC errors) | Measured / PASS |
| **AC-15** | Dashboard `127.0.0.1` IPv4-only, fault-tolerant collector, SQLite dedup, Host/Origin/size guards | `pytest dashboard/tests -v` (`3/3`), `evidence/ui/ui_verify_report.json` | Measured / PASS |
| **AC-16** | `screenesp32.png` fidelity, AAA contrast (`>= 7:1`), live/offline LED, `375px` & `1440px` `0px` overflow | `evidence/ui/dashboard_1440.png`, `evidence/ui/dashboard_375.png`, `ui_verify_report.json` | Measured / PASS |
| **AC-17** | Verified `BUILD.md`, `ROLLBACK.md`, executable `scripts/rollback.sh` with `--flash-*-keep` | `BUILD.md`, `ROLLBACK.md`, `scripts/rollback.sh`, `verify_all.py:static_safety` | Measured / PASS |
| **AC-18** | Complete deliverables + independent `codex` TEST `VERDICT.md` | Pending independent `codex` TEST review | Ready for TEST |
