# SPDX-License-Identifier: GPL-3.0-or-later
"""把设置面板的皮肤列表往下滚 N 格并截图，用来看下半部分的皮肤卡片。"""

import ctypes
import ctypes.wintypes as wt
import subprocess
import sys
import time

from PIL import Image

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
                ("biPlanes", wt.WORD), ("biBitCount", wt.WORD), ("biCompression", wt.DWORD),
                ("biSizeImage", wt.DWORD), ("biXPelsPerMeter", wt.LONG), ("biYPelsPerMeter", wt.LONG),
                ("biClrUsed", wt.DWORD), ("biClrImportant", wt.DWORD)]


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
    exe, out, notches = sys.argv[1], sys.argv[2], int(sys.argv[3])
    subprocess.Popen([exe])
    time.sleep(2.0)
    hwnd = find_panel("OpenIMESettings")[0]
    rect = wt.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(rect))
    w, h = rect.right - rect.left, rect.bottom - rect.top
    # 滚轮处理读的是 ui->mouse_y（上一次 WM_MOUSEMOVE 记下的逻辑坐标 / scale），
    # 所以先往皮肤列表中间发一次移动，再发滚轮。
    move = (w // 2) | ((h // 2) << 16)
    user32.PostMessageW(hwnd, 0x0200, 0, move)
    time.sleep(0.2)
    # WM_MOUSEWHEEL 的 lparam 是屏幕坐标，wparam 高 16 位是滚动量（负数=往下）。
    point = (rect.left + w // 2) | ((rect.top + h // 2) << 16)
    for _ in range(notches):
        user32.PostMessageW(hwnd, 0x020A, (0xFF88 << 16) & 0xFFFFFFFF, point)
        time.sleep(0.05)
    time.sleep(0.4)
    shot(hwnd, out, w, h)
    print("scrolled", notches, "notches ->", out)


main()
