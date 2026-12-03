import http.client
import socket
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from janus_harness import Janus, free_port

try:
    from h2.config import H2Configuration
    from h2.connection import H2Connection
    from h2.events import DataReceived, ResponseReceived, StreamEnded
except ImportError:  # pragma: no cover - dependency is optional for local runs
    H2Connection = None


class _EchoIdHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_GET(self):
        request_id = self.headers.get("X-Request-ID", "")
        body = request_id.encode()
        self.send_response(200)
        self.send_header("X-Request-ID", request_id)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        return


class _Upstream(ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        return


def h2_request(port, request_id):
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
                ("x-request-id", request_id),
            ],
            end_stream=True,
        )
        sock.sendall(connection.data_to_send())
        headers = {}
        body = bytearray()
        ended = False
        while not ended:
            data = sock.recv(65535)
            if not data:
                break
            for event in connection.receive_data(data):
                if isinstance(event, ResponseReceived):
                    headers = dict(event.headers)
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
        return headers.get("x-request-id"), bytes(body)


class ObservabilityTests(unittest.TestCase):
    def setUp(self):
        self.upstream = _Upstream(("127.0.0.1", 0), _EchoIdHandler)
        self.thread = threading.Thread(target=self.upstream.serve_forever, daemon=True)
        self.thread.start()
        self.port = free_port()
        self.config = (
            f":{self.port} {{\n"
            f"    reverse_proxy 127.0.0.1:{self.upstream.server_address[1]}\n"
            f"}}\n"
        )

    def tearDown(self):
        self.upstream.shutdown()
        self.upstream.server_close()
        self.thread.join(timeout=5)

    def test_client_request_id_is_preserved(self):
        with Janus(self.config, [self.port]):
            connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)
            try:
                connection.request("GET", "/", headers={"X-Request-ID": "client-id-123"})
                response = connection.getresponse()
                body = response.read()
                self.assertEqual(response.status, 200)
                self.assertEqual(response.getheader("X-Request-ID"), "client-id-123")
                self.assertEqual(body, b"client-id-123")
            finally:
                connection.close()

    def test_generated_request_id_is_forwarded_and_returned(self):
        with Janus(self.config, [self.port]):
            connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)
            try:
                connection.request("GET", "/")
                response = connection.getresponse()
                body = response.read()
                request_id = response.getheader("X-Request-ID")
                self.assertEqual(response.status, 200)
                self.assertTrue(request_id)
                self.assertEqual(body, request_id.encode())
            finally:
                connection.close()

    @unittest.skipIf(H2Connection is None, "the h2 package is required for HTTP/2 tests")
    def test_h2_request_id_is_preserved(self):
        with Janus(self.config, [self.port]):
            request_id, body = h2_request(self.port, "h2-client-id")
            self.assertEqual(request_id, "h2-client-id")
            self.assertEqual(body, b"h2-client-id")

    def test_metrics_track_upstream_attempts(self):
        admin_port = free_port()
        upstream_address = f"127.0.0.1:{self.upstream.server_address[1]}"
        config = (
            "{\n"
            f"    admin 127.0.0.1:{admin_port}\n"
            "}\n"
            f":{self.port} {{\n"
            f"    reverse_proxy {upstream_address}\n"
            f"}}\n"
        )
        with Janus(config, [self.port, admin_port]):
            proxy = http.client.HTTPConnection("127.0.0.1", self.port, timeout=5)
            try:
                proxy.request("GET", "/")
                response = proxy.getresponse()
                response.read()
                self.assertEqual(response.status, 200)
            finally:
                proxy.close()

            admin = http.client.HTTPConnection("127.0.0.1", admin_port, timeout=5)
            try:
                admin.request("GET", "/metrics")
                response = admin.getresponse()
                text = response.read().decode()
                self.assertEqual(response.status, 200)
            finally:
                admin.close()
        label = f'janus_metrics_upstream_failures_total{{upstream="{upstream_address}"}} 0'
        self.assertIn(label, text)
        self.assertIn(
            f'janus_metrics_upstream_attempts_total{{upstream="{upstream_address}"}}',
            text,
        )


if __name__ == "__main__":
    unittest.main()
