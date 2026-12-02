import socket
import unittest

from janus_harness import Janus, free_port

try:
    from h2.config import H2Configuration
    from h2.connection import H2Connection
    from h2.events import DataReceived, ResponseReceived, StreamEnded
except ImportError:  # pragma: no cover - dependency is optional for local runs
    H2Connection = None


@unittest.skipIf(H2Connection is None, "the h2 package is required for HTTP/2 tests")
class H2Tests(unittest.TestCase):
    def test_h2c_respond(self):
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
                            headers = dict(event.headers)
                            status = int(headers[":status"])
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
                self.assertEqual(bytes(body), b"h2c")


if __name__ == "__main__":
    unittest.main()
