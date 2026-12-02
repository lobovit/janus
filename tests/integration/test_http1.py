import http.client
import unittest

from janus_harness import Janus, free_port


class Http1Tests(unittest.TestCase):
    def test_respond_get(self):
        port = free_port()
        config = f':{port} {{\n    respond "hello" 200\n}}\n'
        with Janus(config, [port]):
            connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
            try:
                connection.request("GET", "/")
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                self.assertEqual(response.read(), b"hello")
            finally:
                connection.close()

    def test_keep_alive_preserves_connection(self):
        port = free_port()
        config = f':{port} {{\n    respond "pong" 200\n}}\n'
        with Janus(config, [port]):
            connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
            try:
                for _ in range(2):
                    connection.request("GET", "/")
                    response = connection.getresponse()
                    self.assertEqual(response.status, 200)
                    self.assertEqual(response.read(), b"pong")
            finally:
                connection.close()


if __name__ == "__main__":
    unittest.main()
