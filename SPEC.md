# LysEdge — ESP32-S3 Hardware and AI Benchmark Specification

**Status:** Drafted from agreed Grill Round 1 (`brief.md` P1–P8, `decisions.md` ADR-001–ADR-008) — Approved by Lystiger (`2026-11-24`; ADR-007 & ADR-008 post-TEST amendments approved `2026-11-24`)  
**Target repository:** `~/Projects/products/LysEdge` (branch `feat/lysedge-v1` from `main`)  
**PRETEST/TEST records:** `~/Projects/agent-stack/LysStack/projects/lysedge/`  
**Holdouts (outside DEV tree):** `~/Work/holdouts/lysedge/`

---

## 1. Context and Goals

Unlock and scientifically benchmark an ESP32-S3 v0.2 board currently misconfigured with a 4 MB / PSRAM-disabled Arduino firmware, without damaging eFuses, calibration data, or unidentified carrier peripherals.

### Goals
1. **Safety first (Phase 0):** Immutable, dual-readback and on-chip MD5-verified 16 MB factory flash backup with preserved partition table, NVS, bootloader, and deterministic byte-for-byte rollback instructions.
2. **Correct hardware enablement (Phase 1):** Clean ESP-IDF `v5.5.3` firmware configured for 16 MB QIO 80 MHz flash, 8 MB Octal OPI PSRAM at 80 MHz, 240 MHz dual-core LX7, and native USB-Serial/JTAG JSONL telemetry, with full PSRAM integrity testing.
3. **Rigorous systems benchmarking (Phase 2):** Measure CoreMark (1-core and 2-core), SRAM vs PSRAM bandwidth, allocator latency & fragmentation, FP32 & INT8 GEMM (scalar vs ESP32-S3 PIE SIMD), FreeRTOS scheduling latency & jitter, Wi-Fi & BLE radio metrics, and sustained thermal/stability run — reporting `p50`, `p95`, `p99`, `min`, `max`, `stddev`, `n`, and units wherever applicable.
4. **Honest TinyML & miniature transformer evaluation (Phase 3):** Compare `esp-nn`, `esp-dl`, and `esp-tflite-micro` on a small INT8 neural network using deterministic test vectors verified against an independent Python integer oracle (reference vs PIE SIMD optimized); separately implement, measure, and verify a miniature INT8 transformer block with exact output correctness, latency, and SRAM/PSRAM footprint.
5. **Local telemetry dashboard (Phase 4):** Local-only (`127.0.0.1`) serial JSONL collector, SQLite history store, and dark monospace web UI faithfully anchored to `~/Downloads/screenesp32.png`.

## 2. Non-Goals

- No eFuse burning, Secure Boot, Flash Encryption, or `VDD_SPI` modifications.
- No GPIO33–37 configuration, toggling, or probing (hardware-reserved for Octal PSRAM).
- No blind display controller, touch IC, I2C, or SPI GPIO discovery/probing on the unidentified carrier board.
- No fabricated, extrapolated, or placeholder hardware measurements; any metric blocked by environment boundaries (e.g., OTA Wi-Fi throughput without disconnecting host uplink) must be labeled `UNPROVEN` with exact cause.
- No committed Wi-Fi SSIDs, passwords, or private keys.
- No remote/public network exposure of the host dashboard (`127.0.0.1` only).

---

## 3. Hardware & Safety Invariants

| Invariant | Enforcement |
|---|---|
| Target device identity verified | Pre-flight verifies `/dev/ttyACM0` MAC matches audited `10:20:ba:44:a0:ec` (USB serial `10:20:BA:44:A0:EC`) before any flash write |
| Backup verified before every flash | Pre-flight `sha256sum -c /home/lystiger/Backups/lysedge/esp32s3_1020ba44a0ec_16mb_2026-11-24.bin.sha256` |
| Sector-level protected flash guard | Pre-flight computes exact 4 KB sector write intervals for every binary (`[offset, align4k(offset + len))`) and aborts if ANY byte overlaps protected `nvs` `[0x9000, 0xe000)` or `otadata` `[0xe000, 0x10000)` |
| Zero eFuse writes | Static check bans `espefuse.*burn` / `esp_efuse_write` across repo; pre/post `espefuse summary` diff confirms zero changes |
| GPIO33–37 forbidden | Firmware defines `LYSEDGE_FORBIDDEN_GPIO_MASK` (`(1ULL<<33)\|(1ULL<<34)\|(1ULL<<35)\|(1ULL<<36)\|(1ULL<<37)`) + static scan verifies no GPIO/peripheral pin config touches 33–37 |
| NVS calibration preservation | Sector preflight guarantees `write-flash` never touches `[0x9000, 0xe000)` (`nvs_post_flash == nvs_post_runtime` byte-identical); `phy/cal_mac`, `phy/cal_version (711)`, and all 3 NVS namespaces match `nvs_orig_0x9000.bin` byte-for-byte; ESP-IDF `v5.5.3` one-time runtime refresh of `phy/cal_data` is accepted per ADR-008 with `nvs_orig_0x9000.bin` untouched in the Phase 0 backup vault |
| Rollback byte-exact | `esptool write-flash --flash-mode keep --flash-freq keep --flash-size keep 0x0 <backup.bin>` followed by `verify-flash --flash-mode keep --flash-freq keep --flash-size keep` |

---

## 4. Technical Design

### 4.1 Firmware Build & Partition Layout (`firmware/`)
- **Toolchain:** Docker `espressif/idf:v5.5.3` (`idf.py set-target esp32s3`, compiler flags and cache config logged verbatim in boot telemetry and `EVIDENCE.md`).
- **Base `sdkconfig.defaults`:**
  - `CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_240=y`
  - `CONFIG_ESPTOOLPY_FLASHMODE_QIO=y`, `CONFIG_ESPTOOLPY_FLASHFREQ_80M=y`, `CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y`
  - `CONFIG_SPIRAM=y`, `CONFIG_SPIRAM_MODE_OCT=y`, `CONFIG_SPIRAM_SPEED_80M=y`, `CONFIG_SPIRAM_BOOT_INIT=y`, `CONFIG_SPIRAM_USE_MALLOC=y`
  - `CONFIG_ESP32S3_DATA_CACHE_64KB=y`, `CONFIG_ESP32S3_DATA_CACHE_LINE_64B=y` (explicitly logged in `hw_info`)
  - `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`, `CONFIG_ESP_CONSOLE_SECONDARY_NONE=y`
  - `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y`, `CONFIG_FREERTOS_USE_TRACE_FACILITY=y` (for real Core 0 / Core 1 utilization percentages)
  - `CONFIG_COMPILER_OPTIMIZATION_PERF=y` (`-O2`, logged verbatim)
- **Partition table (`partitions.csv`, 16 MB):**
  - `nvs` (`0x009000`, `20K`), `otadata` (`0x00e000`, `8K`), `app0` (`0x010000`, `4M`), `app1` (`0x410000`, `4M`), `storage` (`0x810000`, `0x7e0000` / ~7.875M), `coredump` (`0xff0000`, `64K`).

### 4.2 Serial Telemetry Protocol (`lysedge.v1`)
Every structured telemetry frame emitted over USB-Serial/JTAG (`/dev/ttyACM0`, native USB-CDC) is a single UTF-8 line (`<= 65536` bytes) with a trailing IEEE CRC-32 checksum over the exact JSON payload bytes:
```text
@LYSEDGE {"schema":"lysedge.v1","boot_id":"...","run_id":"...","seq":1,"ts_ms":1234,"type":"hw_info","profile":"bench","classification":"measured","data":{...}}|a1b2c3d4
```
- **Required top-level fields:** `schema` (`"lysedge.v1"`), `boot_id` (unique 64-bit random hex per reset), `run_id` (identifies a benchmark invocation), `seq` (monotonic uint32 with wrap handling), `ts_ms` (`esp_timer_get_time()/1000`), `type`, `profile`, `classification` (`"measured" | "estimated" | "theoretical" | "unproven"`), `data`.
- **Framing & loss handling:** Collector enforces a 64 KB max line buffer, validates `|crc32_hex8` against `zlib.crc32(json_bytes)`, drops malformed/partial/non-UTF-8 lines without crashing, detects `seq` gaps or `boot_id` resets, and marks a run `complete: true` ONLY upon receiving a valid `run_complete` frame for that `boot_id` + `run_id`.
- **Required metadata frame (`hw_info`):** chip model/revision, core count, CPU MHz, flash size/mode/freq/JEDEC ID, PSRAM size/mode/speed, physical internal SRAM (`512 KB` architectural spec, labeled `theoretical`/`spec`) vs runtime allocatable internal heap (`heap_caps_get_total_size(MALLOC_CAP_INTERNAL)`, `measured`), data cache size/line size, IDF version, app version/git hash, compiler version, compiler optimization flags, partition table summary, memory placement summary.
- **Required periodic utilization frame (`telemetry`, ~1 Hz during idle & sustained runs):** `core0_pct`, `core1_pct`, `psram_used_bytes`, `psram_total_bytes`, `sram_used_bytes`, `sram_total_bytes`, `flash_used_bytes`, `flash_total_bytes`, `temp_c`, `wifi_state`, `last_inference_ms` (`null` when no inference has run — never fake `0`).
- **Required statistical summary object (`stats`):** `{ "n": int, "warmup_n": int, "unit": str, "method": "linear_r7_sample_stddev", "min": float, "p50": float, "p95": float, "p99": float, "max": float, "mean": float, "stddev": float, "samples": [float, ...] }` using linear interpolation (`R-7`, matching `numpy.percentile(..., method="linear")`), sample standard deviation (`ddof=1`), and retained raw per-iteration sample array `samples` for independent recomputation.
- **Interactive USB serial commands:** `info`, `psram_test`, `bench all`, `bench coremark`, `bench mem`, `bench alloc`, `bench gemm`, `bench rtos`, `bench radio`, `bench sustained [sec]`, `tinyml`, `transformer`, `telemetry on|off`.

### 4.3 Phase 1 — Hardware Discovery & Memory Integrity
- Read chip info (`esp_chip_info`), flash JEDEC ID & size (`esp_flash_get_size`), PSRAM init status & size (`esp_psram_get_size`), heap caps (`MALLOC_CAP_INTERNAL`, `MALLOC_CAP_SPIRAM`, `MALLOC_CAP_DMA`), internal temperature sensor (`temperature_sensor_get_celsius`).
- **PSRAM integrity test (strictly requires 80 MHz Octal PSRAM; a lower-clock fallback fails AC-03/AC-04):**
  - Allocate (a) a single contiguous `>= 4 MB` (`4,194,304` B) PSRAM buffer AND (b) additional non-overlapping PSRAM blocks totaling `>= 7 MB` (`>= 7,340,032` B) unique external PSRAM addresses, verifying `esp_ptr_external_ram(ptr) == true` for every block and logging `{addr, size_bytes}` for each region.
  - Run all 4 patterns across every region with explicit D-cache writeback + invalidation (`esp_cache_msync(..., ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE)`) between write and readback phases so external PSRAM transactions are guaranteed:
    1. Address-dependent pattern (`addr ^ 0xA5A55A5A`)
    2. Walking-1 / Walking-0 bit test across 32-bit words
    3. Checkerboard (`0x55555555` / `0xAAAAAAAA`)
    4. Deterministic PRNG (`xorshift32`)
  - Release all test buffers and verify `0` errors and `0` leaked PSRAM bytes (free PSRAM returns to pre-test baseline).

### 4.4 Phase 2 — Benchmark Suite
All timings use `esp_timer_get_time()` (1 us resolution) or Xtensa `CCOUNT` (`esp_cpu_get_cycle_count()` at 240 MHz = 4.167 ns resolution, pinned to a single core so cycle domains match) with explicit `warmup_n`, sample count `n`, and `linear_r7_sample_stddev` statistics:
1. **CoreMark (1-core and 2-core):** Authentic EEMBC CoreMark C source (standard `list`, `matrix`, `state` workloads with full CRC verification `seedcrc`, `crclist`, `crcmatrix`, `crcstate`, `crcfinal` per context — every context must pass validation CRCs and execute `>= 10.0 s` strictly inside the timed CoreMark loop, excluding setup/serial). Run pinned on Core 0 (`1-core`), then synchronized barrier start on Core 0 + Core 1 (`2-core`), computing aggregate throughput as `total_iterations / common_wall_seconds` alongside per-core rates and scaling factor.
2. **SRAM and PSRAM bandwidth:** Sequential read, write, and copy across `4 KB` (L1 hot-cache baseline), `64 KB` / `128 KB` (internal SRAM), and `256 KB` / `1 MB` / `4 MB` (external OPI PSRAM), `warmup_n >= 3`, `n >= 30` iterations each.
   - `read`: 32-bit word accumulation into a `volatile uint32_t` checksum sink (`esp_cache_msync` invalidation before timed PSRAM reads); `bytes = buf_size`.
   - `write`: 32-bit sequential store, explicitly reporting BOTH `write_cached` AND `write_sync` (including `esp_cache_msync(..., DIR_C2M)` inside the timed window so real external PSRAM writeback throughput is measured).
   - `copy`: explicit endpoint placement (`sram_to_sram`, `psram_to_psram`, `sram_to_psram`, `psram_to_sram`), verified via checksum outside timing, reporting both `payload_mb_s` (`buf_size / dt`) and `bus_traffic_mb_s` (`2 * buf_size / dt`).
   - Log buffer addresses, `esp_ptr_external_ram` flags, alignment, and D-cache config; report any allocation shortfall honestly rather than silently shrinking sizes.
3. **Memory allocation and fragmentation:** Deterministic `malloc`/`free` latency (`n >= 200`, `warmup_n >= 10`) for `64 B`, `4 KB`, `64 KB` blocks in SRAM vs PSRAM, plus checkerboard fragmentation test reporting `largest_free_block / total_free_bytes` before, under fragmentation, and after release (`0` byte net leak in PSRAM; `0` byte net leak in dedicated SRAM test pass).
4. **FP32 and INT8 GEMM + Optimized SIMD kernel comparison:**
   - Square GEMM (`N = 32, 64, 128` in internal SRAM and `N = 128` in PSRAM, `warmup_n = 3`, `n = 30`):
     - FP32 scalar reference (`C -O2`) vs `esp-dsp` (`dspm_mult_f32_aes3` / Xtensa FPU optimized), max abs diff `<= 1e-4`.
     - INT8 scalar reference (`C -O2`, INT32 accumulation) vs ESP32-S3 PIE SIMD (`ee.vmulas.s8.accx` / `esp-dsp` / `esp-nn` 128-bit vector MAC), exact **`0` bit mismatch** (`max_abs_err == 0`) on deterministic matrices (including boundary/saturation and non-multiple-of-16 tail check).
5. **FreeRTOS scheduling latency and jitter:**
   - Real hardware `gptimer` ISR firing at `500 Hz` pinned to Core 0, capturing `isr_ccount = esp_cpu_get_cycle_count()` inside the ISR and waking a high-priority Core 0 task via `xTaskNotifyFromISR`; task immediately reads `task_ccount = esp_cpu_get_cycle_count()`. `n = 1000` samples (after `20` warm-up samples), run both at idle and under Core 1 CPU saturation; report `min/p50/p95/p99/max/mean/stddev` in microseconds.
6. **Wi-Fi and BLE performance (strictly non-disruptive):**
   - **Host preservation rule:** Host `wlp2s0` association/route and `rfkill` Bluetooth state must remain unchanged before, during, and after testing (verified with timestamped `nmcli` + `ip route` + `rfkill list` evidence). Private third-party SSIDs/BSSIDs are redacted from committed logs.
   - **Wi-Fi measured on hardware:** STA active AP scan latency (`n >= 5` scans, AP count, max RSSI); SoftAP start (`LysEdge-S3-Bench`, BSSID `10:20:ba:44:a0:ed`, TX power logged) verified by a fresh host `nmcli dev wifi list --rescan yes` capture (labeled driver-triggered scan, NOT passive!) showing matching BSSID, channel, RSSI, and capture timestamp; on-chip lwIP TCP & UDP socket loopback (`n = 30`, explicitly tagged `scope: "lwip_loopback_non_ota"`). True host-to-ESP32 OTA Wi-Fi TCP/UDP throughput is explicitly emitted as `classification: "unproven"` with reason.
   - **BLE measured on hardware:** NimBLE controller/host init latency, advertising start/stop latency (`n = 10`), GATT characteristic registration, and local notification generation timing (`scope: "local_stack_non_ota"`). Host-to-ESP32 OTA BLE GATT throughput is explicitly emitted as `classification: "unproven"` while host `hci0` is soft-blocked.
7. **Sustained workload stability:**
   - Continuous `>= 120 seconds` dual-core stress combining compute (SIMD GEMM / CoreMark kernels) + continuous PSRAM scrubbing + 1 Hz telemetry (`boot_id` constant across the entire trace, proving zero silent resets; host wall-clock elapsed duration cross-checked). Report start/end/peak temperature, throughput drift (`%` first 20 s vs last 20 s), heap delta (`bytes`), PSRAM errors (`0`), and watchdog resets (`0`).

### 4.5 Phase 3 — TinyML & Miniature Transformer Evaluation
1. **Frozen Deterministic INT8 CNN (shared across `esp-nn`, `esp-tflite-micro`, and `esp-dl`):**
   - Architecture: `Input (1, 16, 16, 1) INT8` -> `Conv2D(3x3, 8 filters, stride 1, VALID, ReLU)` -> `MaxPool2D(2x2)` -> `DepthwiseConv2D(3x3, depth_mult=1, stride 1, VALID, ReLU)` -> `Conv2D(1x1, 16 filters, VALID, ReLU)` -> `AvgPool2D(5x5)` -> `FullyConnected(16 -> 4)` -> `4 INT8 logits`.
   - Frozen `20` deterministic test vectors (16 balanced pattern classes + 4 boundary/saturation/all-min/all-max vectors), SHA-256 hashed in `SPEC`/`EVIDENCE` and verified by an independent Python oracle in `~/Work/holdouts/lysedge/`.
   - **Per-runtime accuracy & timing contract (`warmup_n = 5`, `n = 50` timed inferences + full 20-vector accuracy sweep):**
     1. **`esp-nn` direct kernels (`esp_nn_*_ansi` vs `esp_nn_*_s3`):** Exact `0` max abs error between ANSI and S3 PIE SIMD kernels across every layer.
     2. **`esp-tflite-micro` (`tflm_ref` with `CONFIG_NN_ANSI_C=y` vs `tflm_espnn` with S3 PIE SIMD):** Exact `0` max abs error (`<= 1` LSB max tolerance if rounding differs, reported explicitly) against independent `tf.lite.Interpreter` oracle across all 20 vectors, 100% argmax parity, latency percentiles, SRAM/PSRAM tensor arena bytes, and binary flash size.
     3. **`esp-dl` (`espressif/esp-dl` v3):** Executes the equivalent quantized INT8 model (`QUANT_TYPE_SYMM_8BIT`, symmetric power-of-two exponents) on all 20 vectors; reports exact per-vector outputs, max abs error vs the frozen asymmetric TFLite oracle (declared cross-quantization tolerance per ADR-007: **`<= 4` LSB** max across all 80 logits with **`20/20` argmax parity** and `16/16` class accuracy, AND exact **`0` LSB** mismatch between `esp-dl` and its own independent Python symmetric power-of-two integer reference!), latency percentiles, SRAM/PSRAM peak bytes, and binary flash size.
2. **Miniature INT8 Transformer Encoder Block (separate investigation):**
   - Frozen architecture: `seq_len = 16`, `d_model = 32`, `n_heads = 2` (`d_head = 16`), `d_ff = 64` — full encoder block including INT8 Q/K/V/O linear projections, integer scaled dot-product attention with deterministic fixed-point softmax LUT, residual add + integer LayerNorm, and INT8 2-layer FFN with ReLU.
   - Tested on `10` deterministic input matrices (6 varied token patterns + equal-logit, dominant-logit, zero-variance LayerNorm, and INT8 saturation boundaries), verified against an independently implemented Python integer oracle (`max_abs_err == 0` exact parity for BOTH scalar C reference AND ESP32-S3 PIE SIMD implementation!).
   - Reports `warmup_n = 5`, `n = 50` whole-block latency percentiles (`min/p50/p95/p99/max/stddev`) AND explicit per-stage breakdown (QKV projections, attention+softmax, output projection, LayerNorm, FFN) so projection SIMD speedup is never misrepresented as whole-block speedup without proof; reports exact SRAM & PSRAM memory consumption; marks any extrapolation to larger `seq_len`/`d_model` explicitly as `classification: "estimated"` or `"theoretical"`.

### 4.6 Phase 4 — Host Dashboard (`dashboard/`)
- **Server & Security:** Local-only IPv4 `127.0.0.1` binding (`ss -ltnp` confirms zero wildcard `0.0.0.0` or IPv6 listeners), read-only HTTP API + idempotent local JSONL import (max 16 MB body, strict `Host` and `Origin` validation, zero CORS headers, no unauthenticated device-control endpoints). SQLite WAL mode with deterministic run identity (`run_id` / SHA-256 deduplication so re-importing the same log never duplicates rows or inflates `n`).
- **Live / Stale / Offline semantics:** Dedicated background serial collector thread (HTTP stays responsive if `/dev/ttyACM0` is missing, busy, or unplugged). Hero LED is `#4ADE80` (`ONLINE`) ONLY when live serial frames arrived within `< 5 s`; `#F59E0B` (`STALE`) at `5–15 s`; `#707A88` (`OFFLINE` / `ARCHIVE`) when disconnected or viewing historical imports. Missing metrics render `—` / `UNPROVEN` (never fake `0.0`).
- **UI design (`~/Downloads/screenesp32.png` anchor):**
  - Top hero bezel card mirroring `screenesp32.png` (`#101418` surface, `#27313A` 1px borders/tracks, `#69C7B0` bars & KPI accents, `#4ADE80` live LED, `#D6DEE7` primary text, `#94A3B8` labels — all primary/label/accent tokens `>= 7:1` WCAG AAA contrast on `#101418`, secondary tokens `>= 4.5:1`).
  - Benchmark results table with `min/p50/p95/p99/max/stddev`, `n`, scope, and explicit `MEASURED` / `ESTIMATED` / `THEORETICAL` / `UNPROVEN` pills.
  - TinyML & Miniature Transformer comparison view (reference vs SIMD speedup, oracle status, SRAM/PSRAM arena).
  - Historical run selector + side-by-side delta comparison from SQLite.
  - Verified via automated unit/API tests + headless Chromium screenshots & DOM/contrast assertions at `375px` and `1440px` (zero horizontal overflow, live/stale/offline + `UNPROVEN` states checked).

---

## 5. Acceptance Criteria

| ID | Criterion | Verification Proof |
|---|---|---|
| **AC-01** | Phase 0 full 16 MB flash backup exists read-only (`0444`), exact size `16,777,216` B, SHA-256 & MD5 verified, original partition table, bootloader, NVS, otadata, and app0 slices byte-matched against backup, and Phase 0 probe/metadata retained (`audit_metadata_2026-11-24.json` per ADR-007). | Checksum verify + byte-matched slice audit + Phase 0 metadata |
| **AC-02** | Zero eFuse modifications (`espefuse summary` post-project matches Phase 0 pre-project security/calibration/VDD eFuses), sector-level preflight protects `[0x9000, 0x10000)`, enforces partition bounds (`app0 <= 4 MiB`), validates MAC `10:20:ba:44:a0:ec` before EVERY flash/rollback write, retains post-flash and post-runtime NVS readback proof (`evidence/nvs_cal_preservation.json`: `nvs_post_flash == nvs_post_runtime`, `phy/cal_mac` & `phy/cal_version` byte-identical to `nvs_orig`, `phy/cal_data` one-time IDF v5.5.3 refresh disclosed per ADR-008), and zero GPIO33–37 or unverified display GPIO usage exists in source. | Post-flash `espefuse` diff + NVS binary readbacks + preflight synthetic tests + static source audit |
| **AC-03** | ESP-IDF `v5.5.3` firmware builds cleanly in Docker for `esp32s3` with `16MB QIO 80MHz` flash, `8MB OPI PSRAM 80MHz` (no lower-clock fallback), `240MHz` CPU, `USB-Serial/JTAG`, and boots cleanly on `/dev/ttyACM0`. | Build log + live `hw_info` JSON frame |
| **AC-04** | Runtime hardware discovery distinguishes architectural 512 KB SRAM from runtime allocatable internal heap, confirms 16 MB flash + 8 MB PSRAM initialized, and passes multi-pattern PSRAM integrity testing across a `>= 4 MB` contiguous buffer AND `>= 7 MB` total unique external PSRAM bytes with explicit cache sync (`0` errors, `0` leaked PSRAM bytes). | Live `hw_info` + `psram_test` JSON |
| **AC-05** | Authentic EEMBC CoreMark runs on physical ESP32-S3 for both 1-core and 2-core configurations (`>= 10.0 s` strictly inside the timed loop each) with valid per-context CRCs and barrier-synchronized dual-core aggregate throughput. | Raw benchmark JSON + host elapsed cross-check |
| **AC-06** | SRAM and PSRAM sequential read, write (cached + `write_sync`), and copy (both payload & bus-traffic MB/s, explicit endpoint placement) bandwidth measured across cache-exceeding sizes (`n >= 30`, `warmup_n >= 3`) with `linear_r7_sample_stddev` percentiles and checksum consumption. | Raw benchmark JSON + holdout stat recomputation |
| **AC-07** | Memory allocator latency (`n >= 200`) and fragmentation ratio measured for both SRAM and PSRAM with zero leak after release. | Raw benchmark JSON |
| **AC-08** | FP32 and INT8 GEMM benchmark compares scalar reference vs optimized ESP32-S3 SIMD/DSP kernels with verified numerical equivalence (`<= 1e-4` FP32, `0` mismatch INT8/INT32) and measured speedup. | Raw benchmark JSON + oracle check |
| **AC-09** | FreeRTOS hardware `gptimer` ISR-to-task scheduling latency & jitter measured on same-core `CCOUNT` (`n = 1000` samples, idle and Core 1 loaded) with `min/p50/p95/p99/max/stddev` in microseconds. | Raw benchmark JSON |
| **AC-10** | Wi-Fi & BLE benchmarks preserve host `wlp2s0` uplink & `rfkill` state, capture fresh SoftAP beacon evidence (matching BSSID `10:20:ba:44:a0:ed`, channel, RSSI, timestamp) with third-party SSIDs redacted, label lwIP loopback `lwip_loopback_non_ota`, measure NimBLE init/advertising/local notify, and mark unmeasured OTA links `unproven`. | Raw JSON + timestamped host `nmcli`/`ip route`/`rfkill` logs |
| **AC-11** | Sustained stability run executes `>= 120 s` continuously (`boot_id` invariant, host wall-clock confirmed) with 1 Hz telemetry, zero PSRAM errors, zero watchdog resets, and reported thermal + throughput drift. | Sustained JSONL trace |
| **AC-12** | Frozen INT8 CNN evaluated across `esp-nn` (ANSI vs PIE SIMD, `0` diff), `esp-tflite-micro` (`tflm_ref` vs `tflm_espnn`, verified against `tf.lite.Interpreter` oracle), and `esp-dl` (verified against oracle within declared tolerance) across all 20 deterministic vectors (`n = 50` timed runs) with latency percentiles, SRAM/PSRAM arena, and flash footprint. | Raw TinyML JSON + holdout oracle pass |
| **AC-13** | Frozen miniature INT8 Transformer encoder block (Q/K/V/O, attention+softmax, residual+LayerNorm, FFN) runs on physical ESP32-S3 (scalar vs PIE SIMD, `0` max abs diff vs independent Python integer oracle across all 10 vectors including edge cases), reporting whole-block + per-stage latency percentiles (`n = 50`), SRAM/PSRAM footprint, and explicitly tagged scaling estimates. | Raw Transformer JSON + holdout oracle pass |
| **AC-14** | Every raw `@LYSEDGE` JSONL frame carries valid CRC-32, `boot_id`, `run_id`, `seq`, IDF/app/compiler flags, clocks, cache config, memory placement, and `classification` (`measured`/`estimated`/`theoretical`/`unproven`). | Holdout JSONL/CRC/schema validator + fault corpus test |
| **AC-15** | Host dashboard listens on `127.0.0.1` IPv4 only, stays responsive when serial fails, deduplicates re-imports, marks incomplete runs, enforces `Host`/`Origin`/size limits with zero CORS headers, and serves live utilization, benchmark stats, TinyML comparisons, and historical run diffs from SQLite. | Automated API + SQLite + socket + collector fault tests |
| **AC-16** | Host dashboard visually implements `~/Downloads/screenesp32.png` bezel and color tokens (`>= 7:1` AAA primary/label/accent contrast), correctly shows live/stale/offline LED and `UNPROVEN` badges, and renders cleanly with zero horizontal overflow at `375px` and `1440px` in headless Chromium. | Chromium screenshots + DOM/contrast script |
| **AC-17** | Rollback documentation and executable `scripts/rollback.sh` reproduce exact restore commands using `--flash-mode keep --flash-freq keep --flash-size keep`; `BUILD.md` and `ROLLBACK.md` are complete and verified. | Docs + script dry-run/checksum verify |
| **AC-18** | Complete deliverables present: `SPEC.md`, `EVIDENCE.md`, `VERDICT.md` (written by independent `codex` provider), raw benchmark JSON, firmware source, host dashboard, build & rollback docs; no `FAIL` or unjustified `UNPROVEN` in `VERDICT.md`. | Independent `codex` TEST verdict |

---

## 6. Verification Plan & Rollback

### Automated Verification Commands (run in DEV & TEST)
```bash
# 1. Backup integrity pre-flight
(cd /home/lystiger/Backups/lysedge && sha256sum -c esp32s3_1020ba44a0ec_16mb_2026-11-24.bin.sha256)

# 2. Holdout static safety, JSON schema, statistics & TinyML/Transformer oracle verification
python3 ~/Work/holdouts/lysedge/verify_all.py --repo ~/Projects/products/LysEdge --backup-dir /home/lystiger/Backups/lysedge

# 3. Dashboard unit/API tests + headless Chromium 375px & 1440px layout/contrast audit
python3 -m pytest ~/Projects/products/LysEdge/dashboard/tests -v
python3 ~/Work/holdouts/lysedge/verify_dashboard_ui.py --repo ~/Projects/products/LysEdge --out ~/Projects/products/LysEdge/evidence/ui
```

### Rollback Procedure (Byte-Exact Restoration)
```bash
(cd /home/lystiger/Backups/lysedge && sha256sum -c esp32s3_1020ba44a0ec_16mb_2026-11-24.bin.sha256)
python3 scripts/flash_preflight.py --backup /home/lystiger/Backups/lysedge/esp32s3_1020ba44a0ec_16mb_2026-11-24.bin --port /dev/ttyACM0 --check-mac-only
uvx --from esptool==5.7.0 esptool --chip esp32s3 -p /dev/ttyACM0 --before default-reset --after no-reset \
  write-flash --flash-mode keep --flash-freq keep --flash-size keep \
  0x0 /home/lystiger/Backups/lysedge/esp32s3_1020ba44a0ec_16mb_2026-11-24.bin
uvx --from esptool==5.7.0 esptool --chip esp32s3 -p /dev/ttyACM0 --before no-reset --after hard-reset \
  verify-flash --flash-mode keep --flash-freq keep --flash-size keep \
  0x0 /home/lystiger/Backups/lysedge/esp32s3_1020ba44a0ec_16mb_2026-11-24.bin
```
