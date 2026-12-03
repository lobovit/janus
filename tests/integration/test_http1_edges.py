import socket
import unittest

from janus_harness import Janus, free_port


def raw_request(port, payload, timeout=3.0):
    with socket.create_connection(("127.0.0.1", port), timeout=timeout) as sock:
        sock.settimeout(timeout)
        sock.sendall(payload)
        try:
            sock.shutdown(socket.SHUT_WR)
        except OSError:
            pass
        data = bytearray()
        while True:
            try:
                chunk = sock.recv(65535)
            except socket.timeout:
                break
            if not chunk:
                break
            data.extend(chunk)
        return bytes(data)


class Http1EdgeTests(unittest.TestCase):
    def test_rejects_content_length_with_transfer_encoding(self):
        port = free_port()
        config = f':{port} {{\n    respond "ok" 200\n}}\n'
        request = (
            b"POST / HTTP/1.1\r\n"
            b"Host: example.com\r\n"
            b"Content-Length: 4\r\n"
            b"Transfer-Encoding: chunked\r\n"
            b"Connection: close\r\n\r\n"
            b"4\r\nbody\r\n0\r\n\r\n"
        )
        with Janus(config, [port]):
            response = raw_request(port, request)
        self.assertIn(b"HTTP/1.1 400", response)

    def test_rejects_conflicting_content_lengths(self):
        port = free_port()
        config = f':{port} {{\n    respond "ok" 200\n}}\n'
        request = (
            b"POST / HTTP/1.1\r\n"
            b"Host: example.com\r\n"
            b"Content-Length: 4\r\n"
            b"Content-Length: 5\r\n"
            b"Connection: close\r\n\r\n"
            b"bodyx"
        )
        with Janus(config, [port]):
            response = raw_request(port, request)
        self.assertIn(b"HTTP/1.1 400", response)

    def test_rejects_obsolete_line_folding(self):
        port = free_port()
        config = f':{port} {{\n    respond "ok" 200\n}}\n'
        request = (
            b"GET / HTTP/1.1\r\n"
            b"Host: example.com\r\n"
            b"X-Test: one\r\n"
            b" two\r\n"
            b"Connection: close\r\n\r\n"
        )
        with Janus(config, [port]):
            response = raw_request(port, request)
        self.assertIn(b"HTTP/1.1 400", response)

    def test_accepts_chunked_request_with_trailers(self):
        port = free_port()
        config = f':{port} {{\n    respond "ok" 200\n}}\n'
        request = (
            b"POST / HTTP/1.1\r\n"
            b"Host: example.com\r\n"
            b"Transfer-Encoding: chunked\r\n"
            b"Connection: close\r\n\r\n"
            b"4\r\nbody\r\n0\r\nX-Trailer: yes\r\n\r\n"
        )
        with Janus(config, [port]):
            response = raw_request(port, request)
        self.assertIn(b"HTTP/1.1 200", response)
        self.assertIn(b"ok", response)

    def test_rejects_body_over_configured_limit(self):
        port = free_port()
        config = (
            "{\n"
            "    limits {\n"
            "        max_body_bytes 4\n"
            "    }\n"
            "}\n"
            f":{port} {{\n"
            '    respond "ok" 200\n'
            "}\n"
        )
        request = (
            b"POST / HTTP/1.1\r\n"
            b"Host: example.com\r\n"
            b"Content-Length: 5\r\n"
            b"Connection: close\r\n\r\n"
            b"12345"
        )
        with Janus(config, [port]):
            response = raw_request(port, request)
        self.assertIn(b"HTTP/1.1 413", response)

    def test_keep_alive_pipelining(self):
        port = free_port()
        config = f':{port} {{\n    respond "pong" 200\n}}\n'
        requests = (
            b"GET /one HTTP/1.1\r\nHost: example.com\r\n\r\n"
            b"GET /two HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n"
        )
        with Janus(config, [port]):
            response = raw_request(port, requests)
        self.assertEqual(response.count(b"HTTP/1.1 200"), 2)


if __name__ == "__main__":
    unittest.main()
