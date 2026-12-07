# SPDX-License-Identifier: GPL-3.0-or-later
"""在纯色背上给每个皮肤拍候选窗，让半透明皮肤不再带着桌面。

跑法（仓库根目录）：python Addons/tools/_site_shots.py
产物：docs/assets/skin-*.png（底就是页面的地面色，直接贴进网页）+ panel.png
"""

import os
import pathlib
import subprocess
import tkinter as tk

from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parents[2]
OUT = ROOT / "Addons" / "tools" / "out"
PREVIEW = OUT / "preview.exe"
DEST = ROOT / "docs" / "assets"
CODE = "gonggongjiaotong"
GROUND = "#ebe5e3"  # 与页面 --ground 同一个值

SKINS = ["离析", "墨韵", "铸字局", "薄荷", "简约女巫", "潮汐测绘", "将进酒", "暮色星云"]


def shoot_all() -> None:
    root = tk.Tk()
    root.overrideredirect(True)
    root.geometry(f"{root.winfo_screenwidth()}x{root.winfo_screenheight()}+0+0")
    root.configure(bg=GROUND)
    root.update()
    root.after(150, lambda: None)
    root.update()

    DEST.mkdir(parents=True, exist_ok=True)
    for i, skin in enumerate(SKINS, start=1):
        path = ROOT / "skins" / f"{skin}.openime-skin"
        bmp = OUT / f"_site_{skin}.bmp"
        bmp.unlink(missing_ok=True)
        env = dict(os.environ,
                   OPENIME_SKIN_FILE=str(path),
                   OPENIME_SHOT_PATH=str(bmp),
                   OPENIME_SHOT_X="40",
                   OPENIME_SHOT_Y="520")
        subprocess.run([str(PREVIEW), CODE], cwd=str(OUT), env=env,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
        root.update()
        if not bmp.exists():
            print(skin, "抓图失败")
            continue
        im = Image.open(bmp).convert("RGB")
        im.save(DEST / f"skin-{i}.png", optimize=True)
        print(skin, im.size)

    root.destroy()


def panel() -> None:
    im = Image.open(OUT / "pd_p1.png").convert("RGB").crop((0, 52, 1255, 1180))
    im.thumbnail((1000, 1000), Image.LANCZOS)
    im.save(DEST / "panel.png", optimize=True)
    print("panel", im.size)


if __name__ == "__main__":
    shoot_all()
    panel()
