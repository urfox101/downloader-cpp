"""Exercise the downloader's certificate verification without changing system trust."""

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import ssl
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Thread


PAYLOAD = b"TLS certificate verification fixture\n"


class FixtureHandler(BaseHTTPRequestHandler):
    def do_HEAD(self):
        self.serve_fixture(send_body=False)

    def do_GET(self):
        self.serve_fixture(send_body=True)

    def serve_fixture(self, send_body):
        if self.path != "/fixture.bin":
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(PAYLOAD)))
        self.end_headers()
        if send_body:
            self.wfile.write(PAYLOAD)


class FixtureServer(ThreadingHTTPServer):
    def handle_error(self, request, client_address):
        # Schannel can close the connection after the TLS handshake but
        # before the fixture server reads the HTTP request.
        if not isinstance(sys.exc_info()[1], ConnectionResetError):
            super().handle_error(request, client_address)


def main(downloader, openssl):
    with TemporaryDirectory(prefix="downloader-tls-") as directory:
        root = Path(directory)
        subprocess.run(
            [
                openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                "-keyout", "key.pem", "-out", "cert.pem", "-days", "1",
                "-subj", "/CN=fixture.test", "-addext", "subjectAltName=IP:127.0.0.1",
            ],
            cwd=root,
            check=True,
            capture_output=True,
            timeout=10,
        )
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.minimum_version = ssl.TLSVersion.TLSv1_2
        context.load_cert_chain(root / "cert.pem", root / "key.pem")
        with FixtureServer(("127.0.0.1", 0), FixtureHandler) as server:
            server.socket = context.wrap_socket(server.socket, server_side=True)
            thread = Thread(target=server.serve_forever)
            thread.start()
            try:
                def download(host, env=None):
                    return subprocess.run(
                        [
                            downloader, "--json", "--connections", "1",
                            "--retries", "0", "--dir", directory,
                            f"https://{host}:{server.server_port}/fixture.bin",
                        ],
                        env=env,
                        capture_output=True,
                        text=True,
                        encoding="utf-8",
                        timeout=10,
                    )

                rejection = "WinHttp request failed (12175)" if os.name == "nt" else "TLS handshake failed"
                untrusted = download("127.0.0.1")
                if untrusted.returncode == 0 or rejection not in untrusted.stdout:
                    raise RuntimeError(f"expected untrusted certificate rejection: {untrusted}")
                target = root / "fixture.bin"
                if target.exists():
                    raise RuntimeError("a file was published despite certificate rejection")
                if os.name != "nt":
                    # OpenSSL honors a process-local trust file. First test a
                    # trusted but wrong host, then the matching IP SAN.
                    env = dict(os.environ, SSL_CERT_FILE=str(root / "cert.pem"))
                    mismatch = download("localhost", env)
                    if mismatch.returncode == 0 or rejection not in mismatch.stdout or target.exists():
                        raise RuntimeError(f"expected certificate hostname mismatch: {mismatch}")
                    trusted = download("127.0.0.1", env)
                    if trusted.returncode or target.read_bytes() != PAYLOAD:
                        raise RuntimeError(f"expected successful download with valid IP SAN: {trusted}")
            finally:
                server.shutdown()
                thread.join()


if __name__ == "__main__":
    main(*sys.argv[1:])
