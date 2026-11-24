# LysEdge — Verified Rollback Procedure

This procedure restores the target ESP32-S3 (`MAC 10:20:ba:44:a0:ec`, USB serial `10:20:BA:44:A0:EC`) byte-for-byte to its pre-project state (original 4 MB DIO Arduino bootloader, partition table, NVS RF PHY calibration, otadata, `app0`, and erased `0x400000–0xFFFFFF`).

## Immutable Factory Backup Vault

Stored outside git (mode `0444`) in `/home/lystiger/Backups/lysedge/`:

- **Full 16 MB image:** `/home/lystiger/Backups/lysedge/esp32s3_1020ba44a0ec_16mb_2026-11-24.bin` (`16,777,216` bytes)
- **SHA-256:** `971f83537c45d7fdd34eb9b05d388171f4647ff19a1075595246a933bfc05bd1`
- **MD5:** `a0186cd57406190276a06bb34898d8d3`
- **Preserved slices:** `bootloader_orig_0x0000.bin`, `partitions_orig_0x8000.bin`, `nvs_orig_0x9000.bin`, `otadata_orig_0xe000.bin`, `app0_orig_0x10000.bin`
- **Metadata & eFuse audit:** `audit_metadata_2026-11-24.json`, `efuse_and_probe_2026-11-24.txt`

## Full 16 MB Byte-Exact Restore (Recommended)

> **CRITICAL:** Always pass `--flash-mode keep --flash-freq keep --flash-size keep`. Passing `--flash-size 16MB` causes `esptool` to patch the original `4MB / DIO` bootloader header at `0x0000` in memory and break digest verification.

```bash
# 1. Verify backup SHA-256 before writing anything
(cd /home/lystiger/Backups/lysedge && sha256sum -c esp32s3_1020ba44a0ec_16mb_2026-11-24.bin.sha256)

# 2. Write complete 16 MB backup verbatim to flash
uvx --from esptool esptool --chip esp32s3 -p /dev/ttyACM0 \
  --before default-reset --after no-reset \
  write-flash --flash-mode keep --flash-freq keep --flash-size keep \
  0x0 /home/lystiger/Backups/lysedge/esp32s3_1020ba44a0ec_16mb_2026-11-24.bin

# 3. Verify on-chip flash MD5 matches the backup verbatim, then hard-reset
uvx --from esptool esptool --chip esp32s3 -p /dev/ttyACM0 \
  --before no-reset --after hard-reset \
  verify-flash --flash-mode keep --flash-freq keep --flash-size keep \
  0x0 /home/lystiger/Backups/lysedge/esp32s3_1020ba44a0ec_16mb_2026-11-24.bin
```

## Post-Rollback Smoke Verification

After step 3 completes and the board resets, confirm the original Arduino firmware resumes streaming chip temperature over `/dev/ttyACM0`:

```bash
python3 -c '
import os, select, time
time.sleep(1.0)
fd = os.open("/dev/ttyACM0", os.O_RDONLY | os.O_NOCTTY | os.O_NONBLOCK)
buf = bytearray()
t0 = time.time()
while time.time() - t0 < 2.0:
    if select.select([fd], [], [], 0.2)[0]:
        buf.extend(os.read(fd, 4096))
os.close(fd)
print(buf.decode("utf-8", errors="replace"))
'
```

Expected output: repeated lines of `Chip Temp: XX.XX °C`.

## Fast Partial Restore (Optional)

If only `0x000000–0x810000` was written and you want to avoid flashing 8+ MB of erased `0xFF` tail:

```bash
uvx --from esptool esptool --chip esp32s3 -p /dev/ttyACM0 \
  --before default-reset --after no-reset \
  erase-region 0x150000 0x6c0000

uvx --from esptool esptool --chip esp32s3 -p /dev/ttyACM0 \
  --before no-reset --after no-reset \
  write-flash --flash-mode keep --flash-freq keep --flash-size keep \
  0x0 /home/lystiger/Backups/lysedge/bootloader_orig_0x0000.bin \
  0x8000 /home/lystiger/Backups/lysedge/partitions_orig_0x8000.bin \
  0x9000 /home/lystiger/Backups/lysedge/nvs_orig_0x9000.bin \
  0xe000 /home/lystiger/Backups/lysedge/otadata_orig_0xe000.bin \
  0x10000 /home/lystiger/Backups/lysedge/app0_orig_0x10000.bin

uvx --from esptool esptool --chip esp32s3 -p /dev/ttyACM0 \
  --before no-reset --after hard-reset \
  verify-flash --flash-mode keep --flash-freq keep --flash-size keep \
  0x0 /home/lystiger/Backups/lysedge/esp32s3_1020ba44a0ec_16mb_2026-11-24.bin
```
