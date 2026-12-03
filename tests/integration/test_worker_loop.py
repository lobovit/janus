import socket
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from janus_harness import Janus, free_port

try:
    from h2.config import H2Configuration
    from h2.connection import H2Connection
    from h2.events import DataReceived, ResponseReceived, StreamEnded
except ImportError:  # pragma: no cover - dependency is optional for local runs
    H2Connection = None


class _SlowHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    delay = 0.6

    def do_GET(self):
        time.sleep(self.delay)
        body = b"slow-upstream"
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        return


class _Upstream(ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        return


def http1_get(port):
    with socket.create_connection(("127.0.0.1", port), timeout=5) as sock:
        sock.settimeout(5)
        sock.sendall(
            b"GET / HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n"
        )
        data = bytearray()
        while True:
            chunk = sock.recv(65535)
            if not chunk:
                break
            data.extend(chunk)
    text = bytes(data)
    status = int(text.split(b" ", 2)[1])
    body = text.split(b"\r\n\r\n", 1)[1]
    return status, body


def h2_get(port):
    with socket.create_connection(("127.0.0.1", port), timeout=5) as sock:
        sock.settimeout(5)
        connection = H2Connection(
            config=H2Configuration(client_side=True, header_encoding="utf-8")
        )
        connection.initiate_connection()
        sock.sendall(connection.data_to_send())
        connection.send_headers(
            1,
            [
                (":method", "GET"),
                (":scheme", "http"),
                (":authority", f"127.0.0.1:{port}"),
                (":path", "/"),
            ],
            end_stream=True,
        )
        sock.sendall(connection.data_to_send())
        status = None
        body = bytearray()
        ended = False
        while not ended:
            data = sock.recv(65535)
            if not data:
                break
            for event in connection.receive_data(data):
                if isinstance(event, ResponseReceived):
                    status = int(dict(event.headers)[":status"])
                elif isinstance(event, DataReceived):
                    body.extend(event.data)
                    connection.acknowledge_received_data(
                        event.flow_controlled_length, event.stream_id
                    )
                elif isinstance(event, StreamEnded):
                    ended = True
            pending = connection.data_to_send()
            if pending:
                sock.sendall(pending)
        return status, bytes(body)


def run_concurrently(functions):
    barrier = threading.Barrier(len(functions))
    results = [None] * len(functions)

    def runner(index, function):
        barrier.wait()
        results[index] = function()

    threads = [
        threading.Thread(target=runner, args=(index, function), daemon=True)
        for index, function in enumerate(functions)
    ]
    started = time.monotonic()
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join(timeout=5)
    return time.monotonic() - started, results


class WorkerLoopTests(unittest.TestCase):
    def _upstream(self):
        upstream = _Upstream(("127.0.0.1", 0), _SlowHandler)
        thread = threading.Thread(target=upstream.serve_forever, daemon=True)
        thread.start()
        return upstream, thread

    def test_http1_connections_share_one_worker(self):
        upstream, thread = self._upstream()
        port = free_port()
        config = (
            "{\n"
            "    workers 1\n"
            "}\n"
            f":{port} {{\n"
            f"    reverse_proxy 127.0.0.1:{upstream.server_address[1]}\n"
            f"}}\n"
        )
        try:
            with Janus(config, [port]):
                elapsed, results = run_concurrently(
                    [lambda: http1_get(port), lambda: http1_get(port)]
                )
                self.assertEqual(results, [(200, b"slow-upstream")] * 2)
                self.assertLess(elapsed, 1.0)
        finally:
            upstream.shutdown()
            upstream.server_close()
            thread.join(timeout=5)

    @unittest.skipIf(H2Connection is None, "the h2 package is required for HTTP/2 tests")
    def test_h2_connections_share_one_worker(self):
        upstream, thread = self._upstream()
        port = free_port()
        config = (
            "{\n"
            "    workers 1\n"
            "}\n"
            f":{port} {{\n"
            f"    reverse_proxy 127.0.0.1:{upstream.server_address[1]}\n"
            f"}}\n"
        )
        try:
            with Janus(config, [port]):
                elapsed, results = run_concurrently(
                    [lambda: h2_get(port), lambda: h2_get(port)]
                )
                self.assertEqual(results, [(200, b"slow-upstream")] * 2)
                self.assertLess(elapsed, 1.0)
        finally:
            upstream.shutdown()
            upstream.server_close()
            thread.join(timeout=5)


if __name__ == "__main__":
    unittest.main()
