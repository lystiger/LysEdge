#!/usr/bin/env python3
"""Optional ADR-005 Host-to-ESP32-S3 OTA BLE GATT Client Harness.

NOTE: Not executed automatically while host Bluetooth (hci0) is soft-blocked via rfkill.
Run this script ONLY on a host where Bluetooth is already enabled and `bleak` is available:
  uv run --with bleak python3 scripts/ble_ota_gatt_client.py --name LysEdge-S3-BLE
Never modifies rfkill or system Bluetooth configuration.
"""
from __future__ import annotations

import argparse
import asyncio
import json
import sys
import time

CHAR_UUID = "00002a6e-0000-1000-8000-00805f9b34fb"


async def run_client(device_name: str, duration_s: float) -> dict:
    try:
        from bleak import BleakClient, BleakScanner  # type: ignore
    except ImportError as exc:
        return {"ok": False, "classification": "unproven", "reason": f"bleak_not_installed:{exc}"}

    dev = await BleakScanner.find_device_by_name(device_name, timeout=8.0)
    if dev is None:
        return {"ok": False, "classification": "unproven", "reason": f"device_not_found:{device_name}"}

    rx_bytes = 0
    rx_pkts = 0

    def _on_notify(_sender: int, data: bytearray) -> None:
        nonlocal rx_bytes, rx_pkts
        rx_bytes += len(data)
        rx_pkts += 1

    async with BleakClient(dev) as client:
        read_val = await client.read_gatt_char(CHAR_UUID)
        await client.start_notify(CHAR_UUID, _on_notify)
        t0 = time.perf_counter()
        await asyncio.sleep(duration_s)
        dt = time.perf_counter() - t0
        await client.stop_notify(CHAR_UUID)

    return {
        "ok": True,
        "classification": "measured",
        "scope": "ota_host_peer",
        "device": dev.address,
        "initial_read_bytes": len(read_val),
        "notify_packets": rx_pkts,
        "notify_bytes": rx_bytes,
        "elapsed_s": round(dt, 3),
        "throughput_kbps": round((rx_bytes * 8.0) / max(dt * 1000.0, 1e-6), 3),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Optional ADR-005 OTA BLE GATT client")
    ap.add_argument("--name", default="LysEdge-S3-BLE")
    ap.add_argument("--duration", type=float, default=5.0)
    args = ap.parse_args()
    res = asyncio.run(run_client(args.name, args.duration))
    print(json.dumps(res, indent=2))
    return 0 if res.get("ok") else 1


if __name__ == "__main__":
    sys.exit(main())
