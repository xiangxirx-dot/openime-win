# SPDX-License-Identifier: GPL-3.0-or-later
"""铸字局 · TYPE FOUNDRY 皮肤生成器。

皮肤的每一个数字都在这里，改完直接重跑就能得到 skins/铸字局.openime-skin：

    python Addons/tools/build_foundry_skin.py

设计坐标说明：图层的 x/y/w/h 是面板的万分比，1 单位 = 0.01%。面板高约 88 DPI 像素，
所以「1 单位」在竖直方向不足一个像素，画画时一律按「高度 120 ≈ 1 像素线」来估。
"""

import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

# 明暗两套：白天的宣纸 / 夜里的铁砧。两套都用朱砂做强调，所以切主题时气质不散。
LIGHT = {
    # 系统浅色 = 冷却之后的铜绿：氧化青铜的那种绿黑，配黄铜与朱砂。
    "background": "#2C3B33",      # 氧化青铜
    "border": "#AEBB9A",          # 泛白的铜锈
    "text": "#EAF2E5",
    "muted_text": "#A9BFAE",
    "selected_text": "#EFF7EA",
    "selected_background": "#3B8265",   # 铜绿
    "badge_background": "#26332E",
    "badge_text": "#C6D9C9",
}

DARK = {
    # 系统深色 = 炉火还没熄：冷却的铁底、熔金、朱砂。
    "background": "#3A2C20",      # 冷铁
    "border": "#C09A5E",          # 熔金
    "text": "#F8ECDA",
    "muted_text": "#C9AE8C",
    "selected_text": "#FFF4E2",
    "selected_background": "#9E3C22",   # 还在发红的热铁
    "badge_background": "#3A2A1C",
    "badge_text": "#E7C89A",
}

BRASS = "#B08B57"
VERMILION = "#B4352A"
PAPER_LIGHT = "#FFFFFF"
IRON_SHADE = "#3A2E22"
TICK = "#8C6A3F"


def layer(kind, x, y, w, h, opacity, color, action=""):
    body = f"{kind},{x},{y},{w},{h},{opacity},{color}"
    return body + (f",{action}" if action else "")


LAYERS = [
    # ── 版框：外粗内细的双边，木刻书口就是这么收边的 ──────────────
    layer("rect", 0, 0, 10000, 130, 95, "#C79A5A"),        # 外框·上沿
    layer("rect", 0, 9870, 10000, 130, 78, "#C79A5A"),     # 外框·下沿
    layer("rect", 140, 190, 9720, 55, 62, "#D6AE74"),      # 内框·上线（一根发丝）
    layer("rect", 140, 9755, 9720, 55, 56, "#D6AE74"),     # 内框·下线
    # 顶沿下面压一道暗影：版框立刻有了厚度，不再是一张平贴纸。
    layer("rect", 0, 130, 10000, 300, 66, "#1E150E"),
    layer("rect", 0, 130, 10000, 60, 48, "#FFE6BE"),       # 上沿倒角高光
    # ── 书脊：整块版面唯一的"印"，朱砂竖条 + 一道刀口高光 ─────────
    layer("rect", 0, 0, 96, 10000, 190, "#9E2F1E"),
    layer("rect", 96, 0, 22, 10000, 105, "#FFD9A6"),
    layer("rect", 118, 0, 12, 10000, 45, "#6E1B10"),
    # ── 右版口与底栏 ────────────────────────────────────────
    layer("rect", 9952, 130, 34, 9740, 72, "#C79A5A"),
    layer("rect", 0, 9480, 10000, 390, 52, "#1E150E"),     # 底栏沉下去
    layer("rect", 2400, 9700, 22, 220, 58, "#C79A5A"),     # 界行刻痕 ×3
    layer("rect", 5000, 9700, 22, 220, 58, "#C79A5A"),
    layer("rect", 7600, 9700, 22, 220, 58, "#C79A5A"),
    # ── 四角包角：版框的四个角各钉一块黄铜角铁，像装订时加固的书角 ──
    layer("rect", 150, 250, 760, 66, 88, "#D6AE74"),
    layer("rect", 150, 250, 66, 700, 88, "#D6AE74"),
    layer("rect", 9090, 250, 760, 66, 88, "#D6AE74"),
    layer("rect", 9784, 250, 66, 700, 88, "#D6AE74"),
    layer("rect", 150, 9130, 760, 66, 78, "#D6AE74"),
    layer("rect", 150, 8680, 66, 516, 78, "#D6AE74"),
    layer("rect", 9090, 9130, 760, 66, 78, "#D6AE74"),
    layer("rect", 9784, 8680, 66, 516, 78, "#D6AE74"),
    # 编码行的「墨池」：把上一栏压暗，编码串就浮在墨上，背景再花也不糊。
    layer("rect", 130, 200, 9740, 4040, 58, "#150F0A"),
    # 编码行与候选行之间的那条「铅线」：版面靠它分成上下两栏。
    layer("rect", 140, 4265, 9720, 78, 96, "#D6AE74"),
    layer("rect", 140, 4343, 9720, 46, 46, "#1E150E"),
    # 候选行里三道极淡的槽线：字模盘的排列线，远看只是空气，近看有刻度。
    layer("rect", 140, 5300, 9720, 34, 26, "#C79A5A"),
    layer("rect", 140, 6600, 9720, 34, 22, "#C79A5A"),
    layer("rect", 140, 7900, 9720, 34, 18, "#C79A5A"),
]

SKIN = {
    "version": 3,
    "name": "铸字局",
    # 版式：小圆角、宽字号呼吸、宽一点的最大宽度，让候选像一排字模。
    "corner_radius": 10,
    "padding": 14,
    "candidate_gap": 7,
    "max_width": 660,
    "fade_ms": 80,
    # 描边从右上角烧过来，比常见的 1.1s 更快一点：打字时不能等。
    "border_reveal_ms": 900,
    "sparkles": 44,
    "orbit": 1,
    "seam_flow": 1,
    "press": 1,
    "embers": 1,
    "seal": 1,
    "patrol": 1,
    "layer_count": len(LAYERS),
    # 熔金、钢青、火橘、余烬白——引擎里所有粒子都吃这一套色。
    "glow_deep": "#14100C",
    "glow_a": "#E9A94E",
    "glow_b": "#8FA6B8",
    "glow_c": "#D9611F",
    "glow_hot": "#FFF1C9",
}


def main():
    for index, item in enumerate(LAYERS):
        SKIN[f"layer_{index}"] = item
    for key, value in LIGHT.items():
        SKIN[f"light_{key}"] = value
    for key, value in DARK.items():
        SKIN[f"dark_{key}"] = value
    out = ROOT / "skins" / "铸字局.openime-skin"
    out.write_text(json.dumps(SKIN, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"wrote {out} ({out.stat().st_size} bytes, {len(LAYERS)} layers)")


if __name__ == "__main__":
    main()
