#!/usr/bin/env python3
"""Optional ADR-005 Host-to-ESP32-S3 OTA Wi-Fi TCP/UDP Throughput Harness.

NOTE: Not executed automatically when the host has only a single WLAN uplink (wlp2s0),
because associating to the ESP32-S3 SoftAP would disrupt the host internet link.
Run this script ONLY on a secondary Wi-Fi interface already associated to `LysEdge-S3-Bench`
(default gateway 192.168.4.1) or an isolated test LAN. Never modifies NetworkManager/wlp2s0.
"""
from __future__ import annotations

import argparse
import json
import socket
import sys
import time


def run_tcp_echo(host: str, port: int, burst: int, count: int) -> dict:
    payload = b"\x5a" * burst
    samples_mbps = []
    with socket.create_connection((host, port), timeout=5.0) as s:
        s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        for _ in range(count):
            t0 = time.perf_counter()
            s.sendall(payload)
            ack = s.recv(1)
            t1 = time.perf_counter()
            if len(ack) != 1:
                raise RuntimeError("short_ack")
            samples_mbps.append((burst * 8.0) / ((t1 - t0) * 1e6))
    return {"protocol": "tcp", "host": host, "port": port, "burst_bytes": burst, "samples_mbps": samples_mbps}


def run_udp_burst(host: str, port: int, dgram: int, count: int) -> dict:
    payload = b"\xa5" * dgram
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        t0 = time.perf_counter()
        for _ in range(count):
            s.sendto(payload, (host, port))
        dt = time.perf_counter() - t0
    return {
        "protocol": "udp",
        "host": host,
        "port": port,
        "datagram_bytes": dgram,
        "count": count,
        "tx_mbps": (dgram * count * 8.0) / max(dt * 1e6, 1e-9),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Optional ADR-005 OTA Wi-Fi peer throughput harness")
    ap.add_argument("--host", default="192.168.4.1")
    ap.add_argument("--port", type=int, default=18081)
    ap.add_argument("--proto", choices=["tcp", "udp"], default="tcp")
    ap.add_argument("--bytes", type=int, default=16384)
    ap.add_argument("--count", type=int, default=30)
    args = ap.parse_args()
    try:
        res = (
            run_tcp_echo(args.host, args.port, args.bytes, args.count)
            if args.proto == "tcp"
            else run_udp_burst(args.host, args.port, min(args.bytes, 1472), args.count)
        )
        print(json.dumps({"ok": True, "classification": "measured", "scope": "ota_host_peer", "result": res}, indent=2))
        return 0
    except OSError as exc:
        print(json.dumps({"ok": False, "classification": "unproven", "reason": f"peer_unreachable:{exc}"}, indent=2))
        return 1


if __name__ == "__main__":
    sys.exit(main())
