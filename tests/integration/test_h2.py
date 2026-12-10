import socket
import threading
import time
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from janus_harness import Janus, free_port

try:
    from h2.config import H2Configuration
    from h2.connection import H2Connection
    from h2.events import DataReceived, ResponseReceived, StreamEnded, TrailersReceived
except ImportError:  # pragma: no cover - dependency is optional for local runs
    H2Connection = None


def read_h2_response(sock, connection):
    status = None
    body = bytearray()
    trailers = {}
    ended = False
    while not ended:
        try:
            data = sock.recv(65535)
        except socket.timeout:
            raise AssertionError(
                f"h2 response timeout: status={status} body={len(body)} "
                f"trailers={len(trailers)}"
            ) from None
        if not data:
            break
        events = connection.receive_data(data)
        for event in events:
            if isinstance(event, ResponseReceived):
                status = int(dict(event.headers)[":status"])
            elif isinstance(event, DataReceived):
                body.extend(event.data)
                connection.acknowledge_received_data(
                    event.flow_controlled_length, event.stream_id
                )
            elif isinstance(event, TrailersReceived):
                trailers = dict(event.headers)
            elif isinstance(event, StreamEnded):
                ended = True
        pending = connection.data_to_send()
        if pending:
            sock.sendall(pending)
    return ended, status, bytes(body), trailers


def h2_request(port, method="GET", path="/", body=None, fragment=0):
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
                (":method", method),
                (":scheme", "http"),
                (":authority", f"127.0.0.1:{port}"),
                (":path", path),
            ],
            end_stream=not body,
        )
        if body:
            offset = 0
            while offset < len(body):
                chunk = min(16384, len(body) - offset)
                connection.send_data(
                    1, body[offset : offset + chunk], end_stream=offset + chunk == len(body)
                )
                offset += chunk
        payload = connection.data_to_send()
        if fragment:
            for offset in range(0, len(payload), fragment):
                sock.sendall(payload[offset : offset + fragment])
        else:
            sock.sendall(payload)

        return read_h2_response(sock, connection)


def h2_get(port, path="/"):
    return h2_request(port, path=path)


def send_body_flow_controlled(sock, connection, body, stream_id=1):
    offset = 0
    while offset < len(body):
        window = connection.local_flow_control_window(stream_id)
        if window <= 0:
            data = sock.recv(65535)
            if not data:
                return False
            connection.receive_data(data)
            pending = connection.data_to_send()
            if pending:
                sock.sendall(pending)
            continue
        chunk = min(window, 16384, len(body) - offset)
        connection.send_data(
            stream_id,
            body[offset : offset + chunk],
            end_stream=offset + chunk == len(body),
        )
        sock.sendall(connection.data_to_send())
        offset += chunk
    return True


class _UpstreamHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    delay = 0.0

    def do_GET(self):
        if self.delay:
            time.sleep(self.delay)
        body = b"async-upstream"
        if getattr(self, "large", False):
            body = b"y" * 196608
        self.send_response(200)
        if getattr(self, "trailers", False):
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            self.wfile.write(b"5\r\nhello\r\n0\r\nX-Trailer: yes\r\n\r\n")
            return
        if getattr(self, "chunked", False):
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            self.wfile.write(b"5\r\nhello\r\n0\r\n\r\n")
            return
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        remaining = length
        while remaining:
            chunk = self.rfile.read(min(remaining, 65536))
            if not chunk:
                break
            remaining -= len(chunk)
        body = str(length - remaining).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        return


class _SlowUpstreamHandler(_UpstreamHandler):
    delay = 0.5


class _ChunkedUpstreamHandler(_UpstreamHandler):
    chunked = True


class _LargeUpstreamHandler(_UpstreamHandler):
    large = True


class _TrailersUpstreamHandler(_UpstreamHandler):
    trailers = True


class _UpstreamServer(ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        return


@unittest.skipIf(H2Connection is None, "the h2 package is required for HTTP/2 tests")
class H2Tests(unittest.TestCase):
    def test_h2c_respond(self):
        port = free_port()
        config = f':{port} {{\n    respond "h2c" 200\n}}\n'
        with Janus(config, [port]):
            ended, status, body, trailers = h2_get(port)
            self.assertTrue(ended)
            self.assertEqual(status, 200)
            self.assertEqual(body, b"h2c")

    def test_h2c_reuses_one_connection_beyond_stream_limit(self):
        port = free_port()
        config = f':{port} {{\n    respond "h2c" 200\n}}\n'
        with Janus(config, [port]):
            with socket.create_connection(("127.0.0.1", port), timeout=5) as sock:
                sock.settimeout(5)
                connection = H2Connection(
                    config=H2Configuration(client_side=True, header_encoding="utf-8")
                )
                connection.initiate_connection()
                sock.sendall(connection.data_to_send())
                for index in range(120):
                    stream_id = 1 + index * 2
                    connection.send_headers(
                        stream_id,
                        [
                            (":method", "GET"),
                            (":scheme", "http"),
                            (":authority", f"127.0.0.1:{port}"),
                            (":path", "/"),
                        ],
                        end_stream=True,
                    )
                    sock.sendall(connection.data_to_send())
                    ended, status, body, trailers = read_h2_response(sock, connection)
                    self.assertTrue(ended, f"stream {stream_id} did not end")
                    self.assertEqual(status, 200)
                    self.assertEqual(body, b"h2c")
                    self.assertEqual(trailers, {})

    def test_h2c_accepts_request_trailers(self):
        port = free_port()
        config = f':{port} {{\n    respond "trailers-ok" 200\n}}\n'
        with Janus(config, [port]):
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
                        (":method", "POST"),
                        (":scheme", "http"),
                        (":authority", f"127.0.0.1:{port}"),
                        (":path", "/"),
                    ],
                    end_stream=False,
                )
                connection.send_data(1, b"body", end_stream=False)
                connection.send_headers(1, [("x-trailer", "ok")], end_stream=True)
                sock.sendall(connection.data_to_send())
                ended, status, body, trailers = read_h2_response(sock, connection)
                self.assertTrue(ended)
                self.assertEqual(status, 200)
                self.assertEqual(body, b"trailers-ok")
                self.assertEqual(trailers, {})

    def test_h2c_reverse_proxy(self):
        upstream = _UpstreamServer(("127.0.0.1", 0), _UpstreamHandler)
        thread = threading.Thread(target=upstream.serve_forever, daemon=True)
        thread.start()
        port = free_port()
        upstream_port = upstream.server_address[1]
        config = (
            f":{port} {{\n"
            f"    reverse_proxy 127.0.0.1:{upstream_port}\n"
            f"}}\n"
        )
        try:
            with Janus(config, [port]):
                ended, status, body, trailers = h2_get(port)
                self.assertTrue(ended)
                self.assertEqual(status, 200)
                self.assertEqual(body, b"async-upstream")
        finally:
            upstream.shutdown()
            upstream.server_close()
            thread.join(timeout=5)

    def test_h2c_reverse_proxy_chunked(self):
        upstream = _UpstreamServer(("127.0.0.1", 0), _ChunkedUpstreamHandler)
        thread = threading.Thread(target=upstream.serve_forever, daemon=True)
        thread.start()
        port = free_port()
        upstream_port = upstream.server_address[1]
        config = (
            f":{port} {{\n"
            f"    reverse_proxy 127.0.0.1:{upstream_port}\n"
            f"}}\n"
        )
        try:
            with Janus(config, [port]):
                ended, status, body, trailers = h2_get(port)
                self.assertTrue(ended)
                self.assertEqual(status, 200)
                self.assertEqual(body, b"hello")
        finally:
            upstream.shutdown()
            upstream.server_close()
            thread.join(timeout=5)

    def test_h2c_reverse_proxy_large_post(self):
        upstream = _UpstreamServer(("127.0.0.1", 0), _UpstreamHandler)
        thread = threading.Thread(target=upstream.serve_forever, daemon=True)
        thread.start()
        port = free_port()
        upstream_port = upstream.server_address[1]
        config = (
            f":{port} {{\n"
            f"    reverse_proxy 127.0.0.1:{upstream_port}\n"
            f"}}\n"
        )
        payload = b"x" * 60000
        try:
            with Janus(config, [port]):
                ended, status, body, trailers = h2_request(port, method="POST", path="/upload", body=payload)
                self.assertTrue(ended)
                self.assertEqual(status, 200)
                self.assertEqual(body, b"60000")
        finally:
            upstream.shutdown()
            upstream.server_close()
            thread.join(timeout=5)
    def test_h2c_reverse_proxy_large_response(self):
        upstream = _UpstreamServer(("127.0.0.1", 0), _LargeUpstreamHandler)
        thread = threading.Thread(target=upstream.serve_forever, daemon=True)
        thread.start()
        port = free_port()
        upstream_port = upstream.server_address[1]
        config = (
            f":{port} {{\n"
            f"    reverse_proxy 127.0.0.1:{upstream_port}\n"
            f"}}\n"
        )
        try:
            with Janus(config, [port]):
                ended, status, body, trailers = h2_get(port)
                self.assertTrue(ended)
                self.assertEqual(status, 200)
                self.assertEqual(len(body), 196608)
                self.assertEqual(body, b"y" * 196608)
        finally:
            upstream.shutdown()
            upstream.server_close()
            thread.join(timeout=5)

    def test_h2c_reverse_proxy_trailers(self):
        upstream = _UpstreamServer(("127.0.0.1", 0), _TrailersUpstreamHandler)
        thread = threading.Thread(target=upstream.serve_forever, daemon=True)
        thread.start()
        port = free_port()
        upstream_port = upstream.server_address[1]
        config = (
            f":{port} {{\n"
            f"    reverse_proxy 127.0.0.1:{upstream_port}\n"
            f"}}\n"
        )
        try:
            with Janus(config, [port]):
                ended, status, body, trailers = h2_get(port)
                self.assertTrue(ended)
                self.assertEqual(status, 200)
                self.assertEqual(body, b"hello")
                self.assertEqual(trailers.get("x-trailer"), "yes")
        finally:
            upstream.shutdown()
            upstream.server_close()
            thread.join(timeout=5)
    def test_h2c_fragmented_frames(self):
        port = free_port()
        config = f':{port} {{\n    respond "h2c" 200\n}}\n'
        with Janus(config, [port]):
            ended, status, body, trailers = h2_request(port, fragment=3)
            self.assertTrue(ended)
            self.assertEqual(status, 200)
            self.assertEqual(body, b"h2c")

    def test_h2c_large_request_body_flow_control(self):
        upstream = _UpstreamServer(("127.0.0.1", 0), _UpstreamHandler)
        thread = threading.Thread(target=upstream.serve_forever, daemon=True)
        thread.start()
        port = free_port()
        upstream_port = upstream.server_address[1]
        config = (
            f":{port} {{\n"
            f"    reverse_proxy 127.0.0.1:{upstream_port}\n"
            f"}}\n"
        )
        body = b"z" * 200000
        try:
            with Janus(config, [port]):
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
                            (":method", "POST"),
                            (":scheme", "http"),
                            (":authority", f"127.0.0.1:{port}"),
                            (":path", "/upload"),
                        ],
                        end_stream=False,
                    )
                    sock.sendall(connection.data_to_send())
                    self.assertTrue(send_body_flow_controlled(sock, connection, body))
                    ended, status, response_body, trailers = read_h2_response(sock, connection)
                    self.assertTrue(ended)
                    self.assertEqual(status, 200)
                    self.assertEqual(response_body, b"200000")
        finally:
            upstream.shutdown()
            upstream.server_close()
            thread.join(timeout=5)

    def test_h2c_reset_stream_keeps_connection(self):
        upstream = _UpstreamServer(("127.0.0.1", 0), _SlowUpstreamHandler)
        thread = threading.Thread(target=upstream.serve_forever, daemon=True)
        thread.start()
        port = free_port()
        upstream_port = upstream.server_address[1]
        config = (
            f":{port} {{\n"
            f"    reverse_proxy 127.0.0.1:{upstream_port}\n"
            f"}}\n"
        )
        try:
            with Janus(config, [port]):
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
                            (":method", "POST"),
                            (":scheme", "http"),
                            (":authority", f"127.0.0.1:{port}"),
                            (":path", "/cancelled"),
                        ],
                        end_stream=False,
                    )
                    connection.reset_stream(1)
                    connection.send_headers(
                        3,
                        [
                            (":method", "GET"),
                            (":scheme", "http"),
                            (":authority", f"127.0.0.1:{port}"),
                            (":path", "/kept"),
                        ],
                        end_stream=True,
                    )
                    sock.sendall(connection.data_to_send())
                    ended, status, body, trailers = read_h2_response(sock, connection)
                    self.assertTrue(ended)
                    self.assertEqual(status, 200)
                    self.assertEqual(body, b"async-upstream")
        finally:
            upstream.shutdown()
            upstream.server_close()
            thread.join(timeout=5)
    def test_h2c_reverse_proxy_multiplexed(self):
        upstream = _UpstreamServer(("127.0.0.1", 0), _SlowUpstreamHandler)
        thread = threading.Thread(target=upstream.serve_forever, daemon=True)
        thread.start()
        port = free_port()
        upstream_port = upstream.server_address[1]
        config = (
            f":{port} {{\n"
            f"    reverse_proxy 127.0.0.1:{upstream_port}\n"
            f"}}\n"
        )
        try:
            with Janus(config, [port]):
                with socket.create_connection(("127.0.0.1", port), timeout=5) as sock:
                    sock.settimeout(5)
                    connection = H2Connection(
                        config=H2Configuration(client_side=True, header_encoding="utf-8")
                    )
                    connection.initiate_connection()
                    sock.sendall(connection.data_to_send())
                    for stream_id in (1, 3):
                        connection.send_headers(
                            stream_id,
                            [
                                (":method", "GET"),
                                (":scheme", "http"),
                                (":authority", f"127.0.0.1:{port}"),
                                (":path", f"/{stream_id}"),
                            ],
                            end_stream=True,
                        )
                    sock.sendall(connection.data_to_send())

                    statuses = {}
                    bodies = {1: bytearray(), 3: bytearray()}
                    ended = set()
                    started = time.monotonic()
                    while len(ended) < 2:
                        data = sock.recv(65535)
                        if not data:
                            break
                        self.assertLess(time.monotonic() - started, 3.0)
                        events = connection.receive_data(data)
                        for event in events:
                            if isinstance(event, ResponseReceived):
                                statuses[event.stream_id] = int(dict(event.headers)[":status"])
                            elif isinstance(event, DataReceived):
                                bodies[event.stream_id].extend(event.data)
                                connection.acknowledge_received_data(
                                    event.flow_controlled_length, event.stream_id
                                )
                            elif isinstance(event, StreamEnded):
                                ended.add(event.stream_id)
                        pending = connection.data_to_send()
                        if pending:
                            sock.sendall(pending)
                    elapsed = time.monotonic() - started

                    self.assertEqual(ended, {1, 3})
                    self.assertEqual(statuses, {1: 200, 3: 200})
                    self.assertEqual(bytes(bodies[1]), b"async-upstream")
                    self.assertEqual(bytes(bodies[3]), b"async-upstream")
                    self.assertLess(elapsed, 0.9)
        finally:
            upstream.shutdown()
            upstream.server_close()
            thread.join(timeout=5)


if __name__ == "__main__":
    unittest.main()