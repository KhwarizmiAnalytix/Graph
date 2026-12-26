# SPDX-FileCopyrightText: Copyright (c) 2025-2026 XSigma
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR LicenseRef-Commercial

"""Serve the XGraph viewer and talk to the xgraph_viewer process."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import threading
import webbrowser
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any, Optional
from urllib.parse import urlparse

HERE = Path(__file__).resolve().parent
WEB = HERE / "web"
ROOT = HERE.parents[1]


def find_binary(explicit: Optional[str]) -> Optional[Path]:
    """Return the viewer binary from --binary or common build directories."""
    candidates: list[Path] = []
    if explicit:
        candidates.append(Path(explicit))
    candidates.extend(
        [
            ROOT / "build" / "bin" / "xgraph_viewer",
            ROOT / "build_ninja" / "bin" / "xgraph_viewer",
            ROOT / "build" / "bin" / "xgraph_viewer.exe",
            ROOT / "build_ninja" / "bin" / "xgraph_viewer.exe",
        ]
    )
    for path in candidates:
        if path.is_file():
            return path
    return None


class ViewerProcess:
    """Line-oriented JSON bridge to xgraph_viewer --rpc."""

    def __init__(self, binary: Path) -> None:
        self._lock = threading.Lock()
        self._proc = subprocess.Popen(
            [str(binary), "--rpc"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
        )

    def close(self) -> None:
        if self._proc.poll() is None:
            self._proc.terminate()
            try:
                self._proc.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self._proc.kill()

    def command(self, payload: dict[str, Any]) -> dict[str, Any]:
        line = json.dumps(payload, separators=(",", ":"))
        with self._lock:
            if self._proc.stdin is None or self._proc.stdout is None:
                raise RuntimeError("viewer process pipes are closed")
            self._proc.stdin.write(line + "\n")
            self._proc.stdin.flush()
            reply = self._proc.stdout.readline()
        if not reply:
            raise RuntimeError("viewer process exited")
        parsed = json.loads(reply)
        if not isinstance(parsed, dict):
            raise RuntimeError("viewer reply is not a JSON object")
        return parsed


class ViewerHandler(SimpleHTTPRequestHandler):
    """Static GUI plus a small JSON API."""

    viewer: Optional[ViewerProcess] = None
    static_trace: Optional[dict[str, Any]] = None

    def __init__(self, *args: Any, **kwargs: Any) -> None:
        super().__init__(*args, directory=str(WEB), **kwargs)

    def log_message(self, format: str, *args: Any) -> None:
        sys.stderr.write("viewer: " + (format % args) + "\n")

    def do_GET(self) -> None:  # noqa: N802
        path = urlparse(self.path).path
        if path == "/api/hello":
            self._send_json(self._hello())
            return
        super().do_GET()

    def do_POST(self) -> None:  # noqa: N802
        path = urlparse(self.path).path
        if path != "/api/command":
            self.send_error(404, "unknown endpoint")
            return
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length)
        try:
            payload = json.loads(raw.decode("utf-8"))
            if not isinstance(payload, dict):
                raise ValueError("command must be a JSON object")
            self._send_json(self._command(payload))
        except (ValueError, RuntimeError, json.JSONDecodeError) as error:
            self._send_json({"ok": False, "error": str(error)}, status=400)

    def _hello(self) -> dict[str, Any]:
        if self.static_trace is not None:
            return {"ok": True, "trace": self.static_trace}
        if self.viewer is None:
            return {"ok": False, "error": "viewer process is not running"}
        return self.viewer.command({"cmd": "hello"})

    def _command(self, payload: dict[str, Any]) -> dict[str, Any]:
        if self.static_trace is not None:
            return {"ok": False, "error": "this viewer is showing a saved trace"}
        if self.viewer is None:
            return {"ok": False, "error": "viewer process is not running"}
        return self.viewer.command(payload)

    def _send_json(self, payload: dict[str, Any], status: int = 200) -> None:
        body = json.dumps(payload).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", help="path to the xgraph_viewer executable")
    parser.add_argument("--trace", help="open a saved xgraph-trace JSON file")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--no-browser", action="store_true")
    return parser.parse_args(argv)


def main(argv: Optional[list[str]] = None) -> int:
    args = parse_args(sys.argv[1:] if argv is None else argv)
    viewer: Optional[ViewerProcess] = None
    if args.trace:
        trace_path = Path(args.trace)
        ViewerHandler.static_trace = json.loads(trace_path.read_text(encoding="utf-8"))
    else:
        binary = find_binary(args.binary)
        if binary is None:
            sys.stderr.write(
                "xgraph_viewer was not found. Build with examples on, or pass --binary.\n"
            )
            return 1
        viewer = ViewerProcess(binary)
        ViewerHandler.viewer = viewer

    server = ThreadingHTTPServer((args.host, args.port), ViewerHandler)
    url = f"http://{args.host}:{args.port}/"
    print(f"XGraph viewer at {url}")
    if not args.no_browser:
        webbrowser.open(url)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nstopping viewer")
    finally:
        server.server_close()
        if viewer is not None:
            viewer.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
