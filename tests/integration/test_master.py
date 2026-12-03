import os
import signal
import socket
import time
import unittest

from janus_harness import Janus, free_port


def http1_get(port):
    with socket.create_connection(("127.0.0.1", port), timeout=5) as sock:
        sock.settimeout(5)
        sock.sendall(b"GET / HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n")
        data = bytearray()
        while True:
            chunk = sock.recv(65535)
            if not chunk:
                break
            data.extend(chunk)
    text = bytes(data)
    status = int(text.split(b" ", 2)[1])
    body = text.split(b"\r\n\r\n", 1)[1]
    return status, body


@unittest.skipIf(os.name == "nt", "master_process is POSIX-only")
class MasterProcessTests(unittest.TestCase):
    def test_master_serves_and_reloads(self):
        port = free_port()
        config = (
            "{\n"
            "    workers 2\n"
            "    master_process on\n"
            "}\n"
            f":{port} {{\n"
            '    respond "master" 200\n'
            "}\n"
        )
        with Janus(config, [port]) as janus:
            self.assertEqual(http1_get(port), (200, b"master"))
            janus.process.send_signal(signal.SIGHUP)

            deadline = time.monotonic() + 10.0
            while True:
                self.assertIsNone(janus.process.poll())
                try:
                    if http1_get(port) == (200, b"master"):
                        break
                except OSError:
                    pass
                self.assertLess(time.monotonic(), deadline)
                time.sleep(0.05)


if __name__ == "__main__":
    unittest.main()
