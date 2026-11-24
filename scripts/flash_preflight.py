#!/usr/bin/env python3
"""Pre-flight safety validator for LysEdge flashing and rollback.

Enforces:
1. Immutable Phase 0 backup SHA-256 matches expected digest.
2. Exact 4 KB sector-aligned write intervals do not overlap protected regions:
   - NVS:     [0x009000, 0x00e000)
   - OTADATA: [0x00e000, 0x010000)
3. Exact partition ceiling enforcement (bootloader < 0x8000, partition-table < 0x9000,
   app0 <= 0x410000 [4 MiB], app1 <= 0x810000 [4 MiB]) and 16 MB flash ceiling (0x1000000).
4. Target device identity (MAC address) matches audited ESP32-S3 (10:20:ba:44:a0:ec)
   using pinned esptool==5.7.0.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path
from typing import Iterable, Tuple

FLASH_SIZE = 0x1000000
SECTOR_SIZE = 0x1000
ESPTOOL_SPEC = "esptool==5.7.0"
PROTECTED_REGIONS = [
    ("nvs", 0x009000, 0x00E000),
    ("otadata", 0x00E000, 0x010000),
]
PARTITION_CEILINGS = {
    0x000000: ("bootloader", 0x008000),
    0x008000: ("partition_table", 0x009000),
    0x010000: ("app0", 0x410000),
    0x410000: ("app1", 0x810000),
}
EXPECTED_MAC = "10:20:ba:44:a0:ec"
EXPECTED_BACKUP_SHA256 = "971f83537c45d7fdd34eb9b05d388171f4647ff19a1075595246a933bfc05bd1"


def align_up(value: int, alignment: int = SECTOR_SIZE) -> int:
    return ((value + alignment - 1) // alignment) * alignment


def align_down(value: int, alignment: int = SECTOR_SIZE) -> int:
    return (value // alignment) * alignment


def validate_manifest(entries: Iterable[Tuple[int, int, str]]) -> dict:
    """Validate (offset, size_bytes, label) write intervals against flash & partition safety rules."""
    intervals = []
    errors = []
    for offset, size_bytes, label in entries:
        if offset < 0 or size_bytes <= 0:
            errors.append(f"{label}: invalid offset/size ({offset:#x}, {size_bytes})")
            continue
        sec_start = align_down(offset, SECTOR_SIZE)
        sec_end = align_up(offset + size_bytes, SECTOR_SIZE)
        if sec_end > FLASH_SIZE:
            errors.append(
                f"{label}: write interval [{sec_start:#x}, {sec_end:#x}) exceeds 16 MB flash ({FLASH_SIZE:#x})"
            )
        if offset in PARTITION_CEILINGS:
            part_name, part_end = PARTITION_CEILINGS[offset]
            if sec_end > part_end:
                errors.append(
                    f"{label}: write interval [{sec_start:#x}, {sec_end:#x}) exceeds {part_name} ceiling ({part_end:#x})"
                )
        for pname, pstart, pend in PROTECTED_REGIONS:
            if sec_start < pend and sec_end > pstart:
                errors.append(
                    f"{label}: sector interval [{sec_start:#x}, {sec_end:#x}) overlaps protected {pname} [{pstart:#x}, {pend:#x})"
                )
        intervals.append(
            {
                "label": label,
                "offset": f"0x{offset:06x}",
                "size_bytes": size_bytes,
                "sector_start": f"0x{sec_start:06x}",
                "sector_end": f"0x{sec_end:06x}",
                "_start": sec_start,
                "_end": sec_end,
            }
        )

    intervals_sorted = sorted(intervals, key=lambda x: x["_start"])
    for a, b in zip(intervals_sorted, intervals_sorted[1:]):
        if a["_end"] > b["_start"]:
            errors.append(
                f"overlap between {a['label']} [{a['sector_start']}, {a['sector_end']}) and {b['label']} [{b['sector_start']}, {b['sector_end']})"
            )

    clean_intervals = [
        {k: v for k, v in item.items() if not k.startswith("_")}
        for item in intervals_sorted
    ]
    return {"ok": len(errors) == 0, "intervals": clean_intervals, "errors": errors}


def verify_backup(backup_path: Path, expected_sha256: str = EXPECTED_BACKUP_SHA256) -> dict:
    if not backup_path.is_file():
        return {"ok": False, "error": f"backup file missing: {backup_path}"}
    h = hashlib.sha256()
    total = 0
    with backup_path.open("rb") as f:
        while True:
            chunk = f.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
            total += len(chunk)
    digest = h.hexdigest()
    ok = (total == FLASH_SIZE) and (digest == expected_sha256)
    return {
        "ok": ok,
        "path": str(backup_path),
        "size_bytes": total,
        "sha256": digest,
        "expected_sha256": expected_sha256,
    }


def check_device_mac(port: str, expected_mac: str = EXPECTED_MAC) -> dict:
    cmd = [
        "uvx", "--from", ESPTOOL_SPEC, "esptool",
        "--chip", "esp32s3", "-p", port,
        "--before", "default-reset", "--after", "no-reset",
        "read-mac",
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    out = proc.stdout + "\n" + proc.stderr
    m = re.search(r"MAC:\s*([0-9a-fA-F:]{17})", out)
    found = m.group(1).lower() if m else None
    ok = (proc.returncode == 0) and (found == expected_mac.lower())
    return {"ok": ok, "port": port, "esptool": ESPTOOL_SPEC, "detected_mac": found, "expected_mac": expected_mac.lower()}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="LysEdge pre-flight flash/rollback safety validator")
    parser.add_argument("--backup", default="/home/lystiger/Backups/lysedge/esp32s3_1020ba44a0ec_16mb_2026-11-24.bin")
    parser.add_argument("--port", default="/dev/ttyACM0")
    parser.add_argument("--skip-hardware", action="store_true", help="Skip live MAC check (for synthetic tests)")
    parser.add_argument("--check-mac-only", action="store_true", help="Verify backup SHA-256 and target MAC without partition manifest (for full-image rollback)")
    parser.add_argument("--image", action="append", default=[], metavar="OFFSET:PATH", help="Flash image entry")
    args = parser.parse_args(argv)

    if not args.check_mac_only and not args.image:
        parser.error("--image is required unless --check-mac-only is specified")

    if args.check_mac_only:
        manifest_res = {"ok": True, "mode": "full_16mb_rollback_identity_only", "intervals": [], "errors": []}
    else:
        entries = []
        for item in args.image:
            off_s, path_s = item.split(":", 1)
            off = int(off_s, 0)
            p = Path(path_s)
            if not p.is_file():
                print(json.dumps({"ok": False, "error": f"image missing: {p}"}))
                return 1
            entries.append((off, p.stat().st_size, p.name))
        manifest_res = validate_manifest(entries)

    backup_res = verify_backup(Path(args.backup))
    mac_res = {"ok": True, "skipped": True} if args.skip_hardware else check_device_mac(args.port)

    overall = manifest_res["ok"] and backup_res["ok"] and mac_res["ok"]
    report = {
        "ok": overall,
        "backup": backup_res,
        "manifest": manifest_res,
        "device": mac_res,
    }
    print(json.dumps(report, indent=2))
    return 0 if overall else 1


if __name__ == "__main__":
    sys.exit(main())
