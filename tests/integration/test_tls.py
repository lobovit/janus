import http.client
import ssl
import unittest

from janus_harness import Janus, free_port


class TlsListenerTests(unittest.TestCase):
    def test_https_respond(self):
        port = free_port()
        config = (
            f":{port} {{\n"
            "    tls tests/fixtures/tls/test-cert.pem tests/fixtures/tls/test-key.pem\n"
            '    respond "secure" 200\n'
            "}\n"
        )
        try:
            janus = Janus(config, [port]).__enter__()
        except RuntimeError as error:
            message = str(error)
            if "TLS" in message or "tls" in message:
                self.skipTest("Janus was built without TLS support")
            raise

        try:
            context = ssl.create_default_context()
            context.check_hostname = False
            context.verify_mode = ssl.CERT_NONE
            connection = http.client.HTTPSConnection(
                "127.0.0.1", port, timeout=5, context=context
            )
            try:
                connection.request("GET", "/")
                response = connection.getresponse()
                self.assertEqual(response.status, 200)
                self.assertEqual(response.read(), b"secure")
            finally:
                connection.close()
        finally:
            janus.__exit__(None, None, None)


if __name__ == "__main__":
    unittest.main()
