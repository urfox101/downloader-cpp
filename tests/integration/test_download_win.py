"""Exercise the Windows CLI and WinHTTP with a local range-capable origin."""

import hashlib
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Thread
import time

TOKEN = "0123456789abcdef0123456789abcdef"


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
                if len(sys.argv) > 2:
                    check_remote_control(sys.argv[2], server.server_port, download_dir)
        finally:
            server.shutdown()
            server_thread.join()


def check_remote_control(dlxctl, origin_port, download_dir):
    """Drive a headless `dlxctl serve` through the remote HTTP API."""
    with TemporaryDirectory(prefix="downloader-cpp-state-") as state_dir:
        serve = subprocess.Popen(
            [dlxctl, "--data-dir", state_dir, "--token", TOKEN, "--json", "serve", "--bind", "127.0.0.1:0"],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            encoding="utf-8",
        )
        try:
            ready = json.loads(serve.stdout.readline())
            endpoint = "http://" + ready["data"]["listening"]

            def ctl(*args, token=TOKEN):
                run = subprocess.run(
                    [dlxctl, "--json", "--endpoint", endpoint, "--token", token, *args],
                    capture_output=True, text=True, encoding="utf-8", timeout=60,
                )
                return run.returncode, json.loads(run.stdout) if run.stdout.strip() else None

            code, body = ctl("list", token="wrong-token-wrong-token")
            if code != 4 or body["error"]["code"] != "auth":
                raise RuntimeError(f"wrong token: exit {code} {body!r}")

            remote_dir = str(Path(download_dir, "remote"))
            # Added paused: a loopback download can finish before the next command starts,
            # and a finished download no longer counts as a duplicate.
            code, body = ctl("add", f"http://127.0.0.1:{origin_port}/payload.bin", "-d", remote_dir,
                             "--unique", "--paused")
            if code != 0:
                raise RuntimeError(f"remote add failed: exit {code} {body!r}")
            task_id = str(body["data"]["id"])

            code, body = ctl("add", f"http://127.0.0.1:{origin_port}/payload.bin", "--unique")
            if code != 6:
                raise RuntimeError(f"duplicate add: exit {code} {body!r}")

            code, body = ctl("start", task_id)
            if code != 0:
                raise RuntimeError(f"remote start failed: exit {code} {body!r}")

            code, body = ctl("wait", task_id, "--timeout", "45")
            if code != 0:
                raise RuntimeError(f"remote wait failed: exit {code} {body!r}")
            if Path(remote_dir, "payload.bin").read_bytes() != PAYLOAD:
                raise RuntimeError("remote download differs from the source payload")

            code, body = ctl("status", task_id)
            if code != 0 or body["data"]["id"] != int(task_id):
                raise RuntimeError(f"remote status: exit {code} {body!r}")
            code, body = ctl("remove", task_id)
            if code != 0:
                raise RuntimeError(f"remote remove: exit {code} {body!r}")
        finally:
            serve.terminate()
            try:
                serve.wait(timeout=10)
            except subprocess.TimeoutExpired:
                serve.kill()
            time.sleep(0.2)


if __name__ == "__main__":
    main()
