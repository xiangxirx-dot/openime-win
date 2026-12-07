# SPDX-License-Identifier: GPL-3.0-or-later
"""把 wine_shot 的逐帧 BMP 拼成一张对照表（预乘 alpha 合成到底色上）。
    python contact.py <帧目录> <输出.png> [每行几张] [起始帧] [张数] [底色 #RRGGBB]"""
import sys
from pathlib import Path
from PIL import Image, ImageDraw

src, dst = Path(sys.argv[1]), sys.argv[2]
cols = int(sys.argv[3]) if len(sys.argv) > 3 else 3
first = int(sys.argv[4]) if len(sys.argv) > 4 else 0
count = int(sys.argv[5]) if len(sys.argv) > 5 else 999
bg = sys.argv[6] if len(sys.argv) > 6 else "#2B2B30"
labels = {}
if (src / "frames.txt").exists():
    for line in (src / "frames.txt").read_text().splitlines():
        name, ms, label = line.split(" ", 2)
        labels[name] = f"{name} {ms}ms {label}"
frames = sorted(src.glob("f*.bmp"))[first:first + count]
tiles = []
for f in frames:
    im = Image.open(f).convert("RGBA")
    # DIB 是预乘 alpha：反预乘后再正常合成
    r, g, b, a = im.split()
    base = Image.new("RGBA", im.size, bg)
    px = im.load()
    out = Image.new("RGBA", im.size)
    op = out.load()
    for y in range(im.size[1]):
        for x in range(im.size[0]):
            R, G, B, A = px[x, y]
            if A:
                op[x, y] = (min(255, R * 255 // A), min(255, G * 255 // A), min(255, B * 255 // A), A)
    base.alpha_composite(out)
    d = ImageDraw.Draw(base)
    d.text((6, 4), labels.get(f.stem, f.stem), fill=(255, 80, 80, 255))
    tiles.append(base)
w, h = tiles[0].size
rows = (len(tiles) + cols - 1) // cols
sheet = Image.new("RGBA", (w * cols, h * rows), bg)
for i, t in enumerate(tiles):
    sheet.paste(t, ((i % cols) * w, (i // cols) * h))
sheet.convert("RGB").save(dst)
print(dst, sheet.size, len(tiles))
