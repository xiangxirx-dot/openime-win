// SPDX-License-Identifier: GPL-3.0-or-later
#include "fx_presets.h"

#include "fx_json.h"

#include <cctype>
#include <cstdio>

// 预设名与老模块的对应：
//   press.ring  —— press 模块里「首选外沿迸出的一圈光环」（浇铸 pour 仍是旧代码）
//   embers      —— embers 模块（余烬）
//   patrol      —— 巡边（环绕皮肤：敲键后一颗亮珠拖着光尾沿版框内侧走一圈）
//   arrow_glow  —— 翻页箭头：悬停亮一圈辉光，点击迸一圈往外散的光环
//   border      —— 描边显形（没有发光面板的皮肤：打开时描一圈霓虹边）
//   seam        —— 熔线（环绕皮肤：拼音行下的分隔线上流过一段熔液）
//   seal        —— 落款（文末右下角砸下一枚朱印）
//   decode      —— 乱码解码：打开 / 敲键后每个候选先是乱码，再从左到右逐字解出来
//   scanlines   —— CRT 扫描线 + 刷新光带（post 层滤镜）
//   glitch      —— 打开 / 敲键时的信号撕裂（post 层滤镜）
//   pour        —— 浇铸（敲键后一片熔液漫过版面）
//   orbit       —— 星轨（环绕皮肤：轨道星 + 边星）
//   exit        —— 关闭时沿四边飞出的光点
//   stars       —— 底板上的星点（sparkles / modules.stars）；GPU 星场（光层）仍是旧代码
//
// 写法说明：旧实现都在设备像素上取整（scale() = MulDiv(v, dpi, 96)，int 截断），
// 为了逐像素一致，这里的式子先在像素上算好再除以 dpi 回到「点」，Painter 乘回去时恰好是整数。
// 皮肤作者自己写效果时不需要这样，直接用点就行。

namespace openime::fx {

namespace {
constexpr const char* press_ring = R"json([
  { "type": "shape", "id": "press.ring", "shape": "ring", "around": "focused",
    "on": ["key", "backspace"], "duration": 0.76, "retrigger": "ignore", "layer": "glow",
    "when": "glow_panel and has_focused and t < 0.32",
    "inflate": "(round(dpi) + round(round(9 * dpi) * t / 0.32)) / dpi",
    "corner": "(round(12 * dpi) + round(dpi) + round(round(9 * dpi) * t / 0.32)) / (2 * dpi)",
    "width": "max(1, round(2 * dpi) - floor(t / 0.32 * round(dpi))) / dpi",
    "color": "mix(glow_a, glow_hot, 0.30 + 0.55 * min(1, t / 0.32 * 6) * (1 - t / 0.32)^2)" },
  { "type": "shape", "id": "press.hot", "shape": "ring", "around": "focused",
    "on": ["key", "backspace"], "duration": 0.76, "retrigger": "ignore", "layer": "glow",
    "when": "glow_panel and has_focused and t < 0.16",
    "inflate": "floor((round(dpi) + round(round(9 * dpi) * t / 0.32)) / 2) / dpi",
    "corner": "(round(12 * dpi) + floor((round(dpi) + round(round(9 * dpi) * t / 0.32)) / 2)) / (2 * dpi)",
    "width": "max(1, round(dpi)) / dpi",
    "color": "mix(glow_hot, glow_c, 0.45 * (0.5 - t / 0.32) * 2)" }
])json";

constexpr const char* embers = R"json([
  { "type": "particles", "id": "embers", "on": ["key", "backspace"], "duration": 6, "layer": "base",
    "count": 22,
    "let": {
      "W": "round(inner.w * dpi)",
      "H": "round(inner.h * dpi)",
      "life": "fract(rand(3) + (0.5 + 0.8 * rand(2)) * now / 2.6)",
      "xp": "floor(rand(1) * W + sin(now / 0.52 + i * 1.7) * round(7 * dpi))",
      "fade": "sin(life * pi) * min(1, (6 - t) / 0.9)",
      "core": "snap(mix(glow_c, glow_hot, clamp(0.28 + 0.72 * fade, 0, 1)))"
    },
    "x": "inner.x + xp / dpi",
    "y": "inner.bottom - floor(life * H * 0.92) / dpi",
    "size": "max(1, round((i % 7 == 0 ? 2 : 1) * dpi)) / dpi",
    "alpha": "fade > 0.03 and xp > 2 and xp < W - 4 ? 1 : 0",
    "color": "mix(glow_deep, core, fade)",
    "halo": { "radius": "1 / dpi", "color": "mix(glow_deep, core, fade * 0.34)" } }
])json";

// 星点：每颗星的位置、相位、周期都由 rand 决定；敲键 / 打开后 2.3 秒内闪烁，之后定在 0.48 的亮度。
// $orbit = 1 时（环绕皮肤）只在关掉动效时画（开着动效时星点由环绕层负责）。
// 颜色参数默认是老皮肤没写 glow_* 时的深蓝底 + 金银青三色。
constexpr const char* stars = R"json({
  "state": { "stars_twinkle": { "min": 0, "max": 2.3, "decay_per_s": 1 } },
  "effects": [
  { "type": "set", "id": "stars.twinkle", "on": ["open", "key", "backspace"], "var": "stars_twinkle", "value": 2.3 },
  { "type": "particles", "id": "stars", "layer": "base", "until_idle": 2.3,
    "when": "$orbit == 0 or motion == 0",
    "count": "$count",
    "let": {
      "xp": "floor(rand(1) * round(inner.w * dpi))",
      "yp": "floor(rand(2) * round(inner.h * dpi))",
      "phase": "rand(3) * 6.283",
      "period": "850 + 1050 * rand(4)",
      "beat": "motion > 0 and state.stars_twinkle > 0 ? 0.5 + 0.5 * sin(now * 1000 / period * 6.283 + phase) : 0.48",
      "bright": "0.17 + 0.41 * beat * beat",
      "tint": "i % 5 == 0 ? $warm : i % 3 == 0 ? $middle : $cool",
      "dot": "max(1, round((i % 4 == 0 ? 2 : 1) * dpi))",
      "ray": "i % 7 == 0 and beat > 0.62 ? 1 : 0",
      "arm": "max(dot, round(3 * dpi))",
      "ray_color": "mix($base, tint, bright * 0.55)"
    },
    "x": "inner.x + xp / dpi",
    "y": "inner.y + yp / dpi",
    "size": "dot / dpi",
    "color": "mix($base, tint, bright)",
    "parts": [
      { "when": "ray", "x": "inner.x + (xp - arm) / dpi", "y": "inner.y + yp / dpi",
        "w": "(2 * arm + 1) / dpi", "h": "1 / dpi", "color": "ray_color" },
      { "when": "ray", "x": "inner.x + xp / dpi", "y": "inner.y + (yp - arm) / dpi",
        "w": "1 / dpi", "h": "(2 * arm + 1) / dpi", "color": "ray_color" },
      { "when": "ray", "x": "inner.x + xp / dpi", "y": "inner.y + yp / dpi",
        "w": "dot / dpi", "h": "dot / dpi", "color": "tint" } ] }
]})json";

// 巡边：路径是面板内缩 4 点、圆角半径 = 皮肤圆角（$radius）的圆角矩形。
// 光尾每 2 点一颗方点，头亮尾暗（k³）；头部三层外晕 + 白热核另一个积木画，压在光尾上面。
constexpr const char* patrol = R"json([
  { "type": "particles", "id": "patrol.tail", "on": ["key", "backspace"], "duration": 1.2, "retrigger": "restart",
    "layer": "glow",
    "along": { "around": "panel", "inset": "max(1, round(4 * dpi)) / dpi", "corner": "round($radius * dpi) / dpi",
               "s": "sp / dpi" },
    "when": "p > 0 and p < 1",
    "count": "ceil(max(24, round(340 * dpi)) / max(1, round(2 * dpi)))",
    "let": {
      "L": "path.length * dpi",
      "head": "mod(p * L, L)",
      "fade": "sin(p * pi)",
      "tail": "max(24, round(340 * dpi))",
      "back": "i * max(1, round(2 * dpi))",
      "k": "1 - back / tail",
      "a": "fade * k * k * k",
      "sp": "head - back < 0 ? head - back + L : head - back",
      "size": "max(1, round(2 * dpi)) + (k > 0.85 ? max(1, round(dpi)) : 0)"
    },
    "x": "path.x - floor(size / 2) / dpi",
    "y": "path.y - floor(size / 2) / dpi",
    "size": "size / dpi",
    "alpha": "L >= 24 and a >= 0.02 ? 1 : 0",
    "color": "mix(glow_deep, snap(mix(glow_a, glow_hot, k)), a)" },
  { "type": "particles", "id": "patrol.head", "on": ["key", "backspace"], "duration": 1.2, "retrigger": "restart",
    "layer": "glow",
    "along": { "around": "panel", "inset": "max(1, round(4 * dpi)) / dpi", "corner": "round($radius * dpi) / dpi",
               "s": "mod(p * path.length * dpi, path.length * dpi) / dpi" },
    "when": "p > 0 and p < 1",
    "count": 4,
    "let": {
      "fade": "sin(p * pi)",
      "ring": "2 - i",
      "size": "i < 3 ? max(2, round((4 + ring * 3) * dpi)) : max(2, round(3 * dpi))"
    },
    "x": "path.x - floor(size / 2) / dpi",
    "y": "path.y - floor(size / 2) / dpi",
    "size": "size / dpi",
    "alpha": "path.length * dpi >= 24 ? 1 : 0",
    "color": "i < 3 ? mix(glow_deep, snap(mix(glow_a, glow_hot, 0.75)), fade * (0.16 + 0.12 * (2 - ring))) : mix(glow_deep, glow_hot, fade)" }
])json";

// 翻页箭头。旧代码 ring() 的圆角参数是直径：scale(10) + 外扩量。
constexpr const char* arrow_glow = R"json([
  { "type": "shape", "id": "arrow_glow.hover.prev", "shape": "ring", "around": "arrow.prev", "static": true,
    "layer": "front", "when": "motion > 0 and has_arrows and arrow.hover == -1",
    "inflate": "max(1, round(dpi)) / dpi", "corner": "(round(10 * dpi) + max(1, round(dpi))) / (2 * dpi)",
    "width": "max(1, round(dpi)) / dpi", "color": "mix(glow_a, glow_hot, 0.30)" },
  { "type": "shape", "id": "arrow_glow.hover.next", "shape": "ring", "around": "arrow.next", "static": true,
    "layer": "front", "when": "motion > 0 and has_arrows and arrow.hover == 1",
    "inflate": "max(1, round(dpi)) / dpi", "corner": "(round(10 * dpi) + max(1, round(dpi))) / (2 * dpi)",
    "width": "max(1, round(dpi)) / dpi", "color": "mix(glow_a, glow_hot, 0.30)" },
  { "type": "shape", "id": "arrow_glow.press.prev", "shape": "ring", "around": "arrow.prev",
    "on": "arrow_press", "duration": 0.18, "retrigger": "restart", "layer": "front",
    "when": "has_arrows and event.direction == -1 and arrow.hover != -1",
    "inflate": "max(1, round(dpi)) / dpi", "corner": "(round(10 * dpi) + max(1, round(dpi))) / (2 * dpi)",
    "width": "max(1, round(dpi)) / dpi", "color": "glow_a" },
  { "type": "shape", "id": "arrow_glow.burst.prev", "shape": "ring", "around": "arrow.prev",
    "on": "arrow_press", "duration": 0.18, "retrigger": "restart", "layer": "front",
    "when": "has_arrows and event.direction == -1 and p < 1",
    "inflate": "round(round(8 * dpi) * p) / dpi", "corner": "(round(10 * dpi) + round(round(8 * dpi) * p)) / (2 * dpi)",
    "width": "max(1, round(2 * dpi) - floor(p * max(1, round(dpi)))) / dpi", "color": "mix(glow_hot, glow_c, p)" },
  { "type": "shape", "id": "arrow_glow.press.next", "shape": "ring", "around": "arrow.next",
    "on": "arrow_press", "duration": 0.18, "retrigger": "restart", "layer": "front",
    "when": "has_arrows and event.direction == 1 and arrow.hover != 1",
    "inflate": "max(1, round(dpi)) / dpi", "corner": "(round(10 * dpi) + max(1, round(dpi))) / (2 * dpi)",
    "width": "max(1, round(dpi)) / dpi", "color": "glow_a" },
  { "type": "shape", "id": "arrow_glow.burst.next", "shape": "ring", "around": "arrow.next",
    "on": "arrow_press", "duration": 0.18, "retrigger": "restart", "layer": "front",
    "when": "has_arrows and event.direction == 1 and p < 1",
    "inflate": "round(round(8 * dpi) * p) / dpi", "corner": "(round(10 * dpi) + round(round(8 * dpi) * p)) / (2 * dpi)",
    "width": "max(1, round(2 * dpi) - floor(p * max(1, round(dpi)))) / dpi", "color": "mix(glow_hot, glow_c, p)" }
])json";

// 熔线：敲键后一段熔液沿拼音行下的分隔线来回流一趟，头部溅起火星，尾巴上滴下两滴。
// 头部火星的位置是旧代码里固定种子 0x51ed2f 的随机序列，原样写成常量（所以每次都一样）。
constexpr const char* seam = R"json({ "effects": [
  { "type": "group", "id": "seam", "on": ["key", "backspace"], "duration": 1.5, "retrigger": "ignore", "layer": "glow",
    "effects": [
  { "type": "particles", "id": "trail",
    "count": "max(16, round(54 * dpi))",
    "let": {
      "left": "round(panel.x * dpi) + round(3 * dpi)",
      "right": "round(panel.right * dpi) - round(3 * dpi)",
      "span": "right - left",
      "S": "clamp(round(seam.y * dpi), 1, max(1, round(panel.bottom * dpi) - 2))",
      "head": "left + floor((0.5 - 0.5 * cos(t * 0.9)) * span)",
      "strength": "min(1, t / 0.16, (1.5 - t) / 0.25)",
      "trail": "max(16, round(54 * dpi))",
      "band": "max(1, round(dpi))",
      "col": "head - i",
      "fade": "1 - i / trail",
      "amount": "fade * fade",
      "hot": "snap(mix(border, glow_hot, strength * (0.30 + 0.62 * fade)))",
      "warm": "snap(mix(border, glow_a, strength * (0.26 + 0.52 * fade)))"
    },
    "alpha": "span >= 40 and col >= left ? 1 : 0",
    "x": "col / dpi", "y": "(S - band) / dpi", "w": "1 / dpi", "h": "band / dpi",
    "color": "mix(warm, hot, 0.25 + amount * 0.6)",
    "parts": [
      { "x": "col / dpi", "y": "S / dpi", "w": "1 / dpi", "h": "(band + 1) / dpi", "color": "mix(warm, hot, amount)" },
      { "x": "col / dpi", "y": "(S - 2 * band) / dpi", "w": "1 / dpi", "h": "band / dpi", "color": "mix(border, hot, amount * 0.34)" },
      { "x": "col / dpi", "y": "(S + band + 1) / dpi", "w": "1 / dpi", "h": "band / dpi", "color": "mix(border, warm, amount * 0.30)" } ] },
  { "type": "particles", "id": "splash", "count": 9,
    "let": {
      "left": "round(panel.x * dpi) + round(3 * dpi)",
      "right": "round(panel.right * dpi) - round(3 * dpi)",
      "span": "right - left",
      "S": "clamp(round(seam.y * dpi), 1, max(1, round(panel.bottom * dpi) - 2))",
      "head": "left + floor((0.5 - 0.5 * cos(t * 0.9)) * span)",
      "strength": "min(1, t / 0.16, (1.5 - t) / 0.25)",
      "along": "pick(i, 0.05736875534057617, 0.5336467623710632, 0.3600271940231323, 0.2992119789123535, 0.4757428765296936, 0.696634829044342, 0.33131301403045654, 0.5505005717277527, 0.2260088324546814)",
      "rise": "pick(i, 0.03873640298843384, 0.6949772238731384, 0.5725089311599731, 0.05565458536148071, 0.19645512104034424, 0.34929877519607544, 0.0881047248840332, 0.20526129007339478, 0.6351909637451172) * (0.75 + 0.25 * sin(t * 2 + i))",
      "phase": "pick(i, 0.9693427681922913, 0.20816153287887573, 0.7356290817260742, 0.7266224026679993, 0.7727654576301575, 0.8364338278770447, 0.8412299156188965, 0.7880277633666992, 0.5311908721923828)",
      "dot": "max(1, round((phase > 0.82 ? 2 : 1) * dpi))"
    },
    "alpha": "span >= 40 ? 1 : 0",
    "x": "(head - floor(along * round(15 * dpi))) / dpi", "y": "(S - floor(rise * round(8 * dpi))) / dpi",
    "size": "dot / dpi",
    "color": "mix(border, glow_hot, strength * (0.26 + 0.58 * (1 - rise)))" },
  { "type": "particles", "id": "drops", "count": 2,
    "let": {
      "left": "round(panel.x * dpi) + round(3 * dpi)",
      "right": "round(panel.right * dpi) - round(3 * dpi)",
      "span": "right - left",
      "S": "clamp(round(seam.y * dpi), 1, max(1, round(panel.bottom * dpi) - 2))",
      "head": "left + floor((0.5 - 0.5 * cos(t * 0.9)) * span)",
      "strength": "min(1, t / 0.16, (1.5 - t) / 0.25)",
      "slot": "fract(t * 0.55 + i * 0.5)",
      "dx": "head - round((30 + 40 * i) * dpi)",
      "fall": "slot * slot",
      "drop": "round(2 * dpi)",
      "dy": "S + floor(fall * round(26 * dpi))"
    },
    "alpha": "span >= 40 and dx >= left and dx <= right ? 1 : 0",
    "x": "dx / dpi", "y": "dy / dpi", "w": "drop / dpi", "h": "(drop + floor(fall * drop)) / dpi",
    "color": "mix(border, snap(mix(glow_c, glow_hot, 0.35)), strength * (1 - slot) * 0.9)" } ] } ] })json";

// 落款：敲键后文末右下角砸下一枚朱印（印面 + 四边 + 界格 + 按下那一下的热晕，共 12 块）。
// 旧代码在底板和光层都画了一遍（发光面板两张图都要有），这里同样放两份，只有 layer 不同。
constexpr const char* seal_body = R"json(
  { "type": "particles", "id": "seal.$layer", "on": ["key", "backspace"], "duration": 0.64, "retrigger": "restart",
    "layer": "$layer", "when": "count > 0 and p > 0 and p < 1",
    "count": "p < 0.35 ? 12 : 8",
    "let": {
      "L": "round(inner.x * dpi)", "T": "round(inner.y * dpi)",
      "R": "round(inner.right * dpi)", "B": "round(inner.bottom * dpi)",
      "widest": "round(37 * dpi)",
      "cx": "min(round(last.right * dpi) + round(6 * dpi), R - round(5 * dpi))",
      "cy": "max(min(round(last.bottom * dpi) + round(2 * dpi), B - round(2 * dpi)), T + widest + round(2 * dpi))",
      "press": "clamp(p / 0.2, 0, 1)",
      "ease": "1 - (1 - press) ^ 3",
      "fade": "p < 0.74 ? 1 : 1 - (p - 0.74) / 0.26",
      "size": "floor(round(27 * dpi) * (1.30 - 0.30 * ease))",
      "heavy": "max(2, round(2 * dpi))", "thin": "max(1, round(dpi))", "bloom": "max(1, round(2 * dpi))",
      "third": "floor(size / 3)",
      "SL": "cx - size", "ST": "cy - size", "row": "cy - size + floor(size / 2)",
      "ink": "snap(mix(#9E261E, glow_c, 0.22))",
      "edge": "mix(glow_deep, snap(mix(ink, glow_hot, 0.55)), fade)",
      "carve": "mix(glow_deep, snap(mix(ink, glow_hot, 0.30)), 0.55 * fade)",
      "halo": "mix(glow_deep, glow_hot, 0.42 * (0.35 - p) / 0.35 * fade)",
      "x0": "pick(i, SL, SL, SL, SL, cx - heavy, SL + third, cx - third - thin, SL + heavy, SL - bloom, SL - bloom, SL - bloom, cx)",
      "y0": "pick(i, ST, ST, cy - heavy, ST, ST, ST + heavy, ST + heavy, row, ST - bloom, cy, ST, ST)",
      "x1": "pick(i, cx, cx, cx, SL + heavy, cx, SL + third + thin, cx - third, cx - heavy, cx + bloom, cx + bloom, SL, cx + bloom)",
      "y1": "pick(i, cy, ST + heavy, cy, cy, cy, cy - heavy, cy - heavy, row + thin, ST, cy + bloom, cy, cy)"
    },
    "alpha": "size >= 8 and cx - widest > L ? 1 : 0",
    "x": "x0 / dpi", "y": "y0 / dpi", "w": "(x1 - x0) / dpi", "h": "(y1 - y0) / dpi",
    "color": "pick(i, mix(glow_deep, ink, 0.86 * fade), edge, edge, edge, edge, carve, carve, carve, halo, halo, halo, halo)" })json";

std::string seal_json() {
    std::string out = "[";
    for (const char* layer : {"base", "glow"}) {
        std::string body = seal_body;
        for (size_t at = body.find("$layer"); at != std::string::npos; at = body.find("$layer", at))
            body.replace(at, 6, layer);
        if (out.size() > 1) out += ",";
        out += body;
    }
    return out + "]";
}

// 解码：第 i 个候选晚 22 毫秒开始，每字最多 34 毫秒（整个词 170 毫秒内解完）；乱码每 48 毫秒换一次。
constexpr const char* decode = R"json([
  { "type": "text_fx", "id": "decode", "on": ["open", "key", "backspace"], "duration": 0.42, "retrigger": "restart",
    "target": "all",
    "garble": {
      "revealed": "t * 1000 < 30 + 22 * i ? 0 : min(glyphs, floor((t * 1000 - 30 - 22 * i) / min(34, 170 / max(1, glyphs))))",
      "flicker": "floor(t * 1000 / 48)",
      "color": "glow_a" } }
])json";

// 描边显形：打开时沿面板轮廓从上沿中点顺时针描一圈霓虹管（四层描边），之后常驻。
// 系统要求减少动态效果时直接画满。第三层混入面板描边色 border，跟着深浅色主题走。
constexpr const char* border = R"json({
  "state": { "border_left": { "min": 0, "max": $seconds, "decay_per_s": 1 } },
  "effects": [
  { "type": "set", "id": "border.start", "on": "open", "var": "border_left", "value": $seconds },
  { "type": "trace", "id": "border", "layer": "content", "static": true,
    "path": { "around": "panel", "inset": "max(1, round(2 * dpi)) / dpi",
              "corner": "(round($radius * dpi) - max(1, round(2 * dpi))) / dpi" },
    "to": "motion == 0 ? 1 : 1 - state.border_left / $seconds",
    "strokes": [
      { "width": "max(2, round(9 * dpi)) / dpi", "color": "$deep" },
      { "width": "max(2, round(5 * dpi)) / dpi", "color": "$body" },
      { "width": "max(1, round(2 * dpi)) / dpi", "color": "snap(mix($core, border, 0.65))" },
      { "width": "max(1, round(dpi)) / dpi", "color": "$finish" } ] } ] })json";

// CRT 扫描线：每 3 行暗一行，外加一道 4.2 秒从上到下扫一遍的刷新光带。光带在最后一次输入后再走 30 秒才停
// （旧代码靠星轨一直刷新，光带永远在走；引擎不允许永远在后台转的动画，§7.3）。
constexpr const char* scanlines = R"json([
  { "type": "filter", "id": "scanlines.roll", "layer": "post", "until_idle": 30, "kind": "band", "when": "motion > 0",
    "center": "(-max(6, round(panel.h * dpi) * 0.22) + fract(now / 4.2) * (round(panel.h * dpi) + 2 * max(6, round(panel.h * dpi) * 0.22))) / dpi",
    "reach": "max(6, round(panel.h * dpi) * 0.22) / dpi",
    "amount": 0.075, "edge": 0.16, "color": "glow_b" },
  { "type": "filter", "id": "scanlines", "layer": "post", "static": true, "kind": "scanlines" }
])json";

// 信号撕裂：打开时 0.34 秒、每次敲键 0.23 秒，横向错位条带 + 红蓝分离 + 霓虹染色，越往后越弱。
constexpr const char* glitch_body = R"json(
  { "type": "filter", "id": "glitch.$on", "layer": "post", "kind": "tear", "on": $events, "duration": $seconds,
    "retrigger": "restart",
    "strength": "(1 - p) ^ 1.4",
    "split": "max(p < 0.55 ? 1 : 0, round(round(4 * dpi) * (1 - p) ^ 1.4)) / dpi",
    "tints": ["glow_a", "glow_b", "glow_hot"] })json";

std::string glitch_json() {
    const auto fill = [](std::string body, const char* on, const char* events, const char* seconds) {
        for (const auto& [key, value] : {std::pair<std::string, std::string>{"$on", on}, {"$events", events}, {"$seconds", seconds}})
            for (size_t at = body.find(key); at != std::string::npos; at = body.find(key, at)) body.replace(at, key.size(), value);
        return body;
    };
    return "[" + fill(glitch_body, "open", "\"open\"", "0.34") + "," + fill(glitch_body, "key", "[\"key\", \"backspace\"]", "0.23") + "]";
}

// 浇铸：敲键后一炉熔液从左边斜着漫过整块版面（0.76 秒），前沿是发白的液面，后面拖着冷却中的暗橘；
// 液面顶上溅出 10 粒火星。火星位置是旧代码固定种子 0x2f9e1d 的随机序列，原样写成常量。
constexpr const char* pour = R"json([
  { "type": "wash", "id": "pour", "on": ["key", "backspace"], "duration": 0.76, "retrigger": "ignore", "layer": "base",
    "around": "inner",
    "let": {
      "L": "round(inner.x * dpi)", "T": "round(inner.y * dpi)",
      "W": "round(inner.w * dpi)", "H": "round(inner.h * dpi)",
      "band": "max(14, round(230 * dpi))",
      "strength": "sin(p * 3.141592653589793)",
      "head": "floor(L + p * (W + band))",
      "fy": "row * dpi",
      "edge": "max(2, H * 0.06)",
      "pool": "min(1, min(fy, H - 1 - fy) / edge) ^ 0.55",
      "wob": "(sin(fy * 0.055 + p * 7) * 0.6 + sin(fy * 0.017 - p * 3.3) * 0.4) * round(7 * dpi) * (0.35 + 0.65 * strength)"
    },
    "front": "(head + wob) / dpi", "limit": "head / dpi", "weight": "strength * pool",
    "decay": "max(8, band * 0.42) / dpi", "base": 0.05, "gain": 0.42,
    "lip": "round(3 * dpi) / dpi", "lip_alpha": 0.22, "cap": 0.55, "gamma": 2.2,
    "cool": "snap(mix(glow_c, glow_deep, 0.55))", "hot": "glow_hot" },
  { "type": "particles", "id": "pour.sparks", "on": ["key", "backspace"], "duration": 0.76, "retrigger": "ignore",
    "layer": "base", "count": 10,
    "let": {
      "L": "round(inner.x * dpi)", "T": "round(inner.y * dpi)",
      "W": "round(inner.w * dpi)", "H": "round(inner.h * dpi)",
      "band": "max(14, round(230 * dpi))",
      "strength": "sin(p * 3.141592653589793)",
      "head": "floor(L + p * (W + band))",
      "along": "pick(i, 0.6589131355285645, 0.699068009853363, 0.9742391705513, 0.2482086420059204, 0.054458796977996826, 0.36202192306518555, 0.19587409496307373, 0.997151255607605, 0.3102237582206726, 0.880736231803894)",
      "up": "pick(i, 0.7066949605941772, 0.4934546947479248, 0.7456871867179871, 0.7871361374855042, 0.3147144317626953, 0.8465423583984375, 0.6337457895278931, 0.4321334958076477, 0.45272231101989746, 0.771994411945343)",
      "life": "fract(along + p * 2.2)",
      "sx": "head - floor(life * band * 0.85)",
      "raw": "(0.15 + 0.85 * up) * H - sin(life * 3.141592653589793) * round(9 * dpi)",
      "sy": "T + (raw < 0 ? ceil(raw) : floor(raw))",
      "dot": "max(1, round((up > 0.8 ? 2 : 1) * dpi))",
      "spark": "snap(mix(glow_c, glow_hot, 0.45 + 0.5 * up))"
    },
    "alpha": "W >= 16 and H >= 8 and p > 0 and p < 1 and sx > L + 1 and sx < L + W - 2 and sy > T + 1 ? 1 : 0",
    "x": "(sx - dot) / dpi", "y": "(sy - dot) / dpi", "size": "2 * dot / dpi",
    "color": "mix(glow_deep, spark, 0.30 * strength)",
    "parts": [ { "x": "sx / dpi", "y": "sy / dpi", "w": "dot / dpi", "h": "dot / dpi",
                 "color": "mix(glow_deep, spark, strength * (0.4 + 0.6 * up))" } ] }
])json";

// 星轨：环绕皮肤的星空——68 颗星沿倾斜的椭圆轨道绕着面板转（近大远小、带两段拖尾），92 颗边星
// 贴着面板四边闪。打开时有一下闪光（$duration 是描边显形的毫秒数，闪光峰值跟着它）。随机布局是
// lcg() 序列，两组同在一个 group 里共用种子，取数顺序和旧代码一样。最后一次输入后再转 60 秒停。
constexpr const char* orbit = R"json([
  { "type": "group", "id": "orbit", "layer": "glow", "until_idle": 60,
    "when": "motion > 0 and panel.w * dpi >= 8 and panel.h * dpi >= 8",
    "effects": [
  { "type": "particles", "id": "sky", "dot": "light", "count": 68,
    "let": {
      "sw": "world.w > 0 ? world.w * dpi : panel.w * dpi",
      "sh": "world.h > 0 ? world.h * dpi : panel.h * dpi",
      "ox": "world.x * dpi",
      "oy": "world.y * dpi",
      "ms": "t * 1000",
      "vis": "min(1, 0.32 + 0.68 * ms / 550)",
      "peak": "57 + clamp($duration * 0.16, 105, 240)",
      "fl": "exp(-((ms - peak) / (ms < peak ? 26 : 53)) ^ 2)",
      "phase": "lcg(5 * i + 1) * 6.283185307",
      "tilt": "-0.38 + lcg(5 * i + 2) * 0.66",
      "rx": "sw * (0.13 + 0.68 * lcg(5 * i + 3) ^ 0.84)",
      "ry": "sh * (0.24 + 0.54 * lcg(5 * i + 4))",
      "speed": "round(10 * dpi) + round(35 * dpi) * lcg(5 * i + 5)",
      "ang": "phase + t * clamp(speed / rx, 0.035, 0.42)",
      "depth": "sin(ang)",
      "back": "ang - 0.19",
      "mid": "ang - 0.09",
      "hx": "ox + sw * 0.2 + rx * cos(ang) * (1 + 0.23 * sin(ang))",
      "hy": "oy + sh * 0.39 + (ry * sin(ang) * 0.59 + rx * cos(ang) * tilt) * (1 + 0.23 * sin(ang))",
      "tx": "ox + sw * 0.2 + rx * cos(back) * (1 + 0.23 * sin(back))",
      "ty": "oy + sh * 0.39 + (ry * sin(back) * 0.59 + rx * cos(back) * tilt) * (1 + 0.23 * sin(back))",
      "mx": "ox + sw * 0.2 + rx * cos(mid) * (1 + 0.23 * sin(mid))",
      "my": "oy + sh * 0.39 + (ry * sin(mid) * 0.59 + rx * cos(mid) * tilt) * (1 + 0.23 * sin(mid))",
      "fg": "i % 11 == 0 and depth > 0.25 ? 1 : 0",
      "tw": "0.5 + 0.5 * sin(phase + t * 2)",
      "hue": "fract(phase * 0.73)"
    },
    "x": "hx / dpi", "y": "hy / dpi", "tail_x": "tx / dpi", "tail_y": "ty / dpi", "mid_x": "mx / dpi", "mid_y": "my / dpi",
    "size": "round((fg ? 6 : 3) * dpi) * (0.86 + 0.29 * depth) / dpi",
    "alpha": "min(1, vis * (0.24 + 0.30 * ((depth + 1) / 2) + 0.13 * tw) + 0.46 * fl)",
    "leading": "fg",
    "tone": "i % 11 == 0 or hue < 0.23 ? 1 : hue < 0.31 ? 2 : hue < 0.44 ? 3 : 0" },
  { "type": "particles", "id": "edge", "dot": "light", "count": 92,
    "let": {
      "sw": "world.w > 0 ? world.w * dpi : panel.w * dpi",
      "ox": "world.x * dpi",
      "ms": "t * 1000",
      "vis": "min(1, 0.32 + 0.68 * ms / 550)",
      "peak": "57 + clamp($duration * 0.16, 105, 240)",
      "fl": "exp(-((ms - peak) / (ms < peak ? 26 : 53)) ^ 2)",
      "gate": "lcg(341 + 3 * i)",
      "phase": "lcg(342 + 3 * i) * 6.283185307",
      "along": "lcg(343 + 3 * i)",
      "flutter": "0.5 + 0.5 * sin(t * (1.45 + gate) + phase)",
      "drift": "(0.25 + sin(t * (0.95 + 0.36 * gate) + phase)) * round(7 * dpi)",
      "fa": "clamp(along + sin(t * 0.63 + phase * 1.7) * 0.035, 0, 1)",
      "inset": "round(3 * dpi)",
      "W": "panel.w * dpi",
      "H": "panel.h * dpi",
      "R": "(smooth.right > 0 ? smooth.right * dpi : W) - inset",
      "lx": "i % 7 == 0 ? inset - drift : i % 7 == 1 ? R + drift : ox + inset + fa * (sw - 2 * inset)",
      "ly": "i % 7 < 2 ? 2 * inset + fa * (H - 4 * inset) : i % 2 == 0 ? inset - drift : H - inset + drift"
    },
    "alpha": "i % 7 >= 2 and (lx < -inset or lx > W + 2 * inset) ? 0 : min(1, vis * flutter * (0.46 + 0.50 * gate) + 0.52 * fl)",
    "x": "lx / dpi", "y": "ly / dpi",
    "size": "(round(3 * dpi) + 1.9 * flutter) / dpi",
    "tone": 3 } ] }
])json";

// 关闭飞散：候选框关闭时，沿面板四边飞出一圈紫色光点（0.47 秒），数量随面板宽度。
constexpr const char* exit_scatter = R"json([
  { "type": "particles", "id": "exit", "on": "close", "duration": 0.47, "layer": "glow", "dot": "light",
    "count": "clamp(floor(round(panel.w) / 4), 35, 108)",
    "let": {
      "travel": "1 - (1 - p) ^ 2",
      "W": "panel.w * dpi", "H": "panel.h * dpi", "inset": "round(3 * dpi)",
      "along": "lcg(3 * i + 1)", "speed": "0.35 + 0.65 * lcg(3 * i + 2)", "tangent": "lcg(3 * i + 3) - 0.5",
      "vertical": "i % 7 < 2 ? 1 : 0", "dir": "i % 2 ? 1 : -1",
      "bx": "vertical ? (dir > 0 ? W - inset : inset) : along * W",
      "by": "vertical ? along * H : (dir > 0 ? H - inset : inset)",
      "reach": "round(39 * dpi) * speed",
      "dx": "vertical ? dir : tangent", "dy": "vertical ? tangent : dir",
      "head": "travel * reach", "tail": "max(0, travel - 0.16) * reach", "mid": "max(0, travel - 0.08) * reach"
    },
    "x": "(bx + head * dx) / dpi", "y": "(by + head * dy) / dpi",
    "tail_x": "(bx + tail * dx) / dpi", "tail_y": "(by + tail * dy) / dpi",
    "mid_x": "(bx + mid * dx) / dpi", "mid_y": "(by + mid * dy) / dpi",
    "size": "round((i % 9 == 0 ? 7 : 4) * dpi) * (1 - p * 0.70) / dpi",
    "alpha": "(0.48 + speed * 0.43) * (1 - p) ^ 2",
    "leading": "i % 9 == 0", "tone": 3 }
])json";

struct Param {
    const char* name;
    const char* fallback;
};
struct Preset {
    std::string_view name;
    std::string json;
    std::vector<Param> params;
};
const std::vector<Preset>& presets() {
    static const std::vector<Preset> list{
        {"press.ring", press_ring, {}},
        {"embers", embers, {}},
        {"patrol", patrol, {{"radius", "8"}}},
        {"arrow_glow", arrow_glow, {}},
        {"seam", seam, {}},
        {"border", border, {{"radius", "8"}, {"seconds", "1"}, {"deep", "#1E0A54"}, {"body", "#53189E"},
            {"core", "#9468FF"}, {"finish", "#DCE0FF"}}},
        {"seal", seal_json(), {}},
        {"decode", decode, {}},
        {"scanlines", scanlines, {}},
        {"glitch", glitch_json(), {}},
        {"pour", pour, {}},
        {"orbit", orbit, {{"duration", "900"}}},
        {"exit", exit_scatter, {}},
        {"stars", stars, {{"count", "40"}, {"orbit", "0"}, {"base", "#161330"}, {"warm", "#FFE09A"},
            {"middle", "#BF97FF"}, {"cool", "#9CDAFF"}}},
    };
    return list;
}

bool is_hex_color(const std::string& text) {
    if (text.size() != 7 || text[0] != '#') return false;
    for (size_t k = 1; k < 7; ++k)
        if (!std::isxdigit(static_cast<unsigned char>(text[k]))) return false;
    return true;
}
}  // namespace

const char* preset_json(std::string_view name) {
    for (const auto& preset : presets())
        if (preset.name == name) return preset.json.c_str();
    return nullptr;
}

std::string expand_preset(std::string_view name, const Json& args, std::string& error) {
    const Preset* found = nullptr;
    for (const auto& preset : presets())
        if (preset.name == name) found = &preset;
    if (!found) {
        error = "不认识这个预设";
        return {};
    }
    std::string text = found->json;
    for (const auto& param : found->params) {
        std::string value = param.fallback;
        const Json& given = args[param.name];
        if (given.is_number()) {
            char buffer[32];
            std::snprintf(buffer, sizeof(buffer), "%.17g", given.number());
            value = buffer;
        } else if (given.is_string() && is_hex_color(given.string())) {
            value = given.string();
        } else if (!given.is_null()) {
            error = std::string("参数 ") + param.name + " 应该是数字或 #RRGGBB";
            return {};
        }
        const std::string key = std::string("$") + param.name;
        size_t at = text.find(key);
        while (at != std::string::npos) {
            const size_t end = at + key.size();
            if (end < text.size() && (std::isalnum(static_cast<unsigned char>(text[end])) || text[end] == '_')) {
                at = text.find(key, at + 1);   // 是更长名字的前缀，不换
                continue;
            }
            text.replace(at, key.size(), value);
            at = text.find(key, at + value.size());
        }
    }
    return text;
}

const std::vector<std::string_view>& migrated_presets() {
    static const std::vector<std::string_view> names = [] {
        std::vector<std::string_view> out;
        for (const auto& preset : presets()) out.push_back(preset.name);
        return out;
    }();
    return names;
}

}  // namespace openime::fx
