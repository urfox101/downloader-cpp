"""Inspect the real Win32 title before any language change or window text update."""
import ctypes
from ctypes import wintypes as w
import json
import os
import random
import subprocess
import sys
import tempfile
import time
from pathlib import Path

user = ctypes.WinDLL("user32", use_last_error=True)
callback = ctypes.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
user.EnumWindows.argtypes = [callback, w.LPARAM]
user.GetWindowThreadProcessId.argtypes = [w.HWND, ctypes.POINTER(w.DWORD)]
user.GetClassNameW.argtypes = [w.HWND, w.LPWSTR, ctypes.c_int]
user.GetWindowTextW.argtypes = [w.HWND, w.LPWSTR, ctypes.c_int]
user.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]


def main_window(pid):
    found = []

    @callback
    def visit(hwnd, _):
        owner = w.DWORD()
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid:
            cls = ctypes.create_unicode_buffer(256)
            user.GetClassNameW(hwnd, cls, len(cls))
            if cls.value == "DownloaderCppMainWnd":
                found.append(hwnd)
        return True

    user.EnumWindows(visit, 0)
    return next(iter(found), None)


def test_title(exe, language):
    with tempfile.TemporaryDirectory(prefix="dlcpp-title-") as temp:
        settings = {"language": language, "watch_clipboard": False, "remote": {"enabled": False}}
        Path(temp, "settings.json").write_text(json.dumps(settings), encoding="utf-8")
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = subprocess.SW_HIDE
        process = subprocess.Popen([exe], cwd=temp, startupinfo=startup,
                                   env={**os.environ, "DOWNLOADER_STATE_DIR": temp})
        try:
            user.WaitForInputIdle.argtypes = [w.HANDLE, w.DWORD]
            user.WaitForInputIdle(int(process._handle), 10000)
            end = time.monotonic() + 10
            hwnd = None
            while time.monotonic() < end and process.poll() is None:
                hwnd = main_window(process.pid)
                if hwnd:
                    break
                time.sleep(.05)
            if not hwnd:
                raise RuntimeError(f"{language}: no main window for pid {process.pid}")
            title = ctypes.create_unicode_buffer(256)
            user.GetWindowTextW(hwnd, title, len(title))
            if title.value != "Downloader":
                raise RuntimeError(f"{language}: unexpected title {title.value!r}")
            user.PostMessageW(hwnd, 0x0010, 0, 0)  # WM_CLOSE
            process.wait(timeout=10)
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()


if __name__ == "__main__":
    languages = ["en", "en-US", "zh-TW"]
    random.Random(0x55BEC0C).shuffle(languages)
    for language in languages:
        test_title(str(Path(sys.argv[1]).resolve()), language)
