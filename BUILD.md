# LysEdge — Build, Flash, and Dashboard Instructions

## Prerequisites

- **Docker** (pinned image `espressif/idf:v5.5.3`) for reproducible ESP-IDF firmware builds with committed `dependencies.lock` lockfiles and git-SHA `PROJECT_VER` stamping
- **uv / uvx** (pinned `esptool==5.7.0`, `pyserial`) for host flashing and serial collection
- **Python 3.12+** (`numpy`, `pytest`) for verification scripts and the local host dashboard
- **Verified Phase 0 Backup** in `/home/lystiger/Backups/lysedge/`

## Safety Pre-Flight (Run Before Any Flash)

```bash
(cd /home/lystiger/Backups/lysedge && sha256sum -c esp32s3_1020ba44a0ec_16mb_2026-11-24.bin.sha256)
```

Never burn eFuses. Never run `esptool erase-flash` during normal development (preserving `nvs` at `0x9000` keeps existing RF `phy` calibration).

## Firmware Profiles

LysEdge provides clean, reproducible firmware build profiles targeting ESP32-S3 (`16 MB QIO 80 MHz` flash, `8 MB Octal OPI PSRAM 80 MHz`, `240 MHz` dual-core, native USB-Serial/JTAG console):

| Profile | Directory | Description |
|---|---|---|
| `bench` | `firmware/bench` | Phase 1 & 2 hardware discovery, PSRAM integrity, CoreMark (1C/2C), memory bandwidth, allocator/fragmentation, FP32 & INT8 GEMM (scalar vs PIE SIMD), FreeRTOS latency/jitter, Wi-Fi/BLE, sustained stress, and miniature INT8 Transformer (scalar vs SIMD) |
| `tinyml_tflm_espnn` | `firmware/tinyml_tflm` | Phase 3 `esp-tflite-micro` + `esp-nn` (ESP32-S3 PIE SIMD enabled) + direct `esp-nn` kernel ANSI vs S3 SIMD microbench |
| `tinyml_tflm_ref` | `firmware/tinyml_tflm` (`-DLYSEDGE_FORCE_ANSI_C=1` / `sdkconfig.ref`) | Phase 3 `esp-tflite-micro` with `CONFIG_NN_ANSI_C=y` pure scalar reference kernels |
| `tinyml_espdl` | `firmware/tinyml_espdl` | Phase 3 official `espressif/esp-dl` v3 runtime on identical deterministic INT8 weights and test vectors |

### Build a Profile (Docker `espressif/idf:v5.5.3`)

```bash
./scripts/build.sh bench
./scripts/build.sh tinyml_tflm_espnn
./scripts/build.sh tinyml_tflm_ref
./scripts/build.sh tinyml_espdl
```

### Flash a Profile (Host `esptool`, Preserving NVS at `0x9000`)

```bash
./scripts/flash.sh bench /dev/ttyACM0
```

Under the hood, `scripts/flash.sh` runs `scripts/flash_preflight.py` (verifying the Phase 0 backup SHA-256, target MAC `10:20:ba:44:a0:ec`, and exact 4 KB sector boundaries so `nvs` `[0x9000, 0xe000)` and `otadata` `[0xe000, 0x10000)` are never touched), checks that no eFuse tool is invoked, and flashes only:
- `0x0` `bootloader.bin`
- `0x8000` `partition-table.bin`
- `0x10000` `<app>.bin` (leaving `nvs` at `0x9000` and `otadata` at `0xe000` untouched)

using ESP-IDF's generated flash header arguments (`--flash-mode dio --flash-freq 80m --flash-size 16MB`, matching `CONFIG_ESPTOOLPY_FLASHMODE_QIO=y` where ROM loads the second-stage bootloader in DIO and the second-stage bootloader immediately switches the Winbond `0xEF 0x4018` chip into QIO 80 MHz mode).

## Running Benchmarks & Collecting Telemetry

```bash
# Capture a full benchmark run over USB-Serial/JTAG to raw JSONL + structured JSON
uv run --with pyserial python3 dashboard/collector.py --port /dev/ttyACM0 --command "bench all" --out results/raw/bench_run.jsonl
```

## Launching the Local Host Dashboard

```bash
uv run --with pyserial python3 dashboard/server.py --port 8765 --db dashboard/data/lysedge.db --serial /dev/ttyACM0
# Open http://127.0.0.1:8765
```

For offline browsing/comparison of saved benchmark runs without a connected board, omit `--serial`:

```bash
python3 dashboard/server.py --port 8765 --db dashboard/data/lysedge.db
```
