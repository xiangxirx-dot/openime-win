// SPDX-License-Identifier: GPL-3.0-or-later
#include "fx_paint.h"

#include <algorithm>
#include <cmath>

namespace openime::fx {

Color to_color(const Value& value) {
    const auto channel = [](double v) {
        return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0));
    };
    return {channel(value.v[0]), channel(value.v[1]), channel(value.v[2]), channel(value.v[3])};
}

namespace {
constexpr const char* rect_fields[]{"x", "y", "w", "h"};

// 圆角矩形路径，像素坐标。从上沿中段左端（左上圆角结束处）顺时针走。
// 取点按 int 截断，和旧 border_point() 一致。
struct RoundPath {
    double left = 0, top = 0, right = 0, bottom = 0, r = 0;
    double straight_x() const { return std::max(0.0, right - left - 2 * r); }
    double straight_y() const { return std::max(0.0, bottom - top - 2 * r); }
    double arc() const { return 1.5707963267948966 * r; }
    double length() const { return 2 * straight_x() + 2 * straight_y() + 4 * arc(); }
    void point(double walk, long& x, long& y) const {
        const auto put = [&](double px, double py) {
            x = static_cast<long>(px);
            y = static_cast<long>(py);
        };
        const double sx = straight_x(), sy = straight_y(), a = arc(), turn = std::max(1.0, r);
        if (walk <= sx) return put(left + r + walk, top);
        walk -= sx;
        if (walk <= a) {
            const double angle = -1.5707963267948966 + walk / turn;
            return put(right - r + r * std::cos(angle), top + r + r * std::sin(angle));
        }
        walk -= a;
        if (walk <= sy) return put(right, top + r + walk);
        walk -= sy;
        if (walk <= a) {
            const double angle = walk / turn;
            return put(right - r + r * std::cos(angle), bottom - r + r * std::sin(angle));
        }
        walk -= a;
        if (walk <= sx) return put(right - r - walk, bottom);
        walk -= sx;
        if (walk <= a) {
            const double angle = 1.5707963267948966 + walk / turn;
            return put(left + r + r * std::cos(angle), bottom - r + r * std::sin(angle));
        }
        walk -= a;
        if (walk <= sy) return put(left, bottom - r - walk);
        walk -= sy;
        if (walk <= a) {
            const double angle = 3.1415926535897932 + walk / turn;
            return put(left + r + r * std::cos(angle), top + r + r * std::sin(angle));
        }
        put(left + r, top);
    }
};

bool known_shape(const std::string& kind) {
    return kind == "rect" || kind == "round_rect" || kind == "ring" || kind == "ellipse" || kind == "ellipse_ring"
        || kind == "line";
}
}  // namespace

PaintReport Painter::load(const Runtime& runtime, const Json& skin) {
    PaintReport report;
    plans_.clear();
    std::vector<std::string> asset_names;
    for (const auto& member : skin["assets"].members()) asset_names.push_back(member.first);
    size_t widest = runtime.scope().slot_count();

    for (const auto& effect : runtime.effects()) {
        Plan plan;
        plan.scope = runtime.scope();
        plan.scope.allow_sample = effect.on == EventKind::close;
        const Json& item = effect.raw;
        const std::string name = "effects[" + std::to_string(effect.index) + "]"
            + (effect.id.empty() ? "" : "（" + effect.id + "）");
        bool ok = true;
        const auto fail = [&](const std::string& why) {
            if (ok) report.lines.push_back(name + "：" + why + "，不画");
            ok = false;
        };
        // 编译一个字段。数字直接成常量；缺省时用 fallback（为空表示必填）。
        const auto field = [&](const char* key, Field& out, Type want, const char* fallback, const Json* from = nullptr) {
            const Json& json = from ? (*from)[key] : item[key];
            if (json.is_number()) {
                if (want != Type::number) return fail(std::string(key) + " 的类型不对");
                out.program = Program::constant_of(Value::number(json.number()));
                out.present = true;
                return;
            }
            std::string source;
            if (json.is_string()) source = json.string();
            else if (!json.is_null()) return fail(std::string(key) + " 应该是数字或表达式");
            else if (fallback) source = fallback;
            else return fail("缺少 " + std::string(key));
            auto result = compile(source, plan.scope);
            if (!result.ok) return fail(std::string(key) + " 编译失败：" + result.error);
            if (result.program.type() != want) return fail(std::string(key) + " 的类型不对");
            out.program = std::move(result.program);
            out.present = true;
        };
        const auto asset_of = [&](const std::string& asset) {
            const auto it = std::find(asset_names.begin(), asset_names.end(), asset);
            if (it == asset_names.end()) {
                fail("没有贴图 " + asset);
                return -1L;
            }
            return static_cast<long>(it - asset_names.begin());
        };
        const auto geometry = [&]() {
            plan.around = item["around"].string();
            if (!plan.around.empty()) {
                if (!plan.scope.find(plan.around + ".x")) return fail("没有锚点 " + plan.around);
                field("inflate", plan.inflate, Type::number, "0");
                return;
            }
            Field* targets[]{&plan.x, &plan.y, &plan.w, &plan.h};
            for (size_t k = 0; k < 4; ++k) field(rect_fields[k], *targets[k], Type::number, nullptr);
        };

        if (effect.type == "shape") {
            plan.kind = item["shape"].is_string() ? item["shape"].string() : "rect";
            if (!known_shape(plan.kind)) fail("不认识的形状 " + plan.kind);
            if (plan.kind == "line") {
                field("x", plan.x, Type::number, nullptr);
                field("y", plan.y, Type::number, nullptr);
                field("x2", plan.x2, Type::number, nullptr);
                field("y2", plan.y2, Type::number, nullptr);
            } else {
                geometry();
            }
            field("corner", plan.corner, Type::number, "0");
            field("width", plan.width, Type::number, "1");
            field("color", plan.color, Type::color, nullptr);
        } else if (effect.type == "particles") {
            const Json& along = item["along"];
            if (along.is_object()) {
                plan.along = along["around"].is_string() ? along["around"].string() : "panel";
                if (!plan.scope.find(plan.along + ".x")) fail("没有锚点 " + plan.along);
                field("inset", plan.path_inset, Type::number, "0", &along);
                field("corner", plan.path_corner, Type::number, "0", &along);
                plan.path_length = plan.scope.variable("path.length");
                plan.path_x = plan.scope.variable("path.x");
                plan.path_y = plan.scope.variable("path.y");
            } else if (!along.is_null()) {
                fail("along 应该是对象");
            }
            // let：按顺序编译，每个名字成为后面字段可用的变量。
            for (const auto& [let_name, source] : item["let"].members()) {
                if (!source.is_string() && !source.is_number()) {
                    fail("let." + let_name + " 应该是数字或表达式");
                    break;
                }
                auto result = source.is_number()
                    ? CompileResult{true, Program::constant_of(Value::number(source.number())), {}, 0}
                    : compile(source.string(), plan.scope);
                if (!result.ok) {
                    fail("let." + let_name + " 编译失败：" + result.error);
                    break;
                }
                const auto slot = plan.scope.variable(let_name, result.program.type());
                plan.lets.emplace_back(slot, std::move(result.program));
            }
            plan.kind = item["dot"].is_string() ? item["dot"].string() : "square";
            if (plan.kind != "square" && plan.kind != "circle") fail("dot 只能是 square 或 circle");
            field("count", plan.count, Type::number, nullptr);
            if (!plan.along.empty()) field("s", plan.path_s, Type::number, "0", &along);
            field("x", plan.x, Type::number, plan.along.empty() ? nullptr : "path.x");
            field("y", plan.y, Type::number, plan.along.empty() ? nullptr : "path.y");
            field("size", plan.size, Type::number, "1");
            field("alpha", plan.alpha, Type::number, "1");
            field("color", plan.color, Type::color, nullptr);
            const Json& halo = item["halo"];
            if (halo.is_object()) {
                field("radius", plan.halo_radius, Type::number, "1", &halo);
                field("color", plan.halo_color, Type::color, nullptr, &halo);
            }
            if (item["parts"].items().size() > 8) fail("parts 最多 8 个");
            for (const auto& part_json : item["parts"].items()) {
                if (!part_json.is_object() || plan.parts.size() >= 8) break;
                Plan::Part part;
                field("when", part.when, Type::number, "1", &part_json);
                field("x", part.x, Type::number, nullptr, &part_json);
                field("y", part.y, Type::number, nullptr, &part_json);
                field("w", part.w, Type::number, "1", &part_json);
                field("h", part.h, Type::number, "1", &part_json);
                field("color", part.color, Type::color, nullptr, &part_json);
                plan.parts.push_back(std::move(part));
            }
        } else if (effect.type == "image") {
            plan.asset = asset_of(item["asset"].string());
            geometry();
            field("alpha", plan.alpha, Type::number, "1");
        } else if (effect.type == "clip") {
            const std::string asset_name = item["asset"].string();
            plan.asset = asset_of(asset_name);
            const Json& asset = skin["assets"][asset_name];
            const Json& frames = asset["frames"];
            plan.cols = std::clamp(static_cast<long>(frames["cols"].number(1)), 1L, 120L);
            plan.rows = std::clamp(static_cast<long>(frames["rows"].number(1)), 1L, 120L);
            plan.frames = std::clamp(static_cast<long>(frames["count"].number(double(plan.cols * plan.rows))), 1L,
                std::min(120L, plan.cols * plan.rows));
            plan.fps = std::clamp(item["fps"].number(asset["fps"].number(12)), 1.0, 120.0);
            plan.anchor_x = std::clamp(asset["anchor"].items().size() == 2 ? asset["anchor"].items()[0].number() : 0.0, 0.0, 1.0);
            plan.anchor_y = std::clamp(asset["anchor"].items().size() == 2 ? asset["anchor"].items()[1].number() : 0.0, 0.0, 1.0);
            plan.loop = item["loop"].is_string() ? item["loop"].string() : "once";
            if (plan.loop != "once" && plan.loop != "loop" && plan.loop != "pingpong" && plan.loop != "hold")
                fail("loop 只能是 once / loop / pingpong / hold");
            const auto& range = item["range"].items();
            if (range.size() == 2) {
                plan.range_from = std::clamp(static_cast<long>(range[0].number()), 0L, plan.frames - 1);
                plan.range_to = std::clamp(static_cast<long>(range[1].number()), plan.range_from, plan.frames - 1);
            }
            field("x", plan.x, Type::number, nullptr);
            field("y", plan.y, Type::number, nullptr);
            field("scale", plan.scale, Type::number, "1");
            field("speed", plan.speed, Type::number, "1");
            field("alpha", plan.alpha, Type::number, "1");
            if (item.has("frame")) field("frame", plan.frame, Type::number, nullptr);
        } else if (effect.type == "set" || effect.type == "native") {
            ok = false;   // 不画（native 由宿主自己处理）
        } else {
            fail(effect.type + " 积木在后续阶段实现");
        }
        plan.ok = ok;
        plan.layer = effect.layer;
        widest = std::max<size_t>(widest, plan.scope.slot_count());
        plans_.push_back(std::move(plan));
    }
    slots_.assign(widest, Value{});
    return report;
}

bool Painter::has_layer(Layer layer) const {
    return std::any_of(plans_.begin(), plans_.end(), [&](const Plan& plan) { return plan.ok && plan.layer == layer; });
}

void Painter::paint(Runtime& runtime, Layer layer, Canvas& canvas, double s, long left, long top) {
    particles_drawn_ = 0;
    const size_t base_slots = runtime.scope().slot_count();
    const auto px = [&](double pt) { return std::lround(pt * s); };
    for (const auto& instance : runtime.instances()) {
        const Effect& effect = *instance.effect;
        if (effect.layer != layer || !instance.started) continue;
        const size_t index = static_cast<size_t>(&effect - runtime.effects().data());
        if (index >= plans_.size() || !plans_[index].ok) continue;
        const Plan& plan = plans_[index];

        Frame frame = runtime.frame_for(instance);
        std::copy(runtime.slots(), runtime.slots() + base_slots, slots_.begin());
        frame.slots = slots_.data();
        if (effect.when && effect.when->number(frame) == 0) continue;
        const double opacity = effect.opacity ? std::clamp(effect.opacity->number(frame), 0.0, 1.0) : 1.0;
        if (opacity <= 0.003) continue;
        const auto number = [&](const Field& field, double fallback = 0) {
            return field.present ? field.program.number(frame) : fallback;
        };
        const auto faded = [&](Value value, double alpha) {
            value.v[3] = std::clamp(value.v[3] * alpha, 0.0, 1.0);
            return to_color(value);
        };
        // along 的路径：每个实例每帧算一次（锚点、inset、corner 都是实例级的量）。
        RoundPath path;
        if (!plan.along.empty()) {
            const auto get = [&](const char* suffix) {
                const auto* entry = plan.scope.find(plan.along + suffix);
                return entry ? slots_[entry->slot].num() : 0.0;
            };
            const long inset = px(number(plan.path_inset));
            path.left = double(left + px(get(".x")) + inset);
            path.top = double(top + px(get(".y")) + inset);
            path.right = double(left + px(get(".x")) + px(get(".w")) - inset);
            path.bottom = double(top + px(get(".y")) + px(get(".h")) - inset);
            path.r = double(std::max(0L, px(number(plan.path_corner))));
            slots_[plan.path_length] = Value::number(path.length() / s);
        }
        // 锚点矩形（像素，已加面板偏移）。
        const auto anchor_rect = [&]() {
            const auto get = [&](const char* suffix) {
                const auto* entry = plan.scope.find(plan.around + suffix);
                return entry ? slots_[entry->slot].num() : 0.0;
            };
            PixelRect rect{left + px(get(".x")), top + px(get(".y")), 0, 0};
            rect.right = rect.left + px(get(".w"));
            rect.bottom = rect.top + px(get(".h"));
            const long grow = px(number(plan.inflate));
            rect.left -= grow;
            rect.top -= grow;
            rect.right += grow;
            rect.bottom += grow;
            return rect;
        };
        const auto box = [&]() {
            if (!plan.around.empty()) return anchor_rect();
            PixelRect rect{left + px(number(plan.x)), top + px(number(plan.y)), 0, 0};
            rect.right = rect.left + px(number(plan.w));
            rect.bottom = rect.top + px(number(plan.h));
            return rect;
        };

        if (effect.type == "shape") {
            const Color color = faded(plan.color.program.eval(frame), opacity);
            if (color.a == 0) continue;
            if (plan.kind == "line") {
                canvas.line(left + px(number(plan.x)), top + px(number(plan.y)), left + px(number(plan.x2)),
                    top + px(number(plan.y2)), std::max(1L, px(number(plan.width, 1))), color);
                continue;
            }
            const PixelRect rect = box();
            if (rect.width() <= 0 || rect.height() <= 0) continue;
            const long diameter = std::max(0L, px(2 * number(plan.corner)));
            const long width = std::max(1L, px(number(plan.width, 1)));
            if (plan.kind == "rect") canvas.fill_rect(rect, color);
            else if (plan.kind == "round_rect") canvas.fill_round_rect(rect, diameter, color);
            else if (plan.kind == "ring") canvas.stroke_round_rect(rect, diameter, width, color);
            else if (plan.kind == "ellipse") canvas.fill_ellipse(rect, color);
            else if (plan.kind == "ellipse_ring") canvas.stroke_ellipse(rect, width, color);
        } else if (effect.type == "particles") {
            const double wanted = std::floor(std::clamp(number(plan.count), 0.0, double(max_particles_per_frame)));
            const auto count = static_cast<std::uint32_t>(
                std::min<double>(wanted, double(max_particles_per_frame - particles_drawn_)));
            const auto& slot = runtime.slot_of();
            slots_[slot.n] = Value::number(count);
            for (std::uint32_t i = 0; i < count; ++i) {
                slots_[slot.i] = Value::number(i);
                frame.index = i;
                for (const auto& [let_slot, program] : plan.lets) slots_[let_slot] = program.eval(frame);
                if (!plan.along.empty()) {
                    const double total = path.length();
                    double walk = number(plan.path_s) * s;
                    if (total > 0) walk -= std::floor(walk / total) * total;
                    long px_x = 0, px_y = 0;
                    path.point(walk, px_x, px_y);
                    slots_[plan.path_x] = Value::number(double(px_x - left) / s);
                    slots_[plan.path_y] = Value::number(double(px_y - top) / s);
                }
                const double alpha = std::clamp(number(plan.alpha, 1), 0.0, 1.0) * opacity;
                if (alpha <= 0.03) continue;
                const long size = px(number(plan.size, 1));
                if (size <= 0) continue;
                const long x = left + px(number(plan.x));
                const long y = top + px(number(plan.y));
                if (plan.halo_color.present) {
                    const long reach = px(number(plan.halo_radius, 1));
                    const Color halo = faded(plan.halo_color.program.eval(frame), alpha);
                    if (reach > 0 && halo.a) {
                        const PixelRect glow{x - reach, y - reach, x + size + reach, y + size + reach};
                        if (plan.kind == "circle") canvas.fill_ellipse(glow, halo);
                        else canvas.fill_rect(glow, halo);
                    }
                }
                const Color color = faded(plan.color.program.eval(frame), alpha);
                if (!color.a) continue;
                const PixelRect dot{x, y, x + size, y + size};
                if (plan.kind == "circle") canvas.fill_ellipse(dot, color);
                else canvas.fill_rect(dot, color);
                ++particles_drawn_;
                for (const auto& part : plan.parts) {
                    if (part.when.program.number(frame) == 0) continue;
                    const long px_x = left + px(number(part.x)), px_y = top + px(number(part.y));
                    const PixelRect piece{px_x, px_y, px_x + px(number(part.w, 1)), px_y + px(number(part.h, 1))};
                    const Color tone = faded(part.color.program.eval(frame), alpha);
                    if (tone.a && piece.width() > 0 && piece.height() > 0) canvas.fill_rect(piece, tone);
                }
            }
        } else if (effect.type == "image") {
            long width = 0, height = 0;
            if (!canvas.image_size(static_cast<size_t>(plan.asset), width, height)) continue;
            const PixelRect dst = box();
            const double alpha = std::clamp(number(plan.alpha, 1), 0.0, 1.0) * opacity;
            if (alpha > 0.003 && dst.width() > 0 && dst.height() > 0)
                canvas.draw_image(static_cast<size_t>(plan.asset), {0, 0, width, height}, dst, alpha);
        } else if (effect.type == "clip") {
            long width = 0, height = 0;
            if (!canvas.image_size(static_cast<size_t>(plan.asset), width, height)) continue;
            const long first = plan.range_to >= 0 ? plan.range_from : 0;
            const long last = plan.range_to >= 0 ? plan.range_to : plan.frames - 1;
            const long span = last - first + 1;
            long step;
            if (plan.frame.present) {
                const double wanted = std::floor(number(plan.frame));
                step = static_cast<long>(std::fmod(std::fmod(std::clamp(wanted, -1e9, 1e9), double(span)) + span, double(span)));
            } else {
                const double speed = std::clamp(number(plan.speed, 1), 0.0, 20.0);
                const auto raw = static_cast<long>(std::floor(std::clamp(instance.t * plan.fps * speed, 0.0, 1e9)));
                if (plan.loop == "loop") {
                    step = raw % span;
                } else if (plan.loop == "pingpong") {
                    const long period = std::max(1L, 2 * span - 2);
                    const long phase = raw % period;
                    step = span <= 1 ? 0 : phase < span ? phase : period - phase;
                } else if (plan.loop == "hold") {
                    step = std::min(raw, span - 1);
                } else {
                    if (raw >= span) continue;   // once：播完不再画
                    step = raw;
                }
            }
            const long cell = first + step;
            const long cell_w = width / plan.cols, cell_h = height / plan.rows;
            if (cell_w <= 0 || cell_h <= 0) continue;
            const PixelRect src{(cell % plan.cols) * cell_w, (cell / plan.cols) * cell_h, 0, 0};
            const PixelRect source{src.left, src.top, src.left + cell_w, src.top + cell_h};
            const double scale = std::clamp(number(plan.scale, 1), 0.0, 16.0);
            const long w = px(cell_w * scale), h = px(cell_h * scale);
            const long x = left + px(number(plan.x)) - std::lround(w * plan.anchor_x);
            const long y = top + px(number(plan.y)) - std::lround(h * plan.anchor_y);
            const double alpha = std::clamp(number(plan.alpha, 1), 0.0, 1.0) * opacity;
            if (w > 0 && h > 0 && alpha > 0.003)
                canvas.draw_image(static_cast<size_t>(plan.asset), source, {x, y, x + w, y + h}, alpha);
        }
    }
}

}  // namespace openime::fx
