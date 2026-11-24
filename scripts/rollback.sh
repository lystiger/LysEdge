#!/usr/bin/env bash
set -euo pipefail

PORT="${1:-/dev/ttyACM0}"
BACKUP_DIR="/home/lystiger/Backups/lysedge"
BACKUP_BIN="$BACKUP_DIR/esp32s3_1020ba44a0ec_16mb_2026-11-24.bin"
BACKUP_SHA="$BACKUP_BIN.sha256"

echo "[rollback.sh] Verifying immutable Phase 0 backup SHA-256..."
(cd "$BACKUP_DIR" && sha256sum -c "$(basename "$BACKUP_SHA")")

echo "[rollback.sh] Restoring full 16 MB flash verbatim (keep flags preserve original 4MB DIO header)..."
uvx --from esptool esptool \
  --chip esp32s3 \
  -p "$PORT" \
  --before default-reset \
  --after no-reset \
  write-flash \
  --flash-mode keep \
  --flash-freq keep \
  --flash-size keep \
  0x0 "$BACKUP_BIN"

echo "[rollback.sh] Verifying on-chip flash digest against backup..."
uvx --from esptool esptool \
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
