"""Loopback HTTP origin with Range support serving an in-memory payload.

usage: range_server.py SIZE_MB PORTFILE
Writes "PORT SHA256" to PORTFILE and serves until killed:
  /payload.bin  SIZE_MB of incompressible data, with Range support
  /slow         512 KiB trickled at ~200 KB/s (no Range), for latency checks
"""
import hashlib
import os
import socket
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

SIZE = int(sys.argv[1]) * 1024 * 1024
# Deterministic, incompressible payload.
seed = hashlib.shake_256(b"bench").digest(16 * 1024 * 1024)
PAYLOAD = (seed * (SIZE // len(seed) + 1))[:SIZE]
VIEW = memoryview(PAYLOAD)
DIGEST = hashlib.sha256(PAYLOAD).hexdigest()


class H(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def do_HEAD(self):
        self.serve(False)

    def do_GET(self):
        self.serve(True)

    def serve(self, body):
        if self.path == "/digest":
            data = DIGEST.encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
            return
        if self.path == "/slow":
            import time
            total = 512 * 1024
            self.send_response(200)
            self.send_header("Content-Length", str(total))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.flush()
            for i in range(total // 4096):
                self.connection.sendall(VIEW[i * 4096:(i + 1) * 4096])
                time.sleep(0.02)
            self.close_connection = True
            return
        if self.path != "/payload.bin":
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        start, end = 0, SIZE - 1
        rng = self.headers.get("Range")
        if rng:
            a, b = rng.removeprefix("bytes=").split("-", 1)
            start = int(a)
            end = min(int(b), SIZE - 1) if b else SIZE - 1
            self.send_response(206)
            self.send_header("Content-Range", f"bytes {start}-{end}/{SIZE}")
        else:
            self.send_response(200)
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("ETag", '"bench"')
        self.send_header("Content-Length", str(end - start + 1))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.flush()
        if body:
            sock = self.connection
            pos = start
            stop = end + 1
            try:
                while pos < stop:
                    n = min(stop - pos, 4 * 1024 * 1024)
                    sock.sendall(VIEW[pos:pos + n])
                    pos += n
            except OSError:
                pass
        self.close_connection = True


class S(ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 128


srv = S(("127.0.0.1", 0), H)
with open(sys.argv[2], "w") as f:
    f.write(f"{srv.server_port} {DIGEST}\n")
srv.serve_forever()
