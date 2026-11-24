#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PORT="${1:-/dev/ttyACM0}"
BACKUP_DIR="/home/lystiger/Backups/lysedge"
BACKUP_BIN="$BACKUP_DIR/esp32s3_1020ba44a0ec_16mb_2026-11-24.bin"
BACKUP_SHA="$BACKUP_BIN.sha256"
ESPTOOL_SPEC="esptool==5.7.0"

echo "[rollback.sh] Verifying immutable Phase 0 backup SHA-256..."
(cd "$BACKUP_DIR" && sha256sum -c "$(basename "$BACKUP_SHA")")

echo "[rollback.sh] Verifying target device MAC (10:20:ba:44:a0:ec) and backup identity before write..."
python3 "$ROOT_DIR/scripts/flash_preflight.py" \
  --backup "$BACKUP_BIN" \
  --port "$PORT" \
  --check-mac-only

echo "[rollback.sh] Restoring full 16 MB flash verbatim via $ESPTOOL_SPEC (keep flags preserve original 4MB DIO header)..."
uvx --from "$ESPTOOL_SPEC" esptool \
  --chip esp32s3 \
  -p "$PORT" \
  --before no-reset \
  --after no-reset \
  write-flash \
  --flash-mode keep \
  --flash-freq keep \
  --flash-size keep \
  0x0 "$BACKUP_BIN"

echo "[rollback.sh] Verifying on-chip flash digest against backup..."
uvx --from "$ESPTOOL_SPEC" esptool \
  --chip esp32s3 \
  -p "$PORT" \
  --before no-reset \
  --after hard-reset \
  verify-flash \
  --flash-mode keep \
  --flash-freq keep \
  --flash-size keep \
  0x0 "$BACKUP_BIN"

echo "[rollback.sh] Rollback complete and verified."
