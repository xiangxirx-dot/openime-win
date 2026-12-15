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
    return kind == "rect" || kind == "round_rect" || kind == "ring" || kind == "ellipse" || kind == "ellipse_ring" || kind == "oval"
        || kind == "line";
}
// trace 的路径：锚点矩形内缩后，四个圆角各用 6 段折线近似，从上沿中点顺时针走一圈回到起点。
// 取整方式和旧 reveal_border() 一致（圆角上的点 lround）。
std::vector<PixelPoint> polygon_path(PixelRect bounds, long radius) {
    const long r = std::max(0L, std::min({radius, bounds.width() / 2, bounds.height() / 2}));
    std::vector<PixelPoint> path{{(bounds.left + bounds.right) / 2, bounds.top}};
    const PixelPoint centers[]{{bounds.right - r, bounds.top + r}, {bounds.right - r, bounds.bottom - r},
        {bounds.left + r, bounds.bottom - r}, {bounds.left + r, bounds.top + r}};
    for (int corner = 0; corner < 4; ++corner)
        for (int part = 0; part <= 6; ++part) {
            const double angle = (corner - 1 + part / 6.0) * 1.57079632679;
            path.push_back({centers[corner].x + std::lround(r * std::cos(angle)),
                centers[corner].y + std::lround(r * std::sin(angle))});
        }
    path.push_back(path.front());
    return path;
}

// 折线上弧长 [from, to]（像素）这一段。
std::vector<PixelPoint> sub_path(const std::vector<PixelPoint>& path, double from, double to) {
    std::vector<PixelPoint> out;
    const auto length = [](PixelPoint a, PixelPoint b) { return std::hypot(double(b.x - a.x), double(b.y - a.y)); };
    const auto at = [](PixelPoint a, PixelPoint b, double fraction) {
        return PixelPoint{a.x + std::lround((b.x - a.x) * fraction), a.y + std::lround((b.y - a.y) * fraction)};
    };
    if (path.empty() || to <= from) return out;
    if (from <= 0) out.push_back(path.front());
    double skip = from, remaining = to;
    for (size_t i = 1; i < path.size() && remaining > 0; ++i) {
        const double segment = length(path[i - 1], path[i]);
        if (skip > 0) {
            if (skip >= segment) {
                skip -= segment;
                remaining -= segment;
                continue;
            }
            out.push_back(at(path[i - 1], path[i], skip / segment));
            skip = 0;
        }
        const double fraction = segment > 0 ? std::min(1.0, remaining / segment) : 1;
        out.push_back(at(path[i - 1], path[i], fraction));
        remaining -= segment;
    }
    return out;
}

double polygon_length(const std::vector<PixelPoint>& path) {
    double total = 0;
    for (size_t i = 1; i < path.size(); ++i)
        total += std::hypot(double(path[i].x - path[i - 1].x), double(path[i].y - path[i - 1].y));
    return total;
}

inline std::uint32_t add_light(std::uint32_t pixel, double r, double g, double b) {
    const unsigned pr = std::min(255u, ((pixel >> 16) & 255) + static_cast<unsigned>(r));
    const unsigned pg = std::min(255u, ((pixel >> 8) & 255) + static_cast<unsigned>(g));
    const unsigned pb = std::min(255u, (pixel & 255) + static_cast<unsigned>(b));
    const unsigned pa = std::max({pixel >> 24, pr, pg, pb});
    return (pa << 24) | (pr << 16) | (pg << 8) | pb;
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
        // let：按顺序编译，每个名字成为后面字段可用的变量（particles 每个粒子求一次，wash 每行求一次）。
        const auto parse_lets = [&]() {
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
            parse_lets();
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
            parse_lets();
            plan.kind = item["dot"].is_string() ? item["dot"].string() : "square";
            if (plan.kind != "square" && plan.kind != "circle" && plan.kind != "light")
                fail("dot 只能是 square / circle / light");
            field("count", plan.count, Type::number, nullptr);
            if (!plan.along.empty()) field("s", plan.path_s, Type::number, "0", &along);
            field("x", plan.x, Type::number, plan.along.empty() ? nullptr : "path.x");
            field("y", plan.y, Type::number, plan.along.empty() ? nullptr : "path.y");
            field("size", plan.size, Type::number, "1");
            if (item.has("w")) field("w", plan.w, Type::number, nullptr);   // 长方形粒子：w / h 覆盖 size
            if (item.has("h")) field("h", plan.h, Type::number, nullptr);
            field("alpha", plan.alpha, Type::number, "1");
            if (item.has("z")) field("z", plan.z, Type::number, nullptr);
            if (plan.kind == "light") {
                // 光点：x / y 是头，tail_* / mid_* 是两段拖尾（不写就和头重合），size 是半径，alpha 是亮度。
                for (const auto& [key, target] : {std::pair<const char*, Field*>{"tail_x", &plan.tail_x}, {"tail_y", &plan.tail_y},
                         {"mid_x", &plan.mid_x}, {"mid_y", &plan.mid_y}})
                    if (item.has(key)) field(key, *target, Type::number, nullptr);
                field("leading", plan.leading, Type::number, "0");
                field("tone", plan.tone, Type::number, "0");
                plan.color.program = Program::constant_of(Value::rgba(1, 1, 1, 1));
                plan.color.present = true;
            } else {
                field("color", plan.color, Type::color, nullptr);
            }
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
            parse_lets();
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
        } else if (effect.type == "trace") {
            // 路径：{ "around": 锚点, "inset": 内缩, "corner": 圆角半径 }（点）；from / to 是整圈的比例 0–1。
            const Json& path = item["path"];
            if (!path.is_object()) fail("trace 的 path 应该是对象");
            plan.along = path["around"].is_string() ? path["around"].string() : "panel";
            if (!plan.scope.find(plan.along + ".x")) fail("没有锚点 " + plan.along);
            field("inset", plan.path_inset, Type::number, "0", &path);
            field("corner", plan.path_corner, Type::number, "0", &path);
            field("from", plan.from, Type::number, "0");
            field("to", plan.to, Type::number, "1");
            const auto& strokes = item["strokes"].items();
            if (strokes.empty() || strokes.size() > 8) fail("strokes 要有 1–8 层");
            for (const auto& stroke_json : strokes) {
                if (!stroke_json.is_object() || plan.strokes.size() >= 8) break;
                Plan::Stroke stroke;
                field("width", stroke.width, Type::number, "1", &stroke_json);
                field("color", stroke.color, Type::color, nullptr, &stroke_json);
                plan.strokes.push_back(std::move(stroke));
            }
            plan.kind = "trace";
        } else if (effect.type == "wash") {
            // 一片液体从左往右漫过锚点矩形：front 是这一行的液面（点，面板坐标），liquid 只铺到 limit 为止。
            plan.around = item["around"].is_string() ? item["around"].string() : "inner";
            if (!plan.scope.find(plan.around + ".x")) fail("没有锚点 " + plan.around);
            plan.row = plan.scope.variable("row");   // 这一行离锚点顶边多远（点）
            parse_lets();
            field("front", plan.front, Type::number, nullptr);
            field("weight", plan.weight, Type::number, "1");
            field("limit", plan.limit, Type::number, "1000000");   // 液体最远铺到哪（点）
            field("decay", plan.decay, Type::number, "8");
            field("base", plan.base_alpha, Type::number, "0");
            field("gain", plan.gain, Type::number, "1");
            field("lip", plan.lip, Type::number, "0");
            field("lip_alpha", plan.lip_alpha, Type::number, "0");
            field("cap", plan.cap, Type::number, "1");
            field("gamma", plan.gamma, Type::number, "1");
            field("cool", plan.cool, Type::color, nullptr);
            field("hot", plan.hot, Type::color, nullptr);
            plan.kind = "wash";
        } else if (effect.type == "field") {
            // 到达时间表（§9.3）：组里的其它积木用 field(u, v) 双线性取值。种子按 i 逐个求（可以用 let）。
            parse_lets();
            field("cols", plan.grid_cols, Type::number, "49");
            field("rows", plan.grid_rows, Type::number, "17");
            field("count", plan.count, Type::number, nullptr);
            field("x", plan.x, Type::number, nullptr);
            field("y", plan.y, Type::number, nullptr);
            field("t", plan.seed_t, Type::number, nullptr);
            field("scale_x", plan.scale_x, Type::number, "1");
            field("scale_y", plan.scale_y, Type::number, "1");
            field("speed", plan.speed, Type::number, "1");
            field("cap", plan.cap, Type::number, "1000000");
            field("blur", plan.blur, Type::number, "0");
            plan.kind = "field";
        } else if (effect.type == "mask") {
            // 面板显现遮罩（§9.3）：column.let 每列求（u = 列 / (宽 − 1)，x = 列，点），row.let 每行求
            // （v、y 同理），cover 每个像素求（0–1，底板显现多少），halo 每列求（描边外光晕）。ready 为真时不再算 cover。
            const Json& column = item["column"];
            const Json& row = item["row"];
            for (const auto& [let_name, source] : column["let"].members()) {
                auto result = source.is_number() ? CompileResult{true, Program::constant_of(Value::number(source.number())), {}, 0}
                                                 : compile(source.string(), plan.scope);
                if (!result.ok) { fail("column.let." + let_name + " 编译失败：" + result.error); break; }
                const auto slot = plan.scope.variable(let_name, result.program.type());
                plan.lets.emplace_back(slot, std::move(result.program));
            }
            plan.v = plan.scope.variable("v");
            for (const auto& [let_name, source] : row["let"].members()) {
                auto result = source.is_number() ? CompileResult{true, Program::constant_of(Value::number(source.number())), {}, 0}
                                                 : compile(source.string(), plan.scope);
                if (!result.ok) { fail("row.let." + let_name + " 编译失败：" + result.error); break; }
                const auto slot = plan.scope.variable(let_name, result.program.type());
                plan.row_lets.emplace_back(slot, std::move(result.program));
            }
            if (item.has("cover")) field("cover", plan.cover, Type::number, nullptr);
            if (item.has("halo")) field("halo", plan.halo, Type::number, nullptr);
            if (item.has("ready")) field("ready", plan.ready, Type::number, nullptr);
            if (!plan.cover.present && !plan.halo.present) fail("mask 至少要有 cover 或 halo");
            plan.kind = "mask";
        } else if (effect.type == "window") {
            // 窗口级属性：现在只有 opacity（整个窗口一起淡入淡出，宿主每帧问一次）。
            field("opacity", plan.alpha, Type::number, "1");
            if (item.has("tilt_x")) field("tilt_x", plan.tilt_x, Type::number, nullptr);
            if (item.has("tilt_y")) field("tilt_y", plan.tilt_y, Type::number, nullptr);
            if (item.has("bloom")) field("bloom", plan.bloom, Type::number, nullptr);
            plan.kind = "window";
        } else if (effect.type == "filter") {
            // 后处理：只能在 post 层。kind 决定字段（§10.6）。
            if (effect.layer != Layer::post) fail("filter 只能放在 post 层");
            plan.filter = item["kind"].string();
            if (plan.filter == "scanlines") {
                field("unit", plan.unit, Type::number, "max(1, round(dpi)) / dpi");   // 一条线多高（点）
                field("every", plan.every, Type::number, "3");                         // 每几条暗一条
                field("keep", plan.keep, Type::number, "0.8125");                     // 暗线保留的亮度
            } else if (plan.filter == "band") {
                // 横向光带：离 center（点，面板顶起）越近越亮，reach 是半宽；edge 是下沿一条细亮线。
                field("center", plan.center, Type::number, nullptr);
                field("reach", plan.reach, Type::number, nullptr);
                field("amount", plan.amount, Type::number, "0.075");
                field("edge", plan.edge, Type::number, "0");
                field("unit", plan.unit, Type::number, "max(1, round(dpi)) / dpi");
                field("color", plan.color, Type::color, nullptr);
            } else if (plan.filter == "tear") {
                // 信号撕裂：几条横向错位的条带 + 红蓝通道分离 + 条带染色。tick 每变一次换一组条带。
                field("strength", plan.strength, Type::number, "1");
                field("split", plan.split, Type::number, "0");
                field("tick", plan.tick, Type::number, "floor(t * 1000 / 45)");
                field("tint", plan.tint, Type::number, "0.30");
                const auto& tints = item["tints"].items();
                if (tints.size() != 3) fail("tear 的 tints 要 3 个颜色");
                static const char* keys[]{"0", "1", "2"};
                for (size_t k = 0; k < 3 && k < tints.size(); ++k) {
                    const Json wrap = Json::make_object({{keys[k], tints[k]}});
                    field(keys[k], plan.tints[k], Type::color, nullptr, &wrap);
                }
            } else {
                fail("filter 的 kind 只能是 scanlines / band / tear");
            }
            plan.kind = "filter";
        } else if (effect.type == "text_fx") {
            // 不画东西：宿主画候选文字时用 text_fx() 查询。glyphs = 词长；i / n = 候选下标 / 个数。
            const Json& target = item["target"];
            if (target.is_number()) plan.target = std::to_string(static_cast<long>(target.number()));
            else if (target.is_string()) plan.target = target.string();
            if (plan.target != "all" && plan.target != "focused" && plan.target != "hovered"
                && !(target.is_number() && target.number() >= 0))
                fail("target 只能是 all / focused / hovered / 候选下标");
            const Json& garble = item["garble"];
            if (!garble.is_object()) fail("text_fx 目前支持 garble（halo / per_glyph 在后续版本）");
            plan.glyphs = plan.scope.variable("glyphs");
            field("revealed", plan.revealed, Type::number, "glyphs", &garble);
            field("flicker", plan.flicker, Type::number, "floor(t * 1000 / 48)", &garble);
            field("color", plan.color, Type::color, "glow_a", &garble);
            plan.kind = "text_fx";
        } else if (effect.type == "set" || effect.type == "native") {
            ok = false;   // 不画（native 由宿主自己处理）
        } else {
            fail(effect.type + " 积木在后续阶段实现");
        }
        const Json& clip = item["clip"];
        if (clip.is_object()) {
            plan.clipped = true;
            Field* targets[]{&plan.clip_x, &plan.clip_y, &plan.clip_w, &plan.clip_h};
            for (size_t k = 0; k < 4; ++k) field(rect_fields[k], *targets[k], Type::number, nullptr, &clip);
        } else if (!clip.is_null()) {
            fail("clip 应该是 {x, y, w, h}");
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
    return std::any_of(plans_.begin(), plans_.end(),
        [&](const Plan& plan) {
            return plan.ok && plan.layer == layer && plan.kind != "text_fx" && plan.kind != "window" && plan.kind != "field"
                && plan.kind != "mask";
        });
}

void Painter::prepare_fields(Runtime& runtime) {
    for (auto& cache : grids_) cache.used = false;
    const size_t base_slots = runtime.scope().slot_count();
    const auto* panel_w = runtime.scope().find("panel.w");
    const auto* panel_h = runtime.scope().find("panel.h");
    for (const auto& instance : runtime.instances()) {
        const Effect& effect = *instance.effect;
        if (effect.type != "field" || !instance.started) continue;
        const size_t index = static_cast<size_t>(&effect - runtime.effects().data());
        if (index >= plans_.size() || !plans_[index].ok) continue;
        const Plan& plan = plans_[index];
        Frame frame = runtime.frame_for(instance);
        std::copy(runtime.slots(), runtime.slots() + base_slots, slots_.begin());
        frame.slots = slots_.data();
        const auto& slot = runtime.slot_of();
        // 格数、种子数可以引用 let：先按 i = 0 求一遍。
        slots_[slot.i] = Value::number(0);
        slots_[slot.n] = Value::number(0);
        for (const auto& [let_slot, program] : plan.lets) slots_[let_slot] = program.eval(frame);
        const long cols = static_cast<long>(std::clamp(std::floor(plan.grid_cols.program.number(frame)), 1.0, 4096.0));
        const long rows = static_cast<long>(std::clamp(std::floor(plan.grid_rows.program.number(frame)), 1.0, 256.0));
        const double count = std::clamp(std::floor(plan.count.program.number(frame)), 0.0, 4096.0);
        const double key[6]{double(cols), double(rows), count, panel_w ? slots_[panel_w->slot].num() : 0,
            panel_h ? slots_[panel_h->slot].num() : 0, slots_[runtime.slot_of().dpi].num()};
        GridCache* hit = nullptr;
        for (auto& cache : grids_)
            if (cache.effect == index && cache.seed == instance.seed && cache.trigger == instance.trigger
                && std::equal(std::begin(key), std::end(key), std::begin(cache.key)))
                hit = &cache;
        if (hit) { hit->used = true; continue; }
        if (static_cast<double>(cols) * rows > 65536) continue;
        GridCache cache;
        cache.effect = index;
        cache.seed = instance.seed;
        cache.trigger = instance.trigger;
        std::copy(std::begin(key), std::end(key), std::begin(cache.key));
        cache.used = true;
        const double scale_x = plan.scale_x.program.number(frame), scale_y = plan.scale_y.program.number(frame);
        const double speed = plan.speed.program.number(frame), cap = plan.cap.program.number(frame);
        const int blur = static_cast<int>(std::clamp(std::floor(plan.blur.program.number(frame)), 0.0, 8.0));
        struct Seed { double x, y, t; };
        std::vector<Seed> seeds;
        seeds.reserve(static_cast<size_t>(count));
        slots_[slot.n] = Value::number(count);
        for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(count); ++i) {
            slots_[slot.i] = Value::number(i);
            frame.index = i;
            for (const auto& [let_slot, program] : plan.lets) slots_[let_slot] = program.eval(frame);
            seeds.push_back({plan.x.program.number(frame), plan.y.program.number(frame), plan.seed_t.program.number(frame)});
        }
        Grid& grid = cache.grid;
        grid.cols = cols;
        grid.rows = rows;
        grid.values.resize(static_cast<size_t>(cols * rows));
        for (long gy = 0; gy < rows; ++gy) {
            const double y = rows > 1 ? gy / double(rows - 1) : 0.0;
            for (long gx = 0; gx < cols; ++gx) {
                const double x = cols > 1 ? gx / double(cols - 1) : 0.0;
                double best = cap;
                for (const auto& seed : seeds)
                    best = std::min(best, seed.t + std::hypot((x - seed.x) * scale_x, (y - seed.y) * scale_y) * speed);
                grid.values[static_cast<size_t>(gy * cols + gx)] = best;
            }
        }
        // 平滑（和旧沉积表一样）：1-4-6-4-1 的核，横竖交替，边上夹住。
        constexpr int weights[]{1, 4, 6, 4, 1};
        std::vector<double> filtered(grid.values.size());
        for (int pass = 0; pass < blur; ++pass) {
            for (long y = 0; y < rows; ++y)
                for (long x = 0; x < cols; ++x) {
                    double sum = 0;
                    for (int offset = -2; offset <= 2; ++offset) {
                        const long px = std::clamp(x + (pass % 2 == 0 ? offset : 0), 0L, cols - 1);
                        const long py = std::clamp(y + (pass % 2 != 0 ? offset : 0), 0L, rows - 1);
                        sum += grid.values[static_cast<size_t>(py * cols + px)] * weights[offset + 2];
                    }
                    filtered[static_cast<size_t>(y * cols + x)] = sum / 16;
                }
            grid.values.swap(filtered);
        }
        grids_.push_back(std::move(cache));
    }
    grids_.erase(std::remove_if(grids_.begin(), grids_.end(), [](const GridCache& cache) { return !cache.used; }),
        grids_.end());
}

const Grid* Painter::grid_for(const Runtime& runtime, const Effect& effect) const {
    // 同组同一份的 field；不在组里的积木读不在组里的 field（第一个）。
    for (const auto& cache : grids_) {
        const Effect& owner = runtime.effects()[cache.effect];
        if (owner.group == effect.group && (effect.group < 0 || owner.copy == effect.copy)) return &cache.grid;
    }
    return nullptr;
}

void Painter::mask(Runtime& runtime, long width, long height, double s, MaskFrame& out, const RowRunner& rows,
    bool allow_gpu) {
    out.cover = out.edge = out.gpu = false;
    out.passes.clear();
    out.px_per_pt = s;
    if (width <= 0 || height <= 0) return;
    prepare_fields(runtime);
    const size_t base_slots = runtime.scope().slot_count();
    const auto& slot = runtime.slot_of();
    for (const auto& instance : runtime.instances()) {
        const Effect& effect = *instance.effect;
        if (effect.type != "mask" || !instance.started) continue;
        const size_t index = static_cast<size_t>(&effect - runtime.effects().data());
        if (index >= plans_.size() || !plans_[index].ok) continue;
        const Plan& plan = plans_[index];
        Frame frame = runtime.frame_for(instance);
        std::copy(runtime.slots(), runtime.slots() + base_slots, slots_.begin());
        frame.slots = slots_.data();
        frame.grid = grid_for(runtime, effect);
        if (effect.when && effect.when->number(frame) == 0) continue;
        const bool ready = plan.ready.present && plan.ready.program.number(frame) != 0;
        const bool want_cover = plan.cover.present && !ready;
        if (!want_cover && !plan.halo.present) continue;
        // 每列 / 每行的局部量先算好存起来，逐像素时只拷进槽位再求 cover。
        const size_t kc = plan.lets.size(), kr = plan.row_lets.size();
        std::vector<Value> columns(static_cast<size_t>(width) * kc), lines(static_cast<size_t>(height) * kr);
        if (plan.halo.present && !out.edge) {
            out.halo.assign(static_cast<size_t>(width), 0.0);
            out.edge = true;
        }
        const auto column_slots = [&](Value* into, long c) {
            into[slot.u] = Value::number(width > 1 ? c / double(width - 1) : 0.0);
            into[slot.x] = Value::number(c / s);
        };
        const auto row_slots = [&](Value* into, long r) {
            into[plan.v] = Value::number(r / double(std::max(1L, height - 1)));
            into[slot.y] = Value::number(r / s);
        };
        for (long c = 0; c < width; ++c) {
            column_slots(slots_.data(), c);
            for (size_t k = 0; k < kc; ++k) {
                slots_[plan.lets[k].first] = plan.lets[k].second.eval(frame);
                columns[static_cast<size_t>(c) * kc + k] = slots_[plan.lets[k].first];
            }
            if (plan.halo.present) {
                const double h = std::clamp(plan.halo.program.number(frame), 0.0, 1.0);
                out.halo[static_cast<size_t>(c)] = std::max(out.halo[static_cast<size_t>(c)], h);
            }
        }
        if (!want_cover) continue;
        for (long r = 0; r < height; ++r) {
            row_slots(slots_.data(), r);
            for (size_t k = 0; k < kr; ++k) {
                slots_[plan.row_lets[k].first] = plan.row_lets[k].second.eval(frame);
                lines[static_cast<size_t>(r) * kr + k] = slots_[plan.row_lets[k].first];
            }
        }
        if (allow_gpu) {
            if (!plan.hlsl_state) {
                // 槽位怎么读：后写的盖过先写的（和下面逐像素的顺序一样：u、x → 列局部量 → v、y → 行局部量）。
                const auto load = [&](std::uint16_t at) -> std::string {
                    for (size_t k = kr; k-- > 0;)
                        if (plan.row_lets[k].first == at) return "fx_data[fx_ro + fx_r * fx_kr + " + std::to_string(k) + "]";
                    if (at == plan.v) return "in_v";
                    if (at == slot.y) return "in_y";
                    for (size_t k = kc; k-- > 0;)
                        if (plan.lets[k].first == at) return "fx_data[fx_co + fx_c * fx_kc + " + std::to_string(k) + "]";
                    if (at == slot.u) return "in_u";
                    if (at == slot.x) return "in_x";
                    return "fx_data[fx_so + " + std::to_string(at) + "]";
                };
                const bool lets_numeric = [&] {
                    for (const auto& let : plan.lets) if (let.second.type() != Type::number) return false;
                    for (const auto& let : plan.row_lets) if (let.second.type() != Type::number) return false;
                    return true;
                }();
                plan.hlsl_state = lets_numeric && plan.cover.program.to_hlsl(load, "m", plan.hlsl_body, plan.hlsl_result) ? 1 : -1;
            }
            if (plan.hlsl_state < 0) return mask(runtime, width, height, s, out, rows, false);
            MaskPass pass;
            pass.body = plan.hlsl_body;
            pass.result = plan.hlsl_result;
            pass.kc = static_cast<std::uint32_t>(kc);
            pass.kr = static_cast<std::uint32_t>(kr);
            pass.seed = frame.seed;
            pass.index = frame.index;
            pass.trigger = frame.trigger;
            pass.shared.resize(slots_.size());
            for (size_t k = 0; k < slots_.size(); ++k) pass.shared[k] = static_cast<float>(slots_[k].v[0]);
            pass.columns.resize(columns.size());
            for (size_t k = 0; k < columns.size(); ++k) pass.columns[k] = static_cast<float>(columns[k].v[0]);
            pass.lines.resize(lines.size());
            for (size_t k = 0; k < lines.size(); ++k) pass.lines[k] = static_cast<float>(lines[k].v[0]);
            out.passes.push_back(std::move(pass));
            out.cover = out.gpu = true;
            out.coverage.clear();
            continue;
        }
        if (!out.cover) {
            out.coverage.assign(static_cast<size_t>(width * height), 1.0);
            out.cover = true;
        }
        const std::vector<Value> shared(slots_.begin(), slots_.end());
        // 按列分给线程、列在外层：每列的局部量（通常比每行的多）只拷一次，逐像素只换 v、y 和每行的量。
        const auto body = [&](int first, int end) {
            std::vector<Value> local = shared;   // 每个线程一份槽位
            Frame mine = frame;
            mine.slots = local.data();
            double* cover = out.coverage.data();
            for (long c = first; c < end; ++c) {
                column_slots(local.data(), c);
                for (size_t k = 0; k < kc; ++k) local[plan.lets[k].first] = columns[static_cast<size_t>(c) * kc + k];
                for (long r = 0; r < height; ++r) {
                    row_slots(local.data(), r);
                    for (size_t k = 0; k < kr; ++k) local[plan.row_lets[k].first] = lines[static_cast<size_t>(r) * kr + k];
                    cover[static_cast<size_t>(r * width + c)] *= std::clamp(plan.cover.program.number(mine), 0.0, 1.0);
                }
            }
        };
        if (rows) rows(static_cast<int>(width), body);
        else body(0, static_cast<int>(width));
    }
}

double Painter::window_opacity(Runtime& runtime) {
    double out = -1;
    const size_t base_slots = runtime.scope().slot_count();
    for (const auto& instance : runtime.instances()) {
        const Effect& effect = *instance.effect;
        if (effect.type != "window" || !instance.started) continue;
        const size_t index = static_cast<size_t>(&effect - runtime.effects().data());
        if (index >= plans_.size() || !plans_[index].ok) continue;
        Frame frame = runtime.frame_for(instance);
        std::copy(runtime.slots(), runtime.slots() + base_slots, slots_.begin());
        frame.slots = slots_.data();
        if (effect.when && effect.when->number(frame) == 0) continue;
        const double opacity = std::clamp(plans_[index].alpha.program.number(frame), 0.0, 1.0);
        out = out < 0 ? opacity : std::min(out, opacity);   // 几个一起作用时取最淡的
    }
    return out;
}

Painter::Projection Painter::project(double z) const {
    // z 的单位是「面板宽度」：z = 1 离得比面板远一倍。太近（z ≤ -0.6）会穿过镜头，截住。
    Projection p;
    if (!std::isfinite(z)) return p;
    z = std::clamp(z, -0.6, 6.0);
    p.scale = 1.0 / (1.0 + z);
    p.blur = 1.0 + 0.6 * std::max(0.0, z);          // 景深：越远越虚
    p.bright = z < 0 ? 1.0 + 0.8 * -z : 1.0;           // 近处更亮
    p.center_x = view_center_x_;
    p.center_y = view_center_y_;
    // 视差：相机移动时，面板平面（z = 0）不动，远处的跟着相机走得少、近处的往反方向。
    p.shift_x = depth_.camera_x * (1.0 - p.scale);
    p.shift_y = depth_.camera_y * (1.0 - p.scale);
    return p;
}

Painter::WindowDepth Painter::window_depth(Runtime& runtime) {
    WindowDepth out;
    const size_t base_slots = runtime.scope().slot_count();
    for (const auto& instance : runtime.instances()) {
        const Effect& effect = *instance.effect;
        if (effect.type != "window" || !instance.started) continue;
        const size_t index = static_cast<size_t>(&effect - runtime.effects().data());
        if (index >= plans_.size() || !plans_[index].ok) continue;
        const Plan& plan = plans_[index];
        if (!plan.tilt_x.present && !plan.tilt_y.present && !plan.bloom.present) continue;
        Frame frame = runtime.frame_for(instance);
        std::copy(runtime.slots(), runtime.slots() + base_slots, slots_.begin());
        frame.slots = slots_.data();
        if (effect.when && effect.when->number(frame) == 0) continue;
        const auto value = [&](const Field& field, double low, double high) {
            const double v = field.program.number(frame);
            return std::isfinite(v) ? std::clamp(v, low, high) : 0.0;
        };
        // 几个一起作用时：倾斜相加、泛光取最强。
        if (plan.tilt_x.present || plan.tilt_y.present) out.has_tilt = true;
        if (plan.tilt_x.present) out.tilt_x = std::clamp(out.tilt_x + value(plan.tilt_x, -60, 60), -60.0, 60.0);
        if (plan.tilt_y.present) out.tilt_y = std::clamp(out.tilt_y + value(plan.tilt_y, -60, 60), -60.0, 60.0);
        if (plan.bloom.present) {
            out.has_bloom = true;
            out.bloom = std::max(out.bloom, value(plan.bloom, 0, 4));
        }
    }
    return out;
}

std::vector<FilterPass> Painter::filter_passes(Runtime& runtime, long height, double s) {
    std::vector<FilterPass> passes;
    const auto px = [&](double pt) { return static_cast<long>(std::lround(pt * s)); };
    const size_t base_slots = runtime.scope().slot_count();
    for (const auto& instance : runtime.instances()) {
        const Effect& effect = *instance.effect;
        if (effect.type != "filter" || !instance.started) continue;
        const size_t index = static_cast<size_t>(&effect - runtime.effects().data());
        if (index >= plans_.size() || !plans_[index].ok) continue;
        const Plan& plan = plans_[index];
        Frame frame = runtime.frame_for(instance);
        std::copy(runtime.slots(), runtime.slots() + base_slots, slots_.begin());
        frame.slots = slots_.data();
        if (effect.when && effect.when->number(frame) == 0) continue;
        const auto number = [&](const Field& field, double fallback = 0) {
            return field.present ? field.program.number(frame) : fallback;
        };
        FilterPass pass;
        if (plan.filter == "scanlines") {
            pass.kind = FilterPass::scanlines;
            pass.unit = std::max(1L, px(number(plan.unit, 1)));
            pass.every = std::max(1L, static_cast<long>(number(plan.every, 3)));
            pass.keep = static_cast<unsigned>(std::clamp(std::lround(number(plan.keep, 0.8125) * 256), 0L, 256L));
        } else if (plan.filter == "band") {
            pass.kind = FilterPass::band;
            pass.center = number(plan.center) * s;
            pass.reach = number(plan.reach) * s;
            if (pass.reach <= 0) continue;
            pass.amount = number(plan.amount);
            pass.edge = number(plan.edge);
            pass.unit = std::max(1L, px(number(plan.unit, 1)));
            pass.tint = to_color(plan.color.program.eval(frame));
        } else if (plan.filter == "tear") {
            pass.kind = FilterPass::tear;
            const double strength = std::clamp(number(plan.strength, 1), 0.0, 1.0);
            pass.split = std::max(0L, px(number(plan.split)));
            if (strength > 0) {
                const double tick = std::clamp(std::floor(number(plan.tick)), 0.0, 4294967295.0);
                std::uint32_t random = instance.seed ^ static_cast<std::uint32_t>((static_cast<std::uint32_t>(tick) + 1u) * 2654435761u);
                const auto next = [&] {
                    random ^= random << 13; random ^= random >> 17; random ^= random << 5;
                    return random;
                };
                const double dpi = s;
                const auto scaled = [&](long v) { return static_cast<long>(std::lround(v * dpi)); };
                pass.band_count = 3 + static_cast<int>(next() % 4);
                for (int i = 0; i < pass.band_count; ++i) {
                    const long h = scaled(2 + static_cast<long>(next() % 11));
                    const long y0 = static_cast<long>(next() % static_cast<std::uint32_t>(std::max(1L, height)));
                    const long magnitude = scaled(3 + static_cast<long>(next() % 13));
                    const long shift = std::lround(magnitude * strength) * ((next() & 1) ? 1 : -1);
                    pass.bands[i] = {y0, std::min<long>(height, y0 + h), shift, static_cast<int>(next() % 3)};
                }
            }
            if (!pass.band_count && !pass.split) continue;
            for (int k = 0; k < 3; ++k) pass.tints[k] = to_color(plan.tints[k].program.eval(frame));
            pass.tint_amount = number(plan.tint, 0.30) * strength;
        } else {
            continue;
        }
        passes.push_back(pass);
    }
    return passes;
}

void Painter::filter(Runtime& runtime, const PixelView& view, double s, const RowRunner& rows) {
    if (!view.pixels || view.width <= 0 || view.height <= 0) return;
    apply_filters(filter_passes(runtime, view.height, s), view, rows);
}

void apply_filters(const std::vector<FilterPass>& passes, const PixelView& view, const RowRunner& rows) {
    if (!view.pixels || view.width <= 0 || view.height <= 0) return;
    const auto run = [&](const std::function<void(int, int)>& body) {
        const int count = static_cast<int>(view.height);
        if (rows) rows(count, body);
        else body(0, count);
    };
    const auto line_of = [&](int y) { return view.pixels + static_cast<size_t>(y + view.top) * view.stride + view.left; };
    const int width = static_cast<int>(view.width);
    for (const FilterPass& pass : passes) {
        if (pass.kind == FilterPass::scanlines) {
            const long unit = pass.unit, every = pass.every;
            const unsigned keep = pass.keep;
            run([&](int first, int end) {
                for (int y = first; y < end; ++y) {
                    if ((y / unit) % every != every - 1) continue;
                    std::uint32_t* line = line_of(y);
                    for (int x = 0; x < width; ++x) {
                        const std::uint32_t p = line[x];
                        if ((p >> 24) < 8) continue;
                        const unsigned r = ((p >> 16) & 255) * keep / 256, g = ((p >> 8) & 255) * keep / 256,
                            b = (p & 255) * keep / 256;
                        line[x] = (p & 0xFF000000u) | (r << 16) | (g << 8) | b;
                    }
                }
            });
        } else if (pass.kind == FilterPass::band) {
            const double center = pass.center, reach = pass.reach, amount = pass.amount, edge = pass.edge;
            const long unit = pass.unit;
            const Color tint = pass.tint;
            run([&](int first, int end) {
                for (int y = first; y < end; ++y) {
                    const double d = std::abs(y - center) / reach;
                    if (d >= 1) continue;
                    double k = amount * (1 - d) * (1 - d);
                    if (y - center > 0 && y - center < unit) k += edge;
                    std::uint32_t* line = line_of(y);
                    for (int x = 0; x < width; ++x) {
                        if ((line[x] >> 24) < 8) continue;
                        line[x] = add_light(line[x], tint.r * k, tint.g * k, tint.b * k);
                    }
                }
            });
        } else {
            const auto* bands = pass.bands;
            const int band_count = pass.band_count;
            const long split = pass.split;
            const Color* tints = pass.tints;
            const double tint_amount = pass.tint_amount;
            run([&](int first, int end) {
                std::vector<std::uint32_t> row(static_cast<size_t>(width));
                for (int y = first; y < end; ++y) {
                    const FilterPass::Band* band = nullptr;
                    for (int i = 0; i < band_count; ++i)
                        if (y >= bands[i].y0 && y < bands[i].y1) band = &bands[i];
                    if (!band && !split) continue;
                    std::uint32_t* line = line_of(y);
                    std::copy(line, line + width, row.begin());
                    const long shift = band ? band->shift : 0;
                    const long spread = band ? split * 2 : split;
                    const auto at = [&](long x) { return row[static_cast<size_t>(std::clamp<long>(x, 0, width - 1))]; };
                    for (int x = 0; x < width; ++x) {
                        if (!(row[static_cast<size_t>(x)] >> 24)) continue;   // 圆角外的透明像素不让错位拖出去
                        const std::uint32_t red = at(x - shift + spread), green = at(x - shift), blue = at(x - shift - spread);
                        const unsigned r = (red >> 16) & 255, g = (green >> 8) & 255, b = blue & 255;
                        const unsigned a = std::max({red >> 24, green >> 24, blue >> 24, r, g, b});
                        line[x] = (a << 24) | (r << 16) | (g << 8) | b;
                    }
                    if (band) {
                        const Color tint = tints[band->tint];
                        for (int x = 0; x < width; ++x) {
                            if (!(line[x] >> 24)) continue;
                            line[x] = add_light(line[x], tint.r * tint_amount, tint.g * tint_amount, tint.b * tint_amount);
                        }
                    }
                }
            });
        }
    }
}

TextFx Painter::text_fx(Runtime& runtime, size_t candidate, size_t count, size_t glyphs, size_t focused, size_t hovered) {
    TextFx out;
    const size_t base_slots = runtime.scope().slot_count();
    for (const auto& instance : runtime.instances()) {
        const Effect& effect = *instance.effect;
        if (effect.type != "text_fx" || !instance.started) continue;
        const size_t index = static_cast<size_t>(&effect - runtime.effects().data());
        if (index >= plans_.size() || !plans_[index].ok) continue;
        const Plan& plan = plans_[index];
        const bool hit = plan.target == "all" || (plan.target == "focused" && candidate == focused)
            || (plan.target == "hovered" && candidate == hovered) || plan.target == std::to_string(candidate);
        if (!hit) continue;
        Frame frame = runtime.frame_for(instance);
        std::copy(runtime.slots(), runtime.slots() + base_slots, slots_.begin());
        frame.slots = slots_.data();
        const auto& slot = runtime.slot_of();
        slots_[slot.i] = Value::number(double(candidate));
        slots_[slot.n] = Value::number(double(count));
        slots_[plan.glyphs] = Value::number(double(glyphs));
        frame.index = static_cast<std::uint32_t>(candidate);
        if (effect.when && effect.when->number(frame) == 0) continue;
        const double shown = std::clamp(std::floor(plan.revealed.program.number(frame)), 0.0, double(glyphs));
        out.revealed = static_cast<size_t>(shown);
        out.garbled = out.revealed < glyphs;
        const double roll = std::clamp(std::floor(plan.flicker.program.number(frame)), 0.0, 4294967295.0);
        out.flicker = static_cast<std::uint32_t>(roll) * 2654435761u ^ instance.seed ^ static_cast<std::uint32_t>(candidate * 40503u);
        out.color = to_color(plan.color.program.eval(frame));
    }
    return out;
}

void Painter::paint(Runtime& runtime, Layer layer, Canvas& canvas, double s, long left, long top) {
    // 透视的中心：面板中心（这一层画的时候宿主给的面板原点 + 面板大小）。
    view_center_x_ = double(left) + (runtime.layout().panel.x + runtime.layout().panel.w / 2) * s;
    view_center_y_ = double(top) + (runtime.layout().panel.y + runtime.layout().panel.h / 2) * s;
    particles_drawn_ = 0;
    lights_.clear();
    prepare_fields(runtime);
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
        frame.grid = grid_for(runtime, effect);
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
        // 形状、贴图的 let：每个实例每帧求一次（粒子是每个粒子求一次，在下面）。
        if (effect.type == "shape" || effect.type == "image") {
            for (const auto& [let_slot, program] : plan.lets) slots_[let_slot] = program.eval(frame);
        } else if (plan.clipped && effect.type == "particles") {
            // 粒子的 clip 可以引用 let：按 i = 0 先求一遍（和 count 一样）。
            slots_[runtime.slot_of().i] = Value::number(0);
            slots_[runtime.slot_of().n] = Value::number(0);
            frame.index = 0;
            for (const auto& [let_slot, program] : plan.lets) slots_[let_slot] = program.eval(frame);
        }
        // clip：画之前压一个裁剪矩形，这一轮结束时弹出（各分支里的 continue 也会弹）。
        struct ClipGuard {
            Canvas* canvas = nullptr;
            ~ClipGuard() { if (canvas) canvas->pop_clip(); }
        } clip_guard;
        if (plan.clipped) {
            const PixelRect area{left + px(number(plan.clip_x)), top + px(number(plan.clip_y)), 0, 0};
            const PixelRect clip{area.left, area.top, area.left + px(number(plan.clip_w)), area.top + px(number(plan.clip_h))};
            if (clip.width() <= 0 || clip.height() <= 0) continue;
            canvas.push_clip(clip);
            clip_guard.canvas = &canvas;
        }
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
            else if (plan.kind == "oval") canvas.stroke_oval(rect, width, color);
        } else if (effect.type == "wash") {
            const PixelRect area = anchor_rect();
            const long width = area.width(), height = area.height();
            if (width < 16 || height < 8) continue;
            // limit 在第 0 行求（面板坐标的点）；液面本身逐行求。
            slots_[plan.row] = Value::number(0);
            for (const auto& [let_slot, program] : plan.lets) slots_[let_slot] = program.eval(frame);
            const long right = std::min(area.right, left + px(number(plan.limit)));
            const long span = right - area.left;
            if (span < 2) continue;
            const double decay = std::max(1e-6, number(plan.decay, 8) * s);
            const double base = number(plan.base_alpha), gain = number(plan.gain, 1), lip = double(px(number(plan.lip)));
            const double lip_alpha = number(plan.lip_alpha), cap = number(plan.cap, 1), gamma = number(plan.gamma, 1);
            const Color cool = to_color(plan.cool.program.eval(frame)), hot = to_color(plan.hot.program.eval(frame));
            const auto blend = [](std::uint8_t a, std::uint8_t b, double k) {
                return static_cast<unsigned>(std::lround(a + (b - a) * k));
            };
            std::vector<std::uint32_t> sheet(static_cast<size_t>(span) * height);
            for (long y = 0; y < height; ++y) {
                slots_[plan.row] = Value::number(double(y) / s);
                for (const auto& [let_slot, program] : plan.lets) slots_[let_slot] = program.eval(frame);
                const double front = double(left) + number(plan.front) * s;
                const double weight = number(plan.weight, 1) * opacity;
                std::uint32_t* line = sheet.data() + static_cast<size_t>(y) * span;
                for (long x = 0; x < span; ++x) {
                    const double dist = front - double(area.left + x);
                    if (dist < 0) continue;
                    const double k = std::exp(-dist / decay);
                    double alpha = (base + gain * k) * weight;
                    if (dist < lip) alpha += lip_alpha * weight;
                    alpha = std::min(cap, std::max(0.0, alpha));
                    const unsigned a = static_cast<unsigned>(255 * alpha);
                    const double heat = std::pow(k, gamma);
                    const unsigned r = blend(cool.r, hot.r, heat), g = blend(cool.g, hot.g, heat), b = blend(cool.b, hot.b, heat);
                    line[x] = (a << 24) | ((r * a / 255) << 16) | ((g * a / 255) << 8) | (b * a / 255);
                }
            }
            canvas.blend_pixels(sheet, span, height, area.left, area.top);
        } else if (effect.type == "trace") {
            const auto get = [&](const char* suffix) {
                const auto* entry = plan.scope.find(plan.along + suffix);
                return entry ? slots_[entry->slot].num() : 0.0;
            };
            const long inset = px(number(plan.path_inset));
            PixelRect bounds{left + px(get(".x")), top + px(get(".y")), 0, 0};
            bounds.right = bounds.left + px(get(".w")) - inset;
            bounds.bottom = bounds.top + px(get(".h")) - inset;
            bounds.left += inset;
            bounds.top += inset;
            const auto outline = polygon_path(bounds, px(number(plan.path_corner)));
            const double total = polygon_length(outline);
            const double from = std::clamp(number(plan.from), 0.0, 1.0), to = std::clamp(number(plan.to, 1), 0.0, 1.0);
            const auto points = sub_path(outline, total * from, total * to);
            if (points.size() < 2) continue;
            for (const auto& stroke : plan.strokes) {
                const long width = px(number(stroke.width, 1));
                const Color color = faded(stroke.color.program.eval(frame), opacity);
                if (width > 0 && color.a) canvas.polyline(points, width, color);
            }
        } else if (effect.type == "particles") {
            const auto& slot = runtime.slot_of();
            // count 可以引用 let：先按 i = 0 求一遍 let（面板宽这类每帧不变的量就有了）。
            slots_[slot.i] = Value::number(0);
            slots_[slot.n] = Value::number(0);
            frame.index = 0;
            for (const auto& [let_slot, program] : plan.lets) slots_[let_slot] = program.eval(frame);
            const double wanted = std::floor(std::clamp(number(plan.count), 0.0, double(max_particles_per_frame)));
            const auto count = static_cast<std::uint32_t>(
                std::min<double>(wanted, double(max_particles_per_frame - particles_drawn_)));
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
                if (plan.kind == "light") {
                    const double intensity = std::clamp(number(plan.alpha, 1), 0.0, 1.0) * opacity;
                    if (intensity <= 0) continue;
                    Light light;
                    const auto at = [&](const Field& field, const Field& fallback, long origin) {
                        return static_cast<float>(origin + number(field.present ? field : fallback) * s);
                    };
                    light.head_x = at(plan.x, plan.x, left);
                    light.head_y = at(plan.y, plan.y, top);
                    light.mid_x = at(plan.mid_x, plan.x, left);
                    light.mid_y = at(plan.mid_y, plan.y, top);
                    light.tail_x = at(plan.tail_x, plan.x, left);
                    light.tail_y = at(plan.tail_y, plan.y, top);
                    light.radius = static_cast<float>(number(plan.size, 1) * s);
                    light.intensity = static_cast<float>(intensity);
                    if (depth_.on && plan.z.present) {
                        // 透视：z = 0 在面板平面上，z > 0 往里（远）、z < 0 往外（近）。远处的光点小、虚（半径放大、亮度按面积摊薄）。
                        const Projection p = project(number(plan.z));
                        for (auto [px_, py_] : {std::pair<float*, float*>{&light.head_x, &light.head_y},
                                 {&light.mid_x, &light.mid_y}, {&light.tail_x, &light.tail_y}}) {
                            *px_ = static_cast<float>(p.x(*px_));
                            *py_ = static_cast<float>(p.y(*py_));
                        }
                        light.radius = static_cast<float>(light.radius * p.scale * p.blur);
                        light.intensity = static_cast<float>(std::min(1.0, light.intensity * p.bright / (p.blur * p.blur)));
                        if (light.intensity <= 0.002f) continue;
                    }
                    light.leading = number(plan.leading) != 0;
                    light.tone = static_cast<std::uint8_t>(std::clamp(number(plan.tone), 0.0, 3.0));
                    lights_.push_back(light);
                    ++particles_drawn_;
                    continue;
                }
                // 3D 模拟（极致档以上、粒子写了 z）：整个粒子（主点、光晕、附加矩形）按同一个透视变换，远处变暗。
                const bool deep = depth_.on && plan.z.present;
                const Projection projected = deep ? project(number(plan.z)) : Projection{};
                const double alpha = std::clamp(number(plan.alpha, 1), 0.0, 1.0) * opacity
                    * (deep ? std::min(1.0, projected.bright / projected.blur) : 1.0);
                if (alpha <= 0.03) continue;
                const long size = px(number(plan.size, 1));
                long width = plan.w.present ? px(number(plan.w)) : size;
                long height = plan.h.present ? px(number(plan.h)) : size;
                long x = left + px(number(plan.x));
                long y = top + px(number(plan.y));
                const auto place = [&](long& at_x, long& at_y, long& w, long& h) {
                    if (!deep) return;
                    at_x = std::lround(projected.x(double(at_x)));
                    at_y = std::lround(projected.y(double(at_y)));
                    if (w > 0) w = std::max(1L, std::lround(w * projected.scale));
                    if (h > 0) h = std::max(1L, std::lround(h * projected.scale));
                };
                place(x, y, width, height);
                // 主点为空（宽高 ≤ 0 或全透明）时照样画 parts：一个粒子可以只由几块附加矩形组成。
                const bool visible = width > 0 && height > 0;
                if (visible && plan.halo_color.present) {
                    long reach = px(number(plan.halo_radius, 1));
                    if (deep) reach = std::lround(reach * projected.scale * projected.blur);
                    const Color halo = faded(plan.halo_color.program.eval(frame), alpha);
                    if (reach > 0 && halo.a) {
                        const PixelRect glow{x - reach, y - reach, x + width + reach, y + height + reach};
                        if (plan.kind == "circle") canvas.fill_ellipse(glow, halo);
                        else canvas.fill_rect(glow, halo);
                    }
                }
                const Color color = visible ? faded(plan.color.program.eval(frame), alpha) : Color{0, 0, 0, 0};
                if (color.a) {
                    const PixelRect dot{x, y, x + width, y + height};
                    if (plan.kind == "circle") canvas.fill_ellipse(dot, color);
                    else canvas.fill_rect(dot, color);
                } else if (plan.parts.empty()) {
                    continue;
                }
                ++particles_drawn_;
                for (const auto& part : plan.parts) {
                    if (part.when.program.number(frame) == 0) continue;
                    long px_x = left + px(number(part.x)), px_y = top + px(number(part.y));
                    long part_w = px(number(part.w, 1)), part_h = px(number(part.h, 1));
                    place(px_x, px_y, part_w, part_h);
                    const PixelRect piece{px_x, px_y, px_x + part_w, px_y + part_h};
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
    if (!lights_.empty()) canvas.draw_lights(lights_);
}

}  // namespace openime::fx
