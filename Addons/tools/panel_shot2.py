# SPDX-License-Identifier: GPL-3.0-or-later
"""DPI 感知的设置面板截图（之前的版本没声明 DPI 感知，抓到的是虚拟化坐标）。"""

import ctypes
import ctypes.wintypes as wt
import subprocess
import sys
import time

from PIL import Image

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
try:  # 200% 缩放下必须先声明感知，否则 GetWindowRect 返回一半的尺寸
    user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
except Exception:
    user32.SetProcessDPIAware()


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
                ("biPlanes", wt.WORD), ("biBitCount", wt.WORD), ("biCompression", wt.DWORD),
                ("biSizeImage", wt.DWORD), ("biXPelsPerMeter", wt.LONG), ("biYPelsPerMeter", wt.LONG),
                ("biClrUsed", wt.DWORD), ("biClrImportant", wt.DWORD)]


def find_panel():
    found = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def cb(hwnd, _):
        buf = ctypes.create_unicode_buffer(256)
        user32.GetClassNameW(hwnd, buf, 256)
        if buf.value == "OpenIMESettings" and user32.IsWindowVisible(hwnd):
            found.append(hwnd)
        return True

    user32.EnumWindows(cb, 0)
    return found[0]


def shot(hwnd, path, w, h):
    hdc = user32.GetWindowDC(hwnd)
    mdc = gdi32.CreateCompatibleDC(hdc)
    bmp = gdi32.CreateCompatibleBitmap(hdc, w, h)
    gdi32.SelectObject(mdc, bmp)
    user32.PrintWindow(hwnd, mdc, 2)
    bi = BITMAPINFOHEADER()
    bi.biSize = ctypes.sizeof(bi)
    bi.biWidth, bi.biHeight = w, -h
    bi.biPlanes, bi.biBitCount = 1, 32
    buf = ctypes.create_string_buffer(w * h * 4)
    gdi32.GetDIBits(mdc, bmp, 0, h, buf, ctypes.byref(bi), 0)
    Image.frombuffer("RGBA", (w, h), buf, "raw", "BGRA", 0, 1).convert("RGB").save(path)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mdc)
    user32.ReleaseDC(hwnd, hdc)


def main():
    exe, out = sys.argv[1], sys.argv[2]
    notches = int(sys.argv[3]) if len(sys.argv) > 3 else 0
    yfrac = float(sys.argv[4]) if len(sys.argv) > 4 else 0.45
    subprocess.Popen([exe])
    time.sleep(2.0)
    hwnd = find_panel()
    rect = wt.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(rect))
    w, h = rect.right - rect.left, rect.bottom - rect.top
    if notches:
        # 滚轮位置要落在皮肤网格里：它从「皮肤」标题下方 154 处开始。
        point = (rect.left + w // 2) | ((rect.top + int(h * yfrac)) << 16)
        user32.PostMessageW(hwnd, 0x0200, 0, point)  # WM_MOUSEMOVE 先更新 mouse_y
        time.sleep(0.1)
        for _ in range(notches):
            user32.PostMessageW(hwnd, 0x020A, (0xFF88 << 16) & 0xFFFFFFFF, point)
            time.sleep(0.05)
        time.sleep(0.4)
    shot(hwnd, out, w, h)
    print("shot", out, f"{w}x{h}", "notches", notches)


main()
