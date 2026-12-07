# SPDX-License-Identifier: GPL-3.0-or-later
"""离析 · MOJIBAKE CITY 皮肤生成器（赛博朋克）。

一座靠坏掉的编码运转的城市。每个中国程序员都认识「锟斤拷」「烫烫烫」「屯屯屯」——
它们是 UTF-8 / GBK 互相读错时留下的尸体。输入法的本职就是编码，所以这块皮肤里：

    每个候选先以「它自己的真实乱码」出现（UTF-8 字节按 GBK 读回），再逐字解码成正确的字；
    街上的霓虹招牌写的全是乱码；敲键时信号撕裂，像解码器在硬扛一段坏数据。

引擎模块分工：
    decode    = 候选乱码逐字解码（新）        glitch    = 敲键信号撕裂：色散 + 条带错位（新）
    scanlines = CRT 扫描线 + 刷新光带（新）   border/orbit = 切缝开机，红色霓虹沿框点亮
    stars     = 窗灯与坏像素                   mist      = 全息城市的双重残影
    seam      = 编码 → 候选的数据总线          press     = 首候选锁定环
    patrol    = 校验光点巡边                   seal      = 「已解码」校验章
    embers    = 雨夜电火花                     exit      = 断线解体

    python Addons/tools/build_mojibake_skin.py

旧引擎读不到 decode/glitch/scanlines 也没关系：未知模块名只是不跑，其余照常。
"""

import base64
import io
import json
import random
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = Path(__file__).resolve().parents[2]

# ── 色板：警报红为主，冷白为字，一点青色做信号 ───────────────────────
RED = (255, 42, 61)
AMBER = (255, 138, 61)
CYAN = (45, 226, 230)
WHITE = (244, 246, 255)


def hexc(rgb):
    return "#%02X%02X%02X" % rgb


def mojibake(text):
    """真实的乱码：UTF-8 字节按 GBK 读回。"""
    return text.encode("utf-8").decode("gbk", errors="ignore")


# ── 一、乱码城市 PNG ─────────────────────────────────────────────────
# 引擎把图拉伸到面板（约 5.5:1）里，所以按这个比例画，再压成 512×512。
VW, VH = 1408, 256
FONT = Path("C:/Windows/Fonts/msyh.ttc")


def font(size):
    return ImageFont.truetype(str(FONT), size, index=1) if FONT.exists() else ImageFont.load_default()


def city_png():
    rnd = random.Random(0xEFBFBD)   # U+FFFD 的 UTF-8 字节，锟斤拷的本体
    img = Image.new("RGBA", (VW, VH), (0, 0, 0, 0))

    # 地平线：低处一层红雾，更低处一点琥珀，上方近乎透明保证编码行可读。
    haze = Image.new("RGBA", (VW, VH), (0, 0, 0, 0))
    hp = haze.load()
    for y in range(VH):
        t = y / (VH - 1)
        a_r = max(0.0, 1 - abs(t - 0.74) / 0.30) ** 1.7 * 84
        a_o = max(0.0, (t - 0.84) / 0.16) ** 1.4 * 40
        a = a_r + a_o
        if a <= 0:
            continue
        c = tuple(int((RED[i] * a_r + AMBER[i] * a_o) / a) for i in range(3))
        for x in range(VW):
            hp[x, y] = c + (int(min(255, a)),)
    img.alpha_composite(haze)

    lights = Image.new("RGBA", (VW, VH), (0, 0, 0, 0))
    ld = ImageDraw.Draw(lights)

    # 远景楼群：暗红黑剪影，窗灯大多是白，偶尔一格坏像素（青/红）。
    far = Image.new("RGBA", (VW, VH), (0, 0, 0, 0))
    fd = ImageDraw.Draw(far)
    x = -10
    while x < VW:
        w = rnd.randint(26, 84)
        h = int(VH * rnd.uniform(0.30, 0.66))
        top = VH - h
        fd.rectangle([x, top, x + w, VH], fill=(54, 14, 22, 225))
        if rnd.random() < 0.3:
            ax = x + rnd.randint(4, max(5, w - 4))
            fd.rectangle([ax, top - rnd.randint(10, 26), ax + 1, top], fill=(54, 14, 22, 225))
            ld.rectangle([ax - 1, top - 28, ax + 2, top - 25], fill=RED + (240,))
        for wy in range(top + 6, VH - 4, 7):
            for wx in range(x + 4, x + w - 4, 6):
                if rnd.random() < 0.09:
                    c = rnd.choice([WHITE, WHITE, AMBER, CYAN, RED])
                    ld.rectangle([wx, wy, wx + 2, wy + 2], fill=c + (rnd.randint(110, 200),))
        x += w + rnd.randint(-6, 4)
    img.alpha_composite(far)

    # 近景楼群：更暗更矮，楼顶一道红/白霓虹边。
    near = Image.new("RGBA", (VW, VH), (0, 0, 0, 0))
    nd = ImageDraw.Draw(near)
    x = -20
    roofs = []
    while x < VW:
        w = rnd.randint(54, 150)
        h = int(VH * rnd.uniform(0.16, 0.36))
        top = VH - h
        nd.rectangle([x, top, x + w, VH], fill=(14, 4, 7, 240))
        roofs.append((x, top, w))
        x += w + rnd.randint(0, 10)
    img.alpha_composite(near)
    for i, (x, top, w) in enumerate(roofs):
        ld.line([x + 2, top, x + w - 2, top], fill=(RED, WHITE, RED, CYAN)[i % 4] + (210,), width=2)

    # 招牌：整条街的店招都是乱码。竖招牌放右侧（候选从左排，右边最常空着），
    # 横招牌贴在编码行高度。
    big, small = font(32), font(17)

    def vertical(cx, top, text, color, frame):
        h = len(text) * 36 + 14
        ld.rounded_rectangle([cx - 23, top, cx + 23, top + h], radius=5, outline=frame + (235,), width=2)
        for i, ch in enumerate(text):
            ld.text((cx, top + 25 + i * 36), ch, font=big, fill=color + (255,), anchor="mm")

    def horizontal(cx, cy, text, color, frame):
        w = int(ld.textlength(text, font=small)) + 18
        ld.rounded_rectangle([cx - w // 2, cy - 13, cx + w // 2, cy + 13], radius=4, outline=frame + (220,), width=2)
        ld.text((cx, cy), text, font=small, fill=color + (255,), anchor="mm")

    # 编码行右侧是整块面板最常空着的地方：大招牌挂在那里。
    # mist 会把图上下各放大 1/7，所以招牌画在图高 30% 处，显示时正好落在编码行。
    wide = font(30)

    def banner(cx, cy, text, color, frame):
        w = int(ld.textlength(text, font=wide)) + 26
        ld.rounded_rectangle([cx - w // 2, cy - 22, cx + w // 2, cy + 22], radius=6, outline=frame + (240,), width=3)
        ld.text((cx, cy), text, font=wide, fill=color + (255,), anchor="mm")

    # 注意：mist 按「面板最大宽度」铺图，普通 4 候选的面板只看得到图的左 55% 左右，
    # 所以招牌集中在图宽 22%–50%（显示时约在面板 40%–90%，正好是拼音右边的空地）。
    horizontal(330, 80, mojibake("夜市"), CYAN, WHITE)   # 「夜市」的真实乱码
    banner(470, 78, "锟斤拷", RED, WHITE)
    banner(640, 74, "烫烫烫", WHITE, RED)
    horizontal(790, 80, "GBK ⇄ UTF-8", AMBER, RED)

    glow = lights.filter(ImageFilter.GaussianBlur(7))
    img.alpha_composite(glow)
    img.alpha_composite(glow)
    img.alpha_composite(lights.filter(ImageFilter.GaussianBlur(2)))
    img.alpha_composite(lights)

    # 雨
    rain = Image.new("RGBA", (VW, VH), (0, 0, 0, 0))
    rd = ImageDraw.Draw(rain)
    for _ in range(170):
        x0 = rnd.randint(0, VW + 40)
        y0 = rnd.randint(-30, VH)
        length = rnd.randint(14, 38)
        rd.line([x0, y0, x0 - length * 0.18, y0 + length], fill=(235, 225, 230, rnd.randint(34, 88)), width=1)
    img.alpha_composite(rain)

    sq = img.resize((512, 512), Image.LANCZOS)
    sq = sq.quantize(colors=256, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.NONE)
    buf = io.BytesIO()
    sq.save(buf, "PNG", optimize=True)
    return buf.getvalue(), img


png, full = city_png()
assert len(png) <= 131072, f"png too large: {len(png)}"
full.save(ROOT / "Addons" / "tools" / "out" / "mojibake-city-full.png")

# ── 二、HUD 图层（面板万分比，全部整数）────────────────────────────────
W, H = 660, 130


def hx(px):
    return int(round(px / W * 10000))


def vy(px):
    return int(round(px / H * 10000))


def rect(x, y, w, h, opacity, color):
    return f"rect,{int(x)},{int(y)},{max(1, int(w))},{max(1, int(h))},{int(opacity)},{color}"


layers = ["image,0,0,10000,10000,240,#FFFFFF",
          rect(0, 0, hx(250), vy(30), 70, "#050203")]

# 四角取景括号：冷白
arm_x, arm_y, t = hx(22), vy(11), 2
inset_x, inset_y = hx(5), vy(5)
for sx, sy in ((1, 1), (-1, 1), (1, -1), (-1, -1)):
    x0 = inset_x if sx > 0 else 10000 - inset_x - arm_x
    y0 = inset_y if sy > 0 else 10000 - inset_y - vy(t)
    layers.append(rect(x0, y0, arm_x, vy(t), 220, hexc(WHITE)))
    xv = inset_x if sx > 0 else 10000 - inset_x - hx(t)
    yv = inset_y if sy > 0 else 10000 - inset_y - arm_y
    layers.append(rect(xv, yv, hx(t), arm_y, 220, hexc(WHITE)))

# 顶沿红色灯管：中间断一截，像坏了一节
tube_y = vy(3)
layers.append(rect(hx(150), tube_y - vy(2), hx(330), vy(6), 60, hexc(RED)))
for x0, w in ((150, 120), (276, 64), (346, 98), (450, 30)):
    layers.append(rect(hx(x0), tube_y, hx(w), vy(2), 235, hexc(RED)))

# 右上信号格：最后一格是红的——信号不全，所以才会乱码
for i in range(5):
    h = vy(3 + i * 2)
    layers.append(rect(hx(600 + i * 6), vy(14) - h, hx(3), h, 220 if i < 4 else 160,
                       hexc(WHITE if i < 4 else RED)))

# 左下：红白相间的「坏字节」块——EF BF BD（U+FFFD）的 24 位，1 = 红，0 = 暗
bits = "".join(f"{b:08b}" for b in b"\xef\xbf\xbd")
for i, bit in enumerate(bits):
    layers.append(rect(hx(30 + i * 4.4), vy(123), hx(3), vy(4),
                       230 if bit == "1" else 70, hexc(RED if bit == "1" else WHITE)))

# 底边青色数据轨 + 红色落点
layers.append(rect(hx(150), vy(125), hx(320), vy(1), 140, hexc(CYAN)))
layers.append(rect(hx(468), vy(124), hx(4), vy(3), 240, hexc(RED)))

# 右下条码
x = 520
for i, bw in enumerate([2, 1, 1, 3, 1, 2, 1, 1, 2, 3, 1, 2]):
    if i % 2 == 0:
        layers.append(rect(hx(x), vy(119), hx(bw), vy(7), 170, hexc(WHITE)))
    x += bw + 1

assert len(layers) <= 64, len(layers)

skin = {
    "version": 3,
    "name": "离析",
    "modules": "border stars orbit mist seam press embers seal patrol scanlines glitch decode",
    "fade_ms": 0,
    "border_reveal_ms": 900,
    "sparkles": 48,
    "orbit": 1,
    "mist_motion": 1,
    "opacity": 100,
    "corner_radius": 3,
    "padding": 15,
    "candidate_gap": 7,
    "max_width": 680,
    "glow_deep": "#060203",
    "glow_a": hexc(RED),
    "glow_b": hexc(CYAN),
    "glow_c": hexc(AMBER),
    "glow_hot": hexc(WHITE),
    # 单形态：浅色那套整体对齐深色。这个皮肤靠一张城市夜景 PNG 撑画面，
    # 两套配色只差边框红/青，切明暗几乎看不出变化，留着只会误导用户，
    # 所以干脆做成单形态（gap = 0，面板上不标「双」）。
    # 深色：警报红
    "dark_background": "#0A0507",
    "dark_border": hexc(RED),
    "dark_text": "#F4F1F1",
    "dark_muted_text": "#7FF3F5",
    "dark_selected_text": "#FFFFFF",
    "dark_selected_background": "#4C0A14",
    "dark_badge_background": "#1C0B0F",
    "dark_badge_text": hexc(RED),
    # 浅色：与深色完全一致（单形态）
    "light_background": "#0A0507",
    "light_border": hexc(RED),
    "light_text": "#F4F1F1",
    "light_muted_text": "#7FF3F5",
    "light_selected_text": "#FFFFFF",
    "light_selected_background": "#4C0A14",
    "light_badge_background": "#1C0B0F",
    "light_badge_text": hexc(RED),
    "layer_count": len(layers),
    "image_png": base64.b64encode(png).decode(),
}
for i, layer in enumerate(layers):
    skin[f"layer_{i}"] = layer

out = ROOT / "skins" / "离析.openime-skin"
out.write_text(json.dumps(skin, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
print(f"layers: {len(layers)}  skin: {out.stat().st_size / 1024:.1f} KiB  png: {len(png) / 1024:.1f} KiB")
print("夜市 →", mojibake("夜市"), "| 公共交通 →", mojibake("公共交通"))
