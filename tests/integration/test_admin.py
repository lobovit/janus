import http.client
import unittest

from janus_harness import Janus, free_port


class AdminTests(unittest.TestCase):
    def test_healthz_and_metrics(self):
        port = free_port()
        admin_port = free_port()
        config = (
            "{\n"
            f"    admin 127.0.0.1:{admin_port}\n"
            "}\n"
            f":{port} {{\n"
            '    respond "ok" 200\n'
            "}\n"
        )
        with Janus(config, [port, admin_port]):
            connection = http.client.HTTPConnection("127.0.0.1", admin_port, timeout=5)
            try:
                connection.request("GET", "/healthz")
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                self.assertEqual(response.read(), b"ok\n")
            finally:
                connection.close()

            connection = http.client.HTTPConnection("127.0.0.1", admin_port, timeout=5)
            try:
                connection.request("GET", "/metrics")
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                body = response.read()
                self.assertIn(b"janus_metrics_requests_total", body)
            finally:
                connection.close()


if __name__ == "__main__":
    unittest.main()
