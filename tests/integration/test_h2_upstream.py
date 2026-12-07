import socket
import threading
import time
import unittest

from janus_harness import Janus, free_port

try:
    from h2.config import H2Configuration
    from h2.connection import H2Connection
    from h2.events import DataReceived, RequestReceived, StreamEnded
except ImportError:  # pragma: no cover - dependency is optional for local runs
    H2Connection = None


class H2Upstream:
    """Minimal h2c server used to observe Janus' upstream HTTP/2 client."""

    def __init__(self, interim_responses=0):
        self.interim_responses = interim_responses
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(8)
        self.sock.settimeout(0.5)
        self.port = self.sock.getsockname()[1]
        self.stop = threading.Event()
        self.lock = threading.Lock()
        self.connections = 0
        self.streams = 0
        self.threads = []
        self.thread = threading.Thread(target=self._accept_loop, daemon=True)

    def start(self):
        self.thread.start()
        return self

    def close(self):
        self.stop.set()
        try:
            self.sock.close()
        except OSError:
            pass
        self.thread.join(timeout=5)
        for thread in self.threads:
            thread.join(timeout=5)

    def _accept_loop(self):
        while not self.stop.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with self.lock:
                self.connections += 1
            thread = threading.Thread(target=self._serve, args=(conn,), daemon=True)
            self.threads.append(thread)
            thread.start()

    def _serve(self, conn):
        conn.settimeout(5)
        connection = H2Connection(
            config=H2Configuration(client_side=False, header_encoding="utf-8")
        )
        connection.initiate_connection()
        conn.sendall(connection.data_to_send())
        bodies = {}
        try:
            while not self.stop.is_set():
                data = conn.recv(65535)
                if not data:
                    break
                events = connection.receive_data(data)
                for event in events:
                    if isinstance(event, RequestReceived):
                        with self.lock:
                            self.streams += 1
                        bodies[event.stream_id] = bytearray()
                    elif isinstance(event, DataReceived):
                        bodies.setdefault(event.stream_id, bytearray()).extend(event.data)
                        connection.acknowledge_received_data(
                            event.flow_controlled_length, event.stream_id
                        )
                    elif isinstance(event, StreamEnded):
                        body = bytes(bodies.get(event.stream_id, b""))
                        payload = str(len(body)).encode() if body else b"h2-upstream"
                        for _ in range(self.interim_responses):
                            connection.send_headers(event.stream_id, [(":status", "103")])
                        connection.send_headers(
                            event.stream_id,
                            [(":status", "200"), ("content-type", "text/plain")],
                        )
                        connection.send_data(
                            event.stream_id, payload, end_stream=True
                        )
                pending = connection.data_to_send()
                if pending:
                    conn.sendall(pending)
        except (OSError, TimeoutError):
            pass
        finally:
            try:
                conn.close()
            except OSError:
                pass


class TcpCloser:
    """Accepts TCP connections and closes them immediately."""

    def __init__(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(8)
        self.sock.settimeout(0.5)
        self.port = self.sock.getsockname()[1]
        self.stop = threading.Event()
        self.thread = threading.Thread(target=self._loop, daemon=True)

    def start(self):
        self.thread.start()
        return self

    def close(self):
        self.stop.set()
        try:
            self.sock.close()
        except OSError:
            pass
        self.thread.join(timeout=5)

    def _loop(self):
        while not self.stop.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            try:
                conn.close()
            except OSError:
                pass


def read_h2_response(sock, connection):
    status = None
    body = bytearray()
    ended = False
    while not ended:
        data = sock.recv(65535)
        if not data:
            break
        events = connection.receive_data(data)
        for event in events:
            if hasattr(event, "headers") and not hasattr(event, "data"):
                headers = dict(event.headers)
                if ":status" in headers:
                    status = int(headers[":status"])
            if isinstance(event, DataReceived):
                body.extend(event.data)
                connection.acknowledge_received_data(
                    event.flow_controlled_length, event.stream_id
                )
            if isinstance(event, StreamEnded):
                ended = True
        pending = connection.data_to_send()
        if pending:
            sock.sendall(pending)
    return ended, status, bytes(body)


def h2_client_connection(port):
    sock = socket.create_connection(("127.0.0.1", port), timeout=5)
    sock.settimeout(5)
    connection = H2Connection(
        config=H2Configuration(client_side=True, header_encoding="utf-8")
    )
    connection.initiate_connection()
    sock.sendall(connection.data_to_send())
    return sock, connection


@unittest.skipIf(H2Connection is None, "the h2 package is required for HTTP/2 tests")
class H2UpstreamTests(unittest.TestCase):
    def test_h2c_upstream_get(self):
        upstream = H2Upstream().start()
        port = free_port()
        config = (
            f":{port} {{\n"
            f"    reverse_proxy h2c://127.0.0.1:{upstream.port}\n"
            f"}}\n"
        )
        try:
            with Janus(config, [port]):
                sock, connection = h2_client_connection(port)
                try:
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
                    ended, status, body = read_h2_response(sock, connection)
                    self.assertTrue(ended)
                    self.assertEqual(status, 200)
                    self.assertEqual(body, b"h2-upstream")
                finally:
                    sock.close()
        finally:
            upstream.close()

    def test_h2c_upstream_post_body(self):
        upstream = H2Upstream().start()
        port = free_port()
        config = (
            f":{port} {{\n"
            f"    reverse_proxy h2c://127.0.0.1:{upstream.port}\n"
            f"}}\n"
        )
        payload = b"x" * 40000
        try:
            with Janus(config, [port]):
                sock, connection = h2_client_connection(port)
                try:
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
                    offset = 0
                    while offset < len(payload):
                        chunk = min(16384, len(payload) - offset)
                        connection.send_data(
                            1,
                            payload[offset : offset + chunk],
                            end_stream=offset + chunk == len(payload),
                        )
                        offset += chunk
                    sock.sendall(connection.data_to_send())
                    ended, status, body = read_h2_response(sock, connection)
                    self.assertTrue(ended)
                    self.assertEqual(status, 200)
                    self.assertEqual(body, str(len(payload)).encode())
                finally:
                    sock.close()
        finally:
            upstream.close()

    def test_h2c_upstream_multiplexed(self):
        upstream = H2Upstream().start()
        port = free_port()
        config = (
            f":{port} {{\n"
            f"    reverse_proxy h2c://127.0.0.1:{upstream.port}\n"
            f"}}\n"
        )
        try:
            with Janus(config, [port]):
                sock, connection = h2_client_connection(port)
                try:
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

                    bodies = {1: bytearray(), 3: bytearray()}
                    statuses = {}
                    ended = set()
                    started = time.monotonic()
                    while len(ended) < 2:
                        data = sock.recv(65535)
                        if not data:
                            break
                        self.assertLess(time.monotonic() - started, 5.0)
                        events = connection.receive_data(data)
                        for event in events:
                            if hasattr(event, "headers") and not hasattr(event, "data"):
                                headers = dict(event.headers)
                                if ":status" in headers:
                                    statuses[event.stream_id] = int(headers[":status"])
                            if isinstance(event, DataReceived):
                                bodies[event.stream_id].extend(event.data)
                                connection.acknowledge_received_data(
                                    event.flow_controlled_length, event.stream_id
                                )
                            if isinstance(event, StreamEnded):
                                ended.add(event.stream_id)
                        pending = connection.data_to_send()
                        if pending:
                            sock.sendall(pending)

                    self.assertEqual(ended, {1, 3})
                    self.assertEqual(statuses, {1: 200, 3: 200})
                    self.assertEqual(bytes(bodies[1]), b"h2-upstream")
                    self.assertEqual(bytes(bodies[3]), b"h2-upstream")
                    self.assertEqual(upstream.connections, 1)
                    self.assertEqual(upstream.streams, 2)
                finally:
                    sock.close()
        finally:
            upstream.close()

    def test_h2c_upstream_retry_after_close(self):
        closer = TcpCloser().start()
        upstream = H2Upstream().start()
        port = free_port()
        config = (
            f":{port} {{\n"
            f"    reverse_proxy h2c://127.0.0.1:{closer.port} "
            f"h2c://127.0.0.1:{upstream.port} {{\n"
            f"        lb_retries 1\n"
            f"    }}\n"
            f"}}\n"
        )
        try:
            with Janus(config, [port]):
                sock, connection = h2_client_connection(port)
                try:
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
                    ended, status, body = read_h2_response(sock, connection)
                    self.assertTrue(ended)
                    self.assertEqual(status, 200)
                    self.assertEqual(body, b"h2-upstream")
                finally:
                    sock.close()
        finally:
            closer.close()
            upstream.close()

    def test_h2c_upstream_rejects_excessive_interim(self):
        upstream = H2Upstream(interim_responses=9).start()
        port = free_port()
        config = (
            f":{port} {{\n"
            f"    reverse_proxy h2c://127.0.0.1:{upstream.port}\n"
            f"}}\n"
        )
        try:
            with Janus(config, [port]):
                sock, connection = h2_client_connection(port)
                try:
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
                    ended, status, body = read_h2_response(sock, connection)
                    self.assertTrue(ended)
                    self.assertEqual(status, 502)
                finally:
                    sock.close()
        finally:
            upstream.close()

    def test_h2c_upstream_failover(self):
        upstream = H2Upstream().start()
        dead_port = free_port()
        port = free_port()
        config = (
            f":{port} {{\n"
            f"    reverse_proxy h2c://127.0.0.1:{dead_port} h2c://127.0.0.1:{upstream.port} {{\n"
            "        lb_retries 1\n"
            "        lb_retry_delay_ms 200\n"
            "        lb_retry_backoff on\n"
            "    }\n"
            f"}}\n"
        )
        try:
            with Janus(config, [port]):
                sock, connection = h2_client_connection(port)
                try:
                    start = time.monotonic()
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
                    ended, status, body = read_h2_response(sock, connection)
                    elapsed = time.monotonic() - start
                    self.assertTrue(ended)
                    self.assertEqual(status, 200)
                    self.assertEqual(body, b"h2-upstream")
                    self.assertGreaterEqual(elapsed, 0.15)
                finally:
                    sock.close()
        finally:
            upstream.close()


if __name__ == "__main__":
    unittest.main()
