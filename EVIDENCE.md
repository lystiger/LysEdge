# LysEdge — Hardware & AI Benchmark Evidence Report

**Hardware under test:** Physical Espressif ESP32-S3 (QFN56) revision `v0.2` (`/dev/ttyACM0`, `/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_10:20:BA:44:A0:EC-if00`, USB `303a:1001`, MAC `10:20:ba:44:a0:ec`)  
**Firmware code commit (stamped into every binary `PROJECT_VER`):** `9f3c67ad9cdc6d4d0941a623974701d766b3413b` (`9f3c67ad9cdc`)  
**Toolchain & dependencies:** Docker `espressif/idf:v5.5.3`, `xtensa-esp32s3-elf-gcc 14.2.0`, `-O2 (PERF)`, pinned host `esptool==5.7.0`, committed `dependencies.lock` (`espressif/esp-dsp==1.8.2`, `espressif/esp-tflite-micro==1.4.3`, `espressif/esp-nn==1.5.0`, `espressif/esp-dl==3.3.15`)  
**Specification & ADRs:** `SPEC.md` (`ADR-001`–`ADR-008`, including post-TEST amendments `ADR-007` and `ADR-008` approved `2026-11-24`)  
**Date:** `2026-11-24`  

All measured values below are reproduced directly from CRC-32-verified raw `@LYSEDGE` JSONL files (`316` total frames, `0` CRC errors, `0` parse errors, `0` sequence gaps, `0` watchdog warnings) with raw per-iteration sample arrays retained for every statistical summary object. Unmeasured environmental boundaries are explicitly tagged `UNPROVEN`; extrapolations are explicitly tagged `ESTIMATED`.

---

## 1. Phase 0 — Immutable Factory Backup & Safety Proofs

### 1.1 Factory Backup Vault (`/home/lystiger/Backups/lysedge/`, mode `0444`)

| Artifact | Size (bytes) | SHA-256 | Notes |
|---|---:|---|---|
| `esp32s3_1020ba44a0ec_16mb_2026-11-24.bin` | `16,777,216` | `971f83537c45d7fdd34eb9b05d388171f4647ff19a1075595246a933bfc05bd1` | Full 16 MB factory flash (`MD5 a0186cd57406190276a06bb34898d8d3`), read-only `0444` |
| `bootloader_orig_0x0000.bin` | `20,480` | Byte-matched against full backup `[0x0, 0x5000)` | Original 4 MB DIO Arduino bootloader |
| `partitions_orig_0x8000.bin` | `4,096` | Byte-matched against full backup `[0x8000, 0x9000)` | Original 4 MB partition table |
| `nvs_orig_0x9000.bin` | `20,480` | `01cc924a2d325cb40ddc6b76ef746d6153577bc40fd2fc8861ecc76f333cec0d` | Original NVS (`misc`, `nvs.net80211`, `phy`), preserved untouched in vault |
| `otadata_orig_0xe000.bin` | `8,192` | Byte-matched against full backup `[0xe000, 0x10000)` | Original OTA data |
| `app0_orig_0x10000.bin` | `1,310,720` | Byte-matched against full backup `[0x10000, 0x150000)` | Original Arduino app |
| `audit_metadata_2026-11-24.json` | — | Retained in vault | Phase 0 audit record (accepted per ADR-007 without destructive live rollback recapture) |
| `efuse_and_probe_2026-11-24.txt` | — | Retained in vault | Pre-project `espefuse summary` (`188` lines / `187` rows) |

### 1.2 Post-Project eFuse, NVS Calibration (ADR-008), and Flash Safety Proofs

- **Zero eFuse writes (`evidence/efuse_post_2026-11-24.txt`, `evidence/efuse_diff_2026-11-24.txt`):** Full-table comparison against `efuse_and_probe_2026-11-24.txt` matches identically (`ZERO_EFUSE_DIFF`).
- **Sector-level flash protection & rollback safety (`scripts/flash_preflight.py`, `scripts/flash.sh`, `scripts/rollback.sh`, `ROLLBACK.md`):**
  - Every flash and rollback script pins `esptool==5.7.0` and verifies target MAC `10:20:ba:44:a0:ec` and Phase 0 backup SHA-256 before writing.
  - `validate_manifest()` rejects `[0x9000, 0xe000)` NVS overlap, `[0xe000, 0x10000)` otadata overlap, pairwise overlap, flash overflow, and partition-ceiling violations (`app0 > 4 MiB` at `0x10000` rejected).
  - `ROLLBACK.md` documents ONLY full 16 MB byte-exact restore with `--flash-mode keep --flash-freq keep --flash-size keep`.
- **NVS calibration binary readbacks (`evidence/nvs_post_flash_0x9000.bin`, `evidence/nvs_post_runtime_0x9000.bin`, `evidence/nvs_cal_preservation.json`, ADR-008):**
  - `nvs_post_flash_0x9000.bin` and `nvs_post_runtime_0x9000.bin` are **100% byte-identical** (`SHA-256 738c2abb7031d823b5fc4137d735def9310833d64d68019ebde3cdfd5c6b838a`), proving that flashing and steady-state runtime execution did not touch `[0x9000, 0xe000)`.
  - Compared to pre-project `nvs_orig_0x9000.bin`, all 3 namespaces (`misc`, `nvs.net80211`, `phy`), `phy/cal_mac` (`6 B`, SHA-256 `405ba8ae...`), and `phy/cal_version` (`u32 = 711`, SHA-256 `fe8a5229...`) match byte-for-byte.
  - The active `1,904 B` `phy/cal_data` blob differs from `nvs_orig_0x9000.bin` (`7809d434...` -> `ccb7d05b...`) following ESP-IDF `v5.5.3`'s initial runtime RF calibration refresh during Round 1 Wi-Fi bringup; this acceptance boundary is explicitly approved under **ADR-008** without modifying NVS further, while untouched `nvs_orig_0x9000.bin` remains preserved in the immutable Phase 0 backup vault for full byte-exact restoration.
- **GPIO33–37 & display safety:** Static scans verify zero application GPIO33–37 configuration and zero blind display/I2C/SPI probing.

---

## 2. Reproducible Firmware Builds & Raw Artifact Manifest

### 2.1 Built Firmware Binaries (`evidence/builds/binary_hashes.json`, commit `9f3c67ad9cdc6d4d0941a623974701d766b3413b`)

| Profile | Binary Path | Size (bytes) | `PROJECT_VER` | SHA-256 | Clean Build Log |
|---|---|---:|---|---|---|
| `bench` | `firmware/bench/build/lysedge_bench.bin` | `988,800` | `9f3c67ad9cdc` | `e2fbd2bd9d72c966a3e01d71f172671cbf4b1e27f7d612b06fb666d120988d18` | `evidence/builds/bench_build.log` |
| `tinyml_tflm_espnn` | `firmware/tinyml_tflm/build_espnn/lysedge_tinyml_tflm.bin` | `363,120` | `9f3c67ad9cdc` | `cd9530a3fa5fa003e680ae16c31928363d372ba9de5ef95a9d655a3e123cefd4` | `evidence/builds/tinyml_tflm_espnn_build.log` |
| `tinyml_tflm_ref` | `firmware/tinyml_tflm/build_ref/lysedge_tinyml_tflm.bin` | `321,728` | `9f3c67ad9cdc` | `b540d4d3eb1b3d525ccb2f60908b99cf01f4cf72f7db8f96c0b546e556068502` | `evidence/builds/tinyml_tflm_ref_build.log` |
| `tinyml_espdl` | `firmware/tinyml_espdl/build/lysedge_tinyml_espdl.bin` | `685,136` | `9f3c67ad9cdc` | `9a3069e2478268a4a54ebbe7a4e74713b1efdfc6147777fd1d5a6c4de2439ba1` | `evidence/builds/tinyml_espdl_build.log` |

### 2.2 Raw Telemetry & Host Receipt Timing Manifest (`results/raw/`)

| Raw JSONL File | Bytes | Valid Frames | CRC / Parse Errors | Seq Gaps | Host Elapsed (s) | SHA-256 |
|---|---:|---:|---:|---:|---:|---|
| `phase1_2_bench_all.jsonl` | `85,408` | `48` | `0` | `0` | `83.6105` | `93d04751e61bcc54efa82580e862820ebb940e6b713bc6bab40a13017c1b755f` |
| `phase2_sustained_120s.jsonl` | `103,972` | `246` | `0` | `0` | `121.2478` | `d57653513967994c7522f2c7556dc5a4a9e7a50c8d101e0d39990862f9045788` |
| `phase3_tflm_espnn.jsonl` | `12,724` | `10` | `0` | `0` | `2.3353` | `3a98e24fd21b9501dafb548bb5f50125e5d42560ba68faf8470ad880335eb44a` |
| `phase3_tflm_ref.jsonl` | `7,116` | `6` | `0` | `0` | `2.1637` | `1458b9084cd357782f40027efaf9107e1d0c97cd2b59b2166274b75a1f9a892b` |
| `phase3_espdl.jsonl` | `8,686` | `6` | `0` | `0` | `2.1157` | `fd6a41696b771c64b76f141257756ad31161134b6a3817e9619ddb736a8af3ab` |
| **Total** | `217,906` | **`316`** | **`0`** | **`0`** | — | Each paired with `*.host_timing.json` |

---

## 3. Phase 1 — Hardware Discovery & PSRAM Integrity (`MEASURED`)

- **Chip & clocks (`hw_info`):** ESP32-S3 rev `v0.2`, `2` cores @ `240 MHz`, `64 KB` D-cache (`64 B` line), MAC `10:20:ba:44:a0:ec`.
- **Flash:** `16,777,216` bytes (`16 MB`), JEDEC `0xef4018` (Winbond), `QIO` @ `80 MHz`.
- **PSRAM:** Initialized `true`, `8,388,608` bytes (`8 MB`), `OCTAL_OPI` @ `80 MHz` (no lower-clock fallback), free `8,377,876` B (`bench`) / `8,386,072` B (`tinyml_*`).
- **SRAM distinction:** Architectural total `524,288` B (`theoretical`/`architectural_spec`) vs runtime allocatable internal heap (`measured`): `342,291` B total / `273,363` B free / `217,088` B largest contiguous block (`bench`).
- **PSRAM integrity test (`psram_test`):**
  - Passed: `true`, `80 MHz` Octal OPI, contiguous `4,194,304` B (`4.0 MiB`) primary buffer + `7 × 512 KiB` non-overlapping external blocks = **`7,864,320` unique external bytes (`7.50 MiB`)**, all verified `esp_ptr_external_ram == true`.
  - All 4 patterns (`address_xor`, `walking_bit`, `checkerboard`, `xorshift32 PRNG`) with explicit `esp_cache_msync(..., DIR_C2M | INVALIDATE)`: **`0` errors**, **`0` leaked bytes**, duration `1,165 ms`.

---

## 4. Phase 2 — Systems Benchmark Results (`MEASURED` unless tagged `UNPROVEN`)

Every statistical summary below retains its full raw `"samples"` array in `results/raw/phase1_2_bench_all.jsonl` and passed independent `linear_r7_sample_stddev` recomputation in `verify_all.py`.

### 4.1 Authentic EEMBC CoreMark (`seeds=[0, 0, 102]`, `2000 B` internal SRAM, zero WDT errors)

| Mode | Iterations / Core | Total Iters | Wall (s) | Per-Context Wall (s) | Score (it/s) | CRCs (`seed/list/mat/state/final`) | Valid |
|---|---:|---:|---:|---|---:|---|---|
| 1-core | `6,500` | `6,500` | `11.2095` | C0: `11.2095` | **`579.865`** | `0xe9f5 / 0xe714 / 0x1fd7 / 0x8e3a / 0xd340` | `PASS` |
| 2-core | `6,500` | `13,000` | `13.9263` | C0: `13.9263`, C1: `13.9256` | **`933.483`** | `0xe9f5 / 0xe714 / 0x1fd7 / 0x8e3a / 0xd340` (both) | `PASS` |

- Observed dual-core scaling factor: **`1.610x`** (`933.483 / 579.865`). (No unprofiled microarchitectural cause is asserted.)
- `crcfinal = 0xd340` for `iterations = 6500` was independently cross-verified by compiling and executing the identical upstream `firmware/components/coremark/src/*.c` sources on host x86_64 GCC `13.3.0`.

### 4.2 SRAM & PSRAM Sequential Bandwidth (`decimal MB/s`, `divisor = 1,000,000`, `warmup_n = 3`, `n = 30`)

| Case | Size | Ext RAM | Metric | Min | p50 | p95 | p99 | Max | Stddev |
|---|---:|---|---|---:|---:|---:|---:|---:|---:|
| `psram_4k_cache_baseline` | `4 KB` | `true` | Read / Write-sync | `372.36` / `68.27` | `409.60` / `75.85` | `409.60` / `77.28` | `409.60` / `77.28` | `409.60` / `77.28` | `6.80` / `1.97` |
| `sram_64k` | `64 KB` | `false` | Read / Write | `407.06` / `712.35` | `422.81` / `762.05` | `424.32` / `762.05` | `425.56` / `762.05` | `425.56` / `762.05` | `5.54` / `9.46` |
| `sram_128k` | `128 KB` | `false` | Read / Write | `417.43` / `736.36` | **`425.56`** / **`762.05`** | `425.56` / `766.50` | `425.56` / `766.50` | `425.56` / `766.50` | `3.76` / `8.89` |
| `psram_256k` | `256 KB` | `true` | Read / Write-sync | `86.15` / `47.84` | `86.29` / `47.87` | `86.30` / `47.91` | `86.32` / `47.91` | `86.32` / `47.91` | `0.03` / `0.03` |
| `psram_1m` | `1 MB` | `true` | Read / Write-sync | `86.18` / `48.32` | `86.30` / `48.35` | `86.30` / `48.36` | `86.30` / `48.36` | `86.30` / `48.36` | `0.03` / `0.01` |
| `psram_4m` | `4 MB` | `true` | Read / Write-sync | `86.27` / `48.46` | **`86.30`** / **`48.47`** | `86.31` / `48.47` | `86.31` / `48.47` | `86.31` / `48.47` | `0.01` / `0.00` |
| `sram_to_sram_64k` | `64 KB` | S->S | Copy payload (bus) | `370.26` | `381.02` (`762.05`) | `383.25` | `383.25` | `383.25` | `4.73` |
| `psram_to_psram_256k` | `256 KB` | P->P | Copy payload (bus) | `25.75` | `31.31` (`62.62`) | `31.32` | `31.32` | `31.32` | `1.01` |
| `psram_to_psram_1m` | `1 MB` | P->P | Copy payload (bus) | `31.40` | `31.42` (`62.84`) | `31.42` | `31.42` | `31.42` | `0.00` |
| `psram_to_psram_2m` | `2 MB` | P->P | Copy payload (bus) | `31.43` | **`31.44`** (`62.87`) | `31.44` | `31.44` | `31.44` | `0.00` |
| `sram_to_psram_64k` | `64 KB` | S->P | Copy payload (bus) | `45.48` | `45.67` (`91.34`) | `45.72` | `45.73` | `45.73` | `0.09` |
| `psram_to_sram_64k` | `64 KB` | P->S | Copy payload (bus) | `85.89` | `86.01` (`172.01`) | `86.69` | `86.69` | `86.69` | `0.29` |

### 4.3 Memory Allocator Latency (`n = 200`, `warmup_n = 10`) & Checkerboard Fragmentation

| Region | Block | `malloc` p50 / p95 / p99 / max (us) | `free` p50 / p95 / max (us) | Failures | Leak (B) |
|---|---:|---|---|---:|---:|
| SRAM | `64 B` | `4.00 / 5.00 / 5.00 / 11.0` | `3.00 / 4.00 / 4.0` | `0` | `0` |
| PSRAM | `64 B` | `4.00 / 4.00 / 4.06 / 10.0` | `3.00 / 4.00 / 4.0` | `0` | `0` |
| SRAM | `4096 B` | `4.00 / 5.00 / 5.00 / 11.0` | `3.00 / 4.00 / 4.0` | `0` | `0` |
| PSRAM | `4096 B` | `4.00 / 4.00 / 4.00 / 4.0` | `3.00 / 4.00 / 10.0` | `0` | `0` |
| SRAM | `65536 B` | `6.00 / 6.00 / 6.05 / 12.0` | `3.00 / 4.00 / 4.0` | `0` | `0` |
| PSRAM | `65536 B` | `4.00 / 4.00 / 4.00 / 4.0` | `3.00 / 4.00 / 4.0` | `0` | `0` |

- Checkerboard fragmentation: SRAM (`1024 B × 120`) fragmented `largest/free = 0.5139` (`108,544 / 211,199 B`), `0 B` leak; PSRAM (`16384 B × 384`) fragmented `largest/free = 0.4009` (`2,097,152 / 5,231,380 B`), `0 B` leak.

### 4.4 FP32 & INT8 GEMM (`warmup_n = 3`, `n = 30`, deterministic LCG seed & output CRC-32 recorded on every row)

| Type | Dim | Placement | Ref p50 (us) | Opt p50 / p95 / p99 / max (us) | Stddev | Opt MOPS | Speedup | Max Err | Output CRC-32 (`ref == opt`) |
|---|---:|---|---:|---|---:|---:|---:|---:|---|
| FP32 | `32×32` | `sram` | `1,173.0` | `195.0 / 195.0 / 195.0 / 195.0` | `0.00` | `336.08` | **`6.01x`** | `0.0` | `0x7923992c` |
| FP32 | `64×64` | `sram` | `9,084.0` | `1,497.0 / 1,497.0 / 1,497.0 / 1,497.0` | `0.00` | `350.23` | **`6.07x`** | `0.0` | `0x1d620233` |
| FP32 | `128×128` | `sram` | `71,481.0` | `11,757.0 / 11,757.0 / 11,757.0 / 11,757.0` | `0.00` | **`356.75`** | **`6.08x`** | `0.0` | `0xa7189c1c` |
| FP32 | `128×128` | `psram` | `126,027.0` | `29,967.0 / 29,968.7 / 29,979.9 / 29,984.0` | `3.13` | `139.96` | **`4.21x`** | `0.0` | `0xa7189c1c` |
| INT8 | `32×32` | `sram` | `1,158.0` | `110.0 / 110.0 / 110.0 / 110.0` | `0.00` | `595.78` | **`10.53x`** | `0` | `0x9c3ef24c` |
| INT8 | `37×37` | `sram_tail_test` | `1,773.0` | `380.0 / 380.0 / 380.0 / 380.0` | `0.00` | `266.60` | **`4.67x`** | `0` | `0x51615cd7` |
| INT8 | `64×64` | `sram` | `9,019.0` | `569.0 / 569.0 / 569.0 / 569.0` | `0.00` | `921.42` | **`15.85x`** | `0` | `0x53035361` |
| INT8 | `128×128` | `sram` | `71,214.0` | `3,373.0 / 3,373.0 / 3,373.0 / 3,373.0` | `0.00` | **`1,243.49`** | **`21.11x`** | `0` | `0x1fcfd193` |
| INT8 | `128×128` | `psram` | `71,454.0` | `3,926.5 / 4,058.0 / 4,058.0 / 4,058.0` | `66.01` | `1,068.20` | **`18.20x`** | `0` | `0x1fcfd193` |

### 4.5 FreeRTOS `gptimer` ISR-to-Task Scheduling Latency (`500.0 Hz`, `2000 us` + `373 us` start phase, `n = 1000`, `warmup_n = 20`)

| Mode | Load Cores | Core 0 Busy | Core 1 Busy | Same-Core Matches | Min (us) | p50 (us) | p95 (us) | p99 (us) | Max (us) | Stddev (us) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| `idle` | `[]` | `0.66%` | `0.00%` | `1020/1020` | `6.579` | **`6.579`** | `6.579` | `6.579` | `6.579` | `0.000` |
| `core1_loaded` | `[1]` | `0.67%` | **`100.00%`** | `1020/1020` | `6.588` | **`6.588`** | `6.588` | `6.588` | `6.592` | `0.000` |

### 4.6 Wi-Fi & BLE Performance (Non-Disruptive per ADR-005)

- **Continuous 1 Hz host uplink preservation (`evidence/radio_host_continuous.json`, `radio_host_pre.json`, `radio_host_post.json`):** `85` samples at `1.0 Hz` (`max_gap_s = 1.020 s`) spanning the full retained benchmark window (`14:46:02Z`–`14:47:26Z`) confirmed `0` route, `wlp2s0` association, or `rfkill` Bluetooth (`Soft blocked: yes`) disruptions. Private host SSID is stored only as a truncated SHA-256 hash.
- **Contemporaneous Wi-Fi SoftAP beacon (`MEASURED`, `ota_beacon_tx`, `evidence/radio_softap_beacon.json`):** `LysEdge-S3-Bench`, BSSID `10:20:ba:44:a0:ed`, channel `6` (`2437 MHz`), `20.00 dBm` max TX, start latency `91.394 ms`. Independently observed **during** this exact benchmark run at **`2026-11-24T14:47:22.798Z`** via `nmcli dev wifi list --rescan yes` + `iw dev wlp2s0 scan dump`: BSSID `10:20:ba:44:a0:ed`, channel `6`, `2437 MHz`, **`-41.0 dBm`** RSSI (`beacon_observed: true`).
- **Wi-Fi STA active scan (`MEASURED`, `n = 5`, third-party SSIDs/BSSIDs redacted):** `p50 = 2900.01 ms` (`min 2900.01`, `max 2900.18`, `sd 0.08 ms`), mean `5.60` APs across `4` channels, strongest `-32 dBm`.
- **On-chip lwIP Loopback (`MEASURED`, `scope: lwip_loopback_non_ota`, `n = 30`, `warmup_n = 3`):**
  - **TCP (`16,384 B` bursts):** throughput `p50 = 34.14 Mbps` (`p95 35.24`, `p99 35.63`, `min 27.46`, `max 35.77`, `sd 1.45 Mbps`), RTT `p50 = 3839.50 us` (`sd 191.89 us`).
  - **UDP (`1,472 B` datagrams):** throughput `p50 = 22.45 Mbps` (`p95 23.32`, `p99 24.07`, `min 21.61`, `max 24.38`, `sd 0.62 Mbps`), RTT `p50 = 524.50 us` (`sd 14.19 us`).
- **BLE NimBLE (`MEASURED`, `scope: local_stack_non_ota`):** init+sync `5.805 ms`, GATT value handle `16`, advertising start `p50 = 363.00 us` (`n = 10`), stop `p50 = 274.00 us` (`n = 10`), 244 B mbuf prep `p50 = 9.00 us` (`n = 100`), `ble_gatts_chr_updated()` `p50 = 13.00 us` (`n = 100`), `ble_gatts_notify_custom(BLE_HS_CONN_HANDLE_NONE, ...)` `p50 = 21.00 us` (`n = 100`, `rc = 7 = BLE_HS_ENOTCONN`, expected with zero connected peers).
- **OTA Peer Throughput (`UNPROVEN` per ADR-005):** `wifi_ota_throughput` (`host_wlp2s0_sole_uplink_preserved_non_disruptive`) and `ble_ota_gatt_throughput` (`host_hci0_rfkill_soft_blocked_not_modified`) remain explicitly `UNPROVEN`. Optional peer harnesses are provided at `scripts/wifi_ota_iperf_harness.py` and `scripts/ble_ota_gatt_client.py`.

### 4.7 Sustained 120-Second Dual-Core Stability (`MEASURED`, `phase2_sustained_120s.jsonl` + `.host_timing.json`)

- **Duration & identity:** Device elapsed `120.043 s`, host wall-clock receipt span `121.25 s` (`14:13:55.88Z`–`14:15:57.13Z`), constant `boot_id = 1cd69e29a6772b51`, `246/246` valid frames, **`0` CRC errors**, **`0` sequence gaps** (all `120` 1 Hz `sustained_sample` and all `121` telemetry frames delivered intact).
- **Thermal & throughput:** Die temperature `45.9 °C` -> `52.9 °C` (peak `52.9 °C`); Core 1 INT8 PIE GEMM throughput first-20s mean `838.85 MOPS` vs last-20s mean `838.86 MOPS` (`+0.001%` drift).
- **Memory integrity:** `553` full 4 MiB cache-synced PSRAM scrub passes (`2,212 MiB` verified), **`0` PSRAM errors**, **`0` watchdog resets**, `0 B` SRAM delta, `0 B` PSRAM delta.

---

## 5. Phase 3 — TinyML & Miniature Transformer Evaluation

### 5.1 Frozen INT8 CNN (`lysedge_cnn_v1`, `6,360 B` `.tflite`, SHA-256 `ff311cd9e63366b82e63328a32ec479a2c901c914f4e4edd407c0b403430b413`, 20 deterministic vectors)

#### End-to-End Runtime Comparison (`warmup_n = 5`, `n = 50`, `MEASURED`)

| Framework / Variant | Placement | p50 (ms) | p95 (ms) | p99 (ms) | Min / Max (ms) | Stddev (ms) | Memory (Used / Reserved) | Flash Binary | Oracle Parity (20 vecs) |
|---|---|---:|---:|---:|---|---:|---|---|---|
| `esp-tflite-micro` (`ansi_c_reference`) | SRAM | `3.657` | `3.657` | `3.657` | `3.650 / 3.657` | `0.003` | `3,772 B` used / `49,152 B` res | `321,728 B` | **`0 LSB` exact**, `20/20` argmax, `16/16` cls |
| `esp-tflite-micro` (`ansi_c_reference`) | PSRAM | `3.656` | `3.657` | `3.657` | `3.650 / 3.657` | `0.003` | `3,772 B` used / `49,152 B` res | `321,728 B` | **`0 LSB` exact**, `20/20` argmax, `16/16` cls |
| `esp-tflite-micro` + `esp-nn` (`s3_pie_simd`) | SRAM | **`1.552`** | `1.560` | `1.561` | `1.540 / 1.561` | `0.007` | `4,108 B` used / `49,152 B` res | `363,120 B` | **`0 LSB` exact**, `20/20` argmax, `16/16` cls (`2.36x` vs ref) |
| `esp-tflite-micro` + `esp-nn` (`s3_pie_simd`) | PSRAM | **`1.547`** | `1.553` | `1.554` | `1.539 / 1.554` | `0.004` | `4,108 B` used / `49,152 B` res | `363,120 B` | **`0 LSB` exact**, `20/20` argmax, `16/16` cls (`2.36x` vs ref) |
| `esp-dl` v3 (`symm_pow2_pie_s3`) | SRAM | `1.767` | `1.769` | `1.770` | `1.760 / 1.770` | `0.003` | `5,356 B` SRAM + `1,020 B` PSRAM | `685,136 B` | **`0 LSB`** vs pow2 ref; **`3 LSB` (`<=4` ADR-007)** vs TFLM; `20/20` argmax, `16/16` cls |
| `esp-dl` v3 (`symm_pow2_pie_s3`) | PSRAM | `1.736` | `1.741` | `1.742` | `1.727 / 1.742` | `0.004` | `1,844 B` SRAM + `4,920 B` PSRAM | `685,136 B` | **`0 LSB`** vs pow2 ref; **`3 LSB` (`<=4` ADR-007)** vs TFLM; `20/20` argmax, `16/16` cls |

#### Direct `esp-nn` Kernel Comparison (ANSI-C vs ESP32-S3 PIE SIMD, ALL 20 vectors verified `0 LSB`, `n = 50`, `MEASURED`)

| Layer | Dims | Vectors Checked | Max Diff | ANSI p50 (us) | S3 PIE p50 (us) | Speedup | SRAM + Scratch |
|---|---|---:|---:|---:|---:|---:|---:|
| `esp_nn_direct_conv2d_3x3` | `16×16×1 -> 14×14×8` | `20` | `0` | `2,787.0` | `982.0` | **`2.84x`** | `2,048 B` (`480 B` scr) |
| `esp_nn_direct_dwconv2d_3x3` | `7×7×8 -> 5×5×8` | `20` | `0` | `237.0` | `143.5` | **`1.65x`** | `1,160 B` (`960 B` scr) |
| `esp_nn_direct_pwconv1x1` | `5×5×8 -> 5×5×16` | `20` | `0` | `400.0` | `62.0` | **`6.45x`** | `784 B` (`384 B` scr) |
| `esp_nn_direct_fc` | `16 -> 4` | `20` | `0` | `5.0` | `3.0` | **`1.67x`** | `32 B` (`0 B` scr) |

### 5.2 Miniature INT8 Transformer Encoder Block (`seq = 16, d_model = 32, n_heads = 2, d_ff = 64`, `MEASURED`)

- **Correctness:** `10/10` deterministic vectors match independent Python integer oracle SHA-256 bit-for-bit (`0` mismatches between scalar C and ESP32-S3 PIE SIMD). Fixture `8` (`edge_zero_variance_ln`) genuinely exercises `var_sum == 0` on **`16/16` rows at LN1 AND `16/16` rows at LN2**.
- **Memory:** `7,168 B` workspace struct (`8,204 B` internal SRAM allocated, `0 B` PSRAM) + `9,216 B` flash rodata weights.
- **Whole-block latency (`warmup_n = 5`, `n = 50`):**
  - Scalar C (`-O2`): `p50 = 6,038.0 us` (`p95 6,041.8`, `p99 6,045.0`, `min 6,030.0`, `max 6,045.0`, `sd 2.92 us`)
  - ESP32-S3 PIE SIMD: **`p50 = 1,485.0 us`** (`p95 1,491.0`, `p99 1,491.0`, `min 1,476.0`, `max 1,491.0`, `sd 3.63 us`) — **`4.07x` whole-block speedup**.
- **Per-stage latency breakdown (`n = 50`, full `p50/p95/p99/stddev` + raw samples retained):**

| Stage | Scalar p50 / p95 / p99 / sd (us) | PIE SIMD p50 / p95 / p99 / sd (us) | Stage Speedup |
|---|---|---|---:|
| `qkv` | `1,879.0 / 1,879.0 / 1,879.0 / 2.02` | `267.0 / 273.0 / 273.0 / 2.71` | `7.04x` |
| `attn_softmax` | `832.0 / 833.0 / 833.0 / 2.21` | `569.0 / 570.0 / 570.0 / 2.74` | `1.46x` |
| `out_proj` | `628.0 / 629.0 / 629.0 / 2.87` | `89.0 / 90.0 / 95.5 / 1.30` | `7.06x` |
| `ln1` | `126.0 / 132.0 / 132.0 / 2.67` | `126.0 / 132.0 / 132.5 / 2.38` | `1.00x` |
| `ffn` | `2,448.0 / 2,454.6 / 2,455.0 / 3.02` | `307.0 / 313.6 / 314.0 / 2.91` | `7.97x` |
| `ln2` | `125.0 / 131.0 / 133.0 / 2.90` | `125.0 / 131.0 / 131.5 / 2.25` | `1.00x` |

- **Scaling Extrapolations (`ESTIMATED`, basis = measured `1.485 ms` SIMD p50, NOT measured on hardware):**
  - `1L seq=32 d=64 h=4 dff=128`: est `33.0 KB` weights, `11.88 ms` (fits SRAM)
  - `2L seq=64 d=64 h=4 dff=128`: est `66.0 KB` weights, `53.46 ms` (fits SRAM)
  - `4L seq=128 d=128 h=4 dff=256`: est `528.0 KB` weights, `427.68 ms` (requires PSRAM)

---

## 6. Phase 4 — Host Dashboard, Security, Fault & Visual Verification

- **Per-frame live/archive provenance (`dashboard/db.py`):** The `frames` table stores `source TEXT NOT NULL DEFAULT 'import'` per frame (with automatic backward-compatible schema migration on legacy DBs), `get_state()` filters live telemetry strictly on `frames.source = 'live'` ordered by `received_at DESC, id DESC`, canonical full-record SHA-256 (`_canonical_frame_sha256`) ensures identical deduplication identity across both direct-dict and wire-parsed ingestion (`R4-01`), and duplicate live reception of a previously imported frame preserves deduplication while promoting `frames.source = 'live'` and updating `received_at` / `last_live_at` (whereas re-importing an already-live frame preserves live provenance).
- **Unit, protocol-fault, security, live/archive isolation, duplicate live promotion, canonical hash parity, legacy migration, HTTP 413, and XSS tests (`evidence/pytest_dashboard.txt`):** `6/6 PASSED` (`test_crc_and_fault_corpus`, `test_malformed_types_unterminated_and_gap_integrity`, `test_uint32_seq_wrap_and_live_archive_isolation`, `test_duplicate_live_promotion_and_legacy_schema_migration`, `test_idempotent_reimport_security_and_413`, `test_frontend_xss_escaping`).
- **Physical USB disconnect/reset/reconnect test (`evidence/usb_fault_test.json`):** Verified against physical `/dev/ttyACM0`: reached `ONLINE` (`boot_id = dad4049dc636b6b9`, HTTP `1.43 ms`), remained responsive during disconnect (`OFFLINE`, HTTP `1.23 ms`), recovered automatically after hardware hard-reset to new `boot_id = cce57ea4fbd7f9c7` (`ONLINE`, HTTP `1.34 ms`, `0` CRC errors, `0` parse errors, `0` seq gaps).
- **Socket binding, contrast, and responsive UI (`evidence/ui/ui_verify_report.json`, `dashboard_1440.png`, `dashboard_375.png`):**
  - `ss -ltn` confirms IPv4 loopback only (`127.0.0.1:<port>`, zero `0.0.0.0` or IPv6 listeners).
  - Contrast on `#101418`: `#D6DEE7` `13.62:1`, `#69C7B0` `9.16:1`, `#94A3B8` `7.21:1` (all WCAG AAA `>= 7:1`).
  - Headless Chromium CDP overflow checks: `1440px` (`1440/1440`), `375px` (`375/375`), `OFFLINE · ARCHIVE` gray LED on replay, `MEASURED` and `UNPROVEN` badges, `ORACLE` column, and `USED / RES` TFLM memory rendered cleanly.

---

## 7. Acceptance Criteria Traceability Matrix (DEV Self-Audit — Independent TEST Pending in `VERDICT.md`)

| AC | DEV Check Status | Primary Artifact Proof |
|---|---|---|
| **AC-01** | Verified (ADR-007) | `/home/lystiger/Backups/lysedge/` (`0444`, SHA-256 `971f8353...`, 5 byte-matched slices, `audit_metadata_2026-11-24.json`) |
| **AC-02** | Verified (ADR-008) | `evidence/efuse_diff_2026-11-24.txt` (`ZERO_EFUSE_DIFF`), `evidence/nvs_cal_preservation.json` (`post_flash == post_runtime`, `cal_mac`/`cal_version` preserved, `cal_data` one-time IDF v5.5.3 refresh accepted per ADR-008), `scripts/flash_preflight.py` + `scripts/rollback.sh` MAC check |
| **AC-03** | Verified | `evidence/builds/*_build.log`, `binary_hashes.json`, committed `dependencies.lock`, `hw_info` (`9f3c67ad9cdc`, 16 MB QIO 80 MHz, 8 MB Octal PSRAM 80 MHz, 240 MHz) |
| **AC-04** | Verified | `results/raw/phase1_2_bench_all.jsonl` (`hw_info` + `psram_test`: `7.50 MiB` unique external, `0` errors, `0` leak) |
| **AC-05** | Verified | `phase1_2_bench_all.jsonl` + `.host_timing.json` (`579.865` 1C / `933.483` 2C, all ctx `>=10 s`, `crcfinal=0xd340`, `0` WDT warnings) |
| **AC-06** | Verified | `phase1_2_bench_all.jsonl` (`12` rows, decimal `MB/s`, `n=30` raw samples recomputed in `verify_all.py`) |
| **AC-07** | Verified | `phase1_2_bench_all.jsonl` (`6` alloc rows `n=200` + `2` frag rows, `0` leak, raw samples recomputed) |
| **AC-08** | Verified | `phase1_2_bench_all.jsonl` (`9/9` GEMM rows incl. FP32 `128×128` SRAM, `seed` + `ref_crc32 == opt_crc32`, raw samples recomputed) |
| **AC-09** | Verified | `phase1_2_bench_all.jsonl` (`500.0 Hz`, `2000 us`, Core 1 `100.0%` loaded vs idle, `n=1000` raw samples recomputed) |
| **AC-10** | Verified (OTA `UNPROVEN` per ADR-005) | `phase1_2_bench_all.jsonl` (TCP+UDP loopback, STA scan, SoftAP, NimBLE notify APIs), `evidence/radio_host_continuous.json` (`85` samples at `1.0 Hz`, `max_gap_s=1.020 s`, `0` disruptions, contemporaneous SoftAP beacon `-41.0 dBm` @ `14:47:22.798Z`), optional ADR-005 scripts |
| **AC-11** | Verified | `phase2_sustained_120s.jsonl` + `.host_timing.json` (`120.043 s` dev / `121.25 s` host, `0` gaps, `0` PSRAM errors, `0` WDT resets) |
| **AC-12** | Verified (ADR-007) | `phase3_*.jsonl` + `verify_all.py` (`esp-nn` 20v `0 LSB`, TFLM `0 LSB`, ESP-DL `0 LSB` pow2 ref / `3 LSB <= 4` TFLM oracle / `20/20` argmax) |
| **AC-13** | Verified | `phase1_2_bench_all.jsonl` + `verify_all.py` (`10/10` SHA-256, `16/16` zero-var LN1 & LN2 on fixture 8, all 12 stage stats + raw samples) |
| **AC-14** | Verified | `evidence/verify_all_report.json` (`316/316` valid CRCs, `9f3c67ad9cdc` version, `0` errors) |
| **AC-15** | Verified | `evidence/pytest_dashboard.txt` (`6/6` pass incl. per-frame live/archive isolation, duplicate live promotion, and legacy DB migration), `evidence/usb_fault_test.json`, `evidence/ui/ui_verify_report.json` (`127.0.0.1` only) |
| **AC-16** | Verified | `evidence/ui/dashboard_1440.png`, `dashboard_375.png`, `ui_verify_report.json` (AAA contrast, zero overflow, `OFFLINE · ARCHIVE` LED, `ORACLE` column) |
| **AC-17** | Verified | `ROLLBACK.md`, `BUILD.md`, `scripts/rollback.sh` (MAC preflight + `esptool==5.7.0` + keep flags; partial restore removed) |
| **AC-18** | Pending independent TEST | Awaiting Codex (`gpt-6.1-sol`) Round 5 `VERDICT.md` |
