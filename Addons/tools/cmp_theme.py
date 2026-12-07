# SPDX-License-Identifier: GPL-3.0-or-later
import os

from PIL import Image, ImageChops

BASE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "out")


def load(name):
    return Image.open(os.path.join(BASE, name + ".bmp")).convert("RGB")


for a, b in [
    ("tm_dark", "ref_light"),
    ("tm_dark", "ref_dark"),
    ("tm_light", "ref_light"),
    ("tm_light", "ref_dark"),
]:
    diff = ImageChops.difference(load(a), load(b))
    box = diff.getbbox()
    if box is None:
        print(f"{a} vs {b}: IDENTICAL")
    else:
        print(f"{a} vs {b}: bbox={box} max={diff.convert('L').getextrema()[1]}")
