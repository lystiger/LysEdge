#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PROFILE="${1:-bench}"
PORT="${2:-/dev/ttyACM0}"
BACKUP_BIN="/home/lystiger/Backups/lysedge/esp32s3_1020ba44a0ec_16mb_2026-11-24.bin"
ESPTOOL_SPEC="esptool==5.7.0"

case "$PROFILE" in
  bench)
    BDIR="$ROOT_DIR/firmware/bench/build"
    APP_BIN="$BDIR/lysedge_bench.bin"
    ;;
  tinyml_tflm_espnn)
    BDIR="$ROOT_DIR/firmware/tinyml_tflm/build_espnn"
    APP_BIN="$BDIR/lysedge_tinyml_tflm.bin"
    ;;
  tinyml_tflm_ref)
    BDIR="$ROOT_DIR/firmware/tinyml_tflm/build_ref"
    APP_BIN="$BDIR/lysedge_tinyml_tflm.bin"
    ;;
  tinyml_espdl)
    BDIR="$ROOT_DIR/firmware/tinyml_espdl/build"
    APP_BIN="$BDIR/lysedge_tinyml_espdl.bin"
    ;;
  *)
    echo "Unknown profile: $PROFILE" >&2
    exit 2
    ;;
esac

BOOT_BIN="$BDIR/bootloader/bootloader.bin"
PART_BIN="$BDIR/partition_table/partition-table.bin"

# Pre-flight: validates backup SHA-256, target MAC 10:20:ba:44:a0:ec, partition bounds,
# and exact 4 KB sector write intervals against protected NVS [0x9000,0xe000) and OTADATA [0xe000,0x10000).
python3 "$ROOT_DIR/scripts/flash_preflight.py" \
  --backup "$BACKUP_BIN" \
  --port "$PORT" \
  --image "0x0:$BOOT_BIN" \
  --image "0x8000:$PART_BIN" \
  --image "0x10000:$APP_BIN"

echo "[flash.sh] Preflight PASSED. Writing $PROFILE to $PORT via $ESPTOOL_SPEC (NVS+OTADATA preserved; zero eFuse writes)..."
uvx --from "$ESPTOOL_SPEC" esptool \
  --chip esp32s3 \
  -p "$PORT" \
  --before no-reset \
  --after hard-reset \
  write-flash \
  --flash-mode dio \
  --flash-freq 80m \
  --flash-size 16MB \
  0x0 "$BOOT_BIN" \
  0x8000 "$PART_BIN" \
  0x10000 "$APP_BIN"
