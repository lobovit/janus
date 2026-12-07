import http.client
import socketserver
import threading
import time
import unittest

from janus_harness import Janus, free_port


class _RawHandler(socketserver.BaseRequestHandler):
    def handle(self):
        server = self.server
        index = server.connection_count
        server.connection_count += 1

        data = bytearray()
        while b"\r\n\r\n" not in data:
            chunk = self.request.recv(4096)
            if not chunk:
                return
            data.extend(chunk)
        header_end = data.index(b"\r\n\r\n")
        head = bytes(data[:header_end]).decode("latin-1")
        lines = head.split("\r\n")
        method, path, _ = lines[0].split(" ", 2)
        headers = {}
        for line in lines[1:]:
            name, value = line.split(":", 1)
            headers[name.strip().lower()] = value.strip()
        length = int(headers.get("content-length", "0"))
        body = bytes(data[header_end + 4 :])
        while len(body) < length:
            chunk = self.request.recv(4096)
            if not chunk:
                break
            body += chunk
        server.requests.append((method, path, headers, body))
        server.responder(self.request, index, method, headers, body)


class _RawUpstream(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self, responder):
        super().__init__(("127.0.0.1", 0), _RawHandler)
        self.responder = responder
        self.connection_count = 0
        self.requests = []
        self.thread = None

    def __enter__(self):
        self.thread = threading.Thread(target=self.serve_forever, daemon=True)
        self.thread.start()
        return self

    def __exit__(self, exc_type, exc, traceback):
        self.shutdown()
        self.server_close()
        self.thread.join(timeout=5)
        return False


def _close(sock):
    sock.close()


def _write(sock, payload):
    sock.sendall(payload)
    sock.close()


class ProxyEdgeTests(unittest.TestCase):
    def test_rejects_duplicate_conflicting_content_length(self):
        def responder(sock, index, method, headers, body):
            _write(
                sock,
                b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nContent-Length: 3\r\n"
                b"Connection: close\r\n\r\nok",
            )

        with _RawUpstream(responder) as upstream:
            port = free_port()
            config = f":{port} {{\n    reverse_proxy 127.0.0.1:{upstream.server_address[1]}\n}}\n"
            with Janus(config, [port]):
                connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                try:
                    connection.request("GET", "/")
                    response = connection.getresponse()
                    self.assertEqual(response.status, 502)
                    response.read()
                finally:
                    connection.close()

    def test_upstream_close_before_headers(self):
        def responder(sock, index, method, headers, body):
            _close(sock)

        with _RawUpstream(responder) as upstream:
            port = free_port()
            config = f":{port} {{\n    reverse_proxy 127.0.0.1:{upstream.server_address[1]}\n}}\n"
            with Janus(config, [port]):
                connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                try:
                    connection.request("GET", "/")
                    response = connection.getresponse()
                    self.assertEqual(response.status, 502)
                    response.read()
                finally:
                    connection.close()

    def test_ignores_upstream_bytes_after_content_length(self):
        def responder(sock, index, method, headers, body):
            _write(
                sock,
                b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nokEXTRA",
            )

        with _RawUpstream(responder) as upstream:
            port = free_port()
            config = f":{port} {{\n    reverse_proxy 127.0.0.1:{upstream.server_address[1]}\n}}\n"
            with Janus(config, [port]):
                connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                try:
                    connection.request("GET", "/")
                    response = connection.getresponse()
                    self.assertEqual(response.status, 200)
                    self.assertEqual(response.read(), b"ok")
                finally:
                    connection.close()

    def test_retries_get_but_not_post(self):
        ok_response = (
            b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok"
        )

        def responder(sock, index, method, headers, body):
            if index == 0:
                _close(sock)
            else:
                _write(sock, ok_response)

        with _RawUpstream(responder) as upstream:
            port = free_port()
            config = (
                f":{port} {{\n"
                f"    reverse_proxy 127.0.0.1:{upstream.server_address[1]} {{\n"
                "        lb_retries 1\n"
                "    }\n"
                "}\n"
            )
            with Janus(config, [port]):
                connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                try:
                    connection.request("GET", "/get")
                    response = connection.getresponse()
                    self.assertEqual(response.status, 200)
                    self.assertEqual(response.read(), b"ok")
                finally:
                    connection.close()

                self.assertEqual(upstream.connection_count, 2)

        upstream.connection_count = 0
        upstream.requests.clear()

        def post_responder(sock, index, method, headers, body):
            _close(sock)

        with _RawUpstream(post_responder) as upstream:
            port = free_port()
            config = (
                f":{port} {{\n"
                f"    reverse_proxy 127.0.0.1:{upstream.server_address[1]} {{\n"
                "        lb_retries 1\n"
                "    }\n"
                "}\n"
            )
            with Janus(config, [port]):
                connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                try:
                    connection.request("POST", "/post", body=b"body")
                    response = connection.getresponse()
                    self.assertEqual(response.status, 502)
                    response.read()
                finally:
                    connection.close()
                self.assertEqual(upstream.connection_count, 1)

    def test_retry_delay_is_applied_before_retry(self):
        ok_response = (
            b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok"
        )

        def responder(sock, index, method, headers, body):
            if index == 0:
                _close(sock)
            else:
                _write(sock, ok_response)

        with _RawUpstream(responder) as upstream:
            port = free_port()
            config = (
                f":{port} {{\n"
                f"    reverse_proxy 127.0.0.1:{upstream.server_address[1]} {{\n"
                "        lb_retries 1\n"
                "        lb_retry_delay_ms 200\n"
                "        lb_retry_backoff on\n"
                "    }\n"
                "}\n"
            )
            with Janus(config, [port]):
                connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                try:
                    start = time.monotonic()
                    connection.request("GET", "/get")
                    response = connection.getresponse()
                    elapsed = time.monotonic() - start
                    self.assertEqual(response.status, 200)
                    self.assertEqual(response.read(), b"ok")
                finally:
                    connection.close()
                self.assertGreaterEqual(elapsed, 0.15)

    def test_upstream_strict_status_and_field_validation(self):
        paths = iter(["/early", "/100", "/101", "/102", "/nul", "/control", "/many"])

        def responder(sock, index, method, headers, body):
            path = next(paths)
            if path == "/early":
                _write(
                    sock,
                    b"HTTP/1.1 103 Early Hints\r\nLink: </style.css>; rel=preload\r\n\r\n"
                    b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok",
                )
            elif path == "/100":
                _write(sock, b"HTTP/1.1 100 Continue\r\n\r\n")
            elif path == "/101":
                _write(sock, b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n\r\n")
            elif path == "/102":
                _write(sock, b"HTTP/1.1 102 Processing\r\n\r\n")
            elif path == "/nul":
                _write(
                    sock,
                    b"HTTP/1.1 200 O\x00K\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok",
                )
            elif path == "/control":
                _write(
                    sock,
                    b"HTTP/1.1 200 OK\r\nX-Test: a\x01b\r\nContent-Length: 2\r\n"
                    b"Connection: close\r\n\r\nok",
                )
            elif path == "/many":
                extra = b"".join(b"X-Test-%d: v\r\n" % index for index in range(101))
                _write(
                    sock,
                    b"HTTP/1.1 200 OK\r\n"
                    + extra
                    + b"Content-Length: 2\r\nConnection: close\r\n\r\nok",
                )
            else:
                _write(sock, b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok")

        with _RawUpstream(responder) as upstream:
            port = free_port()
            admin_port = free_port()
            config = (
                "{\n"
                f"    admin 127.0.0.1:{admin_port}\n"
                "}\n"
                f":{port} {{\n    reverse_proxy 127.0.0.1:{upstream.server_address[1]}\n}}\n"
            )
            with Janus(config, [port, admin_port]):
                expectations = {
                    "/early": 200,
                    "/100": 502,
                    "/101": 502,
                    "/102": 502,
                    "/nul": 502,
                    "/control": 502,
                    "/many": 502,
                }
                for path, expected in expectations.items():
                    with self.subTest(path=path):
                        connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                        try:
                            connection.request("GET", path)
                            response = connection.getresponse()
                            self.assertEqual(response.status, expected)
                            response.read()
                        finally:
                            connection.close()
                metrics = http.client.HTTPConnection("127.0.0.1", admin_port, timeout=5)
                try:
                    metrics.request("GET", "/metrics")
                    response = metrics.getresponse()
                    self.assertEqual(response.status, 200)
                    body = response.read().decode("ascii")
                finally:
                    metrics.close()
                protocol_errors = 0
                for line in body.splitlines():
                    if line.startswith("janus_metrics_upstream_protocol_errors "):
                        protocol_errors = int(line.split()[1])
                self.assertGreater(protocol_errors, 0)

    def test_forwarded_headers(self):
        def responder(sock, index, method, headers, body):
            body = f"{headers.get('host')}|{headers.get('x-forwarded-proto')}".encode()
            _write(
                sock,
                b"HTTP/1.1 200 OK\r\nContent-Length: "
                + str(len(body)).encode()
                + b"\r\nConnection: close\r\n\r\n"
                + body,
            )

        with _RawUpstream(responder) as upstream:
            port = free_port()
            config = f":{port} {{\n    reverse_proxy 127.0.0.1:{upstream.server_address[1]}\n}}\n"
            with Janus(config, [port]):
                connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                try:
                    connection.request("GET", "/", headers={"Host": "example.com"})
                    response = connection.getresponse()
                    self.assertEqual(response.status, 200)
                    self.assertEqual(response.read(), b"example.com|http")
                finally:
                    connection.close()


if __name__ == "__main__":
    unittest.main()
