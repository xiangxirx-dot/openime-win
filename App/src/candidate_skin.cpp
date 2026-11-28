#include "candidate_skin.h"
#include <shlobj.h>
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
        } else {
            const size_t start = pos;
            while (pos < body.size() && body[pos] >= '0' && body[pos] <= '9') ++pos;
            value = body.substr(start, pos - start);
            if (value.size() > 1 && value.front() == '0') return false;
        }
        if (value.empty() || !fields.emplace(key.substr(1, key.size() - 2), value).second) return false;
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
    std::string_view tokens[7];
    for (size_t i = 0; i < ARRAYSIZE(tokens); ++i) {
        const auto split = raw.find(',');
        if ((split == raw.npos) != (i + 1 == ARRAYSIZE(tokens))) return false;
        tokens[i] = raw.substr(0, split);
        if (split != raw.npos) raw.remove_prefix(split + 1);
    }
    if (tokens[0] == "rect") out.kind = SkinLayerKind::rectangle;
    else if (tokens[0] == "ellipse") out.kind = SkinLayerKind::ellipse;
    else if (tokens[0] == "image") out.kind = SkinLayerKind::image;
    else return false;
    return number(tokens[1], out.x, -10000, 20000)
        && number(tokens[2], out.y, -10000, 20000)
        && number(tokens[3], out.width, 1, 20000)
        && number(tokens[4], out.height, 1, 20000)
        && number(tokens[5], out.opacity, 0, 255)
        && color(std::string("\"") + std::string(tokens[6]) + "\"", out.fill);
}
CandidateSkin read_candidate_skin(const std::filesystem::path& file) {
    std::ifstream input(file, std::ios::binary);
    if (!input) return {};
    std::string body(184001, '\0');
    input.read(body.data(), static_cast<std::streamsize>(body.size()));
    if (input.bad() || input.gcount() >= static_cast<std::streamsize>(body.size())) return {};

    Fields fields;
    if (!parse(std::string_view(body.data(), static_cast<size_t>(input.gcount())), fields)) return {};
    CandidateSkin skin;
    int version = 0;
    const auto get = [&](const char* key, int& value, int min, int max) {
        const auto it = fields.find(key);
        if (it == fields.end() || !number(it->second, value, min, max)) return false;
        fields.erase(it);
        return true;
    };
    const auto name = fields.find("name");
    if (name == fields.end() || name->second.size() <= 2 || name->second.front() != '"') return {};
    fields.erase(name);
    if (!get("version", version, 1, 3) || !get("corner_radius", skin.radius, 0, 28)
        || !get("padding", skin.padding, 8, 24) || !get("candidate_gap", skin.gap, 3, 16)
        || !get("max_width", skin.max_width, 280, 960)
        || !palette(fields, "light_", skin.light) || !palette(fields, "dark_", skin.dark)
        ) return {};
    if (version >= 2) {
        if (!get("fade_ms", skin.fade_ms, 0, 350)) return {};
        const auto image = fields.find("image_png");
        if (image == fields.end() || image->second.size() < 2 || image->second.front() != '"') return {};
        auto data = image->second.substr(1, image->second.size() - 2);
        if (data.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") != data.npos)
            return {};
        skin.image.assign(data);
        fields.erase(image);
    }
    if (version == 3) {
        if (fields.contains("border_reveal_ms") && !get("border_reveal_ms", skin.border_reveal_ms, 0, 2500)) return {};
        if (fields.contains("sparkles") && !get("sparkles", skin.sparkles, 0, 64)) return {};
        if (fields.contains("orbit") && !get("orbit", skin.orbit, 0, 1)) return {};
        if (fields.contains("mist_motion") && !get("mist_motion", skin.mist_motion, 0, 1)) return {};
        if (skin.mist_motion && (!skin.orbit || skin.image.empty())) return {};
        int count = 0;
        if (!get("layer_count", count, 0, 32)) return {};
        for (int index = 0; index < count; ++index) {
            const auto key = "layer_" + std::to_string(index);
            const auto item = fields.find(key);
            SkinLayer layer{};
            if (item == fields.end() || !read_layer(item->second, layer)
                || (layer.kind == SkinLayerKind::image && skin.image.empty())) return {};
            skin.layers.push_back(layer);
            fields.erase(item);
        }
    }
    if (!fields.empty()) return {};
    return skin;
}

}

CandidateSkin load_candidate_skin() {
    PWSTR folder = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &folder))) return {};
    const std::filesystem::path directory(folder);
    CoTaskMemFree(folder);
    return read_candidate_skin(directory / L"OpenIME" / L"active.openime-skin");
}






