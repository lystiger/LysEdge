"""SQLite storage and @LYSEDGE lysedge.v1 JSONL frame parser/validator."""
from __future__ import annotations

import hashlib
import json
import sqlite3
import threading
import time
import zlib
from pathlib import Path
from typing import Any

MAX_LINE_BYTES = 65536
ALLOWED_CLASSIFICATIONS = {"measured", "estimated", "theoretical", "unproven"}
FRAME_PREFIX = b"@LYSEDGE "


def parse_frame_bytes(raw_line: bytes) -> tuple[dict[str, Any] | None, str | None]:
    """Parse and CRC-32 verify a single @LYSEDGE JSONL frame.

    Returns (record_dict, error_reason). Ignores non-@LYSEDGE ESP-IDF log lines by returning (None, None).
    """
    if len(raw_line) > MAX_LINE_BYTES:
        return None, "line_exceeds_64kb"
    line = raw_line.rstrip(b"\r\n")
    idx = line.find(FRAME_PREFIX)
    if idx < 0:
        return None, None
    body = line[idx + len(FRAME_PREFIX) :]
    sep = body.rfind(b"|")
    if sep <= 0 or len(body) - sep - 1 != 8:
        return None, "missing_or_malformed_crc"
    json_bytes = body[:sep]
    crc_hex = body[sep + 1 :]
    try:
        expected_crc = int(crc_hex.decode("ascii"), 16)
    except (UnicodeDecodeError, ValueError):
        return None, "invalid_crc_hex"
    actual_crc = zlib.crc32(json_bytes) & 0xFFFFFFFF
    if actual_crc != expected_crc:
        return None, f"crc_mismatch:{actual_crc:08x}!={expected_crc:08x}"
    try:
        text = json_bytes.decode("utf-8", errors="strict")
        obj = json.loads(text)
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        return None, f"json_error:{type(exc).__name__}"
    if not isinstance(obj, dict):
        return None, "payload_not_object"
    if obj.get("schema") != "lysedge.v1":
        return None, "unsupported_schema"
    for req in ("boot_id", "run_id", "seq", "ts_ms", "type", "profile", "classification", "data"):
        if req not in obj:
            return None, f"missing_field:{req}"
    if obj["classification"] not in ALLOWED_CLASSIFICATIONS:
        return None, f"invalid_classification:{obj['classification']}"
    if not isinstance(obj["seq"], int) or obj["seq"] < 0 or obj["seq"] > 0xFFFFFFFF:
        return None, "invalid_seq"
    obj["_frame_sha256"] = hashlib.sha256(json_bytes).hexdigest()
    return obj, None


class LysEdgeDB:
    """Thread-safe SQLite WAL store for LysEdge telemetry, benchmarks, and run history."""

    def __init__(self, db_path: str | Path):
        self.db_path = Path(db_path)
        self.db_path.parent.mkdir(parents=True, exist_ok=True)
        self._lock = threading.RLock()
        self._conn = sqlite3.connect(str(self.db_path), check_same_thread=False)
        self._conn.row_factory = sqlite3.Row
        with self._lock:
            self._conn.execute("PRAGMA journal_mode=WAL;")
            self._conn.execute("PRAGMA foreign_keys=ON;")
            self._init_schema()

    def _init_schema(self) -> None:
        self._conn.executescript(
            """
            CREATE TABLE IF NOT EXISTS runs (
                run_key TEXT PRIMARY KEY,
                boot_id TEXT NOT NULL,
                run_id TEXT NOT NULL,
                profile TEXT NOT NULL,
                source TEXT NOT NULL,
                started_at REAL NOT NULL,
                updated_at REAL NOT NULL,
                complete INTEGER NOT NULL DEFAULT 0,
                hw_info_json TEXT,
                seq_last INTEGER DEFAULT 0,
                seq_gaps INTEGER DEFAULT 0,
                accepted_frames INTEGER DEFAULT 0
            );

            CREATE TABLE IF NOT EXISTS frames (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                run_key TEXT NOT NULL,
                boot_id TEXT NOT NULL,
                run_id TEXT NOT NULL,
                seq INTEGER NOT NULL,
                ts_ms INTEGER NOT NULL,
                type TEXT NOT NULL,
                profile TEXT NOT NULL,
                classification TEXT NOT NULL,
                data_json TEXT NOT NULL,
                frame_sha256 TEXT NOT NULL,
                received_at REAL NOT NULL,
                UNIQUE(boot_id, run_id, seq, frame_sha256)
            );

            CREATE INDEX IF NOT EXISTS idx_frames_run_type ON frames(run_key, type);
            CREATE INDEX IF NOT EXISTS idx_frames_received ON frames(received_at DESC);

            CREATE TABLE IF NOT EXISTS ingest_diagnostics (
                id INTEGER PRIMARY KEY CHECK (id = 1),
                accepted_total INTEGER NOT NULL DEFAULT 0,
                duplicate_total INTEGER NOT NULL DEFAULT 0,
                crc_error_total INTEGER NOT NULL DEFAULT 0,
                parse_error_total INTEGER NOT NULL DEFAULT 0,
                seq_gap_total INTEGER NOT NULL DEFAULT 0,
                last_live_at REAL
            );
            INSERT OR IGNORE INTO ingest_diagnostics (id) VALUES (1);
            """
        )
        self._conn.commit()

    def close(self) -> None:
        with self._lock:
            self._conn.close()

    def ingest_record(self, rec: dict[str, Any], source: str = "import", now: float | None = None) -> dict[str, Any]:
        ts_now = time.time() if now is None else now
        boot_id = str(rec["boot_id"])
        run_id = str(rec["run_id"])
        run_key = f"{boot_id}:{run_id}"
        seq = int(rec["seq"])
        ftype = str(rec["type"])
        profile = str(rec["profile"])
        classification = str(rec["classification"])
        data_json = json.dumps(rec["data"], separators=(",", ":"), sort_keys=True)
        frame_sha = str(rec.get("_frame_sha256") or hashlib.sha256(data_json.encode("utf-8")).hexdigest())

        with self._lock:
            cur = self._conn.cursor()
            cur.execute(
                "INSERT OR IGNORE INTO runs (run_key, boot_id, run_id, profile, source, started_at, updated_at) "
                "VALUES (?, ?, ?, ?, ?, ?, ?)",
                (run_key, boot_id, run_id, profile, source, ts_now, ts_now),
            )
            try:
                cur.execute(
                    "INSERT INTO frames (run_key, boot_id, run_id, seq, ts_ms, type, profile, classification, data_json, frame_sha256, received_at) "
                    "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                    (run_key, boot_id, run_id, seq, int(rec["ts_ms"]), ftype, profile, classification, data_json, frame_sha, ts_now),
                )
            except sqlite3.IntegrityError:
                cur.execute("UPDATE ingest_diagnostics SET duplicate_total = duplicate_total + 1 WHERE id = 1")
                self._conn.commit()
                return {"accepted": False, "duplicate": True, "run_key": run_key}

            # Detect sequence gap with uint32 wrap awareness
            row = cur.execute("SELECT seq_last, accepted_frames FROM runs WHERE run_key = ?", (run_key,)).fetchone()
            gap = 0
            if row and row["accepted_frames"] > 0:
                expected_next = (int(row["seq_last"]) + 1) & 0xFFFFFFFF
                if seq != expected_next:
                    # Only count forward gap (ignore benign boot wrap 0xFFFFFFFF->0 handled by mask)
                    gap = 1

            is_complete = 1 if ftype == "run_complete" else 0
            hw_json = data_json if ftype == "hw_info" else None

            if hw_json is not None:
                cur.execute(
                    "UPDATE runs SET updated_at = ?, seq_last = ?, seq_gaps = seq_gaps + ?, "
                    "accepted_frames = accepted_frames + 1, hw_info_json = ?, complete = MAX(complete, ?) "
                    "WHERE run_key = ?",
                    (ts_now, seq, gap, hw_json, is_complete, run_key),
                )
            else:
                cur.execute(
                    "UPDATE runs SET updated_at = ?, seq_last = ?, seq_gaps = seq_gaps + ?, "
                    "accepted_frames = accepted_frames + 1, complete = MAX(complete, ?) "
                    "WHERE run_key = ?",
                    (ts_now, seq, gap, is_complete, run_key),
                )

            if source == "live":
                cur.execute(
                    "UPDATE ingest_diagnostics SET accepted_total = accepted_total + 1, "
                    "seq_gap_total = seq_gap_total + ?, last_live_at = ? WHERE id = 1",
                    (gap, ts_now),
                )
            else:
                cur.execute(
                    "UPDATE ingest_diagnostics SET accepted_total = accepted_total + 1, "
                    "seq_gap_total = seq_gap_total + ? WHERE id = 1",
                    (gap,),
                )
            self._conn.commit()
            return {"accepted": True, "duplicate": False, "run_key": run_key, "seq_gap": bool(gap)}

    def record_error(self, error_reason: str) -> None:
        with self._lock:
            if error_reason.startswith("crc_"):
                self._conn.execute("UPDATE ingest_diagnostics SET crc_error_total = crc_error_total + 1 WHERE id = 1")
            else:
                self._conn.execute("UPDATE ingest_diagnostics SET parse_error_total = parse_error_total + 1 WHERE id = 1")
            self._conn.commit()

    def ingest_jsonl_bytes(self, payload: bytes, source: str = "import") -> dict[str, Any]:
        stats = {"accepted": 0, "duplicates": 0, "crc_errors": 0, "parse_errors": 0, "ignored_logs": 0, "runs": set()}
        for raw_line in payload.splitlines(keepends=True):
            rec, err = parse_frame_bytes(raw_line)
            if err is not None:
                self.record_error(err)
                if err.startswith("crc_"):
                    stats["crc_errors"] += 1
                else:
                    stats["parse_errors"] += 1
                continue
            if rec is None:
                stats["ignored_logs"] += 1
                continue
            res = self.ingest_record(rec, source=source)
            if res["accepted"]:
                stats["accepted"] += 1
                stats["runs"].add(res["run_key"])
            elif res["duplicate"]:
                stats["duplicates"] += 1
        stats["runs"] = sorted(stats["runs"])
        return stats

    def list_runs(self) -> list[dict[str, Any]]:
        with self._lock:
            rows = self._conn.execute(
                "SELECT run_key, boot_id, run_id, profile, source, started_at, updated_at, "
                "complete, seq_gaps, accepted_frames, hw_info_json FROM runs ORDER BY updated_at DESC"
            ).fetchall()
            out = []
            for r in rows:
                d = dict(r)
                d["complete"] = bool(d["complete"])
                d["hw_info"] = json.loads(d.pop("hw_info_json")) if d["hw_info_json"] else None
                out.append(d)
            return out

    def get_run_detail(self, run_key: str) -> dict[str, Any] | None:
        with self._lock:
            r = self._conn.execute("SELECT * FROM runs WHERE run_key = ?", (run_key,)).fetchone()
            if not r:
                return None
            frames = self._conn.execute(
                "SELECT seq, ts_ms, type, profile, classification, data_json, received_at "
                "FROM frames WHERE run_key = ? ORDER BY id ASC",
                (run_key,),
            ).fetchall()
            parsed = []
            for f in frames:
                parsed.append(
                    {
                        "seq": f["seq"],
                        "ts_ms": f["ts_ms"],
                        "type": f["type"],
                        "profile": f["profile"],
                        "classification": f["classification"],
                        "data": json.loads(f["data_json"]),
                        "received_at": f["received_at"],
                    }
                )
            return {
                "run_key": r["run_key"],
                "boot_id": r["boot_id"],
                "run_id": r["run_id"],
                "profile": r["profile"],
                "source": r["source"],
                "started_at": r["started_at"],
                "updated_at": r["updated_at"],
                "complete": bool(r["complete"]),
                "seq_gaps": r["seq_gaps"],
                "accepted_frames": r["accepted_frames"],
                "hw_info": json.loads(r["hw_info_json"]) if r["hw_info_json"] else None,
                "frames": parsed,
            }

    def get_state(self, serial_connected: bool = False, serial_port: str | None = None, now: float | None = None) -> dict[str, Any]:
        ts_now = time.time() if now is None else now
        with self._lock:
            diag = dict(self._conn.execute("SELECT * FROM ingest_diagnostics WHERE id = 1").fetchone())
            last_live = diag.get("last_live_at")
            if serial_connected and last_live is not None:
                age = ts_now - float(last_live)
                if age < 5.0:
                    live_status = "ONLINE"
                elif age < 15.0:
                    live_status = "STALE"
                else:
                    live_status = "OFFLINE"
            else:
                live_status = "OFFLINE"

            latest_telem = self._conn.execute(
                "SELECT data_json, ts_ms, received_at, run_key FROM frames WHERE type = 'telemetry' ORDER BY id DESC LIMIT 1"
            ).fetchone()
            latest_hw = self._conn.execute(
                "SELECT data_json, run_key FROM frames WHERE type = 'hw_info' ORDER BY id DESC LIMIT 1"
            ).fetchone()
            latest_psram = self._conn.execute(
                "SELECT data_json, classification FROM frames WHERE type = 'psram_test' ORDER BY id DESC LIMIT 1"
            ).fetchone()

            # Aggregate latest bench_result and tinyml_result frames across all runs
            bench_rows = self._conn.execute(
                "SELECT run_key, profile, classification, data_json, ts_ms FROM frames "
                "WHERE type IN ('bench_result', 'tinyml_result', 'tinyml_scaling', 'psram_test') ORDER BY id ASC"
            ).fetchall()
            results = [
                {
                    "run_key": b["run_key"],
                    "profile": b["profile"],
                    "classification": b["classification"],
                    "ts_ms": b["ts_ms"],
                    "data": json.loads(b["data_json"]),
                }
                for b in bench_rows
            ]

            return {
                "live_status": live_status,
                "serial_connected": serial_connected,
                "serial_port": serial_port,
                "last_live_age_s": round(ts_now - float(last_live), 2) if last_live is not None else None,
                "diagnostics": diag,
                "telemetry": json.loads(latest_telem["data_json"]) if latest_telem else None,
                "hw_info": json.loads(latest_hw["data_json"]) if latest_hw else None,
                "psram_test": json.loads(latest_psram["data_json"]) if latest_psram else None,
                "results": results,
                "runs": self.list_runs(),
            }
