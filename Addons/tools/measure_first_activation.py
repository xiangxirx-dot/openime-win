# SPDX-License-Identifier: GPL-3.0-or-later
"""量「首次激活」耗时：从按下第一个键到候选窗出现。

用法：python measure_first_activation.py
要求先删掉用户目录里的编译产物（%LOCALAPPDATA%\\XiangLocalPinyin\\Rime\\build），
这样这次激活就是真的从 21 万词词典现场编译。
"""

import ctypes
import ctypes.wintypes as wt
import subprocess
import time

user32 = ctypes.windll.user32


def candidates_window():
    found = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def cb(hwnd, _):
        buf = ctypes.create_unicode_buffer(180)
        user32.GetClassNameW(hwnd, buf, 180)
        if "Candidate" in buf.value and user32.IsWindowVisible(hwnd):
            found.append(buf.value)
            return False
        return True

    user32.EnumWindows(cb, 0)
    return found


def tap(vk):
    user32.keybd_event(vk, 0, 0, 0)
    user32.keybd_event(vk, 0, 2, 0)


def focus(hwnd):
    for attempt in range(3):
        user32.ShowWindow(hwnd, 9)
        user32.SetForegroundWindow(hwnd)
        time.sleep(0.15)
        if user32.GetForegroundWindow() == hwnd:
            return True
    return False


proc = subprocess.Popen(["notepad.exe"])
time.sleep(2.5)
hwnd = user32.FindWindowW("Notepad", None)
if not hwnd:
    print("找不到记事本窗口")
    raise SystemExit(1)
print("focus:", focus(hwnd))
time.sleep(0.3)

started = time.perf_counter()
tap(ord("N"))                      # 第一个键：触发 TSF 激活 + 词典编译
seen = None
for _ in range(400):               # 最多等 20 秒
    if candidates_window():
        seen = time.perf_counter() - started
        break
    time.sleep(0.05)

if seen is None:
    print("候选窗 20 秒内没出现")
else:
    print(f"首次激活到候选窗出现: {seen * 1000:.0f} ms")
for ch in "ihao":
    tap(ord(ch.upper()))
time.sleep(0.8)
print("候选窗:", candidates_window())
for _ in range(6):
    tap(0x1B)
proc.terminate()
