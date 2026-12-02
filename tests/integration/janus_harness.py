"""Black-box harness for Janus integration tests.

The harness starts the real Janus binary with a temporary config, waits for the
requested listeners, and guarantees cleanup. It uses only the Python standard
library so the HTTP/1.1, proxy and admin suites run without extra packages.
"""

import os
import socket
import subprocess
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def binary_path():
    override = os.environ.get("JANUS_BIN")
    if override:
        return Path(override)
    names = ("janus.exe", "janus") if os.name == "nt" else ("janus",)
    for profile in ("debug", "release"):
        for name in names:
            candidate = ROOT / "build" / profile / name
            if candidate.exists():
                return candidate
    raise RuntimeError("Janus binary not found; run `make` first or set JANUS_BIN")


def free_port(host="127.0.0.1"):
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind((host, 0))
        return sock.getsockname()[1]


def wait_port(port, process, timeout=5.0, host="127.0.0.1"):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError(f"Janus exited early with code {process.returncode}")
        try:
            with socket.create_connection((host, port), timeout=0.2):
                return
        except OSError:
            time.sleep(0.05)
    raise RuntimeError(f"Janus did not listen on {host}:{port} within {timeout}s")


class Janus:
    def __init__(self, config, ports, timeout=5.0):
        self.config = config
        self.ports = list(ports)
        self.timeout = timeout
        self.tempdir = None
        self.process = None
        self.log_file = None
        self.log_path = None
        self.log_snapshot = ""

    def __enter__(self):
        self.tempdir = tempfile.TemporaryDirectory(prefix="janus-integration-")
        config_path = Path(self.tempdir.name) / "Caddyfile"
        config_path.write_text(self.config, encoding="utf-8")
        self.log_path = Path(self.tempdir.name) / "janus.log"
        self.log_file = self.log_path.open("w", encoding="utf-8")
        self.process = subprocess.Popen(
            [str(binary_path()), "run", "--config", str(config_path)],
            cwd=str(ROOT),
            stdout=self.log_file,
            stderr=subprocess.STDOUT,
        )
        try:
            for port in self.ports:
                wait_port(port, self.process, self.timeout)
        except Exception:
            self._stop()
            raise RuntimeError(self.log_text())
        return self

    def __exit__(self, exc_type, exc, traceback):
        try:
            self._stop()
        finally:
            if exc_type is not None and self.log_file is not None:
                message = self.log_text()
                if message:
                    print(f"\n--- janus.log ---\n{message}\n--- end log ---")
        return False

    def _stop(self):
        if self.process is not None and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=5)
        if self.log_file is not None:
            self.log_file.close()
            self.log_file = None
        self.log_snapshot = self._read_log()
        if self.tempdir is not None:
            self.tempdir.cleanup()
            self.tempdir = None

    def _read_log(self):
        if self.log_path is None or not self.log_path.exists():
            return ""
        try:
            return self.log_path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            return ""

    def log_text(self):
        return self.log_snapshot or self._read_log()
