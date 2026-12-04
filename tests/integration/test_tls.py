import http.client
import socket
import ssl
import unittest

from janus_harness import ROOT, Janus, free_port


def _certificate_der(name):
    path = ROOT / "tests" / "fixtures" / "tls" / name
    return ssl.PEM_cert_to_DER_cert(path.read_text(encoding="ascii"))


def _https_get(port, server_hostname, client_cert=None, timeout=5, host_header=None):
    context = ssl.create_default_context()
    context.check_hostname = False
    context.verify_mode = ssl.CERT_NONE
    if client_cert is not None:
        context.load_cert_chain(*[str(ROOT / "tests" / "fixtures" / "tls" / part)
                                 for part in client_cert])
    if host_header is None:
        host_header = server_hostname
    with socket.create_connection(("127.0.0.1", port), timeout=timeout) as raw:
        with context.wrap_socket(raw, server_hostname=server_hostname) as sock:
            peer = sock.getpeercert(binary_form=True)
            sock.sendall(
                f"GET / HTTP/1.1\r\nHost: {host_header}\r\nConnection: close\r\n\r\n".encode("ascii")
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
    return peer, status, body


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

    def test_https_h2_alpn(self):
        try:
            from h2.config import H2Configuration
            from h2.connection import H2Connection
            from h2.events import DataReceived, ResponseReceived, StreamEnded
        except ImportError:
            self.skipTest("the h2 package is required for HTTP/2 tests")

        port = free_port()
        config = (
            f":{port} {{\n"
            "    tls tests/fixtures/tls/test-cert.pem tests/fixtures/tls/test-key.pem\n"
            '    respond "secure-h2" 200\n'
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
            context.set_alpn_protocols(["h2"])
            with socket.create_connection(("127.0.0.1", port), timeout=5) as raw:
                with context.wrap_socket(raw, server_hostname="127.0.0.1") as sock:
                    self.assertEqual(sock.selected_alpn_protocol(), "h2")
                    connection = H2Connection(
                        config=H2Configuration(client_side=True, header_encoding="utf-8")
                    )
                    connection.initiate_connection()
                    sock.sendall(connection.data_to_send())
                    connection.send_headers(
                        1,
                        [
                            (":method", "GET"),
                            (":scheme", "https"),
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
                        events = connection.receive_data(data)
                        for event in events:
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
                    self.assertTrue(ended)
                    self.assertEqual(status, 200)
                    self.assertEqual(bytes(body), b"secure-h2")
        finally:
            janus.__exit__(None, None, None)


    def test_sni_selects_certificate(self):
        port = free_port()
        config = (
            f":{port} {{\n"
            "    tls tests/fixtures/tls/default-cert.pem "
            "tests/fixtures/tls/default-key.pem\n"
            "    tls tests/fixtures/tls/sni-cert.pem "
            "tests/fixtures/tls/sni-key.pem sni.example *.wild.example\n"
            '    respond "sni" 200\n'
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
            peer, status, body = _https_get(port, "sni.example")
            self.assertEqual(peer, _certificate_der("sni-cert.pem"))
            self.assertEqual(status, 200)
            self.assertEqual(body, b"sni")

            peer, _, _ = _https_get(port, "www.wild.example")
            self.assertEqual(peer, _certificate_der("sni-cert.pem"))

            peer, _, _ = _https_get(port, "unknown.example")
            self.assertEqual(peer, _certificate_der("default-cert.pem"))
        finally:
            janus.__exit__(None, None, None)

    def test_mtls_requires_client_certificate(self):
        port = free_port()
        config = (
            f":{port} {{\n"
            "    tls tests/fixtures/tls/default-cert.pem "
            "tests/fixtures/tls/default-key.pem\n"
            "    tls_client_auth require\n"
            "    tls_client_ca tests/fixtures/tls/ca-cert.pem\n"
            '    respond "mtls" 200\n'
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
            with self.assertRaises((ssl.SSLError, OSError)):
                _https_get(port, "localhost")

            peer, status, body = _https_get(
                port,
                "localhost",
                ("client-cert.pem", "client-key.pem"),
            )
            self.assertEqual(peer, _certificate_der("default-cert.pem"))
            self.assertEqual(status, 200)
            self.assertEqual(body, b"mtls")
        finally:
            janus.__exit__(None, None, None)

    def test_mtls_rejects_client_without_client_auth_eku(self):
        port = free_port()
        config = (
            f":{port} {{\n"
            "    tls tests/fixtures/tls/default-cert.pem "
            "tests/fixtures/tls/default-key.pem\n"
            "    tls_client_auth require\n"
            "    tls_client_ca tests/fixtures/tls/ca-cert.pem\n"
            '    respond "mtls" 200\n'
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
            with self.assertRaises((ssl.SSLError, OSError)):
                _https_get(
                    port,
                    "localhost",
                    ("default-cert.pem", "default-key.pem"),
                )
        finally:
            janus.__exit__(None, None, None)

    def test_mtls_rejects_host_sni_mismatch(self):
        port = free_port()
        config = (
            f":{port} {{\n"
            "    tls tests/fixtures/tls/default-cert.pem "
            "tests/fixtures/tls/default-key.pem\n"
            "    tls_client_auth require\n"
            "    tls_client_ca tests/fixtures/tls/ca-cert.pem\n"
            '    respond "mtls" 200\n'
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
            _, status, _ = _https_get(
                port,
                "localhost",
                ("client-cert.pem", "client-key.pem"),
                host_header="wrong.example",
            )
            self.assertEqual(status, 421)
        finally:
            janus.__exit__(None, None, None)

    def test_mtls_h2_rejects_host_sni_mismatch(self):
        try:
            from h2.config import H2Configuration
            from h2.connection import H2Connection
            from h2.events import ResponseReceived, StreamEnded
        except ImportError:
            self.skipTest("the h2 package is required for HTTP/2 tests")

        port = free_port()
        config = (
            f":{port} {{\n"
            "    tls tests/fixtures/tls/default-cert.pem "
            "tests/fixtures/tls/default-key.pem\n"
            "    tls_client_auth require\n"
            "    tls_client_ca tests/fixtures/tls/ca-cert.pem\n"
            '    respond "mtls" 200\n'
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
            context.set_alpn_protocols(["h2"])
            context.load_cert_chain(
                str(ROOT / "tests" / "fixtures" / "tls" / "client-cert.pem"),
                str(ROOT / "tests" / "fixtures" / "tls" / "client-key.pem"),
            )
            with socket.create_connection(("127.0.0.1", port), timeout=5) as raw:
                with context.wrap_socket(raw, server_hostname="localhost") as sock:
                    self.assertEqual(sock.selected_alpn_protocol(), "h2")
                    connection = H2Connection(
                        config=H2Configuration(client_side=True, header_encoding="utf-8")
                    )
                    connection.initiate_connection()
                    sock.sendall(connection.data_to_send())
                    connection.send_headers(
                        1,
                        [
                            (":method", "GET"),
                            (":scheme", "https"),
                            (":authority", "wrong.example"),
                            (":path", "/"),
                        ],
                        end_stream=True,
                    )
                    sock.sendall(connection.data_to_send())

                    status = None
                    ended = False
                    while not ended:
                        data = sock.recv(65535)
                        if not data:
                            break
                        for event in connection.receive_data(data):
                            if isinstance(event, ResponseReceived):
                                status = int(dict(event.headers)[":status"])
                            elif isinstance(event, StreamEnded):
                                ended = True
                        pending = connection.data_to_send()
                        if pending:
                            sock.sendall(pending)
                    self.assertTrue(ended)
                    self.assertEqual(status, 421)
        finally:
            janus.__exit__(None, None, None)

    def test_require_any_accepts_untrusted_client(self):
        port = free_port()
        config = (
            f":{port} {{\n"
            "    tls tests/fixtures/tls/default-cert.pem "
            "tests/fixtures/tls/default-key.pem\n"
            "    tls_client_auth require_any\n"
            '    respond "require-any" 200\n'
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
            _, status, body = _https_get(
                port,
                "localhost",
                ("test-cert.pem", "test-key.pem"),
            )
            self.assertEqual(status, 200)
            self.assertEqual(body, b"require-any")
        finally:
            janus.__exit__(None, None, None)

    def test_optional_no_ca_accepts_untrusted_client(self):
        port = free_port()
        config = (
            f":{port} {{\n"
            "    tls tests/fixtures/tls/default-cert.pem "
            "tests/fixtures/tls/default-key.pem\n"
            "    tls_client_auth optional_no_ca\n"
            '    respond "optional" 200\n'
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
            _, status, body = _https_get(
                port,
                "localhost",
                ("test-cert.pem", "test-key.pem"),
            )
            self.assertEqual(status, 200)
            self.assertEqual(body, b"optional")
        finally:
            janus.__exit__(None, None, None)


if __name__ == "__main__":
    unittest.main()