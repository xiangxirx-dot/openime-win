# SPDX-License-Identifier: GPL-3.0-or-later
import os

from PIL import Image

BASE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "out")
# 候选窗主体：避开左侧桌面和右侧图标，只看皮肤自己的面板与字。
BOX = (60, 45, 840, 350)

for name in ("ref_light", "ref_dark", "tm_light", "tm_dark"):
    im = Image.open(os.path.join(BASE, name + ".bmp")).convert("RGB")
    crop = im.crop(BOX)
    px = list(crop.getdata())
    avg = tuple(round(sum(p[i] for p in px) / len(px)) for i in range(3))
    luma = round(sum(0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2] for p in px) / len(px), 1)
    print(f"{name:10s} avg={avg} luma={luma}")
