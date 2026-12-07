# SPDX-License-Identifier: GPL-3.0-or-later
"""给皮肤各拍一张明/暗预览图。

用法（在仓库根目录）：
    python Addons/tools/shoot.py [皮肤文件名] [拼音串]

做的事：
  1. 用 OPENIME_SKIN_FILE 直接把引擎指到仓库里的皮肤文件；
  2. 依次以 OPENIME_FORCE_THEME=dark / light 跑 preview.exe；
  3. 把 panel-screen.bmp 转成 out/<皮肤名>-dark.png / -light.png。

不写 %LOCALAPPDATA%\\OpenIME\\active.openime-skin，是因为这台机器上还挂着
别的输入法实例（甚至是别的皮肤在装自己），那一个「活动皮肤」文件随时会被换掉，
预览就会拍到别人家的皮肤。
"""
import os
import pathlib
import subprocess
import sys

from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parents[2]
OUT = ROOT / "Addons" / "tools" / "out"
PREVIEW = OUT / "preview.exe"


def shoot(skin: pathlib.Path, code: str) -> list[pathlib.Path]:
    made = []
    for theme in ("dark", "light"):
        shot = OUT / f"shot-{skin.stem}-{theme}.bmp"
        env = dict(os.environ, OPENIME_FORCE_THEME=theme, OPENIME_SKIN_FILE=str(skin),
                   OPENIME_SHOT_PATH=str(shot), OPENIME_SHOT_X="40",
                   OPENIME_SHOT_Y=str(520 if theme == "dark" else 300))
        subprocess.run([str(PREVIEW), code], cwd=str(OUT), env=env,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
        png = OUT / f"{skin.stem}-{theme}.png"
        Image.open(shot).save(png)
        made.append(png)
        print(f"{theme}: {Image.open(png).size} -> {png.name}")
    return made


if __name__ == "__main__":
    name = sys.argv[1] if len(sys.argv) > 1 else "铸字局.openime-skin"
    pinyin = sys.argv[2] if len(sys.argv) > 2 else "gonggongjiaotong"
    for path in shoot(ROOT / "skins" / name, pinyin):
        print(path)
