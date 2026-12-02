"""Exercise the Windows CLI and WinHTTP with a local range-capable origin."""

import hashlib
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Thread


PAYLOAD = hashlib.shake_256(b"downloader-cpp WinHTTP fixture").digest(2 * 1024 * 1024)
DIGEST = hashlib.sha256(PAYLOAD).hexdigest()


class DownloadHandler(BaseHTTPRequestHandler):
    def do_HEAD(self):
        self.serve_download(send_body=False)

    def do_GET(self):
        self.serve_download(send_body=True)

    def serve_download(self, send_body):
        if self.path == "/payload.bin.sha256":
            body = f"{DIGEST}  payload.bin\n".encode("ascii")
            self.send_response(200)
        elif self.path == "/payload.bin":
            if header := self.headers.get("Range"):
                first, last = header.removeprefix("bytes=").split("-", maxsplit=1)
                start = int(first)
                end = min(int(last), len(PAYLOAD) - 1) if last else len(PAYLOAD) - 1
                body = PAYLOAD[start : end + 1]
                self.send_response(206)
                self.send_header("Content-Range", f"bytes {start}-{end}/{len(PAYLOAD)}")
                if send_body:
                    self.server.download_ranges.append((start, end))
            else:
                body = PAYLOAD
                self.send_response(200)
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("ETag", '"winhttp-fixture"')
        else:
            self.send_error(404)
            return
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if send_body:
            self.wfile.write(body)


def main():
    with ThreadingHTTPServer(("127.0.0.1", 0), DownloadHandler) as server:
        server.download_ranges = []
        server_thread = Thread(target=server.serve_forever)
        server_thread.start()
        try:
            with TemporaryDirectory(prefix="downloader-cpp-") as download_dir:
                run = subprocess.run(
                    [
                        sys.argv[1],
                        "--json",
                        "--connections",
                        "4",
                        "--dir",
                        download_dir,
                        f"http://127.0.0.1:{server.server_port}/payload.bin",
                    ],
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                    timeout=45,
                )
                if run.returncode:
                    raise RuntimeError(f"dlx exited {run.returncode}\n{run.stdout}\n{run.stderr}")
                events = [json.loads(line) for line in run.stdout.splitlines()]
                completed = next(event for event in events if event["event"] == "done")
                verification = completed["verification"]
                if verification["state"] != "verified" or verification["actual"] != DIGEST:
                    raise RuntimeError(f"unexpected digest verification: {verification!r}")
                if Path(download_dir, "payload.bin").read_bytes() != PAYLOAD:
                    raise RuntimeError("downloaded file differs from the source payload")
                if len({start for start, end in server.download_ranges if end > start}) < 2:
                    raise RuntimeError(f"expected multiple download ranges: {server.download_ranges!r}")
        finally:
            server.shutdown()
            server_thread.join()


if __name__ == "__main__":
    main()
