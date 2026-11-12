#!/usr/bin/env python3
"""Exercise the built server over real loopback sockets; no external services."""
import concurrent.futures
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import time
import unittest

SERVER = str(Path(sys.argv[1]).resolve())
# Extra server flags, e.g. SERVER_ARGS='--backend epoll --threads 2'.
SERVER_ARGS = os.environ.get('SERVER_ARGS', '').split()

class Responses:
    def __init__(self, peer):
        self.stream = peer.makefile('rb')
    def read(self):
        line = self.stream.readline()
        if not line:
            raise AssertionError('connection closed before a response')
        status = int(line.split()[1])
        headers = {}
        while (line := self.stream.readline()) != b'\r\n':
            if not line:
                raise AssertionError('truncated response headers')
            name, value = line.split(b':', 1)
            headers[name.strip().lower()] = value.strip()
        length = int(headers[b'content-length'])
        body = self.stream.read(length)
        if len(body) != length:
            raise AssertionError('truncated response body')
        return status, headers, body
    def close(self):
        self.stream.close()

class SocketRegressions(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = tempfile.TemporaryDirectory()
        cls.errors = tempfile.TemporaryFile()
        with socket.socket() as reservation:
            reservation.bind(('127.0.0.1', 0))
            cls.port = reservation.getsockname()[1]
        cls.server = subprocess.Popen([SERVER, str(cls.port), cls.root.name, '--quiet', '--loopback', *SERVER_ARGS],
                                      stdout=subprocess.DEVNULL, stderr=cls.errors)
        for _ in range(200):
            try:
                with socket.create_connection(('127.0.0.1', cls.port), timeout=.1):
                    return
            except OSError:
                if cls.server.poll() is not None:
                    break
                time.sleep(.01)
        cls.errors.seek(0)
        diagnostics = cls.errors.read().decode(errors='replace')
        cls.server.terminate()
        cls.server.wait()
        raise RuntimeError(f'server did not start: {diagnostics}')

    @classmethod
    def tearDownClass(cls):
        alive = cls.server.poll() is None
        cls.server.terminate()
        cls.server.wait(timeout=5)
        cls.errors.seek(0)
        errors = cls.errors.read().decode(errors='replace')
        cls.errors.close()
        cls.root.cleanup()
        if not alive or errors:
            raise AssertionError(f'server exited or emitted diagnostics: {errors}')

    def connect(self):
        peer = socket.create_connection(('127.0.0.1', self.port), timeout=5)
        self.addCleanup(peer.close)
        responses = Responses(peer)
        self.addCleanup(responses.close)
        return peer, responses

    def test_fragmented_post_and_keep_alive(self):
        peer, replies = self.connect()
        for fragment in [b'POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Len',
                         b'gth: 11\r\n\r\nhello', b' world']:
            peer.sendall(fragment)
            time.sleep(.01)
        self.assertEqual(replies.read()[::2], (200, b'hello world'))
        peer.sendall(b'GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n')
        self.assertEqual(replies.read()[::2], (200, b'{"status":"ok"}\n'))

    def test_pipelined_response_order(self):
        peer, replies = self.connect()
        peer.sendall(b''.join(b'POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1\r\n\r\n' + bytes([i])
                             for i in range(32)))
        for i in range(32):
            self.assertEqual(replies.read()[::2], (200, bytes([i])))

    def test_half_close_flushes_all_responses(self):
        peer, replies = self.connect()
        peer.sendall(b'GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n' * 8)
        peer.shutdown(socket.SHUT_WR)
        for _ in range(8):
            self.assertEqual(replies.read()[0], 200)
        self.assertEqual(replies.stream.read(1), b'')

    def test_connection_close_stops_pipeline(self):
        peer, replies = self.connect()
        peer.sendall(b'GET /health HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n'
                     b'GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n')
        self.assertEqual(replies.read()[0], 200)
        self.assertEqual(replies.stream.read(1), b'')

    def test_ambiguous_and_invalid_framing(self):
        for headers in [b'Content-Length: -1', b'Content-Length: 1junk',
                        b'Content-Length: 1\r\nContent-Length: 2',
                        b'Transfer-Encoding: chunked',
                        b'Content-Length: 18446744073709551615',
                        b'Content-Length: 8388609']:
            with self.subTest(headers=headers):
                peer, replies = self.connect()
                peer.sendall(b'POST /echo HTTP/1.1\r\nHost: localhost\r\n' + headers + b'\r\n\r\nx')
                self.assertEqual(replies.read()[0], 400)
                self.assertEqual(replies.stream.read(1), b'')

    def test_oversized_unterminated_headers(self):
        peer, replies = self.connect()
        peer.sendall(b'GET /health HTTP/1.1\r\nX-Padding: ' + b'x' * (65 * 1024))
        self.assertEqual(replies.read()[0], 400)

    def test_slow_reader_receives_complete_large_body(self):
        peer, replies = self.connect()
        body = b'0123456789abcdef' * (256 * 1024)
        peer.sendall(b'POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: ' + str(len(body)).encode() + b'\r\n\r\n' + body)
        time.sleep(.1)  # Let the nonblocking send reach socket backpressure.
        self.assertEqual(replies.read()[::2], (200, body))

    def test_disconnected_client_does_not_kill_server(self):
        peer = socket.create_connection(('127.0.0.1', self.port), timeout=5)
        peer.sendall(b'GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n' * 128)
        peer.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('ii', 1, 0))
        peer.close()
        healthy, replies = self.connect()
        healthy.sendall(b'GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n')
        self.assertEqual(replies.read()[0], 200)

    def test_concurrent_connection_churn(self):
        def work(index):
            with socket.create_connection(('127.0.0.1', self.port), timeout=5) as peer:
                if index % 3 == 0:
                    return 0
                peer.sendall(b'GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n')
                peer.shutdown(socket.SHUT_WR)
                response = Responses(peer)
                try:
                    self.assertEqual(response.read()[0], 200)
                finally:
                    response.close()
                return 1
        with concurrent.futures.ThreadPoolExecutor(max_workers=16) as workers:
            self.assertEqual(sum(workers.map(work, range(192))), 128)

if __name__ == '__main__':
    unittest.main(argv=[sys.argv[0]], verbosity=2)
