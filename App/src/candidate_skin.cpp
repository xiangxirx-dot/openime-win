// SPDX-License-Identifier: GPL-3.0-or-later
#include "candidate_skin.h"

#include <algorithm>
#include <shlobj.h>
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <unordered_map>

namespace {
using Fields = std::unordered_map<std::string_view, std::string_view>;

bool parse(std::string_view body, Fields& fields) {
    size_t pos = 0;
    auto skip = [&] { pos = body.find_first_not_of(" \t\r\n", pos); };
    auto consume = [&](char ch) {
        skip();
        if (pos == body.npos || body[pos] != ch) return false;
        ++pos;
        return true;
    };
    auto string = [&] {
        const size_t start = pos++;
        while (pos < body.size()) {
            const char ch = body[pos++];
            if (ch == '"') return body.substr(start, pos - start);
            if (static_cast<unsigned char>(ch) < 32) break;
            if (ch == '\\' && pos < body.size()) {
                const char escape = body[pos++];
                if (std::string_view("\\\"/bfnrt").find(escape) != body.npos) continue;
                if (escape != 'u' || body.size() - pos < 4 ||
                    body.substr(pos, 4).find_first_not_of("0123456789abcdefABCDEF") != body.npos) break;
                pos += 4;
            }
        }
        return std::string_view{};
    };
    if (!consume('{')) return false;
    do {
        skip();
        if (pos == body.npos || body[pos] != '"') return false;
        const auto key = string();
        if (key.size() < 3 || !consume(':')) return false;
        skip();
        if (pos == body.npos) return false;
        std::string_view value;
        if (body[pos] == '"') {
            value = string();
        } else if (body[pos] == '{' || body[pos] == '[') {
            // v4 皮肤的嵌套值（effects / state / assets ……）：这里只按括号配对整段跳过、留原文，
            // 真正的解析交给效果运行时的 JSON 解析器（App/src/fx/fx_json.cpp）。
            const size_t start = pos;
            int depth = 0;
            while (pos < body.size()) {
                const char ch = body[pos];
                if (ch == '"') {
                    if (string().empty()) return false;
                    continue;
                }
                ++pos;
                if (ch == '{' || ch == '[') {
                    if (++depth > 64) return false;
                } else if (ch == '}' || ch == ']') {
                    if (--depth == 0) break;
                }
            }
            if (depth != 0) return false;
            value = body.substr(start, pos - start);
        } else {
            const size_t start = pos;
            if (pos < body.size() && body[pos] == '-') ++pos;
            while (pos < body.size() && body[pos] >= '0' && body[pos] <= '9') ++pos;
            value = body.substr(start, pos - start);
            if (value.size() > 1 && value.front() == '0') return false;
        }
        if (value.empty()) return false;
        fields.emplace(key.substr(1, key.size() - 2), value);
    } while (consume(','));
    if (!consume('}')) return false;
    skip();
    return pos == body.npos;
}

bool number(std::string_view raw, int& out, int min, int max) {
    if (raw.empty()) return false;
    const auto result = std::from_chars(raw.data(), raw.data() + raw.size(), out);
    return result.ec == std::errc{} && result.ptr == raw.data() + raw.size() && out >= min && out <= max;
}

// Skin values are hand written, so out-of-range numbers are pulled back into
// range instead of throwing the whole file away.
bool number_clamped(std::string_view raw, int& out, int min, int max) {
    if (raw.empty()) return false;
    long long value = 0;
    const auto result = std::from_chars(raw.data(), raw.data() + raw.size(), value);
    if (result.ec != std::errc{} || result.ptr != raw.data() + raw.size()) return false;
    out = static_cast<int>(std::clamp<long long>(value, min, max));
    return true;
}

bool color(std::string_view raw, COLORREF& out) {
    if (raw.size() != 9 || !raw.starts_with("\"#") || raw.back() != '"') return false;
    unsigned rgb = 0;
    const auto result = std::from_chars(raw.data() + 2, raw.data() + 8, rgb, 16);
    if (result.ec != std::errc{} || result.ptr != raw.data() + 8) return false;
    out = RGB(rgb >> 16, (rgb >> 8) & 255, rgb & 255);
    return true;
}

bool palette(Fields& fields, std::string_view prefix, SkinPalette& out) {
    const auto get = [&](const char* name, COLORREF& value) {
        const auto key = std::string(prefix) + name;
        const auto it = fields.find(key);
        if (it == fields.end() || !color(it->second, value)) return false;
        fields.erase(it);
        return true;
    };
    return get("background", out.surface) && get("border", out.border) && get("text", out.primary)
        && get("muted_text", out.muted) && get("selected_text", out.accent)
        && get("selected_background", out.selected) && get("badge_background", out.badge)
        && get("badge_text", out.badge_text);
}

bool read_layer(std::string_view raw, SkinLayer& out) {
    if (raw.size() < 3 || raw.front() != '"' || raw.back() != '"') return false;
    raw = raw.substr(1, raw.size() - 2);
    // 七段是基本形状，第八段可选：点了要执行的动作。
    std::string_view tokens[8];
    size_t count = 0;
    while (count < ARRAYSIZE(tokens)) {
        const auto split = raw.find(',');
        tokens[count++] = raw.substr(0, split);
        if (split == raw.npos) break;
        raw.remove_prefix(split + 1);
    }
    if (count < 7 || count > 8) return false;
    if (tokens[0] == "rect") out.kind = SkinLayerKind::rectangle;
    else if (tokens[0] == "ellipse") out.kind = SkinLayerKind::ellipse;
    else if (tokens[0] == "image") out.kind = SkinLayerKind::image;
    else return false;
    return number(tokens[1], out.x, -10000, 20000)
        && number(tokens[2], out.y, -10000, 20000)
        && number(tokens[3], out.width, 1, 20000)
        && number(tokens[4], out.height, 1, 20000)
        && number(tokens[5], out.opacity, 0, 255)
        && color(std::string("\"") + std::string(tokens[6]) + "\"", out.fill)
        && (count == 7 || ((out.action = std::string(tokens[7])), true));
}
CandidateSkin read_candidate_skin(const std::filesystem::path& file, std::string* report) {
    // A skin is a hand written file, so nothing here is fatal except unreadable
    // JSON: bad values are clamped, unknown keys are ignored, missing keys keep
    // the built-in default. Whatever was ignored is reported for the log.
    std::vector<std::string> notes;
    CandidateSkin skin;
    auto flush = [&](const char* status) {
        if (!report) return;
        std::string text = status;
        for (const auto& note : notes) {
            text += " | ";
            text += note;
        }
        *report = std::move(text);
    };
    std::ifstream input(file, std::ios::binary);
    if (!input) {
        flush("missing");
        return skin;
    }
    std::string body(4u * 1024u * 1024u + 1u, '\0');
    input.read(body.data(), static_cast<std::streamsize>(body.size()));
    const std::streamsize got = input.gcount();
    if (input.bad() || got >= static_cast<std::streamsize>(body.size())) {
        notes.push_back("file larger than 4 MB, truncated");
        body.resize(static_cast<size_t>(got));
    }
    Fields fields;
    if (!parse(std::string_view(body.data(), static_cast<size_t>(got)), fields)) {
        notes.push_back("not valid JSON");
        flush("invalid");
        return skin;
    }

    const auto take = [&](const char* key, int& value, int min, int max) {
        const auto it = fields.find(key);
        if (it == fields.end()) return;
        int parsed = 0;
        if (number_clamped(it->second, parsed, min, max)) value = parsed;
        else notes.push_back(std::string(key) + " ignored");
        fields.erase(it);
    };
    const auto palette_of = [&](std::string_view prefix, SkinPalette& out) {
        const auto one = [&](const char* name, COLORREF& value) {
            const auto it = fields.find(std::string(prefix) + name);
            if (it == fields.end()) return;
            COLORREF parsed{};
            if (color(it->second, parsed)) value = parsed;
            else notes.push_back(std::string(prefix) + name + " ignored");
            fields.erase(it);
        };
        one("background", out.surface);
        one("border", out.border);
        one("text", out.primary);
        one("muted_text", out.muted);
        one("selected_text", out.accent);
        one("selected_background", out.selected);
        one("badge_background", out.badge);
        one("badge_text", out.badge_text);
        one("hover_background", out.hover);
        one("hover_text", out.hover_text);
        one("arrow", out.arrow);
        one("arrow_hover_background", out.arrow_hover);
    };

    int version = 3;
    take("version", version, 1, 4);
    // v4：效果积木。整份原文留给效果运行时；这些键在这里不再算"未知"。
    int format = 0;
    take("format", format, 1, 4);
    static constexpr const char* fx_keys[]{"effects", "state", "presets", "assets", "texts", "colors", "min_engine",
        "license"};
    for (const char* key : fx_keys) {
        const auto it = fields.find(key);
        if (it == fields.end()) continue;
        if (std::string_view(key) != "license" && std::string_view(key) != "min_engine") format = 4;
        fields.erase(it);
    }
    if (format >= 4) {
        skin.fx_source.assign(body.data(), static_cast<size_t>(got));
        version = std::max(version, 3);
    }
    take("corner_radius", skin.radius, 0, 48);
    take("padding", skin.padding, 4, 48);
    take("candidate_gap", skin.gap, 2, 32);
    take("max_width", skin.max_width, 200, 1920);
    take("fade_ms", skin.fade_ms, 0, 2000);
    take("border_reveal_ms", skin.border_reveal_ms, 0, 8000);
    take("opacity", skin.opacity, 0, 100);
    take("sparkles", skin.sparkles, 0, 256);
    take("orbit", skin.orbit, 0, 1);
    take("mist_motion", skin.mist_motion, 0, 1);
    take("sonar", skin.sonar, 0, 1);
    if (skin.sonar) {
        // Older builds still get the generic reveal from the same skin file.
        skin.orbit = skin.sparkles = skin.border_reveal_ms = skin.mist_motion = skin.fade_ms = 0;
    }
    take("ink", skin.ink, 0, 1);
    if (skin.ink) {
        // 墨韵自己画全部动画；通用的描边、星光、声呐都关掉，免得两套叠在一起。
        skin.orbit = skin.sparkles = skin.border_reveal_ms = skin.mist_motion = skin.fade_ms = skin.sonar = 0;
    }
    take("stage", skin.stage, 0, 1);
    take("persistent", skin.persistent, 0, 1);
    take("panel_x", skin.panel_x, -8000, 20000);
    take("panel_y", skin.panel_y, -8000, 20000);
    palette_of("light_", skin.light);
    palette_of("dark_", skin.dark);
    take("solid", skin.solid, 0, 1);
    take("seam_flow", skin.seam_flow, 0, 1);
    take("press", skin.press, 0, 1);
    take("embers", skin.embers, 0, 1);
    take("seal", skin.seal, 0, 1);
    take("patrol", skin.patrol, 0, 1);

    // modules: stars, orbit, mist
    if (const auto it = fields.find("modules"); it != fields.end()) {
        std::string list(it->second);
        for (char& ch : list) {
            // 值是带引号的 JSON 字符串：引号也当分隔符，否则首尾两个模块名会粘上引号而失效。
            if (ch == ',' || ch == ';' || ch == '|' || ch == '\t' || ch == '"') ch = ' ';
        }
        std::string token;
        const auto flush = [&]() {
            if (token.empty()) return;
            skin.modules.push_back(token);
            token.clear();
        };
        for (const char ch : list) {
            if (ch == ' ') flush();
            else token.push_back(ch);
        }
        flush();
        fields.erase(it);
    }
    if (skin.modules.empty()) {
        // 没写 modules：按老开关推导，保持既有皮肤的观感完全不变。
        const auto legacy = [&](const char* name, int flag) {
            if (flag) skin.modules.emplace_back(name);
        };
        legacy("stars", skin.sparkles > 0);
        legacy("border", skin.border_reveal_ms > 0);
        legacy("orbit", skin.orbit);
        legacy("mist", skin.mist_motion);
        legacy("sonar", skin.sonar);
        legacy("ink", skin.ink);
        legacy("solid", skin.solid);
        legacy("seam", skin.seam_flow);
        legacy("press", skin.press);
        legacy("embers", skin.embers);
        legacy("seal", skin.seal);
        legacy("patrol", skin.patrol);
    } else if (skin.sparkles == 0
        && std::find(skin.modules.begin(), skin.modules.end(), "stars") != skin.modules.end()) {
        // 开了星星却没写数量：给个默认值，不然"开了但看不见"。
        skin.sparkles = 60;
    }

    const auto glow_of = [&](const char* key, COLORREF& value) {
        const auto it = fields.find(key);
        if (it == fields.end()) return;
        COLORREF parsed{};
        if (color(it->second, parsed)) {
            value = parsed;
            skin.glow.custom = true;
        } else {
            notes.push_back(std::string(key) + " ignored");
        }
        fields.erase(it);
    };
    glow_of("glow_deep", skin.glow.deep);
    glow_of("glow_a", skin.glow.a);
    glow_of("glow_b", skin.glow.b);
    glow_of("glow_c", skin.glow.c);
    glow_of("glow_hot", skin.glow.hot);

    const auto name = fields.find("name");
    if (name != fields.end()) fields.erase(name);

    take("arrow_size", skin.arrow_size, 14, 48);
    for (auto [key, target] : {std::pair<const char*, std::string*>{"image_png", &skin.image}, {"arrow_png", &skin.arrow_image}}) {
        const auto image = fields.find(key);
        if (image == fields.end()) continue;
        const std::string_view raw = image->second;
        if (raw.size() > 2 && raw.front() == '"' && raw.back() == '"') {
            const std::string_view data = raw.substr(1, raw.size() - 2);
            if (data.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=\r\n") == data.npos)
                target->assign(data);
            else
                notes.push_back(std::string(key) + " ignored (not base64)");
        } else {
            notes.push_back(std::string(key) + " ignored (not a string)");
        }
        fields.erase(image);
    }

    int count = 0;
    take("layer_count", count, 0, 64);
    for (int index = 0; index < count; ++index) {
        const auto key = "layer_" + std::to_string(index);
        const auto item = fields.find(key);
        SkinLayer layer{};
        if (item == fields.end()) {
            notes.push_back(key + " missing");
            continue;
        }
        if (read_layer(item->second, layer) && (layer.kind != SkinLayerKind::image || !skin.image.empty()))
            skin.layers.push_back(layer);
        else
            notes.push_back(key + " ignored");
        fields.erase(item);
    }
    if (skin.mist_motion && (!skin.orbit || skin.image.empty())) {
        notes.push_back("mist_motion needs orbit=1 and image_png, switched off");
        skin.mist_motion = 0;
    }

    // Unknown keys are how people annotate their own skins; keep them harmless.
    int unknown = 0;
    for (const auto& field : fields) {
        if (unknown++ == 3) {
            notes.push_back("...");
            break;
        }
        notes.push_back("unknown key: " + std::string(field.first));
    }
    flush(version >= 3 ? "ok" : "ok (older version)");
    return skin;
}

}

namespace {
std::filesystem::path skin_path() {
    // 预览/截图用：OPENIME_SKIN_FILE 指向任意皮肤文件，不用覆盖正在用的 active 皮肤。
    wchar_t forced[MAX_PATH]{};
    if (const DWORD length = GetEnvironmentVariableW(L"OPENIME_SKIN_FILE", forced, MAX_PATH); length && length < MAX_PATH)
        return std::filesystem::path(forced);
    PWSTR folder = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &folder))) return {};
    const std::filesystem::path directory(folder);
    CoTaskMemFree(folder);
    return directory / L"OpenIME" / L"active.openime-skin";
}

void write_note(const std::string& text) {
    const std::filesystem::path file = skin_path().parent_path() / L"skin.log";
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (out) out << text << "\n";
}
}

std::wstring candidate_skin_file() {
    return skin_path().wstring();
}

CandidateSkin load_candidate_skin(std::string* report) {
    std::string text;
    const CandidateSkin skin = read_candidate_skin(skin_path(), &text);
    write_note(text);
    if (report) *report = std::move(text);
    return skin;
}

bool CandidateSkin::on(const char* name) const {
    return std::find(modules.begin(), modules.end(), name) != modules.end();
}

namespace {
int channel_gap(COLORREF a, COLORREF b) {
    const int dr = std::abs(static_cast<int>(GetRValue(a)) - static_cast<int>(GetRValue(b)));
    const int dg = std::abs(static_cast<int>(GetGValue(a)) - static_cast<int>(GetGValue(b)));
    const int db = std::abs(static_cast<int>(GetBValue(a)) - static_cast<int>(GetBValue(b)));
    return std::max(dr, std::max(dg, db));
}

int palette_gap(const SkinPalette& a, const SkinPalette& b) {
    return std::max({channel_gap(a.surface, b.surface), channel_gap(a.border, b.border),
        channel_gap(a.primary, b.primary), channel_gap(a.muted, b.muted),
        channel_gap(a.accent, b.accent), channel_gap(a.selected, b.selected),
        channel_gap(a.badge, b.badge), channel_gap(a.badge_text, b.badge_text)});
}
}

bool CandidateSkin::dual() const {
    // 16/255 是个宽松阈值：作者写了 dark_* 但只差一两个色号，视觉上没有区别，
    // 按单形态处理，明暗开关和角标都不掺和。
    // 设置面板读不了这里解析好的调色板，用的是 skin_file.h 里同一套判定和同一个阈值，
    // 两边必须改一起改。
    return palette_gap(light, dark) >= 16;
}
