// SPDX-License-Identifier: GPL-3.0-or-later
#include "fx_presets.h"

#include "fx_json.h"

#include <algorithm>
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
//   fade        —— 打开时整个窗口淡入
//   resize      —— 面板变宽 / 变窄时边上的白色星屑
//   reveal      —— 发光面板的沉积显现：飞星落点处底板逐块显现 + 霓虹描边（旧 particle_reveal / make_star_field）
//   cut         —— 星轨的裂口：面板从接缝上下裂开、接缝和上下边轨亮起、光点从接缝飞向两边（旧 draw_cut）
//   mist        —— 底图漂移：皮肤图层里的那张底图铺在稳定画布上，远近两层缓慢错动（旧 draw_mist）。
//                  要夹在图层中间，所以写在 effects 里：{"preset": "mist", "x": …, "asset": "…"}
//   sonar       —— 声呐：测绘轨、海沟剖面、扫描头、上屏回声（旧 paint_sonar）；sonar.layers 是给图层积木的裁切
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
    "z": "-0.2 * depth",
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

// 淡入：打开时整个窗口的不透明度从 96/255 升到 1（$ms 毫秒；$seconds 是同一个时长的秒数）。
// 底图漂移。x / y / w / h 是图层在 inner 里的位置（万分比，旧 layer_N 的写法），op 是不透明度 0–255。
// 图层矩形、稳定画布上的底图区域都先在像素上取整（MulDiv 的四舍五入），两层底图都裁到二者的交集里。
#define OPENIME_MIST_LETS R"json(
      "IW": "round(inner.w * dpi)", "IH": "round(inner.h * dpi)",
      "lx": "round(inner.x * dpi) + round($x * IW / 10000)", "ly": "round(inner.y * dpi) + round($y * IH / 10000)",
      "lw": "max(1, round($w * IW / 10000))", "lh": "max(1, round($h * IH / 10000))",
      "sw": "round($w * round(world.w * dpi) / 10000)", "sh": "round($h * round(world.h * dpi) / 10000)",
      "ax": "lx + round(world.x * dpi)", "ay": "ly + round(world.y * dpi)",
      "padx": "max(1, floor(sw / 18))", "pady": "max(1, floor(sh / 7))")json"
#define OPENIME_MIST_CLIP R"json(
    "clip": { "x": "max(lx, ax) / dpi", "y": "max(ly, ay) / dpi",
              "w": "max(0, min(lx + lw, ax + sw) - max(lx, ax)) / dpi", "h": "max(0, min(ly + lh, ay + sh) - max(ly, ay)) / dpi" })json"
const std::string mist = std::string(R"json([
  { "type": "image", "id": "mist.still", "layer": "base", "static": true, "asset": "$asset", "when": "motion == 0",
    "let": {)json") + OPENIME_MIST_LETS + R"json( },
    "x": "lx / dpi", "y": "ly / dpi", "w": "lw / dpi", "h": "lh / dpi", "alpha": "$op / 255" },
  { "type": "image", "id": "mist.far", "layer": "base", "until_idle": 60, "asset": "$asset", "when": "motion > 0",
    "let": {)json" + OPENIME_MIST_LETS + R"json(,
      "dx": "round(padx * 0.75 * sin(t * 0.34))", "dy": "round(pady * 0.56 * sin(t * 0.46))" },
    "x": "(ax - padx + dx) / dpi", "y": "(ay - pady + dy) / dpi", "w": "(sw + 2 * padx) / dpi", "h": "(sh + 2 * pady) / dpi",
    "alpha": "$op / 255",)json" + OPENIME_MIST_CLIP + R"json( },
  { "type": "image", "id": "mist.near", "layer": "base", "until_idle": 60, "asset": "$asset", "when": "motion > 0",
    "let": {)json" + OPENIME_MIST_LETS + R"json(,
      "nx": "padx + floor(padx / 2)", "ny": "pady + floor(pady / 3)",
      "dx": "round(padx * 0.88 * sin(t * 0.42 + 2.1))", "dy": "round(pady * 0.74 * sin(t * 0.37 + 1.2))",
      "breath": "0.5 + 0.5 * sin(t * 0.54 + 0.8)" },
    "x": "(ax - nx + dx) / dpi", "y": "(ay - ny + dy) / dpi", "w": "(sw + 2 * nx) / dpi", "h": "(sh + 2 * ny) / dpi",
    "alpha": "round($op * (0.25 + 0.15 * breath)) / 255",)json" + OPENIME_MIST_CLIP + R"json( }
])json";
#undef OPENIME_MIST_LETS
#undef OPENIME_MIST_CLIP

// 声呐（旧 paint_sonar）：拼音下方一条测绘轨。敲键时扫描头沿轨道扫过（方向跟着加字 / 删字 / 翻页），
// 轨道上方是一段海沟剖面，勘测过的部分（从右往左，拼音越长越宽）画成实线、没勘测的只点几个点；
// 上屏时从选中的词发出两圈回声，刻度和剖面被回声扫到时发亮。上屏关闭面板时回声改在面板中线上、
// 窗口淡出（hold：宿主留着窗口播完）。皮肤图层按勘测进度裁切（sonar.layers，合进图层积木）。
// 状态：扫描方向 / 开始 / 结束时刻、回声的位置 / 时刻。时间先取整到毫秒（和旧代码的毫秒时钟一样）。
#define OPENIME_SONAR_LETS R"json(
      "IL": "round(inner.x * dpi)", "IT": "round(inner.y * dpi)", "IR": "IL + round(inner.w * dpi)", "IB": "IT + round(inner.h * dpi)",
      "L": "IL + round($pad * dpi)", "R": "IR - round($pad * dpi)", "rail": "IB - round(12 * dpi)",
      "dot": "max(1, round(dpi))", "step": "max(1, round(12 * dpi))", "live": "motion > 0",
      "trail": "live and now < state.sonar_until ? min(1, round((state.sonar_until - now) * 1000) / 112) : 0",
      "age": "round((now - state.echo_t) * 1000)", "echoing": "live and state.echo_t >= 0 and age < 220",
      "origin": "clamp(state.echo_x, L, R - 1)",
      "r1": "echoing ? step + floor((R - L) * 0.73 * (1 - (1 - clamp(age / 220, 0, 1)) ^ 2)) : 0",
      "r2": "echoing and age >= 42 ? step + floor((R - L) * 0.73 * (1 - (1 - clamp((age - 42) / 178, 0, 1)) ^ 2)) : 0",
      "phase": "mod(round((now - state.sonar_start) * 1000), 264) / 264",
      "head": "state.sonar_dir > 0 ? phase : 1 - phase")json"
#define OPENIME_SONAR_ECHO R"json(,
      "center": "closing ? floor((IT + IB) / 2) : rail - dot",
      "depth": "closing ? max(1, floor((IB - IT) / 2) - round(5 * dpi)) : round(6 * dpi)",
      "flash": "max(0, 1 - age / 115)")json"
#define OPENIME_SONAR_CLIP R"json(
    "clip": { "x": "L / dpi", "y": "(closing ? IT : rail - depth) / dpi", "w": "max(0, R - L) / dpi",
              "h": "(IB - (closing ? IT : rail - depth)) / dpi" })json"
#define OPENIME_SONAR_SCAN(dir, guard) R"json(
    { "type": "set", "on": ")json" guard R"json(", "var": "sonar_start", "when": "motion > 0",
      "value": "(now >= state.sonar_until or state.sonar_dir != )json" dir R"json() ? now : state.sonar_start" },
    { "type": "set", "on": ")json" guard R"json(", "var": "sonar_dir", "when": "motion > 0", "value": )json" dir R"json( },
    { "type": "set", "on": ")json" guard R"json(", "var": "sonar_until", "when": "motion > 0", "value": "now + 0.264" },)json"
const std::string sonar = std::string(R"json({
  "state": {
    "sonar_dir": { "min": -1, "max": 1, "initial": 1 },
    "sonar_start": { "min": -1, "max": 1000000000, "initial": -1 },
    "sonar_until": { "min": -1, "max": 1000000000, "initial": -1 },
    "echo_x": { "min": -1000000, "max": 1000000, "initial": 0 },
    "echo_t": { "min": -1, "max": 1000000000, "initial": -1 }
  },
  "effects": [
    { "type": "set", "on": "open", "var": "echo_t", "value": -1 },
    { "type": "set", "on": "open", "var": "sonar_start", "when": "motion > 0", "value": "now" },
    { "type": "set", "on": "open", "var": "sonar_dir", "when": "motion > 0", "value": 1 },
    { "type": "set", "on": "open", "var": "sonar_until", "when": "motion > 0", "value": "now + 0.264" },
    { "type": "set", "on": "page", "var": "sonar_start", "when": "motion > 0", "value": "now" },
    { "type": "set", "on": "page", "var": "sonar_dir", "when": "motion > 0", "value": "event.direction" },
    { "type": "set", "on": "page", "var": "sonar_until", "when": "motion > 0", "value": "now + 0.264" },)json")
    + OPENIME_SONAR_SCAN("1", "key") + OPENIME_SONAR_SCAN("-1", "backspace") + R"json(
    { "type": "set", "on": "commit", "var": "echo_x", "when": "motion > 0",
      "value": "floor((round(event.x * dpi) + round((event.x + event.w) * dpi)) / 2)" },
    { "type": "set", "on": "commit", "var": "echo_t", "when": "motion > 0", "value": "now" },
    { "type": "set", "on": "commit", "var": "sonar_until", "when": "motion > 0", "value": "event.committed ? -1 : state.sonar_until" },
    { "type": "window", "id": "sonar.fade", "on": "commit", "duration": 0.22, "hold": true, "when": "motion > 0",
      "opacity": "closing ? floor(255 * (148 - (max(round(t * 1000), 72) - 72)) / 148) / 255 : 1" },
    { "type": "shape", "id": "sonar.rail", "layer": "base", "until_idle": 0.3, "let": {)json" + OPENIME_SONAR_LETS + R"json( },
      "x": "L / dpi", "y": "rail / dpi", "w": "max(0, R - L) / dpi", "h": "dot / dpi", "color": "snap(mix(background, border, 0.35))" },
    { "type": "particles", "id": "sonar.trench", "layer": "base", "until_idle": 0.3, "let": {)json" + OPENIME_SONAR_LETS + R"json(,
      "stride": "max(2, round(3 * dpi))", "shelf": "rail - round(19 * dpi)", "relief": "round(14 * dpi)",
      "rem": "live and now < state.sonar_until ? min(1, round((state.sonar_until - now) * 1000) / 264) : 0",
      "front": "R - floor((R - L) * (live ? 1 - 0.9 * exp(-0.16 * max(0, min(letters, 24) - rem * rem)) : 1))",
      "x": "L + i * stride", "smp": "(x - L) / (R - L) * 24", "k": "min(floor(smp), 23)", "f": "smp - k",
      "d0": "k < 13 ? pick(k, 0.26, 0.22, 0.29, 0.25, 0.37, 0.33, 0.4, 0.39, 0.58, 0.88, 0.95, 0.89, 0.77) : pick(k - 13, 0.8, 0.74, 0.46, 0.28, 0.31, 0.24, 0.51, 0.83, 0.76, 0.38, 0.32, 0.36)", "d1": "k + 1 < 13 ? pick(k + 1, 0.26, 0.22, 0.29, 0.25, 0.37, 0.33, 0.4, 0.39, 0.58, 0.88, 0.95, 0.89, 0.77) : pick(k + 1 - 13, 0.8, 0.74, 0.46, 0.28, 0.31, 0.24, 0.51, 0.83, 0.76, 0.38, 0.32, 0.36)", "slope": "d1 - d0", "y": "shelf + floor(relief * (d0 + slope * f * f * (3 - 2 * f)))",
      "past": "x < front",
      "glint": "(echoing ? max(0, 1 - abs(abs(x - origin) - r1) / (step * 3)) : 0) * min(1, 0.28 + 3 * abs(slope))",
      "sweep": "trail * max(0, 1 - (x - front) / (step * 2))",
      "crest": "snap(mix(#44E6CE, #EFFFF7, glint))",
      "lit": "snap(mix(background, crest, min(1, 0.48 + 0.52 * glint + 0.40 * sweep)))",
      "spike": "floor(round(5 * dpi) * glint)", "x2": "min(R, x + stride)" },
      "count": "R > L ? floor((R - L) / stride) + 1 : 0",
      "x": "x / dpi", "y": "y / dpi", "size": 0, "color": "#00000000",
      "parts": [
        { "when": "past and i % 8 == 0", "x": "x / dpi", "y": "y / dpi", "w": "1 / dpi", "h": "1 / dpi",
          "color": "snap(mix(background, #44E6CE, 0.36))" },
        { "when": "not past", "x": "x / dpi", "y": "y / dpi", "w": "1 / dpi", "h": "(rail - dot - y) / dpi",
          "color": "snap(mix(background, crest, 0.15 + 0.48 * glint))" },
        { "when": "not past and x2 > x", "x": "x / dpi", "y": "y / dpi", "w": "(x2 - x) / dpi", "h": "1 / dpi", "color": "lit" },
        { "when": "not past and glint > 0.25", "x": "x / dpi", "y": "(y - spike) / dpi", "w": "1 / dpi",
          "h": "(spike + dot) / dpi", "color": "lit" } ] },
    { "type": "particles", "id": "sonar.ticks", "layer": "base", "until_idle": 0.3, "let": {)json" + OPENIME_SONAR_LETS + R"json(,
      "x": "L + i * step", "behind": "(head - (x - L) / (R - L)) * state.sonar_dir",
      "light": "behind >= 0 and behind < 0.27 ? trail * (1 - behind / 0.27) : 0",
      "wake": "echoing ? max(0, 1 - abs(abs(x - origin) - r1) / (3 * step)) : 0",
      "after": "r2 > 0 ? max(0, 1 - abs(abs(x - origin) - r2) / (2 * step)) : 0",
      "resp": "max(wake, 0.55 * after) * (1 - (echoing ? age : 0) / 220)",
      "tick": "(i % 4 == 0 ? 4 : 2) + floor(2 * resp)" },
      "count": "R > L ? floor((R - L - 1) / step) + 1 : 0",
      "x": "x / dpi", "y": "(rail - dot * tick) / dpi", "w": "dot / dpi", "h": "(dot * tick + dot) / dpi",
      "color": "snap(mix(background, snap(mix(#44E6CE, #FFCE7D, 0.65 * resp)), 0.22 + 0.78 * max(light, resp)))" },
    { "type": "shape", "id": "sonar.head", "layer": "base", "until_idle": 0.3, "let": {)json" + OPENIME_SONAR_LETS + R"json( },
      "x": "(L + floor((R - L - dot) * head)) / dpi", "y": "(rail - 5 * dot) / dpi",
      "w": "(trail > 0 and R > L ? dot : 0) / dpi", "h": "8 * dot / dpi", "color": "snap(mix(background, #44E6CE, trail))" },
    { "type": "shape", "shape": "oval", "id": "sonar.echo0", "layer": "base", "until_idle": 0.3, "when": "motion > 0 and state.echo_t >= 0 and round((now - state.echo_t) * 1000) < 220 and round((now - state.echo_t) * 1000) >= 42", "let": {)json" + OPENIME_SONAR_LETS + R"json()json" OPENIME_SONAR_ECHO R"json(,
      "pr": "(age - 42) / 178", "ry": "dot + floor((depth - dot) * (1 - (1 - pr) ^ 2))", "en": "(1 - pr) * 0.72", "rx": "r2" },)json" OPENIME_SONAR_CLIP R"json(,
      "x": "(origin - rx) / dpi", "y": "(center - ry) / dpi", "w": "(echoing and age >= 42 ? 2 * rx + 1 : 0) / dpi",
      "h": "(2 * ry + 1) / dpi", "width": "3 * dot / dpi", "color": "snap(mix(background, border, 0.25 * en))" },
    { "type": "shape", "shape": "oval", "id": "sonar.echo1", "layer": "base", "until_idle": 0.3, "when": "motion > 0 and state.echo_t >= 0 and round((now - state.echo_t) * 1000) < 220 and round((now - state.echo_t) * 1000) >= 42", "let": {)json" + OPENIME_SONAR_LETS + R"json()json" OPENIME_SONAR_ECHO R"json(,
      "pr": "(age - 42) / 178", "ry": "dot + floor((depth - dot) * (1 - (1 - pr) ^ 2))", "en": "(1 - pr) * 0.72", "rx": "r2" },)json" OPENIME_SONAR_CLIP R"json(,
      "x": "(origin - rx) / dpi", "y": "(center - ry) / dpi", "w": "(echoing and age >= 42 ? 2 * rx + 1 : 0) / dpi",
      "h": "(2 * ry + 1) / dpi", "width": "1 * dot / dpi", "color": "snap(mix(background, snap(mix(border, #EAFFF9, 0.40)), en))" },
    { "type": "shape", "shape": "oval", "id": "sonar.echo2", "layer": "base", "until_idle": 0.3, "when": "motion > 0 and state.echo_t >= 0 and round((now - state.echo_t) * 1000) < 220", "let": {)json" + OPENIME_SONAR_LETS + R"json()json" OPENIME_SONAR_ECHO R"json(,
      "pr": "(age - 0) / 220", "ry": "dot + floor((depth - dot) * (1 - (1 - pr) ^ 2))", "en": "(1 - pr) * 1", "rx": "r1" },)json" OPENIME_SONAR_CLIP R"json(,
      "x": "(origin - rx) / dpi", "y": "(center - ry) / dpi", "w": "(echoing and age >= 0 ? 2 * rx + 1 : 0) / dpi",
      "h": "(2 * ry + 1) / dpi", "width": "5 * dot / dpi", "color": "snap(mix(background, #44E6CE, 0.25 * en))" },
    { "type": "shape", "shape": "oval", "id": "sonar.echo3", "layer": "base", "until_idle": 0.3, "when": "motion > 0 and state.echo_t >= 0 and round((now - state.echo_t) * 1000) < 220", "let": {)json" + OPENIME_SONAR_LETS + R"json()json" OPENIME_SONAR_ECHO R"json(,
      "pr": "(age - 0) / 220", "ry": "dot + floor((depth - dot) * (1 - (1 - pr) ^ 2))", "en": "(1 - pr) * 1", "rx": "r1" },)json" OPENIME_SONAR_CLIP R"json(,
      "x": "(origin - rx) / dpi", "y": "(center - ry) / dpi", "w": "(echoing and age >= 0 ? 2 * rx + 1 : 0) / dpi",
      "h": "(2 * ry + 1) / dpi", "width": "1 * dot / dpi", "color": "snap(mix(background, snap(mix(#44E6CE, #EAFFF9, 0.40)), en))" },
    { "type": "particles", "id": "sonar.beacon", "layer": "base", "until_idle": 0.3, "when": "motion > 0 and state.echo_t >= 0 and round((now - state.echo_t) * 1000) < 220", "let": {)json" + OPENIME_SONAR_LETS + R"json(,
      "reach": "(2 + floor(3 * max(0, 1 - age / 115))) * dot", "yy": "i * dot - reach", "half": "reach - abs(yy)")json" OPENIME_SONAR_ECHO R"json( },)json" OPENIME_SONAR_CLIP R"json(,
      "count": "echoing ? floor(2 * reach / dot) + 1 : 0",
      "x": "(origin - half) / dpi", "y": "(center + yy) / dpi", "w": "(2 * half + dot) / dpi", "h": "dot / dpi",
      "color": "snap(mix(background, #FFCE7D, 0.88 * (1 - age / 220)))" },
    { "type": "particles", "id": "sonar.flare", "layer": "base", "until_idle": 0.3, "when": "motion > 0 and state.echo_t >= 0 and round((now - state.echo_t) * 1000) < 115", "let": {)json" + OPENIME_SONAR_LETS + R"json(,
      "dist": "7 * dot + floor((1 - max(0, 1 - age / 115)) * 8 * dot)")json" OPENIME_SONAR_ECHO R"json( },)json" OPENIME_SONAR_CLIP R"json(,
      "count": "echoing and flash > 0 ? 4 : 0",
      "x": "pick(i, origin - dist - 4 * dot, origin + dist, origin, origin) / dpi",
      "y": "pick(i, center, center, center - dist, center + dist - 3 * dot) / dpi",
      "w": "pick(i, 4, 4, 1, 1) * dot / dpi", "h": "pick(i, 1, 1, 3, 3) * dot / dpi",
      "color": "snap(mix(background, #FFCE7D, flash))" }
  ]
})json";
// 声呐皮肤的图层：按勘测进度裁掉左边还没测到的部分（合进 layer_effects 生成的每个图层积木）。
const std::string sonar_layers = std::string(R"json({
  "static": false, "until_idle": 0.3,
  "let": {)json") + OPENIME_SONAR_LETS + R"json(,
    "rem": "live and now < state.sonar_until ? min(1, round((state.sonar_until - now) * 1000) / 264) : 0",
    "cut": "live ? IR - floor((IR - IL) * (1 - 0.9 * exp(-0.16 * max(0, min(letters, 24) - rem * rem)))) : IL" },
  "clip": { "x": "cut / dpi", "y": "IT / dpi", "w": "(IR - cut) / dpi", "h": "(IB - IT) / dpi" }
})json";
#undef OPENIME_SONAR_LETS
#undef OPENIME_SONAR_ECHO
#undef OPENIME_SONAR_CLIP
#undef OPENIME_SONAR_SCAN

constexpr const char* fade = R"json([
  { "type": "window", "id": "fade", "on": "open", "duration": $seconds,
    "opacity": "(96 + floor(t * 1000 * 159 / $ms + 0.000001)) / 255" }
])json";

// 变宽星屑：面板宽度变化时，在变化的那条边上撒 30 粒白色十字星（0.42 秒）：变宽时从边上散开，
// 变窄时往边上聚拢。event.dw 是这次宽度变了多少（点）。
constexpr const char* resize_sparks = R"json([
  { "type": "particles", "id": "resize", "on": "resize", "duration": 0.42, "retrigger": "restart", "layer": "glow",
    "when": "event.dw != 0", "count": 30,
    "let": {
      "to": "round(panel.w * dpi)", "from": "round((panel.w - event.dw) * dpi)",
      "H": "round(panel.h * dpi)",
      "ease": "p * p * (3 - 2 * p)",
      "position": "lcg(3 * i + 1)", "flight": "lcg(3 * i + 2)", "phase": "lcg(3 * i + 3)",
      "spread": "to > from ? 1 - ease : ease",
      "angle": "flight * 6.283",
      "scatter": "round(22 * dpi) * spread * (0.38 + 0.62 * phase)",
      "raw": "position * (H - 8) + sin(angle) * scatter",
      "sx": "round(max(from, to) + cos(angle) * scatter)",
      "sy": "(raw < 0 ? ceil(raw) : floor(raw)) + 4",
      "pulse": "clamp(0.48 + 0.52 * sin(t * 1000 / 95 + phase * 6.283), 0, 1)",
      "big": "i % 12 == 0",
      "unit": "max(1, round(dpi))",
      "ray": "max(2, round(((big ? 4 : 2) + floor(pulse * 2)) * dpi))",
      "core": "max(unit, floor(ray / 2))",
      "glow": "mix(#000000, #8199FF, 0.54 + pulse * 0.28)",
      "light": "mix(#91AEDC, #FFFFFF, 0.44 + pulse * 0.56)"
    },
    "alpha": "H > 0 and phase >= p * 0.63 ? 1 : 0",
    "x": "(sx - ray) / dpi", "y": "sy / dpi", "w": "(2 * ray + 1) / dpi", "h": "unit / dpi", "color": "glow",
    "parts": [
      { "x": "sx / dpi", "y": "(sy - ray) / dpi", "w": "unit / dpi", "h": "(2 * ray + 1) / dpi", "color": "glow" },
      { "x": "(sx - core) / dpi", "y": "sy / dpi", "w": "(2 * core + 1) / dpi", "h": "unit / dpi", "color": "light" },
      { "x": "sx / dpi", "y": "(sy - core) / dpi", "w": "unit / dpi", "h": "(2 * core + 1) / dpi", "color": "light" },
      { "x": "sx / dpi", "y": "sy / dpi", "w": "unit / dpi", "h": "unit / dpi", "color": "#FFFFFF" } ] }
])json";


// 发光面板的显现（暮色星云、离析、通电、铸字局）：打开时一群星从面板外飞来，落在哪里，底板就从哪里
// 「沉积」出来，同时沿边亮起霓虹描边。field 是每处被最近的星够到的时刻（49×17，平滑 4 遍）；
// mask 按它逐像素显现底板（前 $seconds 秒），描边和飞星在 content 层（压在拼音下面）。
// $orbit = 1（环绕皮肤）时上下两条边由 cut 的轨道画，这里只画左右竖边。颜色由宿主按皮肤的辉光配色给。
constexpr const char* reveal = R"json([
  { "type": "group", "id": "reveal", "layer": "content", "when": "glow_panel", "effects": [
  { "type": "field", "id": "deposit", "static": true, "cols": 49, "rows": 17,
    "count": "17 * max(3, floor($stars * 2 / 17))",
    "let": {
      "pc": "max(3, floor($stars * 2 / 17))",
      "col": "floor(i / pc)", "k": "i % pc", "lane": "col / 16",
      "base": "col * (1 + 8 * pc + 2 * floor(pc / 4) + max(0, pc % 4 - 2))",
      "sk": "base + 1 + 8 * k + 2 * floor(k / 4) + max(0, k % 4 - 2)",
      "e": "k % 4 >= 2 ? 1 : 0",
      "nominal": "22 + $ms * 0.66 * lane + (lcg(base + 1) - 0.5) * $ms * 0.055",
      "tx": "clamp(lane + (lcg(sk + 4) - 0.5) * 0.045, 0, 1)",
      "ty": "k % 4 == 0 ? 0 : k % 4 == 1 ? 1 : 0.08 + lcg(sk + 5) * 0.84",
      "arrive": "max(34, nominal + $ms * (0.015 + 0.095 * lcg(sk + 5 + e)))"
    },
    "x": "tx", "y": "ty", "t": "arrive",
    "scale_x": 4.1, "scale_y": 0.94, "speed": "190 + 0.31 * $ms", "cap": "130 + 3 * $ms", "blur": 4 },
  { "type": "mask", "id": "panel", "on": "open", "duration": $seconds, "when": "motion > 0 and $orbit == 0",
    "column": { "let": {
      "ms": "t * 1000", "fade": "clamp($ms * 0.34, 150, 390)",
      "iw": "round(first.right * dpi) + round(5 * dpi)",
      "st": "clamp(iw / max(1, round(panel.w * dpi) - 1), 0, 1)",
      "open": "u <= st or st >= 1 ? 1 : 0",
      "fu": "clamp((u - st) / (1 - st), 0, 1)",
      "c": "round(x * dpi)",
      "jn": "c > iw ? max(0, 1 - (c - iw) / (round(15 * dpi) + min(1, ms / 140) * round(11 * dpi))) : 0" } },
    "cover": "open ? 1 : max(smoothstep(0, 1, (ms - field(fu, v)) / fade), jn * jn)" },
  { "type": "particles", "id": "rim", "settle": $settle, "when": "$orbit == 0 or motion == 0",
    "count": "W >= 4 and H >= 4 ? max(0, floor((R - L) / step) + 1) : 0",
    "let": {
      "W": "round(panel.w * dpi)", "H": "round(panel.h * dpi)",
      "L": "max(2, round(2 * dpi))", "R": "W - L - 1", "B": "H - L - 1",
      "r": "max(0, min(round($radius * dpi) - L, floor((R - L) / 2), floor((B - L) / 2)))",
      "step": "max(1, round(2 * dpi))",
      "st": "clamp((round(first.right * dpi) + round(5 * dpi)) / (W - 1), 0, 1)",
      "ms": "t * 1000", "fade": "clamp($ms * 0.34, 150, 390)",
      "xp": "L + i * step", "pos": "xp / (W - 1)",
      "d": "max(0, L + r - xp, xp - (R - r))",
      "lift": "r - floor(sqrt(max(0, r * r - d * d)))",
      "up": "L + lift", "down": "B - lift",
      "a1": "motion == 0 or pos <= st or st >= 1 ? 1 : smoothstep(0, 1, (ms - field(clamp((pos - st) / (1 - st), 0, 1), up / (H - 1))) / fade)",
      "a2": "motion == 0 or pos <= st or st >= 1 ? 1 : smoothstep(0, 1, (ms - field(clamp((pos - st) / (1 - st), 0, 1), down / (H - 1))) / fade)",
      "halo": "max(1, round(2 * dpi))",
      "tone": "snap(mix(pick(floor(xp / step) % 4, $n0, $n1, $n2, $n3), border, 0.16))"
    },
    "x": "xp / dpi", "y": 0, "size": 0, "color": "#00000000",
    "parts": [
      { "when": "a1 > 0.04", "x": "xp / dpi", "y": "(up - halo) / dpi", "w": "step / dpi", "h": "(2 * halo + 1) / dpi",
        "color": "mix(#000000, $bloom, a1 * 0.49)" },
      { "when": "a1 > 0.04", "x": "xp / dpi", "y": "up / dpi", "w": "max(1, step - 1) / dpi", "h": "max(1, floor(step / 2)) / dpi",
        "color": "mix(#000000, tone, a1)" },
      { "when": "a2 > 0.04", "x": "xp / dpi", "y": "(down - halo) / dpi", "w": "step / dpi", "h": "(2 * halo + 1) / dpi",
        "color": "mix(#000000, $bloom, a2 * 0.49)" },
      { "when": "a2 > 0.04", "x": "xp / dpi", "y": "down / dpi", "w": "max(1, step - 1) / dpi", "h": "max(1, floor(step / 2)) / dpi",
        "color": "mix(#000000, tone, a2)" } ] },
  { "type": "particles", "id": "rim.side", "settle": $settle,
    "count": "W >= 4 and H >= 4 ? 2 * max(0, floor((B - r - (L + r)) / step) + 1) : 0",
    "let": {
      "W": "round(panel.w * dpi)", "H": "round(panel.h * dpi)",
      "L": "max(2, round(2 * dpi))", "R": "W - L - 1", "B": "H - L - 1",
      "r": "max(0, min(round($radius * dpi) - L, floor((R - L) / 2), floor((B - L) / 2)))",
      "step": "max(1, round(2 * dpi))",
      "st": "clamp((round(first.right * dpi) + round(5 * dpi)) / (W - 1), 0, 1)",
      "ms": "t * 1000", "fade": "clamp($ms * 0.34, 150, 390)",
      "nv": "max(0, floor((B - r - (L + r)) / step) + 1)",
      "xp": "i < nv ? L : R", "yp": "L + r + (i % nv) * step", "pos": "xp / (W - 1)",
      "a": "motion == 0 or pos <= st or st >= 1 ? 1 : smoothstep(0, 1, (ms - field(clamp((pos - st) / (1 - st), 0, 1), yp / (H - 1))) / fade)"
    },
    "x": "xp / dpi", "y": "yp / dpi", "size": 0, "color": "#00000000",
    "parts": [ { "when": "a > 0.04", "x": "(xp - 1) / dpi", "y": "yp / dpi", "w": "3 / dpi", "h": "max(1, step - 1) / dpi",
      "color": "mix(#000000, pick(floor(yp / step) % 4, $n0, $n1, $n2, $n3), a * 0.92)" } ] },
  { "type": "particles", "id": "flight", "on": "open", "duration": $flight, "dot": "light", "when": "motion > 0",
    "count": "17 * max(3, floor($stars * 2 / 17))",
    "let": {
      "pc": "max(3, floor($stars * 2 / 17))",
      "col": "floor(i / pc)", "k": "i % pc", "lane": "col / 16",
      "base": "col * (1 + 8 * pc + 2 * floor(pc / 4) + max(0, pc % 4 - 2))",
      "sk": "base + 1 + 8 * k + 2 * floor(k / 4) + max(0, k % 4 - 2)",
      "e": "k % 4 >= 2 ? 1 : 0",
      "nominal": "22 + $ms * 0.66 * lane + (lcg(base + 1) - 0.5) * $ms * 0.055",
      "tx": "clamp(lane + (lcg(sk + 4) - 0.5) * 0.045, 0, 1)",
      "ty": "k % 4 == 0 ? 0 : k % 4 == 1 ? 1 : 0.08 + lcg(sk + 5) * 0.84",
      "arrive": "max(34, nominal + $ms * (0.015 + 0.095 * lcg(sk + 5 + e)))",
      "W": "round(panel.w * dpi)", "H": "round(panel.h * dpi)",
      "L": "max(2, round(2 * dpi))", "R": "W - L - 1", "B": "H - L - 1",
      "r": "max(0, min(round($radius * dpi) - L, floor((R - L) / 2), floor((B - L) / 2)))",
      "step": "max(1, round(2 * dpi))",
      "st": "clamp((round(first.right * dpi) + round(5 * dpi)) / (W - 1), 0, 1)",
      "ms": "t * 1000", "fade": "clamp($ms * 0.34, 150, 390)",
      "side": "(k + floor(lcg(sk + 1) * 4)) % 4",
      "off": "lcg(sk + 2)", "dist": "0.025 + lcg(sk + 3) * 0.12",
      "own": "k % 4 < 2",
      "oxn": "side == 0 ? -dist : side == 1 ? 1 + dist : off",
      "oyn": "own ? (k % 4 == 0 ? -dist : 1 + dist) : side == 2 ? -dist : side == 3 ? 1 + dist : off",
      "begin": "max(0, arrive - 145 - $ms * (0.08 + 0.18 * lcg(sk + 6 + e)))",
      "phase": "lcg(sk + 7 + e) * 6.283",
      "large": "lcg(sk + 8 + e) < 0.10",
      "life": "arrive - begin",
      "travel": "clamp((ms - begin) / life, 0, 1)",
      "anchor": "clamp(floor((st + (1 - st) * tx) * (W - 1)), L, R)",
      "d": "max(0, L + r - anchor, anchor - (R - r))",
      "lift": "r - floor(sqrt(max(0, r * r - d * d)))",
      "goal": "lerp(L + lift, B - lift, ty)",
      "ox": "own ? anchor + sin(phase) * round(19 * dpi) : oxn * W",
      "oy": "oyn * H",
      "bend": "sin(phase) * round((large ? 13 : 7) * dpi)",
      "pk": "1.5 * sqrt((ox - anchor) ^ 2 + (oy - goal) ^ 2) + 3.14159265 * abs(bend) * sqrt(1 + 0.48 * 0.48)",
      "sc": "pk <= 0 ? 1 : min(1, 180 * dpi * life / 1000 / pk)",
      "fx0": "lerp(anchor, ox, sc)", "fy0": "lerp(goal, oy, sc)",
      "p0": "travel", "e0": "p0 * p0 * (3 - 2 * p0)", "c0": "sin(p0 * 3.14159265) * bend * sc",
      "p1": "clamp(travel - 58 / life, 0, 1)", "e1": "p1 * p1 * (3 - 2 * p1)", "c1": "sin(p1 * 3.14159265) * bend * sc",
      "p2": "clamp(travel - 27 / life, 0, 1)", "e2": "p2 * p2 * (3 - 2 * p2)", "c2": "sin(p2 * 3.14159265) * bend * sc",
      "tw": "0.5 + 0.5 * sin(ms / 105 + phase)",
      "peak": "57 + clamp($ms * 0.16, 105, 240)",
      "flash": "exp(-((ms - peak) / (ms < peak ? 26 : 53)) ^ 2)",
      "hue": "phase / 6.283185307"
    },
    "x": "(lerp(fx0, anchor, e0) + c0) / dpi", "y": "(lerp(fy0, goal, e0) - c0 * 0.48) / dpi",
    "tail_x": "(lerp(fx0, anchor, e1) + c1) / dpi", "tail_y": "(lerp(fy0, goal, e1) - c1 * 0.48) / dpi",
    "mid_x": "(lerp(fx0, anchor, e2) + c2) / dpi", "mid_y": "(lerp(fy0, goal, e2) - c2 * 0.48) / dpi",
    "size": "round((large ? 7 : 3) * dpi) * (0.86 + 0.13 * tw + 0.42 * clamp((ms - arrive) / 190, 0, 1)) / dpi",
    "alpha": "st >= 1 or W < 4 or H < 4 or ms < begin or ms > arrive + 190 ? 0 : min(1, (large ? 0.47 + 0.12 * tw : 0.18 + 0.11 * tw) * clamp(1 - (ms - arrive) / 190, 0, 1) * ($orbit == 0 ? 1 : 1 + 1.05 * flash))",
    "leading": "large",
    "tone": "large or hue < 0.23 ? 1 : hue < 0.31 ? 2 : hue < 0.44 ? 3 : 0" } ] }
])json";

// 星轨的裂口（环绕皮肤）：打开时面板从拼音行下的接缝处上下裂开显出底板，接缝上亮起一条轨道，
// 一群紫色光点从接缝飞向上下两边，落到哪里，那里的边轨就从落点往两旁亮开。field 记每一列最早被
// 落点够到的时刻（上下两行）；mask 的 halo 是描边外的光晕，裂开之后一直亮着。
constexpr const char* cut = R"json([
  { "type": "group", "id": "cut", "layer": "glow", "when": "glow_panel and motion > 0", "effects": [
  { "type": "field", "id": "landings", "static": true, "rows": 2,
    "cols": "max(1, round(panel.w * dpi) - 2 * max(2, round(2 * dpi)))",
    "count": "2 * clamp(floor(max(1, round(panel.w * dpi) - 2 * max(2, round(2 * dpi))) / max(1, round(7 * dpi))), 18, 64)",
    "let": {
      "W": "round(panel.w * dpi)", "H": "round(panel.h * dpi)", "ms": "t * 1000",
      "inset": "max(2, round(2 * dpi))", "span": "max(1, W - 2 * inset)",
      "seam": "clamp(round(seam.y * dpi), 1, H - 2)",
      "reach": "max(1, round($radius * dpi) - inset)",
      "journey": "clamp($ms * 0.19, 115, 255)",
      "settled": "ms > 70 + 115 + journey * 1.22 + 130",
      "cnt": "clamp(floor(span / max(1, round(7 * dpi))), 18, 64)",
      "idx": "i % cnt", "lower": "i >= cnt ? 1 : 0",
      "pos": "(idx + 0.16 + 0.68 * lcg(5 * i + 1, 725738)) / cnt",
      "colj": "floor(pos * span)",
      "dep": "22 + 49 * lcg(5 * i + 2, 725738)",
      "life": "journey * (0.70 + 0.52 * lcg(5 * i + 3, 725738))"
    },
    "x": "colj / max(1, span - 1)", "y": "lower", "t": "43 * pos - 8 + dep + life",
    "scale_x": "max(1, round(panel.w * dpi) - 2 * max(2, round(2 * dpi)) - 1)", "scale_y": 1000000, "speed": 2.6, "cap": 1000000 },
  { "type": "mask", "id": "split", "settle": 0.42, "ready": "t >= 0.4199",
    "column": { "let": {
      "ms": "t * 1000", "local": "ms + 8 - 43 * clamp(u, 0, 1)",
      "open": "local <= 22 ? -1 : smoothstep(0, 1, (local - 30) / clamp($ms * 0.16, 105, 240))" } },
    "row": { "let": {
      "H": "round(panel.h * dpi)", "seam": "clamp(round(seam.y * dpi), 1, max(1, H - 2))", "yp": "round(y * dpi)",
      "dist": "yp < seam ? (seam - yp) / seam : (yp - seam) / max(1, H - seam - 1)" } },
    "cover": "open < 0 ? 0 : smoothstep(0, 1, (open * 1.18 - clamp(dist, 0, 1)) / 0.17)",
    "halo": "open < 0 ? 0 : smoothstep(0, 1, (open * 1.18 - 0.94) / 0.17)" },
  { "type": "particles", "id": "rail.seam", "settle": $settle,
    "count": "floor((max(1, round(panel.w * dpi) - 2 * max(2, round(2 * dpi))) + max(1, round(2 * dpi)) - 1) / max(1, round(2 * dpi)))",
    "let": {
      "W": "round(panel.w * dpi)", "H": "round(panel.h * dpi)", "ms": "t * 1000",
      "inset": "max(2, round(2 * dpi))", "span": "max(1, W - 2 * inset)",
      "seam": "clamp(round(seam.y * dpi), 1, H - 2)",
      "reach": "max(1, round($radius * dpi) - inset)",
      "journey": "clamp($ms * 0.19, 115, 255)",
      "settled": "ms > 70 + 115 + journey * 1.22 + 130",
      "step": "max(1, round(2 * dpi))", "column": "i * step",
      "local": "ms + 8 - 43 * clamp(column / span, 0, 1)",
      "xp": "inset + column", "right": "min(xp + step, W - inset)",
      "halo": "max(2, round(3 * dpi))",
      "s0": "local < 0 ? 0 : 0.42 + 0.58 * exp(-local / 160)"
    },
    "x": "xp / dpi", "y": 0, "size": 0, "color": "#00000000",
    "parts": [
      { "when": "s0 >= 0.04 and right > xp", "x": "xp / dpi", "y": "(seam - halo) / dpi", "w": "(right - xp) / dpi", "h": "(2 * halo + 1) / dpi", "color": "mix(#000000, $halo_c, s0 * 0.34)" },
      { "when": "s0 >= 0.04 and right > xp", "x": "xp / dpi", "y": "(seam - 1) / dpi", "w": "(right - xp) / dpi", "h": "3 / dpi", "color": "mix(#000000, $body_c, s0 * 0.64)" },
      { "when": "s0 >= 0.04 and right > xp", "x": "xp / dpi", "y": "seam / dpi", "w": "(right - xp) / dpi", "h": "1 / dpi", "color": "mix(#000000, $top_c, s0)" } ] },
  { "type": "particles", "id": "rail.edge", "settle": $settle,
    "count": "floor((max(1, round(panel.w * dpi) - 2 * max(2, round(2 * dpi))) + max(1, round(2 * dpi)) - 1) / max(1, round(2 * dpi)))",
    "let": {
      "W": "round(panel.w * dpi)", "H": "round(panel.h * dpi)", "ms": "t * 1000",
      "inset": "max(2, round(2 * dpi))", "span": "max(1, W - 2 * inset)",
      "seam": "clamp(round(seam.y * dpi), 1, H - 2)",
      "reach": "max(1, round($radius * dpi) - inset)",
      "journey": "clamp($ms * 0.19, 115, 255)",
      "settled": "ms > 70 + 115 + journey * 1.22 + 130",
      "step": "max(1, round(2 * dpi))", "column": "i * step",
      "local": "ms + 8 - 43 * clamp(column / span, 0, 1)",
      "xp": "inset + column", "right": "min(xp + step, W - inset)",
      "halo": "max(2, round(3 * dpi))",
      "corner": "clamp(max(reach - column, column - (span - reach)), 0, reach)",
      "lift": "reach - floor(sqrt(reach * reach - corner * corner))",
      "upper": "inset + lift", "bottom": "H - inset - 1 - lift",
      "g1": "settled ? 1 : clamp((ms - field(column / max(1, span - 1), 0)) / 108, 0, 1)",
      "g2": "settled ? 1 : clamp((ms - field(column / max(1, span - 1), 1)) / 108, 0, 1)",
      "s1": "local < 0 ? 0 : 0.92 * g1 * g1 * (3 - 2 * g1)",
      "s2": "local < 0 ? 0 : 0.92 * g2 * g2 * (3 - 2 * g2)"
    },
    "x": "xp / dpi", "y": 0, "size": 0, "color": "#00000000",
    "parts": [
      { "when": "s1 >= 0.04 and right > xp", "x": "xp / dpi", "y": "(upper - halo) / dpi", "w": "(right - xp) / dpi", "h": "(2 * halo + 1) / dpi", "color": "mix(#000000, $halo_c, s1 * 0.34)" },
      { "when": "s1 >= 0.04 and right > xp", "x": "xp / dpi", "y": "(upper - 1) / dpi", "w": "(right - xp) / dpi", "h": "3 / dpi", "color": "mix(#000000, $body_c, s1 * 0.64)" },
      { "when": "s1 >= 0.04 and right > xp", "x": "xp / dpi", "y": "upper / dpi", "w": "(right - xp) / dpi", "h": "1 / dpi", "color": "mix(#000000, $top_c, s1)" },
      { "when": "s2 >= 0.04 and right > xp", "x": "xp / dpi", "y": "(bottom - halo) / dpi", "w": "(right - xp) / dpi", "h": "(2 * halo + 1) / dpi", "color": "mix(#000000, $halo_c, s2 * 0.34)" },
      { "when": "s2 >= 0.04 and right > xp", "x": "xp / dpi", "y": "(bottom - 1) / dpi", "w": "(right - xp) / dpi", "h": "3 / dpi", "color": "mix(#000000, $body_c, s2 * 0.64)" },
      { "when": "s2 >= 0.04 and right > xp", "x": "xp / dpi", "y": "bottom / dpi", "w": "(right - xp) / dpi", "h": "1 / dpi", "color": "mix(#000000, $top_c, s2)" } ] },
  { "type": "particles", "id": "rail.light", "on": "open", "duration": 0.7, "dot": "light",
    "count": "2 * clamp(floor(max(1, round(panel.w * dpi) - 2 * max(2, round(2 * dpi))) / max(1, round(7 * dpi))), 18, 64)",
    "let": {
      "W": "round(panel.w * dpi)", "H": "round(panel.h * dpi)", "ms": "t * 1000",
      "inset": "max(2, round(2 * dpi))", "span": "max(1, W - 2 * inset)",
      "seam": "clamp(round(seam.y * dpi), 1, H - 2)",
      "reach": "max(1, round($radius * dpi) - inset)",
      "journey": "clamp($ms * 0.19, 115, 255)",
      "settled": "ms > 70 + 115 + journey * 1.22 + 130",
      "cnt": "clamp(floor(span / max(1, round(7 * dpi))), 18, 64)",
      "idx": "i % cnt", "lower": "i >= cnt ? 1 : 0",
      "pos": "(idx + 0.16 + 0.68 * lcg(5 * i + 1, 725738)) / cnt",
      "colj": "floor(pos * span)",
      "dep": "22 + 49 * lcg(5 * i + 2, 725738)",
      "life": "journey * (0.70 + 0.52 * lcg(5 * i + 3, 725738))",
      "age": "ms + 8 - 43 * pos - dep",
      "shift": "(lcg(5 * i + 4, 725738) - 0.5) * round(31 * dpi)",
      "bend": "(lcg(5 * i + 5, 725738) - 0.5) * round(24 * dpi)",
      "corner": "clamp(max(reach - colj, colj - (span - reach)), 0, reach)",
      "lift": "reach - floor(sqrt(reach * reach - corner * corner))",
      "goal": "lower ? H - inset - 1 - lift : inset + lift",
      "p0": "clamp(age / life, 0, 1)", "e0": "p0 * p0 * (3 - 2 * p0)",
      "p1": "clamp(age / life - 0.20, 0, 1)", "e1": "p1 * p1 * (3 - 2 * p1)",
      "p2": "clamp(age / life - 0.09, 0, 1)", "e2": "p2 * p2 * (3 - 2 * p2)",
      "bx": "inset + colj",
      "peak": "57 + clamp($ms * 0.16, 105, 240)",
      "flash": "exp(-((ms - peak) / (ms < peak ? 26 : 53)) ^ 2)"
    },
    "x": "(bx + (1 - e0) * shift + sin(p0 * 3.14159265) * bend) / dpi", "y": "lerp(seam, goal, e0) / dpi",
    "tail_x": "(bx + (1 - e1) * shift + sin(p1 * 3.14159265) * bend) / dpi", "tail_y": "lerp(seam, goal, e1) / dpi",
    "mid_x": "(bx + (1 - e2) * shift + sin(p2 * 3.14159265) * bend) / dpi", "mid_y": "lerp(seam, goal, e2) / dpi",
    "size": "round((idx % 7 == 0 ? 6 : 4) * dpi) / dpi",
    "alpha": "settled or age < 0 or age > life + 120 ? 0 : min(1, clamp((life + 120 - age) / 120, 0, 1) * (0.38 + 0.30 * clamp(age / 75, 0, 1)) * (1 + 0.75 * flash))",
    "leading": "idx % 7 == 0", "tone": 3 } ] }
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
        {"fade", fade, {{"ms", "75"}, {"seconds", "0.075"}}},
        {"resize", resize_sparks, {}},
        {"reveal", reveal, {{"ms", "900"}, {"stars", "40"}, {"radius", "8"}, {"orbit", "0"}, {"seconds", "1.69"},
            {"flight", "1.29"}, {"settle", "3.3"}, {"n0", "#EBBCFF"}, {"n1", "#D392FF"}, {"n2", "#F8D2FF"},
            {"n3", "#DDA4FF"}, {"bloom", "#AD40FF"}}},
        {"cut", cut, {{"ms", "900"}, {"radius", "8"}, {"settle", "1.6"}, {"halo_c", "#8129EB"}, {"body_c", "#B35BFF"},
            {"top_c", "#EEC2FF"}}},
        {"mist", mist, {{"x", "0"}, {"y", "0"}, {"w", "10000"}, {"h", "10000"}, {"op", "255"}, {"asset", "image"}}},
        {"sonar", sonar, {{"pad", "12"}}},
        {"sonar.layers", sonar_layers, {{"pad", "12"}}},
        {"stars", stars, {{"count", "40"}, {"orbit", "0"}, {"base", "#161330"}, {"warm", "#FFE09A"},
            {"middle", "#BF97FF"}, {"cool", "#9CDAFF"}}},
    };
    return list;
}

bool is_name(const std::string& text) {
    if (text.empty() || text.size() > 64) return false;
    for (const char c : text)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '.' && c != '-') return false;
    return true;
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
        } else if (given.is_string() && (is_hex_color(given.string()) || is_name(given.string()))) {
            value = given.string();   // 颜色，或素材名这类简单名字（只有字母数字和 _ . -，不会弄坏 JSON）
        } else if (!given.is_null()) {
            error = std::string("参数 ") + param.name + " 应该是数字、#RRGGBB 或名字";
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

std::vector<Json> layer_effects(const std::vector<LayerSpec>& layers, bool drift, const std::string& asset,
    const Json* extra) {
    std::vector<Json> blocks;
    const auto num = [](double v) { return Json::make_number(v); };
    const auto str = [](std::string v) { return Json::make_string(std::move(v)); };
    for (const auto& layer : layers) {
        if (layer.opacity <= 0) continue;
        const bool image = layer.kind == LayerSpec::Kind::image;
        if (image && drift) {
            blocks.push_back(Json::make_object({{"preset", str("mist")}, {"x", num(layer.x)}, {"y", num(layer.y)},
                {"w", num(layer.w)}, {"h", num(layer.h)}, {"op", num(layer.opacity)}, {"asset", str(asset)}}));
            continue;
        }
        char text[4][96];
        std::snprintf(text[0], sizeof(text[0]), "round(inner.x * dpi) + round(%d * IW / 10000)", layer.x);
        std::snprintf(text[1], sizeof(text[1]), "round(inner.y * dpi) + round(%d * IH / 10000)", layer.y);
        std::snprintf(text[2], sizeof(text[2]), "max(1, round(%d * IW / 10000))", layer.w);
        std::snprintf(text[3], sizeof(text[3]), "max(1, round(%d * IH / 10000))", layer.h);
        std::vector<std::pair<std::string, Json>> members{{"layer", str("base")}, {"static", Json::make_bool(true)},
            {"let", Json::make_object({{"IW", str("round(inner.w * dpi)")}, {"IH", str("round(inner.h * dpi)")},
                {"lx", str(text[0])}, {"ly", str(text[1])}, {"lw", str(text[2])}, {"lh", str(text[3])}})},
            {"x", str("lx / dpi")}, {"y", str("ly / dpi")}};
        if (image) {
            members.emplace_back("type", str("image"));
            members.emplace_back("asset", str(asset));
            members.emplace_back("w", str("lw / dpi"));
            members.emplace_back("h", str("lh / dpi"));
            members.emplace_back("alpha", num(std::min(layer.opacity, 255) / 255.0));
        } else {
            char color[16];
            std::snprintf(color, sizeof(color), "#%02X%02X%02X%02X", layer.r, layer.g, layer.b, std::min(layer.opacity, 255));
            // 画布的椭圆按「含右下边」的外接矩形画（Windows：CreateEllipticRgn(l, t, r + 1, b + 1)），旧代码不含。
            const bool ellipse = layer.kind == LayerSpec::Kind::ellipse;
            members.emplace_back("type", str("shape"));
            members.emplace_back("shape", str(ellipse ? "ellipse" : "rect"));
            members.emplace_back("w", str(ellipse ? "(lw - 1) / dpi" : "lw / dpi"));
            members.emplace_back("h", str(ellipse ? "(lh - 1) / dpi" : "lh / dpi"));
            members.emplace_back("color", str(color));
        }
        if (extra && extra->is_object()) {
            for (const auto& [key, value] : extra->members()) {
                auto it = std::find_if(members.begin(), members.end(), [&](const auto& m) { return m.first == key; });
                if (it == members.end()) {
                    members.emplace_back(key, value);
                } else if (key == "let" && value.is_object()) {
                    auto lets = it->second.members();
                    lets.insert(lets.end(), value.members().begin(), value.members().end());
                    it->second = Json::make_object(std::move(lets));
                } else {
                    it->second = value;
                }
            }
        }
        blocks.push_back(Json::make_object(std::move(members)));
    }
    return blocks;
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
