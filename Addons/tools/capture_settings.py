# SPDX-License-Identifier: GPL-3.0-or-later
import ctypes, ctypes.wintypes as wt, subprocess, sys, time
from PIL import Image, ImageGrab

exe = sys.argv[1] if len(sys.argv) > 1 else r"settings\OpenIMESettings.exe"
out = sys.argv[2] if len(sys.argv) > 2 else r"settings\shot.png"
proc = subprocess.Popen([exe], creationflags=0x00000008)
time.sleep(2.0)
u = ctypes.windll.user32
hwnd = u.FindWindowW("OpenIMESettings", None)
if not hwnd:
    proc.kill()
    raise SystemExit("window not found")
u.SetWindowPos(hwnd, -1, 40, 20, 0, 0, 0x0041)
u.SetForegroundWindow(hwnd)
time.sleep(1.2)

rc = wt.RECT()
u.GetWindowRect(hwnd, ctypes.byref(rc))
full = ImageGrab.grab(all_screens=True)
# PIL resets the process dpi awareness, so the rect may come back in 96-dpi
# units while the grabbed bitmap is in physical pixels. Scale to match instead
# of trusting either one.
scale = full.width / u.GetSystemMetrics(0)
box = (int(rc.left * scale), int(rc.top * scale), int(rc.right * scale), int(rc.bottom * scale))
full.crop(box).save(out)
print("saved", out, box[2] - box[0], box[3] - box[1], "scale", scale)
proc.kill()
