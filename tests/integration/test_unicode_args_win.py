"""Unicode command-line arguments, folders and file names reach the Windows CLIs intact."""

import hashlib
import json
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Thread
from urllib.parse import quote, unquote

PAYLOAD = hashlib.shake_256(b"downloader-cpp unicode fixture").digest(96 * 1024)

# CJK, a combining-free accented letter, a space and a non-BMP character (surrogate pair).
FOLDER = "下載 目錄 é😀"
STATE = "狀態 資料夾 ü"
OUT_NAME = "輸出 檔案 ñ😀.bin"
URL_NAME = "網址 名稱 ö.bin"
HEADER_NAME = "標頭 檔名 å😀.bin"


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_HEAD(self):
        self.serve(False)

    def do_GET(self):
        self.serve(True)

    def serve(self, send_body):
        path = unquote(self.path)
        if path not in ("/plain.bin", "/" + URL_NAME, "/disposition"):
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(PAYLOAD)))
        if path == "/disposition":
            self.send_header(
                "Content-Disposition",
                "attachment; filename=\"fallback.bin\"; filename*=UTF-8''" + quote(HEADER_NAME),
            )
        self.end_headers()
        if send_body:
            self.wfile.write(PAYLOAD)


def run(args, env=None):
    done = subprocess.run(
        args, capture_output=True, text=True, encoding="utf-8", timeout=45, env=env)
    if done.returncode:
        raise RuntimeError(f"{args!r} exited {done.returncode}\n{done.stdout}\n{done.stderr}")
    return done.stdout


def expect_file(folder, name):
    names = sorted(p.name for p in folder.iterdir())
    if names != [name]:
        raise RuntimeError(f"expected only {name!r} in {folder}, found {names!r}")
    if (folder / name).read_bytes() != PAYLOAD:
        raise RuntimeError(f"{name!r} differs from the source payload")


def main():
    dlx, dlxctl = sys.argv[1], sys.argv[2]
    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        thread = Thread(target=server.serve_forever)
        thread.start()
        try:
            origin = f"http://127.0.0.1:{server.server_port}"
            with TemporaryDirectory(prefix="downloader-cpp-unicode-") as base:
                base = Path(base)

                # --dir and --out given as Unicode arguments.
                first = base / FOLDER / "a"
                events = run([dlx, "--json", "--dir", str(first), "--out", OUT_NAME,
                              origin + "/plain.bin"])
                expect_file(first, OUT_NAME)
                done = next(e for e in map(json.loads, events.splitlines()) if e["event"] == "done")
                if Path(done["path"]) != first / OUT_NAME:
                    raise RuntimeError(f"reported path {done['path']!r} is not the Unicode path")

                # Name taken from a percent-encoded URL path.
                second = base / FOLDER / "b"
                run([dlx, "--quiet", "--dir", str(second), origin + "/" + quote(URL_NAME)])
                expect_file(second, URL_NAME)

                # Name taken from an RFC 5987 Content-Disposition header.
                third = base / FOLDER / "c"
                run([dlx, "--quiet", "--dir", str(third), origin + "/disposition"])
                expect_file(third, HEADER_NAME)

                # State folder from the environment and from --data-dir; Unicode --dir
                # survives the queue file.
                state = base / STATE
                state.mkdir()
                env = dict(os.environ, DOWNLOADER_STATE_DIR=str(state))
                target = base / FOLDER / "d"
                run([dlxctl, "--local", "--json", "add", "--paused", "--dir", str(target),
                     origin + "/plain.bin"], env=env)
                if not (state / "downloads.json").is_file():
                    raise RuntimeError("the queue was not written under the Unicode state folder")
                env.pop("DOWNLOADER_STATE_DIR")
                listed = json.loads(run(
                    [dlxctl, "--local", "--json", "--data-dir", str(state), "list"], env=env))
                paths = [Path(item["path"]) for item in listed["data"]]
                if paths != [target / "plain.bin"]:
                    raise RuntimeError(f"queue paths {paths!r} lost the Unicode folder")
        finally:
            server.shutdown()
            thread.join()


if __name__ == "__main__":
    main()
