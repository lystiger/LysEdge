"""Unit, security, protocol-fault, and persistence tests for LysEdge dashboard."""
from __future__ import annotations

import json
import socket
import sys
import threading
import time
import urllib.error
import urllib.request
import zlib
from pathlib import Path

import pytest

DASH_DIR = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(DASH_DIR))

from db import LysEdgeDB, parse_frame_bytes
from server import IPv4LoopbackHTTPServer


def make_frame(obj: dict) -> bytes:
    payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
    crc = zlib.crc32(payload) & 0xFFFFFFFF
    return b"@LYSEDGE " + payload + f"|{crc:08x}\n".encode("ascii")


def sample_records(boot_id: str = "aabbccdd11223344", run_id: str = "r1", complete: bool = True) -> list[dict]:
    recs = [
        {
            "schema": "lysedge.v1", "boot_id": boot_id, "run_id": run_id, "seq": 1, "ts_ms": 1000,
            "type": "hw_info", "profile": "bench", "classification": "measured",
            "data": {
                "chip_model": "ESP32-S3", "revision_major": 0, "revision_minor": 2,
                "cores": 2, "cpu_freq_mhz": 240,
                "flash": {"size_bytes": 16777216, "jedec_id": "0xef4018", "mode": "QIO", "freq_mhz": 80},
                "psram": {"initialized": True, "size_bytes": 8388608, "mode": "OCTAL_OPI", "speed_mhz": 80},
                "firmware": {"idf_version": "v5.5.3", "opt_flags": "-O2 (PERF)"},
                "safety": {"forbidden_gpios": "33-37", "efuse_writes": 0},
            },
        },
        {
            "schema": "lysedge.v1", "boot_id": boot_id, "run_id": run_id, "seq": 2, "ts_ms": 2000,
            "type": "telemetry", "profile": "bench", "classification": "measured",
            "data": {
                "core0_pct": 64.0, "core1_pct": 38.0,
                "psram_used_bytes": 3523215, "psram_total_bytes": 8388608,
                "sram_used_bytes": 120000, "sram_total_bytes": 340000,
                "flash_used_bytes": 3187671, "flash_total_bytes": 16777216,
                "temp_c": 42.1, "wifi_state": "IDLE", "last_inference_ms": None,
            },
        },
        {
            "schema": "lysedge.v1", "boot_id": boot_id, "run_id": run_id, "seq": 3, "ts_ms": 3000,
            "type": "bench_result", "profile": "bench", "classification": "unproven",
            "data": {"suite": "wifi_ota_throughput", "scope": "ota_host_peer", "reason": "single_uplink"},
        },
    ]
    if complete:
        recs.append(
            {
                "schema": "lysedge.v1", "boot_id": boot_id, "run_id": run_id, "seq": 4, "ts_ms": 4000,
                "type": "run_complete", "profile": "bench", "classification": "measured",
                "data": {"command": "bench all", "ok": True},
            }
        )
    return recs


def test_crc_and_fault_corpus(tmp_path: Path):
    db = LysEdgeDB(tmp_path / "fault.db")
    good = sample_records(complete=False)
    corpus = (
        b"I (100) boot: ESP-IDF v5.5.3\n"
        + make_frame(good[0])
        + b"@LYSEDGE {\"broken\":1}|deadbeef\n"  # bad CRC
        + b"@LYSEDGE \xff\xfe\xfd|00000000\n"    # malformed UTF-8
        + b"@LYSEDGE " + (b"x" * 70000) + b"\n"  # oversized >64KB
        + make_frame(good[1])
        + make_frame(good[0])                    # duplicate
    )
    res = db.ingest_jsonl_bytes(corpus, source="import")
    assert res["accepted"] == 2
    assert res["duplicates"] == 1
    assert res["crc_errors"] >= 1
    assert res["parse_errors"] >= 1
    assert res["ignored_logs"] == 1
    runs = db.list_runs()
    assert len(runs) == 1
    assert runs[0]["complete"] is False  # no run_complete received!
    assert runs[0]["accepted_frames"] == 2
    db.close()


def test_uint32_seq_wrap_and_live_stale_offline(tmp_path: Path):
    db = LysEdgeDB(tmp_path / "live.db")
    r1 = sample_records()[1]
    r1["seq"] = 0xFFFFFFFF
    r2 = sample_records()[2]
    r2["seq"] = 0
    assert db.ingest_record(r1, source="live", now=100.0)["seq_gap"] is False
    assert db.ingest_record(r2, source="live", now=101.0)["seq_gap"] is False

    # < 5s => ONLINE; 5..15s => STALE; >= 15s => OFFLINE; disconnected => OFFLINE
    assert db.get_state(serial_connected=True, now=104.0)["live_status"] == "ONLINE"
    assert db.get_state(serial_connected=True, now=108.0)["live_status"] == "STALE"
    assert db.get_state(serial_connected=True, now=120.0)["live_status"] == "OFFLINE"
    assert db.get_state(serial_connected=False, now=102.0)["live_status"] == "OFFLINE"
    db.close()


def test_idempotent_reimport_and_loopback_security(tmp_path: Path):
    db = LysEdgeDB(tmp_path / "srv.db")
    srv = IPv4LoopbackHTTPServer(0, db, collector=None)
    port = srv.server_address[1]
    assert srv.server_address[0] == "127.0.0.1"
    assert srv.address_family == socket.AF_INET

    th = threading.Thread(target=srv.serve_forever, daemon=True)
    th.start()
    try:
        base = f"http://127.0.0.1:{port}"
        blob = b"".join(make_frame(r) for r in sample_records(complete=True))

        # 1. Valid import twice => second import adds 0 new records (deduplicated)
        for expected_acc, expected_dup in [(4, 0), (0, 4)]:
            req = urllib.request.Request(
                base + "/api/import",
                data=blob,
                headers={"Content-Type": "application/x-ndjson"},
                method="POST",
            )
            with urllib.request.urlopen(req) as resp:
                assert resp.status == 200
                assert "Access-Control-Allow-Origin" not in resp.headers
                body = json.loads(resp.read())
                assert body["stats"]["accepted"] == expected_acc
                assert body["stats"]["duplicates"] == expected_dup

        # 2. Replayed import must NEVER turn live_status ONLINE
        with urllib.request.urlopen(base + "/api/state") as resp:
            st = json.loads(resp.read())
            assert st["live_status"] == "OFFLINE"
            assert st["telemetry"]["last_inference_ms"] is None
            assert st["runs"][0]["complete"] is True

        # 3. Forged Host & Origin refused (403) with zero CORS headers
        for bad_hdrs in [{"Host": "evil.example:80"}, {"Origin": "http://evil.example"}]:
            req = urllib.request.Request(base + "/api/state", headers=bad_hdrs)
            with pytest.raises(urllib.error.HTTPError) as exc:
                urllib.request.urlopen(req)
            assert exc.value.code == 403
            assert "Access-Control-Allow-Origin" not in exc.value.headers

        # 4. Wrong Content-Type refused (415)
        req = urllib.request.Request(
            base + "/api/import", data=b"{}", headers={"Content-Type": "application/json"}, method="POST"
        )
        with pytest.raises(urllib.error.HTTPError) as exc:
            urllib.request.urlopen(req)
        assert exc.value.code == 415

        # 5. OPTIONS returns 405 with zero CORS headers
        req = urllib.request.Request(base + "/api/state", method="OPTIONS")
        with pytest.raises(urllib.error.HTTPError) as exc:
            urllib.request.urlopen(req)
        assert exc.value.code == 405
        assert "Access-Control-Allow-Origin" not in exc.value.headers
    finally:
        srv.shutdown()
        srv.server_close()
        db.close()
