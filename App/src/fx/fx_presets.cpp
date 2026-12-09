// SPDX-License-Identifier: GPL-3.0-or-later
#include "fx_presets.h"

#include "fx_json.h"

#include <cctype>
#include <cstdio>

// 预设名与老模块的对应：
//   press.ring  —— press 模块里「首选外沿迸出的一圈光环」（浇铸 pour 仍是旧代码）
//   embers      —— embers 模块（余烬）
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
      "core": "mix(glow_c, glow_hot, clamp(0.28 + 0.72 * fade, 0, 1))"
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
