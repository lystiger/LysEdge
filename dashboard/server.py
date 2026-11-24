#!/usr/bin/env python3
"""Local-only (127.0.0.1 IPv4) LysEdge telemetry & benchmark dashboard server."""
from __future__ import annotations

import argparse
import json
import signal
import socket
import sys
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

from collector import SerialCollectorThread
from db import LysEdgeDB

STATIC_DIR = Path(__file__).resolve().parent / "static"
MAX_IMPORT_BYTES = 16 * 1024 * 1024


class IPv4LoopbackHTTPServer(ThreadingHTTPServer):
    address_family = socket.AF_INET
    allow_reuse_address = True

    def __init__(self, port: int, db: LysEdgeDB, collector: SerialCollectorThread | None):
        self.db = db
        self.collector = collector
        super().__init__(("127.0.0.1", port), LysEdgeHandler)


class LysEdgeHandler(BaseHTTPRequestHandler):
    server: IPv4LoopbackHTTPServer

    def log_message(self, format: str, *args) -> None:
        return  # quiet by default

    def _validate_host_origin(self) -> bool:
        port = self.server.server_address[1]
        allowed_hosts = {f"127.0.0.1:{port}", f"localhost:{port}"}
        host = self.headers.get("Host", "")
        if host not in allowed_hosts:
            self._send_json(HTTPStatus.FORBIDDEN, {"error": "forbidden_host"})
            return False
        origin = self.headers.get("Origin")
        if origin is not None:
            allowed_origins = {f"http://127.0.0.1:{port}", f"http://localhost:{port}"}
            if origin not in allowed_origins:
                self._send_json(HTTPStatus.FORBIDDEN, {"error": "forbidden_origin"})
                return False
        return True

    def _send_json(self, status: int, obj: dict) -> None:
        body = json.dumps(obj, separators=(",", ":")).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        self.wfile.write(body)

    def _send_file(self, path: Path, content_type: str) -> None:
        if not path.is_file():
            self._send_json(HTTPStatus.NOT_FOUND, {"error": "not_found"})
            return
        body = path.read_bytes()
        self.send_response(HTTPStatus.OK)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()
        self.wfile.write(body)

    def do_OPTIONS(self) -> None:
        # Zero CORS headers on any response
        self.send_response(HTTPStatus.METHOD_NOT_ALLOWED)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_GET(self) -> None:
        if not self._validate_host_origin():
            return
        parsed = urlparse(self.path)
        p = parsed.path

        if p == "/":
            self._send_file(STATIC_DIR / "index.html", "text/html; charset=utf-8")
            return
        if p == "/style.css":
            self._send_file(STATIC_DIR / "style.css", "text/css; charset=utf-8")
            return
        if p == "/app.js":
            self._send_file(STATIC_DIR / "app.js", "application/javascript; charset=utf-8")
            return
        if p == "/api/state":
            col = self.server.collector
            state = self.server.db.get_state(
                serial_connected=bool(col and col.connected),
                serial_port=col.port if col else None,
            )
            self._send_json(HTTPStatus.OK, state)
            return
        if p == "/api/runs":
            self._send_json(HTTPStatus.OK, {"runs": self.server.db.list_runs()})
            return
        if p == "/api/run":
            qs = parse_qs(parsed.query)
            rk = qs.get("key", [""])[0]
            detail = self.server.db.get_run_detail(rk) if rk else None
            if detail is None:
                self._send_json(HTTPStatus.NOT_FOUND, {"error": "run_not_found"})
                return
            self._send_json(HTTPStatus.OK, detail)
            return

        self._send_json(HTTPStatus.NOT_FOUND, {"error": "not_found"})

    def do_POST(self) -> None:
        if not self._validate_host_origin():
            return
        parsed = urlparse(self.path)
        if parsed.path != "/api/import":
            self._send_json(HTTPStatus.NOT_FOUND, {"error": "not_found"})
            return
        ctype = (self.headers.get("Content-Type") or "").split(";", 1)[0].strip().lower()
        if ctype not in {"text/plain", "application/x-ndjson", "application/octet-stream"}:
            self._send_json(HTTPStatus.UNSUPPORTED_MEDIA_TYPE, {"error": "unsupported_content_type"})
            return
        try:
            clen = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            self._send_json(HTTPStatus.BAD_REQUEST, {"error": "invalid_content_length"})
            return
        if clen <= 0:
            self._send_json(HTTPStatus.BAD_REQUEST, {"error": "empty_body"})
            return
        if clen > MAX_IMPORT_BYTES:
            self._send_json(HTTPStatus.REQUEST_ENTITY_TOO_LARGE, {"error": "body_exceeds_16mb"})
            return
        payload = self.rfile.read(clen)
        try:
            stats = self.server.db.ingest_jsonl_bytes(payload, source="import")
        except Exception as exc:
            self._send_json(HTTPStatus.BAD_REQUEST, {"error": f"ingest_failed:{type(exc).__name__}"})
            return
        self._send_json(HTTPStatus.OK, {"ok": True, "stats": stats})


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="LysEdge Local Dashboard (127.0.0.1 only)")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--db", default="dashboard/data/lysedge.db")
    parser.add_argument("--serial", default=None, help="Optional live USB-Serial device (e.g. /dev/ttyACM0)")
    parser.add_argument("--import-file", action="append", default=[], help="Optional raw JSONL file(s) to pre-import")
    args = parser.parse_args(argv)

    db = LysEdgeDB(args.db)
    for fp in args.import_file:
        path = Path(fp)
        if path.is_file():
            db.ingest_jsonl_bytes(path.read_bytes(), source="import")

    collector = None
    if args.serial:
        collector = SerialCollectorThread(args.serial, db)
        collector.start()

    srv = IPv4LoopbackHTTPServer(args.port, db, collector)
    actual_port = srv.server_address[1]
    print(f"http://127.0.0.1:{actual_port}/", flush=True)

    def _handle_sig(_sig, _frame):
        raise KeyboardInterrupt

    signal.signal(signal.SIGINT, _handle_sig)
    signal.signal(signal.SIGTERM, _handle_sig)

    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()
        if collector:
            collector.stop()
        db.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
