# SPDX-License-Identifier: GPL-3.0-or-later
"""通电 · POWER ON 皮肤生成器。

把候选框做成一块正在工作的印制电路板：每一次敲键都是一次真实的电流脉冲，
候选是上了电的元件，上屏是质检盖章。引擎的每个特效都拿到一个电路叙事：

    border_reveal = 上电自检    patrol    = 测试探针巡边
    sparkles      = 状态 LED    seam_flow = 总线数据流
    orbit         = 时钟载流子  press     = 首候选引脚通电脉冲
    mist_motion   = 全息辉光    embers    = 焊点余温火星
    fade_ms = 0（通电即显）     seal      = 质检章

    python Addons/tools/build_circuit_skin.py

布局的可靠性设计：面板高度随候选行数变化，图层坐标是面板万分比，
所以所有装饰只放进三条**任何行数下都没有文字的保险带**——
顶部 0–5.4%、底部 94.4–100%、左右 0–1.6% 的边距。
中间不摆任何与行位置相关的元素，分隔线在哪里都不会错位。
"""

import io
import json
import zlib
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

# 参考面板：编码行 + 5 个候选 ≈ 660 × 250 px。
W, H = 660, 250


def hx(px):
    """水平像素 → 万分比。"""
    return round(px / W * 10000)


def vy(px):
    """竖直像素 → 万分比（按参考面板高度）。"""
    return round(px / H * 10000)


# ── 金属色板：全部装饰都是「板上的金属」，明暗两套底色都成立 ──────────
# 注意引擎的合成是「亮度即 alpha」：暗色装饰会沉进板底看不见，
# 所以元件体用"被照亮的绿"而不是黑色，走线一律用高亮度的金属色。
COPPER = "#D89A55"       # 铜走线（受光面）
COPPER_DIM = "#9C6334"   # 冷却的铜（内层走线）
COPPER_HI = "#E8B366"    # 高光
GOLD = "#E9C46A"         # 金手指 / 焊盘
GOLD_HI = "#F7DC90"      # 通电的焊盘
BOARD_DEEP = "#04110B"   # 孔内 / 暗角
SMD_BODY = "#234536"     # 贴片元件本体（微亮的绿，像被板灯照着）
SMD_PIN = "#D8A85B"      # 元件引脚

TOP_LANE_Y = 0.032       # 顶部数据 lane（保险带内，任何行数都在文字上方）
BOTTOM_LANE_Y = 0.954    # 底部数据 lane（保险带内，任何行数都在文字下方）
RAIL_Y = 0.008           # 顶部电源轨，贴着上沿


def rect(x, y, w, h, opacity, color, action=""):
    # 引擎按整数解析每个字段，浮点（0.008*10000=80.000001）会被整层丢弃。
    body = f"rect,{int(x)},{int(y)},{int(w)},{int(h)},{int(opacity)},{color}"
    return body + (f",{action}" if action else "")


def ellipse(x, y, w, h, opacity, color):
    return f"ellipse,{int(x)},{int(y)},{int(w)},{int(h)},{int(opacity)},{color}"


def via(cx_u, cy_u, size_px=3.2, opacity=200, color=GOLD_HI):
    """过孔：以 (cx_u, cy_u) 为中心的亮点。圆度按参考面板宽高比修正。"""
    w = hx(size_px)
    h = round(w * W / H)
    return rect(int(cx_u) - w // 2, int(cy_u) - h // 2, w, h, opacity, color)


layers = []

# ── 板面暗角：上/左/右三条极淡的暗带，给板面一点厚度 ────────────────
layers += [
    rect(0, 0, 10000, vy(2.6), 50, BOARD_DEEP),
    rect(0, 0, hx(3.0), 10000, 40, BOARD_DEEP),
    rect(10000 - hx(3.0), 0, hx(3.0), 10000, 40, BOARD_DEEP),
]

# 顶部保险带：所有纵向坐标 ≤ 3.5%（竖排 5 候选的高面板下，文字顶部
# 在 14px ≈ 3.75% 处，这是不能碰的红线）。
rail = 0.0080 * 10000          # 电源轨上沿 0.8%
lane_y = 0.0260 * 10000        # 数据 lane 中心 2.6%
shoulder = 0.9700 * 10000      # 金手指肩线（底部回流总线）

# ── 顶部电源轨：贴上沿的一根铜线 + 高光 ─────────────────────────────
layers += [
    rect(hx(7), rail, 10000 - 2 * hx(7), vy(2.2), 165, COPPER),
    rect(hx(7), rail, 10000 - 2 * hx(7), vy(1.0), 175, COPPER_HI),
]
# 轨上的过孔
for fx in (0.10, 0.34, 0.62, 0.90):
    layers.append(via(int(fx * 10000), rail + vy(1.1), 2.8, 205))

# ── 顶部数据 lane：从左边进板，横穿整个元件带 ────────────────────────
layers.append(rect(hx(4), lane_y - vy(1.0), 10000 - 2 * hx(4), vy(2.0), 170, COPPER))
# lane 上的贴片元件：微亮的元件体坐在走线上，两端是发亮的金属引脚
for fx, wpx in ((0.13, 16), (0.36, 13), (0.55, 18), (0.78, 14)):
    cx = int(fx * 10000)
    layers.append(rect(cx - hx(wpx) // 2, lane_y - vy(1.7), hx(wpx), vy(3.4), 150, SMD_BODY))
    layers.append(rect(cx - hx(wpx) // 2 - hx(1.6), lane_y - vy(1.2), hx(2.2), vy(2.4), 235, SMD_PIN))
    layers.append(rect(cx + hx(wpx) // 2 - hx(0.6), lane_y - vy(1.2), hx(2.2), vy(2.4), 235, SMD_PIN))
# lane 中段的过孔 + 两端的进板孔
for fx in (0.25, 0.66):
    layers.append(via(int(fx * 10000), lane_y, 2.6, 190))
layers.append(via(hx(4), lane_y, 3.0, 220))
layers.append(via(10000 - hx(4), lane_y, 3.0, 220))

# ── 内层走线： PCB 内层铜层透过板面隐约可见的两条暗纹（70%/84% 在
#    任何面板高度下都落在候选区/底部保险带，不会碰到编码行）──────────
for fy in (0.70, 0.84):
    layers.append(rect(hx(4), int(fy * 10000), 10000 - 2 * hx(4), vy(1.2), 48, COPPER_DIM))

# ── 左右边距里的回流竖线：从数据 lane 一路接到金手指肩线，闭环 ──────
layers.append(rect(hx(1.6), lane_y, hx(1.2), shoulder - lane_y, 115, COPPER_DIM))
layers.append(rect(10000 - hx(2.8), lane_y, hx(1.2), shoulder - lane_y, 115, COPPER_DIM))
# 边距里的测试点（边距永远没有文字，任何面板高度都成立）
for fy in (0.24, 0.50, 0.76):
    y = int(lane_y + (shoulder - lane_y) * fy)
    layers.append(via(hx(2.1), y, 2.6, 190, GOLD_HI))
    layers.append(via(10000 - hx(2.1), y, 2.6, 190, GOLD_HI))

# ── 从电源轨垂下的短引出线：只垂进保险带，碰不到文字 ─────────────────
for fx in (0.46, 0.90):
    x = int(fx * 10000)
    layers.append(rect(x - hx(0.6), rail, hx(1.2), lane_y - rail + vy(1.0), 125, COPPER))
    layers.append(via(x, lane_y, 2.4, 180))

# ── 金手指：底边一排镀金焊盘，整块「板」就插在你正在打字的文档里 ────
layers.append(rect(0, shoulder, 10000, vy(1.6), 165, COPPER))
pad_w, step, start = 570, 970, 150
for i in range(10):
    x = start + i * step
    bright = i % 2 == 1
    layers.append(rect(x, vy(0.978 * H), pad_w, vy(0.022 * H), 215 if bright else 185,
                       GOLD if bright else COPPER_HI))

# ── 四角安装孔：外圈铜环 + 孔内暗色（圆度按面板宽高比修正）───────────
# 上孔缩小上移（顶部保险带 ≤3.5% 的红线），下孔贴着底部保险带。
for cx_u, cy_u, size in ((hx(18), 220, 6), (10000 - hx(18), 220, 6),
                         (hx(18), 9320, 8), (10000 - hx(18), 9320, 8)):
    w = hx(size)
    h = round(w * W / H)
    layers.append(ellipse(cx_u - w // 2, cy_u - h // 2, w, h, 150, COPPER_HI))
    wi, hi = round(w * 0.52), round(h * 0.52)
    layers.append(ellipse(cx_u - wi // 2, cy_u - hi // 2, wi, hi, 230, BOARD_DEEP))

# ── 全息辉光：一层软渐变 PNG 铺满板面，mist_motion 让它缓慢漂移 ─────
layers.append("image,0,0,10000,10000,40,#FFFFFF")

assert len(layers) <= 64, len(layers)

# ── 辉光 PNG：几团磷光绿 / 信号青 / 铜橙的软渐变，全透明底 ───────────
def glow_png():
    size = 512
    blobs = [
        (170, 320, 300, (69, 232, 143), 64),   # 磷光绿
        (400, 130, 230, (86, 216, 255), 46),   # 信号青
        (440, 430, 190, (255, 174, 77), 30),   # 铜热橙
    ]
    pixels = bytearray(size * size * 4)
    for y in range(size):
        for x in range(size):
            r = g = b = a = 0
            for cx, cy, rad, (cr, cg, cb), ca in blobs:
                d2 = (x - cx) ** 2 + (y - cy) ** 2
                t = max(0.0, 1.0 - (d2 / (rad * rad)) ** 0.9)
                t = t * t * (3 - 2 * t)  # smoothstep，边缘更软
                if t > 0:
                    na = ca * t
                    # 颜色按 alpha 加权混合（近似 over 合成，底是全透明）
                    r += cr * na
                    g += cg * na
                    b += cb * na
                    a += na
            i = (y * size + x) * 4
            if a > 0:
                pixels[i] = min(255, round(r / a))
                pixels[i + 1] = min(255, round(g / a))
                pixels[i + 2] = min(255, round(b / a))
                pixels[i + 3] = min(255, round(a))
    # 手写 PNG（无 PIL 依赖也行，但这里直接用 zlib 组装最稳）
    def chunk(tag, data):
        body = tag + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))
    ihdr = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    raw = b"".join(b"\x00" + bytes(pixels[y * size * 4:(y + 1) * size * 4]) for y in range(size))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")


png = glow_png()
assert len(png) <= 131072, f"glow png too large: {len(png)}"
import base64
image_png = base64.b64encode(png).decode()

# ── 两套阻焊油墨：深色 = 经典绿油板，浅色 = 瓷白阻焊板 ────────────────
skin = {
    "version": 3,
    "name": "通电",
    "fade_ms": 0,                 # 通电即显，不拖打字后腿
    "border_reveal_ms": 950,      # 上电自检：电流沿板边巡行一圈
    "sparkles": 46,               # 状态 LED
    "orbit": 1,                   # 时钟载流子环绕主板
    "mist_motion": 1,             # 全息辉光微漂
    "seam_flow": 1,               # 敲键 = 总线上流过一拍数据
    "press": 1,                   # 首候选引脚通电脉冲
    "embers": 1,                  # 焊点余温
    "seal": 1,                    # 质检章
    "patrol": 1,                  # 测试探针巡边
    "corner_radius": 8,
    "padding": 14,
    "candidate_gap": 7,
    "max_width": 660,
    "layer_count": len(layers),
    "glow_deep": "#020805",       # 近黑的绿
    "glow_a": "#45E88F",          # 磷光绿（主色）
    "glow_b": "#56D8FF",          # 信号青
    "glow_c": "#FFAE4D",          # 铜热橙
    "glow_hot": "#F4FFE9",        # 电弧白
    # 深色主题：经典绿油板
    "dark_background": "#0B1F16",
    "dark_border": "#3E9E6C",
    "dark_text": "#E2F7E8",
    "dark_muted_text": "#93BDA4",
    "dark_selected_text": "#EDFFF2",
    "dark_selected_background": "#1E5E3A",
    "dark_badge_background": "#123023",
    "dark_badge_text": "#A6DDBB",
    # 浅色主题：蓝油阻焊板（同一块板的另一种油墨；引擎的合成管线
    # 是「亮度即透明度」，浅色系统主题下也必须保持暗底亮字）
    "light_background": "#0D2033",
    "light_border": "#4FB6D8",
    "light_text": "#E8F4FB",
    "light_muted_text": "#9FC3D8",
    "light_selected_text": "#F2FBFF",
    "light_selected_background": "#1B6E96",
    "light_badge_background": "#13314A",
    "light_badge_text": "#A9CFE4",
    "image_png": image_png,
}
for i, layer in enumerate(layers):
    skin[f"layer_{i}"] = layer

out = ROOT / "skins" / "通电.openime-skin"
out.write_text(json.dumps(skin, ensure_ascii=False, separators=(",", ":")), encoding="utf-8")
print(f"layers: {len(layers)}  skin: {out.stat().st_size / 1024:.1f} KiB  png: {len(png) / 1024:.1f} KiB")
