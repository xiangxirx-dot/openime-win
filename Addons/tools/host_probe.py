# SPDX-License-Identifier: GPL-3.0-or-later
"""宿主矩阵探针：在 Chromium（Edge）与资源管理器地址栏里敲拼音，确认候选窗出现、上屏正确。

用法：
    python Addons/tools/host_probe.py edge nihao zhongguo
    python Addons/tools/host_probe.py explorer nihao      # 只验证候选窗，按 Esc 不留痕

会打印每个输入的候选窗类名/位置；edge 模式最后用剪贴板回读 textarea，确认上屏文本。
截图落在 Addons/tools/out/host_*.png。
"""

import ctypes
import ctypes.wintypes as wt
import json
import pathlib
import subprocess
import sys
import tempfile
import time

from PIL import ImageGrab

user32 = ctypes.windll.user32
kernel32 = ctypes.windll.kernel32
user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))   # 这台机器 200% 缩放，不声明会拿到一半尺寸

EDGE = r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe"
OUT = pathlib.Path(__file__).resolve().parent / "out"

kernel32.GlobalLock.argtypes = [wt.HGLOBAL]
kernel32.GlobalLock.restype = ctypes.c_void_p
kernel32.GlobalUnlock.argtypes = [wt.HGLOBAL]
user32.GetClipboardData.argtypes = [wt.UINT]
user32.GetClipboardData.restype = wt.HANDLE
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]


class RECT(ctypes.Structure):
    _fields_ = [("left", wt.LONG), ("top", wt.LONG), ("right", wt.LONG), ("bottom", wt.LONG)]


def all_windows():
    found = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def cb(hwnd, _):
        if user32.IsWindowVisible(hwnd):
            title = ctypes.create_unicode_buffer(512)
            user32.GetWindowTextW(hwnd, title, 512)
            cls = ctypes.create_unicode_buffer(256)
            user32.GetClassNameW(hwnd, cls, 256)
            rect = RECT()
            user32.GetWindowRect(hwnd, ctypes.byref(rect))
            found.append({"hwnd": hwnd, "title": title.value, "cls": cls.value,
                          "rect": (rect.left, rect.top, rect.right, rect.bottom),
                          "w": rect.right - rect.left, "h": rect.bottom - rect.top})
        return True

    user32.EnumWindows(cb, 0)
    return found


def candidates_now(exclude=0):
    return [{"cls": w["cls"], "rect": w["rect"]} for w in all_windows()
            if w["hwnd"] != exclude and w["w"] < 2600 and w["h"] < 700
            and ("candidate" in w["cls"].lower() or "surface" in w["cls"].lower())]


def tap(vk, hold=0.03, gap=0.05):
    user32.keybd_event(vk, 0, 0, 0)
    time.sleep(hold)
    user32.keybd_event(vk, 0, 2, 0)
    time.sleep(gap)


def type_code(code):
    for ch in code:
        tap(ord(ch.upper()), 0.02, 0.03)


def focus(hwnd):
    """抢前台。SetForegroundWindow 单独用几乎必然被前台锁挡住，要连着试几种手段。"""
    user32.SwitchToThisWindow.argtypes = [wt.HWND, wt.BOOL]
    for _ in range(6):
        if user32.GetForegroundWindow() == hwnd:
            return True
        user32.ShowWindow(hwnd, 9)                     # SW_RESTORE
        user32.BringWindowToTop(hwnd)
        target = user32.GetWindowThreadProcessId(hwnd, None)
        current = kernel32.GetCurrentThreadId()
        if target and target != current:
            user32.AttachThreadInput(current, target, True)
            user32.SetForegroundWindow(hwnd)
            user32.SetFocus(hwnd)
            user32.AttachThreadInput(current, target, False)
        else:
            user32.SetForegroundWindow(hwnd)
        if user32.GetForegroundWindow() == hwnd:
            return True
        # ALT 抖一下：让系统认为用户刚操作过，前台锁就松了。
        user32.keybd_event(0x12, 0, 0, 0)
        user32.keybd_event(0x12, 0, 2, 0)
        user32.SetForegroundWindow(hwnd)
        user32.SwitchToThisWindow(hwnd, True)
        time.sleep(0.3)
    return user32.GetForegroundWindow() == hwnd


def read_clipboard():
    for _ in range(20):
        if user32.OpenClipboard(None):
            break
        time.sleep(0.05)
    else:
        return ""
    try:
        handle = user32.GetClipboardData(13)
        if not handle:
            return ""
        ptr = kernel32.GlobalLock(handle)
        try:
            return ctypes.wstring_at(ptr) if ptr else ""
        finally:
            kernel32.GlobalUnlock(handle)
    finally:
        user32.CloseClipboard()


def window_of_pid(pid):
    for w in all_windows():
        owner = wt.DWORD()
        user32.GetWindowThreadProcessId(w["hwnd"], ctypes.byref(owner))
        if owner.value == pid and w["w"] > 500 and w["h"] > 400:
            return w
    return None


def close_leftovers():
    count = 0
    for w in all_windows():
        if "host-probe" in w["title"].lower():
            user32.PostMessageW(w["hwnd"], 0x0010, 0, 0)
            count += 1
    time.sleep(1.0)
    return count


def probe_edge(codes):
    close_leftovers()
    box = pathlib.Path(tempfile.gettempdir()) / "openime-host-probe"
    box.mkdir(parents=True, exist_ok=True)
    page = box / "probe.html"
    page.write_text("<meta charset=utf-8><title>openime-host-probe</title>"
                    "<body style='margin:0;background:#101418'>"
                    "<textarea id=t autofocus style='width:700px;height:200px;margin:40px;font-size:26px'></textarea>",
                    encoding="utf-8")
    # 每次换一个新 profile：Edge 对同一 profile 是单实例，第二个进程会并进旧进程，拿不到窗口。
    profile = box / f"profile_{int(time.time())}"
    # 新 profile 每次都会弹「同步浏览数据」，那个对话框会把点击和键盘全抢走 —— 关掉这些推广。
    flags = ["--no-first-run", "--no-default-browser-check", "--disable-sync",
             "--disable-features=msEdgeSyncPromo,msEdgeIdentityPromo,msEdgeFirstRunExperience",
             "--disable-component-update"]
    proc = subprocess.Popen([EDGE, "--new-window", *flags, f"--user-data-dir={profile}",
                             f"--app=file:///{page.as_posix()}"])
    win = None
    for _ in range(40):
        win = window_of_pid(proc.pid)
        if win:
            break
        time.sleep(0.5)
    if not win:
        return {"error": "edge window not found"}
    rect = win["rect"]
    # 用真实鼠标点击激活窗口：比 SetForegroundWindow 可靠，前台锁不管点击激活。
    user32.SetCursorPos(rect[0] + 300, rect[1] + 170)
    time.sleep(0.15)
    user32.mouse_event(0x0002, 0, 0, 0, 0)
    user32.mouse_event(0x0004, 0, 0, 0, 0)
    time.sleep(0.6)
    if user32.GetForegroundWindow() != win["hwnd"]:
        focus(win["hwnd"])
    if user32.GetForegroundWindow() != win["hwnd"]:
        # 拿不到前台也继续：打字会进到当前前台窗口，脚本至少能报出「没抓到焦点」。
        pass

    report = {"host": "edge", "window": {"cls": win["cls"], "rect": rect}, "codes": []}
    for index, code in enumerate(codes):
        if user32.GetForegroundWindow() != win["hwnd"]:
            report.setdefault("warnings", []).append(f"lost foreground before {code}")
            focus(win["hwnd"])
        type_code(code)
        time.sleep(0.7)
        entry = {"code": code, "candidate_window": candidates_now(win["hwnd"])[:2]}
        ImageGrab.grab(all_screens=True).save(OUT / f"host_edge_{index}.png")
        tap(0x31)          # 数字 1：选第一个候选
        time.sleep(0.5)
        report["codes"].append(entry)

    user32.keybd_event(0x11, 0, 0, 0)
    tap(0x41, 0.02, 0.02)
    tap(0x43, 0.02, 0.02)
    user32.keybd_event(0x11, 0, 2, 0)
    time.sleep(0.5)
    report["textarea"] = read_clipboard()

    user32.PostMessageW(win["hwnd"], 0x0010, 0, 0)
    time.sleep(0.8)
    if proc.poll() is None:
        proc.terminate()
    return report


def probe_explorer(codes):
    target = next((w for w in all_windows() if w["cls"] == "CabinetWClass"), None)
    if not target:
        return {"error": "no explorer window"}
    if not focus(target["hwnd"]):
        return {"error": "cannot take foreground"}
    user32.keybd_event(0x11, 0, 0, 0)   # Ctrl+L 聚焦地址栏
    tap(0x4C, 0.02, 0.02)
    user32.keybd_event(0x11, 0, 2, 0)
    time.sleep(0.5)

    report = {"host": "explorer", "codes": []}
    for index, code in enumerate(codes):
        type_code(code)
        time.sleep(0.7)
        report["codes"].append({"code": code, "candidate_window": candidates_now(target["hwnd"])[:2]})
        ImageGrab.grab(all_screens=True).save(OUT / f"host_explorer_{index}.png")
        tap(0x1B)        # Esc 撤销组合
        time.sleep(0.2)
    tap(0x1B)            # 再 Esc 退出地址栏编辑，不留痕
    return report


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return
    kind, codes = sys.argv[1], sys.argv[2:]
    rapport = probe_edge(codes) if kind == "edge" else probe_explorer(codes)
    (OUT / f"host_{kind}.json").write_text(json.dumps(rapport, ensure_ascii=False, indent=1), encoding="utf-8")
    print(json.dumps(rapport, ensure_ascii=False, indent=1))


main()
