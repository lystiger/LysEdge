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


def _validate_record_types(obj: dict[str, Any]) -> str | None:
    if obj.get("schema") != "lysedge.v1":
        return "unsupported_schema"
    for req in ("boot_id", "run_id", "seq", "ts_ms", "type", "profile", "classification", "data"):
        if req not in obj:
            return f"missing_field:{req}"
    for sfield, maxlen in (("boot_id", 64), ("run_id", 128), ("type", 64), ("profile", 64)):
        val = obj[sfield]
        if not isinstance(val, str) or not (1 <= len(val) <= maxlen):
            return f"invalid_{sfield}"
    cls = obj["classification"]
    if not isinstance(cls, str) or cls not in ALLOWED_CLASSIFICATIONS:
        return "invalid_classification"
    seq = obj["seq"]
    if not isinstance(seq, int) or isinstance(seq, bool) or seq < 0 or seq > 0xFFFFFFFF:
        return "invalid_seq"
    ts_ms = obj["ts_ms"]
    if not isinstance(ts_ms, int) or isinstance(ts_ms, bool) or ts_ms < 0:
        return "invalid_ts_ms"
    if not isinstance(obj["data"], dict):
        return "invalid_data_not_object"
    return None


def _canonical_frame_sha256(rec: dict[str, Any]) -> str:
    """Deterministic SHA-256 over the full logical record (excluding internal _ keys),
    so direct-dict and wire-parsed ingestion produce identical deduplication identities."""
    canonical = {k: v for k, v in rec.items() if not k.startswith("_")}
    blob = json.dumps(canonical, separators=(",", ":"), sort_keys=True).encode("utf-8")
    return hashlib.sha256(blob).hexdigest()


def parse_frame_bytes(
    raw_line: bytes, *, require_newline: bool = True
) -> tuple[dict[str, Any] | None, str | None]:
    """Parse and CRC-32 verify a single @LYSEDGE JSONL frame.

    Returns (record_dict, error_reason). Ignores non-@LYSEDGE ESP-IDF log lines by returning (None, None).
    Enforces complete newline framing when require_newline=True.
    """
    if len(raw_line) > MAX_LINE_BYTES:
        return None, "line_exceeds_64kb"
    has_nl = raw_line.endswith(b"\n")
    line = raw_line.rstrip(b"\r\n")
    idx = line.find(FRAME_PREFIX)
    if idx < 0:
        return None, None
    if require_newline and not has_nl:
        return None, "unterminated_frame"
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
    verr = _validate_record_types(obj)
    if verr is not None:
        return None, verr
    obj["_frame_sha256"] = _canonical_frame_sha256(obj)
    return obj, None


class LysEdgeDB:
    """Thread-safe SQLite WAL store for LysEdge telemetry, benchmarks, and run history."""

    def __init__(self, db_path: str | Path):
        self.db_path = Path(db_path)
        if str(db_path) != ":memory:":
            self.db_path.parent.mkdir(parents=True, exist_ok=True)
        self._lock = threading.RLock()
        self._conn = sqlite3.connect(str(db_path), check_same_thread=False)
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
                source TEXT NOT NULL DEFAULT 'import',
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
        cols = {r["name"] for r in self._conn.execute("PRAGMA table_info(frames)").fetchall()}
        if "source" not in cols:
            self._conn.execute("ALTER TABLE frames ADD COLUMN source TEXT NOT NULL DEFAULT 'import'")
        self._conn.execute(
            "CREATE INDEX IF NOT EXISTS idx_frames_type_source_recv ON frames(type, source, received_at DESC, id DESC)"
        )
        self._conn.commit()

    def close(self) -> None:
        with self._lock:
            self._conn.close()

    def ingest_record(self, rec: dict[str, Any], source: str = "import", now: float | None = None) -> dict[str, Any]:
        verr = _validate_record_types(rec)
        if verr is not None:
            self.record_error(verr)
            return {"accepted": False, "duplicate": False, "error": verr}

        ts_now = time.time() if now is None else now
        boot_id = rec["boot_id"]
        run_id = rec["run_id"]
        run_key = f"{boot_id}:{run_id}"
        seq = rec["seq"]
        ts_ms = rec["ts_ms"]
        ftype = rec["type"]
        profile = rec["profile"]
        classification = rec["classification"]
        data_json = json.dumps(rec["data"], separators=(",", ":"), sort_keys=True)
        frame_sha = _canonical_frame_sha256(rec)

        with self._lock:
            cur = self._conn.cursor()
            cur.execute(
                "INSERT OR IGNORE INTO runs (run_key, boot_id, run_id, profile, source, started_at, updated_at) "
                "VALUES (?, ?, ?, ?, ?, ?, ?)",
                (run_key, boot_id, run_id, profile, source, ts_now, ts_now),
            )
            try:
                cur.execute(
                    "INSERT INTO frames (run_key, boot_id, run_id, seq, ts_ms, type, profile, classification, source, data_json, frame_sha256, received_at) "
                    "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                    (run_key, boot_id, run_id, seq, ts_ms, ftype, profile, classification, source, data_json, frame_sha, ts_now),
                )
            except sqlite3.IntegrityError:
                cur.execute("UPDATE ingest_diagnostics SET duplicate_total = duplicate_total + 1 WHERE id = 1")
                if source == "live":
                    cur.execute(
                        "UPDATE frames SET source = 'live', received_at = ? "
                        "WHERE boot_id = ? AND run_id = ? AND seq = ? AND frame_sha256 = ?",
                        (ts_now, boot_id, run_id, seq, frame_sha),
                    )
                    cur.execute(
                        "UPDATE ingest_diagnostics SET last_live_at = MAX(COALESCE(last_live_at, ?), ?) WHERE id = 1",
                        (ts_now, ts_now),
                    )
                self._conn.commit()
                return {"accepted": False, "duplicate": True, "run_key": run_key}

            row = cur.execute("SELECT seq_last, accepted_frames FROM runs WHERE run_key = ?", (run_key,)).fetchone()
            gap = 0
            if row and row["accepted_frames"] > 0:
                expected_next = (int(row["seq_last"]) + 1) & 0xFFFFFFFF
                if seq != expected_next:
                    gap = 1

            is_complete = 1 if (ftype == "run_complete" and rec["data"].get("ok") is not False) else 0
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
                    "seq_gap_total = seq_gap_total + ?, last_live_at = MAX(COALESCE(last_live_at, ?), ?) WHERE id = 1",
                    (gap, ts_now, ts_now),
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
        stats: dict[str, Any] = {
            "accepted": 0,
            "duplicates": 0,
            "crc_errors": 0,
            "parse_errors": 0,
            "ignored_logs": 0,
            "runs": set(),
        }
        for raw_line in payload.splitlines(keepends=True):
            rec, err = parse_frame_bytes(raw_line, require_newline=True)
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
            if res.get("accepted"):
                stats["accepted"] += 1
                stats["runs"].add(res["run_key"])
            elif res.get("duplicate"):
                stats["duplicates"] += 1
            else:
                stats["parse_errors"] += 1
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
                comp = bool(d["complete"])
                gaps = int(d["seq_gaps"])
                d["complete"] = comp
                d["intact"] = comp and (gaps == 0)
                d["status"] = "COMPLETE_INTACT" if d["intact"] else ("COMPLETE_WITH_GAPS" if comp else "INCOMPLETE")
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
            parsed = [
                {
                    "seq": f["seq"],
                    "ts_ms": f["ts_ms"],
                    "type": f["type"],
                    "profile": f["profile"],
                    "classification": f["classification"],
                    "data": json.loads(f["data_json"]),
                    "received_at": f["received_at"],
                }
                for f in frames
            ]
            comp = bool(r["complete"])
            gaps = int(r["seq_gaps"])
            intact = comp and (gaps == 0)
            return {
                "run_key": r["run_key"],
                "boot_id": r["boot_id"],
                "run_id": r["run_id"],
                "profile": r["profile"],
                "source": r["source"],
                "started_at": r["started_at"],
                "updated_at": r["updated_at"],
                "complete": comp,
                "intact": intact,
                "status": "COMPLETE_INTACT" if intact else ("COMPLETE_WITH_GAPS" if comp else "INCOMPLETE"),
                "seq_gaps": gaps,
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

            # Isolate LIVE telemetry using per-frame source provenance (never runs.source)
            # so even a same-run archive import can NEVER replace hero telemetry under ONLINE/STALE.
            if live_status in ("ONLINE", "STALE"):
                latest_telem = self._conn.execute(
                    "SELECT data_json, ts_ms, received_at, run_key, source "
                    "FROM frames "
                    "WHERE type = 'telemetry' AND source = 'live' "
                    "ORDER BY received_at DESC, id DESC LIMIT 1"
                ).fetchone()
                telem_source = "live" if latest_telem else "none"
            else:
                latest_telem = self._conn.execute(
                    "SELECT data_json, ts_ms, received_at, run_key, source "
                    "FROM frames "
                    "WHERE type = 'telemetry' "
                    "ORDER BY received_at DESC, id DESC LIMIT 1"
                ).fetchone()
                if not latest_telem:
                    telem_source = "none"
                elif latest_telem["source"] == "import":
                    telem_source = "archive"
                else:
                    telem_source = "live_cached"

            latest_hw = self._conn.execute(
                "SELECT data_json, run_key FROM frames WHERE type = 'hw_info' ORDER BY id DESC LIMIT 1"
            ).fetchone()
            latest_psram = self._conn.execute(
                "SELECT data_json, classification FROM frames WHERE type = 'psram_test' ORDER BY id DESC LIMIT 1"
            ).fetchone()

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
                "telemetry_source": telem_source,
                "telemetry_run_key": latest_telem["run_key"] if latest_telem else None,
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
