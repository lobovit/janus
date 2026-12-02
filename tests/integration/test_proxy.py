import http.client
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from janus_harness import Janus, free_port


class _UpstreamHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_GET(self):
        body = b"upstream"
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("X-Upstream", "yes")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        return


class _UpstreamServer(ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        return


class ProxyTests(unittest.TestCase):
    def test_reverse_proxy_get(self):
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
                connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                try:
                    connection.request("GET", "/")
                    response = connection.getresponse()
                    self.assertEqual(response.status, 200)
                    self.assertEqual(response.read(), b"upstream")
                    self.assertEqual(response.getheader("X-Upstream"), "yes")
                finally:
                    connection.close()
        finally:
            upstream.shutdown()
            upstream.server_close()
            thread.join(timeout=5)


if __name__ == "__main__":
    unittest.main()
