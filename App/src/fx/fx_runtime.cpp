// SPDX-License-Identifier: GPL-3.0-or-later
#include "fx_runtime.h"

#include "fx_presets.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <iterator>
#include <limits>

namespace openime::fx {

namespace {
constexpr double infinity = std::numeric_limits<double>::infinity();

constexpr std::pair<EventKind, const char*> event_names[]{
    {EventKind::open, "open"}, {EventKind::close, "close"}, {EventKind::key, "key"},
    {EventKind::backspace, "backspace"}, {EventKind::focus, "focus"}, {EventKind::page, "page"},
    {EventKind::commit, "commit"}, {EventKind::hover, "hover"}, {EventKind::unhover, "unhover"},
    {EventKind::arrow_press, "arrow_press"}, {EventKind::idle, "idle"}, {EventKind::state, "state"},
    {EventKind::resize, "resize"},
};

constexpr const char* known_types[]{
    "shape", "particles", "trace", "wash", "window", "image", "text_fx", "filter", "field", "mask", "group", "set", "scene", "clip", "native",
};

constexpr const char* palette_names[]{
    "background", "border", "text", "muted_text", "selected_text", "selected_background", "badge_background",
    "badge_text", "hover_background", "hover_text", "arrow", "arrow_hover_background",
};

// 主题辉光的默认值与 candidate_skin.h 的 SkinGlow 一致。
constexpr std::pair<const char*, const char*> glow_defaults[]{
    {"glow_deep", "#08041C"}, {"glow_a", "#9468FF"}, {"glow_b", "#59C1FF"}, {"glow_c", "#F573F5"},
    {"glow_hot", "#FFF5C7"},
};

std::uint32_t hash32(std::uint32_t h) {
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}

// 秒数字段：数字，或字符串 "inf"。
bool seconds(const Json& json, double& out, double max = 3600) {
    if (json.is_number()) {
        out = std::clamp(json.number(), 0.0, max);
        return true;
    }
    if (json.is_string() && (json.string() == "inf" || json.string() == "infinite")) {
        out = infinity;
        return true;
    }
    return false;
}

std::string describe(const Effect& effect) {
    std::string name = "effects[" + std::to_string(effect.index) + "]";
    if (!effect.id.empty()) name += "（" + effect.id + "）";
    if (!effect.type.empty()) name += " " + effect.type;
    return name;
}
}  // namespace

const char* event_name(EventKind kind) {
    for (const auto& [k, name] : event_names)
        if (k == kind) return name;
    return "?";
}

std::optional<EventKind> event_of(std::string_view name) {
    for (const auto& [k, n] : event_names)
        if (name == n) return k;
    return std::nullopt;
}

// ── 加载 ──────────────────────────────────────────────────────────────────

void Runtime::declare_scope(const Json& skin) {
    scope_ = Scope{};
    slot_.t = scope_.variable("t");
    slot_.p = scope_.variable("p");
    slot_.now = scope_.variable("now");
    slot_.motion = scope_.variable("motion");   // 1 = 正常，0 = 系统要求减少动态效果
    slot_.quality = scope_.variable("quality");   // 画质档位 0–3
    slot_.group_i = scope_.variable("group.i");   // group 展开的份号 / 份数（§10.7）
    slot_.group_n = scope_.variable("group.n");
    slot_.i = scope_.variable("i");
    slot_.n = scope_.variable("n");
    slot_.u = scope_.variable("u");
    slot_.x = scope_.variable("x");
    slot_.y = scope_.variable("y");
    slot_.dpi = scope_.variable("dpi");

    anchors_.clear();
    const std::pair<const char*, Rect Layout::*> rects[]{
        {"panel", &Layout::panel}, {"inner", &Layout::inner}, {"code", &Layout::code}, {"seam", &Layout::seam},
        {"row", &Layout::row}, {"focused", &Layout::focused}, {"hovered", &Layout::hovered},
        {"last", &Layout::last}, {"arrow.prev", &Layout::arrow_prev}, {"arrow.next", &Layout::arrow_next},
        {"world", &Layout::world}, {"smooth", &Layout::smooth}, {"first", &Layout::first},
    };
    for (const auto& [name, member] : rects) {
        const std::string base(name);
        const auto v = [&](const char* field) { return scope_.variable(base + "." + field); };
        Anchor a{};
        a.x = v("x"); a.y = v("y"); a.w = v("w"); a.h = v("h");
        a.left = v("left"); a.top = v("top"); a.right = v("right"); a.bottom = v("bottom");
        a.cx = v("cx"); a.cy = v("cy");
        a.px = v("prev.x"); a.py = v("prev.y"); a.pw = v("prev.w"); a.ph = v("prev.h");
        anchors_.push_back({member, a});
    }
    glow_panel_ = scope_.variable("glow_panel");
    caret_x_ = scope_.variable("caret.x");
    caret_y_ = scope_.variable("caret.y");
    has_focused_ = scope_.variable("has_focused");
    has_hovered_ = scope_.variable("has_hovered");
    has_arrows_ = scope_.variable("has_arrows");
    arrow_hover_ = scope_.variable("arrow.hover");
    count_ = scope_.variable("count");
    page_ = scope_.variable("page");
    focus_ = scope_.variable("focus");
    letters_ = scope_.variable("letters");
    closing_ = scope_.variable("closing");

    const char* event_fields[]{"event.count", "event.speed", "event.direction", "event.index", "event.from",
        "event.to", "event.dw", "event.dh", "event.word.len", "event.removed.len", "event.committed",
        "event.x", "event.y", "event.w", "event.h"};
    for (size_t k = 0; k < std::size(event_fields); ++k) event_slots_[k] = scope_.variable(event_fields[k]);

    for (const char* name : palette_names) scope_.variable(name, Type::color);
    for (const auto& [name, fallback] : glow_defaults) {
        Value color;
        const auto& given = skin[name];
        if (!given.is_string() || !parse_color(given.string(), color)) parse_color(fallback, color);
        scope_.constant(name, color, Type::color);
    }
    for (const auto& [name, value] : skin["colors"].members()) {
        Value color;
        if (value.is_string() && parse_color(value.string(), color) && !scope_.find(name))
            scope_.constant(name, color, Type::color);
    }
    for (const auto& [name, value] : skin["texts"].members())
        if (value.is_array()) scope_.text_tables.push_back(name);
}

LoadReport Runtime::load(const Json& skin, StateStore* store, std::string store_prefix,
    const std::vector<std::string>& presets) {
    LoadReport report;
    *this = Runtime{};
    store_ = store;
    prefix_ = std::move(store_prefix);
    declare_scope(skin);
    const auto log = [&](std::string line) { report.lines.push_back(std::move(line)); };

    // 预设：宿主给的名字 + 皮肤 "presets" 里的名字或 {"name": ..., 参数...}，同名只装一次。
    // 预设可以是积木数组，也可以是 {"state": {...}, "effects": [...]}。
    std::vector<std::pair<std::string, const Json*>> wanted;
    static const Json no_args;
    for (const auto& name : presets) wanted.emplace_back(name, &no_args);
    for (const auto& entry : skin["presets"].items()) {
        if (entry.is_string()) wanted.emplace_back(entry.string(), &no_args);
        else if (entry.is_object() && entry["name"].is_string()) wanted.emplace_back(entry["name"].string(), &entry);
        else log("presets 里有一项既不是名字也不是 {\"name\": ...}，跳过");
    }
    std::vector<Json> expanded;
    expanded.reserve(wanted.size());
    std::vector<std::string> installed;
    for (const auto& [name, args] : wanted) {
        if (std::find(installed.begin(), installed.end(), name) != installed.end()) continue;
        installed.push_back(name);
        std::string error;
        const std::string text = expand_preset(name, *args, error);
        if (text.empty()) {
            log("预设 " + name + "：" + error + "，跳过");
            continue;
        }
        auto parsed = parse_json(text);
        if (!parsed.ok || !(parsed.value.is_array() || parsed.value.is_object())) {
            log("预设 " + name + " 本身有错（" + parsed.error + "），跳过");
            continue;
        }
        expanded.push_back(std::move(parsed.value));
    }

    // 状态变量：皮肤自己的，再接上预设带的
    std::vector<std::pair<std::string, const Json*>> state_defs;
    for (const auto& [name, def] : skin["state"].members()) state_defs.emplace_back(name, &def);
    for (const auto& group : expanded)
        for (const auto& [name, def] : group["state"].members()) state_defs.emplace_back(name, &def);
    for (const auto& [name, def_ptr] : state_defs) {
        const Json& def = *def_ptr;
        if (std::any_of(states_.begin(), states_.end(), [&](const StateVar& s) { return s.name == name; })) {
            log("状态变量 " + name + " 重名，忽略后一个");
            continue;
        }
        if (states_.size() >= max_state_vars) {
            log("状态变量超过 16 个，忽略 " + name);
            continue;
        }
        if (!def.is_object()) {
            log("状态变量 " + name + " 不是对象，忽略");
            continue;
        }
        StateVar var;
        var.name = name;
        var.min = def["min"].number(0);
        var.max = def["max"].number(1);
        if (!(var.max >= var.min)) std::swap(var.min, var.max);
        var.initial = std::clamp(def["initial"].number(var.min), var.min, var.max);
        var.decay_per_s = std::max(0.0, def["decay_per_s"].number(0));
        var.wrap = def["wrap"].boolean(false);
        var.persist = def["persist"].boolean(false);
        if (var.persist && std::count_if(states_.begin(), states_.end(), [](const StateVar& s) { return s.persist; })
                >= static_cast<long>(max_persisted)) {
            log("持久化的状态变量最多 4 个，" + name + " 改为不持久化");
            var.persist = false;
        }
        var.value = var.initial;
        if (var.persist && store_) {
            double saved;
            if (store_->load(prefix_ + name, saved) && std::isfinite(saved))
                var.value = std::clamp(saved, var.min, var.max);
        }
        var.slot = scope_.variable("state." + name);
        states_.push_back(var);
    }
    close_scope_ = scope_;
    close_scope_.allow_sample = true;

    // 积木：皮肤自己的 effects，后面接上预设展开出来的积木。
    // effects 里也可以就地写 {"preset": "名字", 参数...}：展开出来的积木就放在这个位置（夹在图层中间的 mist）。
    std::vector<const Json*> list;
    std::deque<Json> inline_presets;
    for (const auto& item : skin["effects"].items()) {
        if (!(item.is_object() && item["preset"].is_string())) {
            list.push_back(&item);
            continue;
        }
        const std::string& name = item["preset"].string();
        std::string error;
        const std::string text = expand_preset(name, item, error);
        auto parsed = text.empty() ? JsonResult{} : parse_json(text);
        if (text.empty() || !parsed.ok || !(parsed.value.is_array() || parsed.value.is_object())) {
            log("effects 里的预设 " + name + "：" + (text.empty() ? error : "本身有错（" + parsed.error + "）") + "，跳过");
            continue;
        }
        if (parsed.value.is_object() && parsed.value.has("state")) log("effects 里的预设 " + name + " 带的状态变量不装");
        inline_presets.push_back(std::move(parsed.value));
        const Json& body = inline_presets.back();
        for (const auto& child : (body.is_array() ? body : body["effects"]).items()) list.push_back(&child);
    }
    for (const auto& group : expanded)
        for (const auto& item : (group.is_array() ? group : group["effects"]).items()) list.push_back(&item);

    // group（§10.7）：加载时展开成普通积木。组上的 on / duration / retrigger / layer / priority / until_idle /
    // static 传给没写这些的子积木；when 与子积木的 when 取「且」，opacity 相乘；delay 是 i（份号）的表达式，
    // 每份算一次加到子积木自己的 delay 上。组里的表达式用 group.i / group.n 拿份号，形状积木里 i 也是份号。
    // 组不能嵌套（子积木里的 group 跳过）。
    std::deque<Json> unpacked;
    std::vector<std::pair<long, std::pair<double, double>>> copy_of;   // 与 list 对应：组号、份号、份数
    {
        std::vector<const Json*> flat;
        long groups = 0;
        for (const Json* item : list) {
            if (!(item->is_object() && (*item)["type"].string() == "group")) {
                flat.push_back(item);
                copy_of.push_back({-1, {0, 1}});
                continue;
            }
            const Json& group = *item;
            const long copies = std::clamp(static_cast<long>(group["repeat"].number(1)), 1L, 64L);
            const long id = groups++;
            std::optional<Program> delay;
            if (group["delay"].is_string()) {
                Scope local;
                local.constant("i", Value::number(0));
                local.constant("n", Value::number(double(copies)));
                auto compiled = compile(group["delay"].string(), local);
                if (compiled.ok && compiled.program.type() == Type::number) delay = std::move(compiled.program);
                else log("group " + group["id"].string() + " 的 delay 不是 i 的数字表达式，按 0 处理");
            }
            const auto text_of = [](const Json& value) {
                if (value.is_string()) return value.string();
                char buffer[32];
                std::snprintf(buffer, sizeof(buffer), "%.17g", value.number());
                return std::string(buffer);
            };
            for (long copy = 0; copy < copies; ++copy) {
                double offset = group["delay"].number(0);
                if (delay) {
                    // 份号是常量：把 i 换成这一份的号再求一次
                    Scope local;
                    local.constant("i", Value::number(double(copy)));
                    local.constant("n", Value::number(double(copies)));
                    auto compiled = compile(group["delay"].string(), local);
                    if (compiled.ok) offset = compiled.program.number(Frame{});
                }
                for (const auto& child : group["effects"].items()) {
                    if (!child.is_object() || child["type"].string() == "group") {
                        log("group 里不能再放 group 或非对象，跳过一项");
                        continue;
                    }
                    std::vector<std::pair<std::string, Json>> members = child.members();
                    const auto set = [&](const std::string& key, Json value) {
                        for (auto& [name, existing] : members)
                            if (name == key) { existing = std::move(value); return; }
                        members.emplace_back(key, std::move(value));
                    };
                    for (const char* key : {"on", "duration", "retrigger", "layer", "priority", "until_idle", "static", "settle", "clip", "hold", "min_quality"})
                        if (group.has(key) && !child.has(key)) set(key, group[key]);
                    for (const char* key : {"when", "opacity"}) {
                        if (!group.has(key)) continue;
                        if (!child.has(key)) { set(key, group[key]); continue; }
                        const char* join = std::string_view(key) == "when" ? ") and (" : ") * (";
                        set(key, Json::make_string("(" + text_of(group[key]) + join + text_of(child[key]) + ")"));
                    }
                    const double own = child["delay"].number(0);
                    if (offset != 0 || own != 0) set("delay", Json::make_number(std::max(0.0, offset + own)));
                    if (!group["id"].string().empty())
                        set("id", Json::make_string(group["id"].string() + "/" + child["id"].string()));
                    unpacked.push_back(Json::make_object(std::move(members)));
                    flat.push_back(&unpacked.back());
                    copy_of.push_back({id, {double(copy), double(copies)}});
                }
            }
        }
        list = std::move(flat);
    }

    for (size_t k = 0; k < list.size(); ++k) {
        const Json& item = *list[k];
        Effect effect;
        effect.index = k;
        effect.group = copy_of[k].first;
        effect.copy = copy_of[k].second.first;
        effect.copies = copy_of[k].second.second;
        const auto skip = [&](const std::string& why) {
            log(describe(effect) + "：" + why + "，跳过");
            ++report.skipped;
        };
        if (!item.is_object()) {
            skip("不是对象");
            continue;
        }
        effect.type = item["type"].string();
        effect.id = item["id"].string();
        if (effects_.size() >= max_effects) {
            skip("积木超过 128 个");
            continue;
        }
        if (std::find_if(std::begin(known_types), std::end(known_types),
                [&](const char* t) { return effect.type == t; }) == std::end(known_types)) {
            skip(effect.type.empty() ? "没有 type" : "这一版输入法不认识这种积木");
            continue;
        }

        // on
        const Json& on = item["on"];
        bool ok = true;
        if (on.is_null()) {
            effect.persistent = true;
            effect.on = EventKind::open;
        } else if (on.is_string()) {
            const auto kind = event_of(on.string());
            if (!kind) {
                skip("不认识的事件 " + on.string());
                continue;
            }
            effect.on = *kind;
        } else if (on.is_array() && !on.items().empty() && on.items().size() <= 8) {
            // 多个事件：只允许普通输入事件（idle / state 有自己的参数，不能混写）。
            for (const auto& name : on.items()) {
                const auto kind = name.is_string() ? event_of(name.string()) : std::nullopt;
                if (!kind || *kind == EventKind::idle || *kind == EventKind::state) {
                    ok = false;
                    break;
                }
                if (&name == &on.items().front()) effect.on = *kind;
                else effect.also.push_back(*kind);
            }
        } else if (on.is_object() && on.has("idle")) {
            effect.on = EventKind::idle;
            ok = seconds(on["idle"], effect.idle_after, 86400);
        } else if (on.is_object() && on.has("state")) {
            effect.on = EventKind::state;
            effect.state_name = on["state"].string();
            effect.crosses = on["crosses"].number(0);
        } else {
            ok = false;
        }
        if (!ok) {
            skip("on 写得不对");
            continue;
        }
        if (effect.on == EventKind::idle && item.has("idle_after") && !seconds(item["idle_after"], effect.idle_after, 86400)) {
            skip("idle_after 应该是秒数");
            continue;
        }
        if (effect.on == EventKind::idle && effect.idle_after <= 0) {
            skip("on: idle 需要 idle_after（秒）");
            continue;
        }
        if (effect.on == EventKind::state
            && std::none_of(states_.begin(), states_.end(), [&](const StateVar& s) { return s.name == effect.state_name; })) {
            skip("没有状态变量 " + effect.state_name);
            continue;
        }

        effect.duration = effect.persistent ? infinity : 1.0;
        if (item.has("duration") && !seconds(item["duration"], effect.duration)) {
            skip("duration 应该是秒数或 \"inf\"");
            continue;
        }
        // settle：常驻效果开始后这么多秒定格（动画播完停在最后一刻，不再出帧）。
        seconds(item["settle"], effect.settle, 3600);
        // clip 没写 duration：按帧表算。once 播完结束；hold 播完定格（常驻，但不再出帧）。
        if (effect.type == "clip" && !item.has("duration")) {
            const Json& asset = skin["assets"][item["asset"].string()];
            const double frames = std::clamp(asset["frames"]["count"].number(
                asset["frames"]["cols"].number(1) * asset["frames"]["rows"].number(1)), 1.0, 120.0);
            const double fps = std::clamp(item["fps"].number(asset["fps"].number(12)), 1.0, 120.0);
            const double speed = item["speed"].is_number() ? std::clamp(item["speed"].number(), 0.05, 20.0) : 1.0;
            const double length = frames / fps / speed;
            const std::string& loop = item["loop"].string();
            if (loop == "hold") {
                effect.duration = infinity;
                effect.settle = length;
            } else if (loop == "loop" || loop == "pingpong") {
                effect.duration = infinity;
            } else {
                effect.duration = length;
            }
        }
        seconds(item["delay"], effect.delay, 60);
        seconds(item["until_idle"], effect.until_idle, 3600);
        effect.still = item["static"].boolean(false);
        effect.hold = item["hold"].boolean(false);
        // 像素档（0）默认不画粒子和 post 滤镜：老皮肤不改一个字就能变轻。皮肤可以自己写 min_quality 改掉。
        const int default_quality = effect.type == "particles" || effect.type == "filter" ? 1 : 0;
        effect.min_quality = static_cast<int>(std::clamp(item["min_quality"].number(default_quality), 0.0, 3.0));
        if (std::isinf(effect.duration) && !effect.still && effect.settle <= 0 && effect.until_idle <= 0
            && effect.type != "set") {
            log(describe(effect) + "：常驻效果没写 until_idle 或 static，按 until_idle = 5 秒处理");
            effect.until_idle = 5;
        }
        const auto& retrigger = item["retrigger"].string();
        if (retrigger == "stack") effect.retrigger = Retrigger::stack;
        else if (retrigger == "ignore") effect.retrigger = Retrigger::ignore;
        const std::pair<const char*, Layer> layers[]{{"behind", Layer::behind}, {"base", Layer::base},
            {"content", Layer::content}, {"glow", Layer::glow}, {"front", Layer::front}, {"post", Layer::post}};
        for (const auto& [name, layer] : layers)
            if (item["layer"].string() == name) effect.layer = layer;
        const std::pair<const char*, Blend> blends[]{{"normal", Blend::normal}, {"add", Blend::add},
            {"screen", Blend::screen}, {"multiply", Blend::multiply}};
        for (const auto& [name, blend] : blends)
            if (item["blend"].string() == name) effect.blend = blend;
        effect.priority = static_cast<int>(std::clamp(item["priority"].number(0), -100.0, 100.0));

        // 表达式字段：数字直接当常量，字符串编译。
        const Scope& scope = effect.on == EventKind::close ? close_scope_ : scope_;
        const auto expr = [&](const char* key, std::optional<Program>& out, Type want) {
            const Json& field = item[key];
            if (field.is_null()) return true;
            std::string source;
            if (field.is_number()) {
                if (want != Type::number) {
                    skip(std::string(key) + " 的类型不对");
                    return false;
                }
                out = Program::constant_of(Value::number(field.number()));
                return true;
            }
            if (field.is_string()) {
                source = field.string();
            } else {
                skip(std::string(key) + " 应该是数字或表达式");
                return false;
            }
            auto result = compile(source, scope);
            if (!result.ok) {
                skip(std::string(key) + " 编译失败：" + result.error + "（第 " + std::to_string(result.position + 1)
                    + " 个字节）");
                return false;
            }
            if (result.program.type() != want) {
                skip(std::string(key) + " 的类型不对");
                return false;
            }
            out = std::move(result.program);
            return true;
        };
        if (!expr("opacity", effect.opacity, Type::number) || !expr("when", effect.when, Type::number)) continue;

        if (effect.type == "set") {
            effect.var = item["var"].string();
            if (std::none_of(states_.begin(), states_.end(), [&](const StateVar& s) { return s.name == effect.var; })) {
                skip("没有状态变量 " + effect.var);
                continue;
            }
            if (!expr("add", effect.add, Type::number) || !expr("value", effect.value, Type::number)
                || !expr("mul", effect.mul, Type::number))
                continue;
            if (!effect.add && !effect.value && !effect.mul) {
                skip("set 需要 add / value / mul 之一");
                continue;
            }
            if (effect.persistent) {
                skip("set 必须写 on");
                continue;
            }
        }
        effect.raw = item;
        effects_.push_back(std::move(effect));
        ++report.effects;
    }
    triggers_.assign(effects_.size(), 0);
    idle_fired_.assign(effects_.size(), false);
    slots_.assign(scope_.slot_count(), Value{});
    write_state();
    return report;
}

// ── 宿主输入 ──────────────────────────────────────────────────────────────

void Runtime::set_layout(const Layout& layout) {
    prev_ = has_layout_ ? layout_ : layout;
    layout_ = layout;
    has_layout_ = true;
    write_layout();
}

void Runtime::write_layout() {
    if (slots_.empty()) return;
    const auto put = [&](std::uint16_t slot, double value) { slots_[slot] = Value::number(value); };
    for (const auto& [member, a] : anchors_) {
        const Rect& r = layout_.*member;
        const Rect& q = prev_.*member;
        put(a.x, r.x); put(a.y, r.y); put(a.w, r.w); put(a.h, r.h);
        put(a.left, r.x); put(a.top, r.y); put(a.right, r.x + r.w); put(a.bottom, r.y + r.h);
        put(a.cx, r.x + r.w / 2); put(a.cy, r.y + r.h / 2);
        put(a.px, q.x); put(a.py, q.y); put(a.pw, q.w); put(a.ph, q.h);
    }
    put(glow_panel_, layout_.glow_panel ? 1 : 0);
    put(caret_x_, layout_.caret_x);
    put(caret_y_, layout_.caret_y);
    put(has_focused_, layout_.has_focused ? 1 : 0);
    put(has_hovered_, layout_.has_hovered ? 1 : 0);
    put(has_arrows_, layout_.has_arrows ? 1 : 0);
    put(arrow_hover_, layout_.arrow_hover);
    put(count_, layout_.count);
    put(page_, layout_.page);
    put(focus_, layout_.focus);
    put(letters_, layout_.letters);
    put(closing_, layout_.closing ? 1 : 0);
    put(slot_.dpi, layout_.dpi);
}

void Runtime::set_color(std::string_view name, Value color) {
    const auto* entry = scope_.find(name);
    if (entry && !entry->constant && entry->type == Type::color && entry->slot < slots_.size())
        slots_[entry->slot] = color;
}

void Runtime::write_state() {
    for (const auto& var : states_)
        if (var.slot < slots_.size()) slots_[var.slot] = Value::number(var.value);
}

double Runtime::state(std::string_view name) const {
    for (const auto& var : states_)
        if (var.name == name) return var.value;
    return 0;
}

void Runtime::dispatch(const Event& event, double now) {
    if (epoch_ < 0) epoch_ = now;
    advance(now);
    const double values[]{event.count, event.speed, event.direction, event.index, event.from, event.to, event.dw,
        event.dh, event.word_len, event.removed_len, event.committed ? 1.0 : 0.0, event.x, event.y, event.w, event.h};
    for (size_t k = 0; k < std::size(values); ++k) slots_[event_slots_[k]] = Value::number(values[k]);

    switch (event.kind) {
    case EventKind::open:
        open_ = true;
        instances_.clear();
        // 每次弹出换一个种子（和现在的 fresh_seed 一样）：同一个效果每次看起来不完全一样。
        // 定格调试（OPENIME_FX_AT）时种子固定：同一帧拍两次逐像素相同，改渲染器前后可以对照。
        seed_ = freeze_ >= 0 ? 0x9e3779b9u
                             : hash32(seed_ ^ static_cast<std::uint32_t>(std::fmod(now * 1000.0, 4294967296.0)) ^ 0x9e3779b9u);
        break;
    case EventKind::close:
        open_ = false;
        instances_.erase(std::remove_if(instances_.begin(), instances_.end(),
                             [](const Instance& i) { return i.effect->persistent; }),
            instances_.end());
        break;
    case EventKind::idle:
    case EventKind::state:
        return;   // 这两种由运行时自己产生，宿主发来的忽略
    default:
        break;
    }
    if (event.kind != EventKind::close && event.kind != EventKind::resize && event.kind != EventKind::unhover) {
        last_input_ = now;
        std::fill(idle_fired_.begin(), idle_fired_.end(), false);
    }
    fire(event.kind, now, nullptr, 0, 0, 0);
}

void Runtime::fire(EventKind kind, double now, const std::string* state_name, double old_value, double new_value,
    int depth) {
    if (depth > 4) return;   // 状态越线 → set → 又越线……最多连锁 4 层
    for (const auto& effect : effects_) {
        if (kind == EventKind::open && effect.persistent) {
            trigger(effect, now);
            continue;
        }
        if (effect.persistent) continue;
        if (effect.on != kind && std::find(effect.also.begin(), effect.also.end(), kind) == effect.also.end()) continue;
        if (kind == EventKind::state) {
            if (effect.state_name != *state_name) continue;
            const double line = effect.crosses;
            const bool crossed = (old_value < line && new_value >= line) || (old_value > line && new_value <= line);
            if (!crossed) continue;
        }
        if (effect.type == "set") apply_set(effect, now, depth);
        else trigger(effect, now);
    }
}

void Runtime::trigger(const Effect& effect, double now) {
    const size_t index = static_cast<size_t>(&effect - effects_.data());
    if (reduced_motion_ && !effect.persistent) return;
    if (quality_ < effect.min_quality) return;
    if (effect.retrigger == Retrigger::ignore) {
        for (const auto& instance : instances_)
            if (instance.effect == &effect) return;
    }
    if (effect.retrigger == Retrigger::restart) {
        instances_.erase(std::remove_if(instances_.begin(), instances_.end(),
                             [&](const Instance& i) { return i.effect == &effect; }),
            instances_.end());
    }
    // 实例上限只算会动的：static 的常驻积木（皮肤图层这类，只画、不出帧）不占名额，
    // 它们的数量已经被积木总数（max_effects）限住了，也从不被挤掉。
    const auto counted = [](const Instance& i) { return !(i.effect->persistent && i.effect->still); };
    if (counted(Instance{&effect}) && static_cast<size_t>(std::count_if(instances_.begin(), instances_.end(), counted))
            >= max_instances) {
        // 满了：先踢同一个积木自己最老的实例（stack 刷屏只挤掉自己）；
        // 没有的话踢有限时长里优先级最低、最老的；常驻效果最后才动。
        auto victim = instances_.end();
        for (auto it = instances_.begin(); it != instances_.end(); ++it)
            if (it->effect == &effect && (victim == instances_.end() || it->start < victim->start)) victim = it;
        if (victim == instances_.end()) {
            for (auto it = instances_.begin(); it != instances_.end(); ++it) {
                if (!counted(*it)) continue;
                if (victim == instances_.end()) { victim = it; continue; }
                const Instance& a = *it;
                const Instance& b = *victim;
                const bool better = a.effect->persistent != b.effect->persistent ? !a.effect->persistent
                    : a.effect->priority != b.effect->priority                   ? a.effect->priority < b.effect->priority
                                                                                 : a.start < b.start;
                if (better) victim = it;
            }
            if (victim == instances_.end()) return;
            if (victim->effect->persistent && !effect.persistent) return;
            if (victim->effect->priority > effect.priority) return;
        }
        instances_.erase(victim);
    }
    Instance instance;
    instance.effect = &effect;
    instance.start = now + effect.delay;
    instance.trigger = ++triggers_[index];
    // 同一组同一份的积木共用种子（rand 一致，便于拼出一个整体）
    const std::uint32_t key = effect.group >= 0
        ? 0x40000000u + static_cast<std::uint32_t>(effect.group) * 64u + static_cast<std::uint32_t>(effect.copy)
        : static_cast<std::uint32_t>(index);
    instance.seed = hash32(seed_ ^ (key * 0x9e3779b1u));
    instance.clock = now;
    for (size_t k = 0; k < std::size(instance.event); ++k) instance.event[k] = slots_[event_slots_[k]].num();
    instances_.push_back(instance);
}

void Runtime::apply_set(const Effect& effect, double now, int depth) {
    for (auto& var : states_) {
        if (var.name != effect.var) continue;
        slots_[slot_.motion] = Value::number(reduced_motion_ ? 0 : 1);
        slots_[slot_.quality] = Value::number(quality_);
        slots_[slot_.now] = Value::number(now - (epoch_ < 0 ? 0 : epoch_));   // 事件发生的那一刻
        Frame frame;
        frame.slots = slots_.data();
        frame.seed = seed_;
        frame.trigger = ++triggers_[static_cast<size_t>(&effect - effects_.data())];
        if (effect.when && effect.when->number(frame) == 0) return;
        double value = var.value;
        if (effect.value) value = effect.value->number(frame);
        if (effect.mul) value *= effect.mul->number(frame);
        if (effect.add) value += effect.add->number(frame);
        set_state(var, value, now, depth);
        return;
    }
}

void Runtime::set_state(StateVar& var, double value, double now, int depth) {
    if (!std::isfinite(value)) return;
    if (var.wrap) {
        // 整数语义：0..199 的变量加到 200 回到 0。
        const double period = var.max - var.min + 1;
        if (period > 0 && (value > var.max || value < var.min)) {
            value = var.min + std::fmod(value - var.min, period);
            if (value < var.min) value += period;
        }
    } else {
        value = std::clamp(value, var.min, var.max);
    }
    const double old = var.value;
    if (old == value) return;
    var.value = value;
    last_state_change_ = now;
    write_state();
    if (var.persist && store_) store_->save(prefix_ + var.name, value);
    const std::string name = var.name;   // fire 可能改 states_，先拷一份名字
    fire(EventKind::state, now, &name, old, value, depth + 1);
}

// ── 时间推进 ──────────────────────────────────────────────────────────────

void Runtime::advance(double now) {
    if (epoch_ < 0) epoch_ = now;
    const double dt = last_advance_ < 0 ? 0 : std::max(0.0, now - last_advance_);
    last_advance_ = now;

    // 状态变量自动衰减：向下限靠拢。
    bool decayed = false;
    for (auto& var : states_) {
        if (var.decay_per_s <= 0 || var.value <= var.min || dt <= 0) continue;
        var.value = std::max(var.min, var.value - var.decay_per_s * dt);
        decayed = true;
    }
    if (decayed) write_state();

    // 空闲事件：每个 idle 积木在一次空闲里只触发一次，下一次输入后重新计时。
    if (open_) {
        for (size_t k = 0; k < effects_.size(); ++k) {
            const auto& effect = effects_[k];
            if (effect.on != EventKind::idle || idle_fired_[k]) continue;
            if (now - last_input_ < effect.idle_after) continue;
            idle_fired_[k] = true;
            if (effect.type == "set") apply_set(effect, now, 0);
            else trigger(effect, now);
        }
    }

    // 实例：推进局部时间，清掉播完的。
    instances_.erase(std::remove_if(instances_.begin(), instances_.end(),
                         [&](Instance& instance) {
                             const Effect& effect = *instance.effect;
                             double clock = now;
                             if (std::isinf(effect.duration) && effect.until_idle > 0)
                                 clock = std::min(now, std::max(instance.start, last_input_ + effect.until_idle));
                             if (std::isinf(effect.duration) && effect.still) clock = instance.start;
                             if (effect.settle > 0) clock = std::min(clock, instance.start + effect.settle);
                             if (freeze_ >= 0) clock = instance.start + freeze_;
                             instance.clock = clock;
                             instance.t = clock - instance.start;
                             instance.started = instance.t >= 0;
                             if (!instance.started) instance.t = 0;
                             if (std::isinf(effect.duration)) {
                                 instance.p = 0;
                                 return false;
                             }
                             instance.p = effect.duration > 0 ? std::clamp(instance.t / effect.duration, 0.0, 1.0) : 1.0;
                             return instance.started && instance.t > effect.duration;
                         }),
        instances_.end());
}

bool Runtime::animating(double now) const {
    if (reduced_motion_ || freeze_ >= 0) return false;
    for (const auto& instance : instances_) {
        const Effect& effect = *instance.effect;
        if (!std::isinf(effect.duration)) return true;           // 有限时长：还在播
        if (now < instance.start) return true;                   // delay 还没到
        if (effect.still) continue;
        if (effect.settle > 0 && now >= instance.start + effect.settle) continue;
        if (effect.until_idle > 0 && now >= last_input_ + effect.until_idle) continue;
        return true;
    }
    for (const auto& var : states_)
        if (var.decay_per_s > 0 && var.value > var.min) return true;
    return false;
}

double Runtime::next_frame(double now) const {
    if (animating(now)) return frame_interval;
    // 没有在动的东西：如果还有没触发的空闲效果，睡到那一刻再醒。
    double wake = -1;
    if (open_) {
        for (size_t k = 0; k < effects_.size(); ++k) {
            const auto& effect = effects_[k];
            if (effect.on != EventKind::idle || idle_fired_[k]) continue;
            if (reduced_motion_ && effect.type != "set") continue;
            const double wait = std::max(0.0, last_input_ + effect.idle_after - now);
            wake = wake < 0 ? wait : std::min(wake, wait);
        }
    }
    return wake;
}

Frame Runtime::frame_for(const Instance& instance, std::uint32_t index) {
    slots_[slot_.t] = Value::number(instance.t);
    slots_[slot_.p] = Value::number(instance.p);
    slots_[slot_.now] = Value::number(instance.clock - (epoch_ < 0 ? 0 : epoch_));
    slots_[slot_.motion] = Value::number(reduced_motion_ ? 0 : 1);
    slots_[slot_.quality] = Value::number(quality_);
    for (size_t k = 0; k < std::size(instance.event); ++k) slots_[event_slots_[k]] = Value::number(instance.event[k]);
    slots_[slot_.i] = Value::number(index ? index : instance.effect->copy);
    slots_[slot_.group_i] = Value::number(instance.effect->copy);
    slots_[slot_.group_n] = Value::number(instance.effect->copies);
    Frame frame;
    frame.slots = slots_.data();
    frame.seed = instance.seed;
    frame.index = index;
    frame.trigger = instance.trigger;
    return frame;
}

CompileResult Runtime::compile_for(const Effect& effect, std::string_view source) const {
    return compile(source, effect.on == EventKind::close ? close_scope_ : scope_);
}

}  // namespace openime::fx
