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

struct Param {
    const char* name;
    const char* fallback;
};
struct Preset {
    std::string_view name;
    const char* json;
    std::vector<Param> params;
};
const std::vector<Preset>& presets() {
    static const std::vector<Preset> list{
        {"press.ring", press_ring, {}},
        {"embers", embers, {}},
        {"patrol", patrol, {{"radius", "8"}}},
        {"arrow_glow", arrow_glow, {}},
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
        if (preset.name == name) return preset.json;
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
