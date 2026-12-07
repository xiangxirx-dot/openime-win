# SPDX-License-Identifier: GPL-3.0-or-later
"""在设置面板上做一次真实鼠标点击（屏幕坐标），用完把光标放回原处。"""

import ctypes
import ctypes.wintypes as wt
import subprocess
import sys
import time


class POINT(ctypes.Structure):
    _fields_ = [("x", wt.LONG), ("y", wt.LONG)]


user32 = ctypes.windll.user32
user32.SetCursorPos.argtypes = [ctypes.c_int, ctypes.c_int]
user32.mouse_event.argtypes = [wt.DWORD, wt.DWORD, wt.DWORD, wt.DWORD, ctypes.c_void_p]


def find_panel(cls_name):
    found = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def cb(hwnd, _):
        buf = ctypes.create_unicode_buffer(256)
        user32.GetClassNameW(hwnd, buf, 256)
        if buf.value == cls_name and user32.IsWindowVisible(hwnd):
            found.append(hwnd)
        return True

    user32.EnumWindows(cb, 0)
    return found


def main():
    exe, cx, cy = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
    subprocess.Popen([exe])
    time.sleep(2.0)

    windows = find_panel("OpenIMESettings")
    if not windows:
        print("panel not found")
        return 1
    hwnd = windows[0]
    rect = wt.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(rect))
    origin = POINT()
    user32.GetCursorPos(ctypes.byref(origin))

    left = rect.left
    top = rect.top
    user32.SetCursorPos(left + cx, top + cy)
    time.sleep(0.15)
    user32.mouse_event(0x0002, 0, 0, 0, None)   # MOUSEEVENTF_LEFTDOWN
    time.sleep(0.05)
    user32.mouse_event(0x0004, 0, 0, 0, None)   # MOUSEEVENTF_LEFTUP
    time.sleep(0.45)
    user32.SetCursorPos(origin.x, origin.y)
    print("clicked", left + cx, top + cy)
    return 0


sys.exit(main())
