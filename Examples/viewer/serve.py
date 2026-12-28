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
WATCH_PATH = "/api/watch"
WATCH_KEEPALIVE_SECONDS = 1.0
WATCH_CLOSE_GRACE_SECONDS = 2.0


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


class ViewerLifecycle:
    """Stop the HTTP server after the last viewer page disconnects."""

    def __init__(self, server: ThreadingHTTPServer) -> None:
        self._server = server
        self._lock = threading.Lock()
        self._clients = 0
        self._seen_client = False
        self._timer: Optional[threading.Timer] = None
        self._stop = threading.Event()

    @property
    def stopped(self) -> threading.Event:
        return self._stop

    def connected(self) -> None:
        with self._lock:
            self._clients += 1
            self._seen_client = True
            self._cancel_timer()

    def disconnected(self) -> None:
        with self._lock:
            self._clients = max(0, self._clients - 1)
            if self._clients == 0 and self._seen_client and not self._stop.is_set():
                self._cancel_timer()
                self._timer = threading.Timer(
                    WATCH_CLOSE_GRACE_SECONDS, self._shutdown_if_idle
                )
                self._timer.daemon = True
                self._timer.start()

    def cancel(self) -> None:
        self._stop.set()
        with self._lock:
            self._cancel_timer()

    def _cancel_timer(self) -> None:
        if self._timer is not None:
            self._timer.cancel()
            self._timer = None

    def _shutdown_if_idle(self) -> None:
        with self._lock:
            if self._clients != 0 or self._stop.is_set():
                return
            self._timer = None
        print("viewer closed", flush=True)
        self._server.shutdown()


class ViewerHTTPServer(ThreadingHTTPServer):
    """HTTP server that treats a closed viewer page as a normal disconnect."""

    def handle_error(self, request: Any, client_address: Any) -> None:
        error = sys.exc_info()[1]
        if isinstance(
            error, (BrokenPipeError, ConnectionResetError, ConnectionAbortedError)
        ):
            return
        super().handle_error(request, client_address)


class ViewerHandler(SimpleHTTPRequestHandler):
    """Static GUI plus a small JSON API."""

    viewer: Optional[ViewerProcess] = None
    static_trace: Optional[dict[str, Any]] = None
    lifecycle: Optional[ViewerLifecycle] = None

    def __init__(self, *args: Any, **kwargs: Any) -> None:
        super().__init__(*args, directory=str(WEB), **kwargs)

    def log_message(self, format: str, *args: Any) -> None:
        sys.stderr.write("viewer: " + (format % args) + "\n")

    def do_GET(self) -> None:
        path = urlparse(self.path).path
        if path == "/api/hello":
            self._send_json(self._hello())
            return
        if path == WATCH_PATH:
            self._watch()
            return
        super().do_GET()

    def do_POST(self) -> None:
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

    def _watch(self) -> None:
        lifecycle = self.lifecycle
        if lifecycle is None:
            self.send_error(503, "viewer lifecycle is not running")
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "keep-alive")
        self.end_headers()
        self.close_connection = True
        lifecycle.connected()
        try:
            while not lifecycle.stopped.wait(WATCH_KEEPALIVE_SECONDS):
                self.wfile.write(b": keepalive\n\n")
                self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError, OSError):
            pass
        finally:
            lifecycle.disconnected()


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
                "xgraph_viewer was not found. "
                "Build with examples on, or pass --binary.\n"
            )
            return 1
        viewer = ViewerProcess(binary)
        ViewerHandler.viewer = viewer

    server = ViewerHTTPServer((args.host, args.port), ViewerHandler)
    lifecycle = ViewerLifecycle(server)
    ViewerHandler.lifecycle = lifecycle
    url = f"http://{args.host}:{args.port}/"
    print(f"XGraph viewer at {url}", flush=True)
    if not args.no_browser:
        webbrowser.open(url)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nstopping viewer")
    finally:
        lifecycle.cancel()
        server.server_close()
        if viewer is not None:
            viewer.close()
        ViewerHandler.lifecycle = None
    return 0


if __name__ == "__main__":
    sys.exit(main())
