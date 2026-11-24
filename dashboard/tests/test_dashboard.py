"""Unit, security, protocol-fault, XSS, live/archive isolation, and persistence tests for LysEdge dashboard."""
from __future__ import annotations

import http.client
import json
import socket
import sqlite3
import sys
import threading
import urllib.error
import urllib.request
import zlib
from pathlib import Path

import pytest

DASH_DIR = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(DASH_DIR))

from db import LysEdgeDB, parse_frame_bytes
from server import IPv4LoopbackHTTPServer


def make_frame(obj: dict, *, newline: bool = True) -> bytes:
    payload = json.dumps(obj, separators=(",", ":")).encode("utf-8")
    crc = zlib.crc32(payload) & 0xFFFFFFFF
    end = b"\n" if newline else b""
    return b"@LYSEDGE " + payload + f"|{crc:08x}".encode("ascii") + end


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
                "firmware": {"idf_version": "v5.5.3", "version": "abc123def456", "opt_flags": "-O2 (PERF)"},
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
    assert runs[0]["complete"] is False
    assert runs[0]["intact"] is False
    assert runs[0]["status"] == "INCOMPLETE"
    assert runs[0]["accepted_frames"] == 2
    db.close()


def test_malformed_types_unterminated_and_gap_integrity(tmp_path: Path):
    """Covers Codex Round 1 F02/F03: malformed JSON field types, unterminated trailing frame, and gap+completion."""
    db = LysEdgeDB(tmp_path / "typed.db")
    base = sample_records(complete=True)[0]

    bad_cases = [
        {**base, "classification": []},
        {**base, "ts_ms": "bad"},
        {**base, "ts_ms": True},
        {**base, "seq": True},
        {**base, "data": []},
        {**base, "boot_id": 12345},
    ]
    for bad in bad_cases:
        rec, err = parse_frame_bytes(make_frame(bad))
        assert rec is None and err is not None, f"Expected rejection for {bad}"

    # Unterminated run_complete (missing trailing newline) MUST be rejected!
    recs = sample_records(complete=True)
    unterminated = make_frame(recs[0]) + make_frame(recs[3], newline=False)
    st = db.ingest_jsonl_bytes(unterminated, source="import")
    assert st["accepted"] == 1
    assert st["parse_errors"] == 1
    assert db.list_runs()[0]["complete"] is False

    # Sequence gap + valid run_complete -> complete=True, seq_gaps=1, intact=False, status=COMPLETE_WITH_GAPS
    gapped = [
        {**recs[0], "run_id": "gapped", "seq": 1},
        {**recs[3], "run_id": "gapped", "seq": 5},  # gap: skipped 2,3,4
    ]
    st2 = db.ingest_jsonl_bytes(b"".join(make_frame(r) for r in gapped), source="import")
    assert st2["accepted"] == 2
    gapped_run = [r for r in db.list_runs() if r["run_id"] == "gapped"][0]
    assert gapped_run["complete"] is True
    assert gapped_run["seq_gaps"] == 1
    assert gapped_run["intact"] is False
    assert gapped_run["status"] == "COMPLETE_WITH_GAPS"
    db.close()


def test_uint32_seq_wrap_and_live_archive_isolation(tmp_path: Path):
    """Covers uint32 wrap, ONLINE/STALE/OFFLINE transitions, and live vs archive telemetry isolation (F03)."""
    db = LysEdgeDB(tmp_path / "live.db")
    r_live = sample_records(boot_id="1111111111111111", run_id="live1")[1]
    r_live["seq"] = 0xFFFFFFFF
    r_live["data"]["temp_c"] = 41.5
    r_live2 = sample_records(boot_id="1111111111111111", run_id="live1")[2]
    r_live2["seq"] = 0
    assert db.ingest_record(r_live, source="live", now=100.0)["seq_gap"] is False
    assert db.ingest_record(r_live2, source="live", now=101.0)["seq_gap"] is False

    # Import an archive telemetry frame with DIFFERENT run_id AND another with the SAME boot_id+run_id!
    r_arch_diff = sample_records(boot_id="2222222222222222", run_id="arch1")[1]
    r_arch_diff["data"]["temp_c"] = 88.8
    db.ingest_record(r_arch_diff, source="import", now=102.0)

    r_arch_same = sample_records(boot_id="1111111111111111", run_id="live1")[1]
    r_arch_same["seq"] = 1
    r_arch_same["ts_ms"] = 2500
    r_arch_same["data"]["temp_c"] = 99.9
    db.ingest_jsonl_bytes(make_frame(r_arch_same), source="import")

    # Under ONLINE & STALE, hero telemetry MUST stay from per-frame LIVE source (41.5), NEVER archive (88.8 or 99.9)!
    st_on = db.get_state(serial_connected=True, now=104.0)
    assert st_on["live_status"] == "ONLINE"
    assert st_on["telemetry_source"] == "live"
    assert st_on["telemetry"]["temp_c"] == 41.5

    st_stale = db.get_state(serial_connected=True, now=108.0)
    assert st_stale["live_status"] == "STALE"
    assert st_stale["telemetry_source"] == "live"
    assert st_stale["telemetry"]["temp_c"] == 41.5

    st_off = db.get_state(serial_connected=True, now=120.0)
    assert st_off["live_status"] == "OFFLINE"
    assert st_off["telemetry_source"] == "archive"
    assert st_off["telemetry"]["temp_c"] == 99.9

    assert db.get_state(serial_connected=False, now=102.0)["live_status"] == "OFFLINE"

    # Reverse order: archive exists first for boot/run, then live frame arrives for same boot/run
    db2 = LysEdgeDB(tmp_path / "live_rev.db")
    r_imp = sample_records(boot_id="3333333333333333", run_id="shared")[1]
    r_imp["seq"] = 1
    r_imp["data"]["temp_c"] = 77.7
    db2.ingest_record(r_imp, source="import", now=200.0)
    r_live_after = sample_records(boot_id="3333333333333333", run_id="shared")[1]
    r_live_after["seq"] = 2
    r_live_after["data"]["temp_c"] = 42.2
    db2.ingest_record(r_live_after, source="live", now=201.0)
    st_rev = db2.get_state(serial_connected=True, now=202.0)
    assert st_rev["live_status"] == "ONLINE"
    assert st_rev["telemetry_source"] == "live"
    assert st_rev["telemetry"]["temp_c"] == 42.2
    db2.close()
    db.close()


def test_duplicate_live_promotion_and_legacy_schema_migration(tmp_path: Path):
    """Covers Codex Round 3 R3-01: identical import-then-live promotes provenance & refreshes freshness,
    re-importing live preserves live provenance, and pre-migration DBs upgrade cleanly."""
    # Case 1: Earlier live frame + imported identical frame + live arrival of that identical frame
    db1 = LysEdgeDB(tmp_path / "dup_with_prior.db")
    f1 = sample_records(boot_id="4444444444444444", run_id="same")[1]
    f1["seq"] = 1
    f1["data"]["temp_c"] = 41.0
    f2 = sample_records(boot_id="4444444444444444", run_id="same")[1]
    f2["seq"] = 2
    f2["ts_ms"] = 2500
    f2["data"]["temp_c"] = 42.0

    assert db1.ingest_record(f1, source="live", now=100.0)["accepted"] is True
    assert db1.ingest_record(f2, source="import", now=101.0)["accepted"] is True
    # Before live sees f2, ONLINE hero telemetry must stay at f1 (41.0)
    st_pre = db1.get_state(serial_connected=True, now=101.5)
    assert st_pre["telemetry"]["temp_c"] == 41.0
    # Identical f2 arrives live -> deduplicated, promoted to live, freshness updated to 102.0
    res_dup_live = db1.ingest_record(f2, source="live", now=102.0)
    assert res_dup_live["accepted"] is False and res_dup_live["duplicate"] is True
    st_post = db1.get_state(serial_connected=True, now=103.0)
    assert st_post["live_status"] == "ONLINE"
    assert st_post["telemetry_source"] == "live"
    assert st_post["telemetry"]["temp_c"] == 42.0
    assert st_post["diagnostics"]["last_live_at"] == 102.0
    assert st_post["diagnostics"]["duplicate_total"] == 1
    assert st_post["runs"][0]["accepted_frames"] == 2
    # Re-importing an already-live frame must preserve live provenance and not alter last_live_at
    res_reimp = db1.ingest_record(f2, source="import", now=105.0)
    assert res_reimp["accepted"] is False and res_reimp["duplicate"] is True
    st_reimp = db1.get_state(serial_connected=True, now=106.0)
    assert st_reimp["live_status"] == "ONLINE"
    assert st_reimp["telemetry_source"] == "live"
    assert st_reimp["telemetry"]["temp_c"] == 42.0
    assert st_reimp["diagnostics"]["last_live_at"] == 102.0
    db1.close()

    # Case 2: Import-then-live identical frame with NO earlier live telemetry
    db2 = LysEdgeDB(tmp_path / "dup_no_prior.db")
    f_only = sample_records(boot_id="5555555555555555", run_id="only")[1]
    f_only["seq"] = 2
    f_only["data"]["temp_c"] = 43.5
    assert db2.ingest_record(f_only, source="import", now=200.0)["accepted"] is True
    assert db2.get_state(serial_connected=True, now=200.5)["live_status"] == "OFFLINE"
    res2 = db2.ingest_record(f_only, source="live", now=201.0)
    assert res2["accepted"] is False and res2["duplicate"] is True
    st2 = db2.get_state(serial_connected=True, now=202.0)
    assert st2["live_status"] == "ONLINE"
    assert st2["telemetry_source"] == "live"
    assert st2["telemetry"]["temp_c"] == 43.5
    assert st2["diagnostics"]["last_live_at"] == 201.0
    db2.close()

    # Case 3: Out-of-id-order promotion (imported earlier with lower id, then live older frame, then live promotes lower id)
    db3 = LysEdgeDB(tmp_path / "dup_ooo.db")
    fa = sample_records(boot_id="6666666666666666", run_id="ooo")[1]
    fa["seq"] = 2
    fa["data"]["temp_c"] = 50.0
    fb = sample_records(boot_id="6666666666666666", run_id="ooo")[1]
    fb["seq"] = 1
    fb["data"]["temp_c"] = 40.0
    db3.ingest_record(fa, source="import", now=300.0)  # id=1
    db3.ingest_record(fb, source="live", now=301.0)    # id=2
    db3.ingest_record(fa, source="live", now=302.0)    # promotes id=1 to live, received_at=302.0
    st3 = db3.get_state(serial_connected=True, now=303.0)
    assert st3["live_status"] == "ONLINE"
    assert st3["telemetry_source"] == "live"
    assert st3["telemetry"]["temp_c"] == 50.0
    db3.close()

    # Case 4: Opening a pre-migration SQLite DB (missing frames.source column) upgrades cleanly
    legacy_path = tmp_path / "legacy.db"
    conn = sqlite3.connect(str(legacy_path))
    conn.executescript(
        """
        CREATE TABLE runs (
            run_key TEXT PRIMARY KEY, boot_id TEXT NOT NULL, run_id TEXT NOT NULL,
            profile TEXT NOT NULL, source TEXT NOT NULL, started_at REAL NOT NULL,
            updated_at REAL NOT NULL, complete INTEGER NOT NULL DEFAULT 0,
            hw_info_json TEXT, seq_last INTEGER DEFAULT 0, seq_gaps INTEGER DEFAULT 0,
            accepted_frames INTEGER DEFAULT 0
        );
        CREATE TABLE frames (
            id INTEGER PRIMARY KEY AUTOINCREMENT, run_key TEXT NOT NULL, boot_id TEXT NOT NULL,
            run_id TEXT NOT NULL, seq INTEGER NOT NULL, ts_ms INTEGER NOT NULL,
            type TEXT NOT NULL, profile TEXT NOT NULL, classification TEXT NOT NULL,
            data_json TEXT NOT NULL, frame_sha256 TEXT NOT NULL, received_at REAL NOT NULL,
            UNIQUE(boot_id, run_id, seq, frame_sha256)
        );
        CREATE TABLE ingest_diagnostics (
            id INTEGER PRIMARY KEY CHECK (id = 1), accepted_total INTEGER NOT NULL DEFAULT 0,
            duplicate_total INTEGER NOT NULL DEFAULT 0, crc_error_total INTEGER NOT NULL DEFAULT 0,
            parse_error_total INTEGER NOT NULL DEFAULT 0, seq_gap_total INTEGER NOT NULL DEFAULT 0,
            last_live_at REAL
        );
        INSERT INTO ingest_diagnostics (id, accepted_total) VALUES (1, 1);
        INSERT INTO runs (run_key, boot_id, run_id, profile, source, started_at, updated_at, accepted_frames)
        VALUES ('leg:r1', 'leg', 'r1', 'bench', 'import', 10.0, 10.0, 1);
        INSERT INTO frames (run_key, boot_id, run_id, seq, ts_ms, type, profile, classification, data_json, frame_sha256, received_at)
        VALUES ('leg:r1', 'leg', 'r1', 1, 1000, 'telemetry', 'bench', 'measured', '{"temp_c":91.0}', 'deadbeef', 10.0);
        """
    )
    conn.commit()
    conn.close()

    db_leg = LysEdgeDB(legacy_path)
    fl = sample_records(boot_id="leg", run_id="r1")[1]
    fl["seq"] = 2
    fl["data"]["temp_c"] = 44.0
    db_leg.ingest_record(fl, source="live", now=500.0)
    st_leg = db_leg.get_state(serial_connected=True, now=501.0)
    assert st_leg["live_status"] == "ONLINE"
    assert st_leg["telemetry_source"] == "live"
    assert st_leg["telemetry"]["temp_c"] == 44.0
    db_leg.close()

    # Case 5 (R4-01): Direct dict ingest_record + wire-parsed parse_frame_bytes share identical frame_sha256
    db4 = LysEdgeDB(tmp_path / "dup_wire_vs_dict.db")
    f_raw = sample_records(boot_id="7777777777777777", run_id="hash_parity")[1]
    f_raw["seq"] = 1
    f_raw["data"]["temp_c"] = 46.5
    assert db4.ingest_record(f_raw, source="import", now=400.0)["accepted"] is True
    parsed_rec, err = parse_frame_bytes(make_frame(f_raw))
    assert err is None and parsed_rec is not None
    res_wire = db4.ingest_record(parsed_rec, source="live", now=402.0)
    assert res_wire["accepted"] is False and res_wire["duplicate"] is True
    st4 = db4.get_state(serial_connected=True, now=403.0)
    assert st4["live_status"] == "ONLINE"
    assert st4["telemetry_source"] == "live"
    assert st4["telemetry"]["temp_c"] == 46.5
    assert st4["runs"][0]["accepted_frames"] == 1
    assert st4["runs"][0]["seq_gaps"] == 0
    db4.close()


def test_idempotent_reimport_security_and_413(tmp_path: Path):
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

        # 2. Malformed typed import returns 200 with parse_errors (no uncaught 500)
        bad_rec = {**sample_records()[0], "classification": [], "ts_ms": "not_int"}
        req = urllib.request.Request(
            base + "/api/import",
            data=make_frame(bad_rec),
            headers={"Content-Type": "application/x-ndjson"},
            method="POST",
        )
        with urllib.request.urlopen(req) as resp:
            assert resp.status == 200
            body = json.loads(resp.read())
            assert body["stats"]["accepted"] == 0
            assert body["stats"]["parse_errors"] == 1

        # 3. Replayed import must NEVER turn live_status ONLINE
        with urllib.request.urlopen(base + "/api/state") as resp:
            st = json.loads(resp.read())
            assert st["live_status"] == "OFFLINE"
            assert st["telemetry_source"] == "archive"
            assert st["telemetry"]["last_inference_ms"] is None
            assert st["runs"][0]["complete"] is True
            assert st["runs"][0]["intact"] is True

        # 4. Forged Host & Origin refused (403) with zero CORS headers
        for bad_hdrs in [{"Host": "evil.example:80"}, {"Origin": "http://evil.example"}]:
            req = urllib.request.Request(base + "/api/state", headers=bad_hdrs)
            with pytest.raises(urllib.error.HTTPError) as exc:
                urllib.request.urlopen(req)
            assert exc.value.code == 403
            assert "Access-Control-Allow-Origin" not in exc.value.headers

        # 5. Wrong Content-Type refused (415)
        req = urllib.request.Request(
            base + "/api/import", data=b"{}", headers={"Content-Type": "application/json"}, method="POST"
        )
        with pytest.raises(urllib.error.HTTPError) as exc:
            urllib.request.urlopen(req)
        assert exc.value.code == 415

        # 6. Oversized Content-Length (> 16 MiB) refused with HTTP 413
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
        conn.putrequest("POST", "/api/import")
        conn.putheader("Host", f"127.0.0.1:{port}")
        conn.putheader("Content-Type", "application/x-ndjson")
        conn.putheader("Content-Length", str(16 * 1024 * 1024 + 1))
        conn.endheaders()
        resp_413 = conn.getresponse()
        assert resp_413.status == 413
        conn.close()

        # 7. OPTIONS returns 405 with zero CORS headers
        req = urllib.request.Request(base + "/api/state", method="OPTIONS")
        with pytest.raises(urllib.error.HTTPError) as exc:
            urllib.request.urlopen(req)
        assert exc.value.code == 405
        assert "Access-Control-Allow-Origin" not in exc.value.headers
    finally:
        srv.shutdown()
        srv.server_close()
        db.close()


def test_frontend_xss_escaping():
    """Verify app.js escapes HTML special chars in all table/selector render paths (F02)."""
    app_js = (DASH_DIR / "static" / "app.js").read_text()
    assert "function escHtml(" in app_js
    assert "ALLOWED_BADGE_CLASSES" in app_js
    # Verify no unescaped ${b.*} / ${t.*} / ${r.*} / ${k} remains inside innerHTML templates
    assert "<td>${b." not in app_js
    assert "<td>${t." not in app_js
    assert "<td>${k}" not in app_js
    assert 'value="${r.run_key}"' not in app_js
