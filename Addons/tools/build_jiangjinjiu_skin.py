# SPDX-License-Identifier: GPL-3.0-or-later
"""将进酒 · 金樽对月 皮肤生成器。

整块候选框由引擎里的 `wine` 场景（App/src/wine_scene.cpp）用 Direct2D 自绘，
皮肤文件只负责配色和排版参数——所以这块皮肤只有几百字节，没有贴图。

配色按诗意分两套，跟着系统明暗走：
    深色 = 暮：夜色里一条金河、一轮满月（暮成雪）
    浅色 = 朝：晨光里的宣纸色、一条青河（朝如青丝）

    python Addons/tools/build_jiangjinjiu_skin.py
"""

import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

GOLD = "#E3B454"      # 金樽 / 河上的金光
QING = "#3E8C8A"      # 青丝 / 晨色里的河
WINE = "#C0662A"      # 酒
MOON = "#FFF2D2"      # 月光
NIGHT = "#070914"

skin = {
    "version": 3,
    "name": "将进酒",
    "modules": "wine",
    "padding": 14,
    "candidate_gap": 8,
    "max_width": 720,
    "glow_deep": NIGHT,
    "glow_a": GOLD,
    "glow_b": QING,
    "glow_c": WINE,
    "glow_hot": MOON,
    # 暮
    "dark_background": "#0F1326",
    "dark_border": "#D9A94E",
    "dark_text": "#F2E6CC",
    "dark_muted_text": "#D6B06A",
    "dark_selected_text": "#FFF7E4",
    "dark_selected_background": "#7E3B10",
    "dark_badge_background": "#1C2140",
    "dark_badge_text": "#E0BE78",
    # 朝
    "light_background": "#F5EFE0",
    "light_border": "#A87A2E",
    "light_text": "#2A2018",
    "light_muted_text": "#8A6326",
    "light_selected_text": "#FFF9EC",
    "light_selected_background": "#9C561A",
    "light_badge_background": "#EAE0C9",
    "light_badge_text": "#6E5122",
}

out = ROOT / "skins" / "将进酒.openime-skin"
out.write_text(json.dumps(skin, ensure_ascii=False, indent=2), encoding="utf-8")
print(out, out.stat().st_size, "bytes")
