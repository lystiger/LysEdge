#!/usr/bin/env python3
"""USB-Serial/JTAG JSONL telemetry collector & benchmark runner for LysEdge."""
from __future__ import annotations

import argparse
import datetime as dt
import json
import sys
import threading
import time
from pathlib import Path

from db import LysEdgeDB, MAX_LINE_BYTES, parse_frame_bytes


def open_esp32s3_serial(port: str, baud: int = 115200, timeout: float = 0.25):
    """Open ESP32-S3 native USB-Serial/JTAG without holding CHIP_PU in reset via DTR/RTS."""
    import serial  # type: ignore

    ser = serial.Serial()
    ser.port = port
    ser.baudrate = baud
    ser.timeout = timeout
    ser.rtscts = False
    ser.dsrdtr = False
    ser.dtr = False
    ser.rts = False
    ser.open()
    ser.dtr = False
    ser.rts = False
    return ser


class SerialCollectorThread(threading.Thread):
    """Non-blocking background serial ingestion thread resilient to disconnect/busy errors."""

    def __init__(self, port: str, db: LysEdgeDB, baud: int = 115200, raw_log: Path | None = None):
        super().__init__(daemon=True)
        self.port = port
        self.baud = baud
        self.db = db
        self.raw_log = raw_log
        self._stop = threading.Event()
        self.connected = False
        self.last_error: str | None = None

    def stop(self) -> None:
        self._stop.set()

    def run(self) -> None:
        try:
            import serial  # type: ignore  # noqa: F401
        except ImportError:
            self.last_error = "pyserial_not_installed"
            return

        buf = bytearray()
        while not self._stop.is_set():
            ser = None
            try:
                ser = open_esp32s3_serial(self.port, self.baud, timeout=0.25)
                self.connected = True
                self.last_error = None
                while not self._stop.is_set():
                    chunk = ser.read(4096)
                    if not chunk:
                        continue
                    if self.raw_log:
                        with self.raw_log.open("ab") as f:
                            f.write(chunk)
                    buf.extend(chunk)
                    while b"\n" in buf:
                        nl = buf.index(b"\n")
                        line = bytes(buf[: nl + 1])
                        del buf[: nl + 1]
                        rec, err = parse_frame_bytes(line, require_newline=True)
                        if err:
                            self.db.record_error(err)
                        elif rec:
                            self.db.ingest_record(rec, source="live")
                    if len(buf) > MAX_LINE_BYTES:
                        buf.clear()
                        self.db.record_error("line_exceeds_64kb")
            except Exception as exc:
                self.connected = False
                self.last_error = str(exc)
                buf.clear()
                self._stop.wait(1.0)
            finally:
                self.connected = False
                if ser is not None:
                    try:
                        ser.close()
                    except Exception:
                        pass


def run_cli_capture(port: str, command: str | None, out_path: Path, db_path: Path | None, timeout_s: float) -> int:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    db = LysEdgeDB(db_path) if db_path else None
    utc_start = dt.datetime.now(dt.timezone.utc).isoformat()
    t0 = time.monotonic()
    cmd_sent_s: float | None = None
    completed = False
    accepted = 0
    crc_errs = 0
    frame_timings: list[dict] = []

    with open_esp32s3_serial(port, 115200, timeout=0.25) as ser, out_path.open("wb") as fout:
        time.sleep(0.4)
        ser.reset_input_buffer()
        if command:
            ser.write((command.strip() + "\n").encode("utf-8"))
            ser.flush()
            cmd_sent_s = round(time.monotonic() - t0, 4)

        buf = bytearray()
        while (time.monotonic() - t0) < timeout_s:
            chunk = ser.read(4096)
            if not chunk:
                continue
            fout.write(chunk)
            fout.flush()
            buf.extend(chunk)
            while b"\n" in buf:
                nl = buf.index(b"\n")
                line = bytes(buf[: nl + 1])
                del buf[: nl + 1]
                now_mono = time.monotonic()
                rec, err = parse_frame_bytes(line, require_newline=True)
                if err:
                    crc_errs += 1
                    if db:
                        db.record_error(err)
                elif rec:
                    accepted += 1
                    if db:
                        db.ingest_record(rec, source="live")
                    suite_or_model = rec["data"].get("suite") or rec["data"].get("model") or rec["type"]
                    frame_timings.append(
                        {
                            "seq": rec["seq"],
                            "type": rec["type"],
                            "tag": suite_or_model,
                            "boot_id": rec["boot_id"],
                            "run_id": rec["run_id"],
                            "device_ts_ms": rec["ts_ms"],
                            "host_elapsed_s": round(now_mono - t0, 4),
                            "host_utc": dt.datetime.now(dt.timezone.utc).isoformat(),
                        }
                    )
                    print(f"[{rec['type']}] seq={rec['seq']} class={rec['classification']} t={now_mono-t0:.2f}s", flush=True)
                    if rec["type"] == "run_complete":
                        completed = True
            if completed:
                break
            if len(buf) > MAX_LINE_BYTES:
                buf.clear()
                crc_errs += 1

    elapsed_s = round(time.monotonic() - t0, 4)
    utc_end = dt.datetime.now(dt.timezone.utc).isoformat()
    timing_path = out_path.with_suffix(".host_timing.json")
    timing_doc = {
        "raw_file": out_path.name,
        "port": port,
        "command": command,
        "utc_start": utc_start,
        "utc_end": utc_end,
        "command_sent_offset_s": cmd_sent_s,
        "host_elapsed_s": elapsed_s,
        "completed": completed,
        "accepted_frames": accepted,
        "errors": crc_errs,
        "frames": frame_timings,
    }
    timing_path.write_text(json.dumps(timing_doc, indent=2) + "\n")

    if db:
        db.close()
    print(f"CAPTURE_DONE completed={completed} accepted={accepted} errors={crc_errs} elapsed_s={elapsed_s:.2f}")
    return 0 if (completed or command is None) else 1


def main() -> int:
    p = argparse.ArgumentParser(description="LysEdge USB-Serial JSONL Collector")
    p.add_argument("--port", default="/dev/ttyACM0")
    p.add_argument("--command", default=None, help="Optional interactive firmware command to send")
    p.add_argument("--out", required=True, help="Output raw JSONL path")
    p.add_argument("--db", default=None, help="Optional SQLite DB to also ingest into")
    p.add_argument("--timeout", type=float, default=180.0)
    args = p.parse_args()
    return run_cli_capture(args.port, args.command, Path(args.out), Path(args.db) if args.db else None, args.timeout)


if __name__ == "__main__":
    sys.exit(main())
