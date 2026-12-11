"""Moving the selection keeps the list's size: the details card never flashes away.

A click or an arrow key makes the list deselect the old row, scroll the new one into view
and only then select it. The GUI used to update the details on the deselect, so every
selection change hid the card, grew the list over it and shrank it back. Watch the list's
window rect from outside (out-of-context WinEvents) while arrow keys walk the selection.
"""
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
win_event = ctypes.WINFUNCTYPE(None, w.HANDLE, w.DWORD, w.HWND, w.LONG, w.LONG, w.DWORD, w.DWORD)
user.EnumWindows.argtypes = [callback, w.LPARAM]
user.EnumChildWindows.argtypes = [w.HWND, callback, w.LPARAM]
user.GetWindowThreadProcessId.argtypes = [w.HWND, ctypes.POINTER(w.DWORD)]
user.GetClassNameW.argtypes = [w.HWND, w.LPWSTR, ctypes.c_int]
user.GetWindowRect.argtypes = [w.HWND, ctypes.POINTER(w.RECT)]
user.PostMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
user.SendMessageW.argtypes = [w.HWND, w.UINT, w.WPARAM, w.LPARAM]
user.SendMessageW.restype = ctypes.c_ssize_t
user.SetWinEventHook.argtypes = [w.DWORD, w.DWORD, w.HMODULE, win_event, w.DWORD, w.DWORD, w.DWORD]
user.SetWinEventHook.restype = w.HANDLE
user.UnhookWinEvent.argtypes = [w.HANDLE]
user.PeekMessageW.argtypes = [ctypes.POINTER(w.MSG), w.HWND, w.UINT, w.UINT, w.UINT]
user.TranslateMessage.argtypes = [ctypes.POINTER(w.MSG)]
user.DispatchMessageW.argtypes = [ctypes.POINTER(w.MSG)]

WM_CLOSE = 0x0010
WM_KEYDOWN = 0x0100
WM_KEYUP = 0x0101
VK_DOWN = 0x28
VK_UP = 0x26
LVM_GETITEMCOUNT = 0x1004
LVM_GETNEXTITEM = 0x100C
LVNI_SELECTED = 0x0002
EVENT_OBJECT_LOCATIONCHANGE = 0x800B
WINEVENT_OUTOFCONTEXT = 0x0000
OBJID_WINDOW = 0


def windows(pid):
    found = []

    @callback
    def visit(hwnd, _):
        owner = w.DWORD()
        user.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid:
            found.append(hwnd)
        return True

    user.EnumWindows(visit, 0)
    return found


def class_name(hwnd):
    cls = ctypes.create_unicode_buffer(256)
    user.GetClassNameW(hwnd, cls, len(cls))
    return cls.value


def child_of_class(parent, name):
    found = []

    @callback
    def visit(hwnd, _):
        if class_name(hwnd) == name:
            found.append(hwnd)
        return True

    user.EnumChildWindows(parent, visit, 0)
    return next(iter(found), None)


def rect(hwnd):
    r = w.RECT()
    user.GetWindowRect(hwnd, ctypes.byref(r))
    return (r.left, r.top, r.right, r.bottom)


def pump(seconds):
    end = time.monotonic() + seconds
    msg = w.MSG()
    while time.monotonic() < end:
        while user.PeekMessageW(ctypes.byref(msg), None, 0, 0, 1):
            user.TranslateMessage(ctypes.byref(msg))
            user.DispatchMessageW(ctypes.byref(msg))
        time.sleep(0.005)


def task(i, folder):
    total = 1_000_000 + i * 4096
    return {"added": 1_700_000_000 + i, "category": i % 7, "conflict": 0, "connections": 4,
            "dir": folder, "file_name": f"selection-{i:03d}.bin", "had_cookie": False, "id": i,
            "kind": 0, "priority": 0, "resumable": True,
            "segments": [{"end": total, "pos": total, "start": 0}], "speed_limit": 0,
            "status": 4, "total": total, "url": f"http://127.0.0.1:9/selection-{i:03d}.bin"}


def test_selection(exe, rng):
    with tempfile.TemporaryDirectory(prefix="dlcpp-selection-") as temp:
        settings = {"language": "en", "watch_clipboard": False, "remote": {"enabled": False}}
        Path(temp, "settings.json").write_text(json.dumps(settings), encoding="utf-8")
        count = rng.randint(12, 40)
        tasks = [task(i, Path(temp).as_posix()) for i in range(1, count + 1)]
        Path(temp, "downloads.json").write_text(json.dumps(tasks), encoding="utf-8")
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = subprocess.SW_HIDE
        process = subprocess.Popen([exe], cwd=temp, startupinfo=startup,
                                   env={**os.environ, "DOWNLOADER_STATE_DIR": temp})
        hook = None
        main = None
        try:
            end = time.monotonic() + 10
            while time.monotonic() < end and process.poll() is None and not main:
                main = next((h for h in windows(process.pid) if class_name(h) == "DownloaderCppMainWnd"), None)
                time.sleep(.05)
            if not main:
                raise RuntimeError(f"no main window for pid {process.pid} (exit {process.poll()})")
            lv = child_of_class(main, "SysListView32")
            end = time.monotonic() + 10
            while time.monotonic() < end and user.SendMessageW(lv, LVM_GETITEMCOUNT, 0, 0) != count:
                time.sleep(.05)
            if user.SendMessageW(lv, LVM_GETITEMCOUNT, 0, 0) != count:
                raise RuntimeError(f"list never showed the {count} downloads")

            moves = []

            @win_event
            def on_event(_hook, event, hwnd, id_object, _child, _thread, _time):
                if hwnd == lv and id_object == OBJID_WINDOW:
                    moves.append(rect(lv))

            hook = user.SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, None,
                                        on_event, process.pid, 0, WINEVENT_OUTOFCONTEXT)
            if not hook:
                raise RuntimeError("SetWinEventHook failed")

            def key(vk):
                user.PostMessageW(lv, WM_KEYDOWN, vk, 1)
                user.PostMessageW(lv, WM_KEYUP, vk, 0xC0000001)
                pump(.25)

            full = rect(lv)
            key(VK_DOWN)  # selects the first row: the details card opens once
            if user.SendMessageW(lv, LVM_GETNEXTITEM, ctypes.c_size_t(-1).value, LVNI_SELECTED) != 0:
                raise RuntimeError("the first arrow key did not select the first row")
            with_details = rect(lv)
            if with_details[3] >= full[3]:
                raise RuntimeError(f"the details card did not open: list {full} -> {with_details}")

            moves.clear()
            row = 0
            for _ in range(rng.randint(6, 12)):
                vk = VK_DOWN if row == 0 or (row < count - 1 and rng.random() < .75) else VK_UP
                key(vk)
                row += 1 if vk == VK_DOWN else -1
                selected = user.SendMessageW(lv, LVM_GETNEXTITEM, ctypes.c_size_t(-1).value, LVNI_SELECTED)
                if selected != row:
                    raise RuntimeError(f"expected row {row} selected, got {selected}")
            if moves:
                raise RuntimeError(f"the list moved or resized {len(moves)} times while the selection "
                                   f"moved between rows: {moves[:6]} (details layout {with_details})")
            if rect(lv) != with_details:
                raise RuntimeError(f"list rect {rect(lv)} != {with_details}")
        finally:
            if hook:
                user.UnhookWinEvent(hook)
            if main:
                user.PostMessageW(main, WM_CLOSE, 0, 0)
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


if __name__ == "__main__":
    exe = str(Path(sys.argv[1]).resolve())
    rng = random.Random(0x5E1EC7)
    for _ in range(3):
        test_selection(exe, rng)
