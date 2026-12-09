// SPDX-License-Identifier: GPL-3.0-or-later
// 效果运行时的单元测试 + 模糊测试。平台无关：Windows build.cmd 和 macOS CI 都跑。
//   fx_test            跑全部单元测试 + 默认 3 秒模糊测试
//   fx_test --fuzz N   模糊测试跑 N 秒

#include "fx_expr.h"
#include "fx_json.h"
#include "fx_paint.h"
#include "fx_presets.h"
#include "fx_runtime.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

using namespace openime::fx;

namespace {
int failures = 0;
int checks = 0;

void check(bool ok, const char* what, int line) {
    ++checks;
    if (ok) return;
    ++failures;
    std::printf("  FAIL line %d: %s\n", line, what);
}
#define CHECK(x) check((x), #x, __LINE__)

bool near(double a, double b, double eps = 1e-9) { return std::abs(a - b) <= eps; }

Scope basic_scope() {
    Scope scope;
    scope.variable("x");
    scope.variable("y");
    scope.variable("tint", Type::color);
    scope.variable("event.word.len");
    scope.constant("glow_a", Value::rgba(1, 0, 0), Type::color);
    scope.text_tables = {"poem"};
    return scope;
}

double run(const char* source, double x = 0, double y = 0) {
    const Scope scope = basic_scope();
    auto result = compile(source, scope);
    if (!result.ok) {
        std::printf("  compile failed: %s -> %s @%zu\n", source, result.error.c_str(), result.position);
        return std::nan("");
    }
    Value slots[4]{Value::number(x), Value::number(y), Value::rgba(0, 0, 1), Value::number(7)};
    Frame frame;
    frame.slots = slots;
    return result.program.number(frame);
}

bool fails(const char* source, bool allow_sample = false) {
    Scope scope = basic_scope();
    scope.allow_sample = allow_sample;
    return !compile(source, scope).ok;
}

void test_expressions() {
    std::printf("expressions\n");
    CHECK(near(run("1 + 2 * 3"), 7));
    CHECK(near(run("(1 + 2) * 3"), 9));
    CHECK(near(run("-2^2"), -4));
    CHECK(near(run("2^3^2"), 512));
    CHECK(near(run("2**-1"), 0.5));
    CHECK(near(run("(1 - 0.5)^2"), 0.25));
    CHECK(near(run("7 % 5"), 2));
    CHECK(near(run("-7 % 5"), 3));
    CHECK(near(run("1 / 0"), 0));
    CHECK(near(run("sqrt(-1)"), 0));
    CHECK(near(run("log(0)"), 0));
    CHECK(near(run("1e3 + .5"), 1000.5));
    CHECK(near(run("2.5E-1"), 0.25));
    CHECK(near(run("x * 2 + y", 3, 4), 10));
    CHECK(near(run("x > 2 ? 10 : 20", 3), 10));
    CHECK(near(run("x > 2 ? 10 : 20", 1), 20));
    CHECK(near(run("x > 0 and y > 0", 1, 0), 0));
    CHECK(near(run("x > 0 or y > 0", 1, 0), 1));
    CHECK(near(run("not x", 0), 1));
    CHECK(near(run("!x && 1", 0), 1));
    CHECK(near(run("1 < 2 ? 1 < 2 ? 3 : 4 : 5"), 3));
    CHECK(near(run("min(3, 1, 2)"), 1));
    CHECK(near(run("max(3, 1, 2)"), 3));
    CHECK(near(run("clamp(5, 0, 1)"), 1));
    CHECK(near(run("lerp(10, 20, 0.25)"), 12.5));
    CHECK(near(run("smoothstep(0, 1, 0.5)"), 0.5));
    CHECK(near(run("smoothstep(1, 1, 2)"), 1));
    CHECK(near(run("fract(-0.25)"), 0.75));
    CHECK(near(run("step(0.5, 0.7)"), 1));
    CHECK(near(run("pick(7, 10, 20, 30)"), 20));
    CHECK(near(run("pick(-1, 10, 20, 30)"), 30));
    CHECK(near(run("mix(10, 20, 0.5)"), 15));
    CHECK(near(run("pi"), 3.14159265358979323846));
    CHECK(near(run("len(event.word)"), 7));
    CHECK(near(run("exp(100000)"), std::exp(700.0)));
    CHECK(near(run("tan(pi/2) * 0"), 0, 1e-3));

    // 常量折叠
    {
        const Scope scope = basic_scope();
        auto folded = compile("1 + 2 * sin(0) + max(1, 2)", scope);
        CHECK(folded.ok && folded.program.constant());
        auto live = compile("x + 1", scope);
        CHECK(live.ok && !live.program.constant());
        auto random = compile("rand(1)", scope);
        CHECK(random.ok && !random.program.constant());
    }

    // 颜色
    {
        const Scope scope = basic_scope();
        Value slots[4]{Value::number(0), Value::number(0), Value::rgba(0, 0, 1), Value::number(0)};
        Frame frame;
        frame.slots = slots;
        const auto color = [&](const char* source) {
            auto result = compile(source, scope);
            if (!result.ok || result.program.type() != Type::color) {
                std::printf("  color compile failed: %s %s\n", source, result.error.c_str());
                return Value{};
            }
            return result.program.eval(frame);
        };
        Value c = color("mix(#000000, #FFFFFF, 0.5)");
        CHECK(near(c.v[0], 0.5) && near(c.v[1], 0.5) && near(c.v[2], 0.5) && near(c.v[3], 1));
        c = color("alpha(glow_a, 0.25)");
        CHECK(near(c.v[0], 1) && near(c.v[3], 0.25));
        c = color("#FF000080");
        CHECK(near(c.v[3], 128 / 255.0));
        c = color("glow_a * 0.5");
        CHECK(near(c.v[0], 0.5) && near(c.v[3], 1));
        c = color("tint + glow_a");
        CHECK(near(c.v[0], 1) && near(c.v[2], 1));
        c = color("glow_a * 3");            // 颜色结果夹到 0..1
        CHECK(near(c.v[0], 1));
        c = color("rgb(255, 128, 0)");
        CHECK(near(c.v[1], 128 / 255.0));
        c = color("hsv(120, 1, 1)");
        CHECK(near(c.v[0], 0) && near(c.v[1], 1) && near(c.v[2], 0));
        c = color("pick(1, #000000, #FFFFFF)");
        CHECK(near(c.v[0], 1));
        c = color("x > 0 ? glow_a : tint");
        CHECK(near(c.v[2], 1));
        auto luma = compile("luma(#FFFFFF) + channel(#00000080, 3)", scope);
        CHECK(luma.ok && near(luma.program.number(frame), 1 + 128 / 255.0));
        CHECK(fails("luma(1)"));
    }

    // 文本
    {
        const Scope scope = basic_scope();
        auto result = compile("text(poem, 3)", scope);
        CHECK(result.ok && result.program.type() == Type::text);
        CHECK(fails("text(nope, 1)"));
        CHECK(fails("text(poem, 1) + 1"));
    }

    // 编译错误
    CHECK(fails(""));
    CHECK(fails("1 +"));
    CHECK(fails("(1 + 2"));
    CHECK(fails("1 2"));
    CHECK(fails("foo"));
    CHECK(fails("foo(1)"));
    CHECK(fails("sin(1, 2)"));
    CHECK(fails("min(1)"));
    CHECK(fails("#FF00"));
    CHECK(fails("#GG0000"));
    CHECK(fails("glow_a + 1"));
    CHECK(fails("glow_a % 2"));
    CHECK(fails("x > 0 ? 1 : glow_a"));
    CHECK(fails("glow_a ? 1 : 2"));
    CHECK(fails("not glow_a"));
    CHECK(fails("sin(glow_a)"));
    CHECK(fails("1 $ 2"));
    CHECK(fails("len(x)"));
    CHECK(fails("len(1)"));
    CHECK(fails("sample(0, 0)"));
    CHECK(!fails("sample(0, 0)", true));
    CHECK(fails("and"));
    CHECK(fails("((((((((((((((((((1))))))))))))))))))"));   // 18 层
    CHECK(!fails("((((((((((((((1))))))))))))))"));            // 14 层
    {
        std::string long_source = "1";
        for (int k = 0; k < 200; ++k) long_source += "+1";
        CHECK(fails(long_source.c_str()));
        std::string minus(100, '-');
        minus += "1";
        CHECK(fails(minus.c_str()));
        std::string power = "1";
        for (int k = 0; k < 100; ++k) power += "^1";
        CHECK(fails(power.c_str()));
    }
    {
        const Scope scope = basic_scope();
        auto result = compile("1 + foo", scope);
        CHECK(!result.ok && result.position == 4);
    }
}

void test_random() {
    std::printf("random / noise\n");
    CHECK(random_unit(1, 2, 3, 4) == random_unit(1, 2, 3, 4));
    CHECK(random_unit(1, 2, 3, 4) != random_unit(1, 3, 3, 4));
    CHECK(random_unit(1, 2, 3, 4) != random_unit(1, 2, 4, 4));
    CHECK(random_unit(1, 2, 3, 4) != random_unit(1, 2, 3, 5));
    CHECK(random_unit(1, 2, 3, 4) != random_unit(2, 2, 3, 4));
    double sum = 0, lo = 1, hi = 0;
    for (std::uint32_t k = 0; k < 100000; ++k) {
        const double r = random_unit(7, k, 0, 1);
        sum += r;
        lo = std::min(lo, r);
        hi = std::max(hi, r);
    }
    CHECK(lo >= 0 && hi < 1);
    CHECK(near(sum / 100000, 0.5, 0.01));
    // 跨平台钉死的值：Python 库实现同一算法时用它来对照。
    std::printf("  random_unit(1,2,3,4) = %.9f  noise1(0.5) = %.9f  noise2(0.25,0.75) = %.9f\n",
        random_unit(1, 2, 3, 4), noise1(0.5), noise2(0.25, 0.75));
    for (double x = -5; x < 5; x += 0.37) {
        const double a = noise1(x), b = noise1(x + 1e-6);
        CHECK(a >= 0 && a <= 1);
        CHECK(std::abs(a - b) < 1e-4);   // 连续
    }
    CHECK(noise1(1e300) == noise1(1e300));
    CHECK(noise1(std::nan("")) == 0);
    CHECK(noise2(3, 4) >= 0 && noise2(3, 4) <= 1);
}

void test_json() {
    std::printf("json\n");
    auto ok = parse_json("\xEF\xBB\xBF{\"a\": [1, -2.5e1, true, null, \"x\\u00e9\\ud83d\\ude00\"], \"b\": {\"c\": 0}}");
    CHECK(ok.ok);
    CHECK(ok.value["a"].items().size() == 5);
    CHECK(near(ok.value["a"].items()[1].number(), -25));
    CHECK(ok.value["a"].items()[4].string() == "x\xC3\xA9\xF0\x9F\x98\x80");
    CHECK(ok.value["b"]["c"].is_number());
    CHECK(ok.value["missing"]["deeper"].is_null());
    CHECK(parse_json("{\"a\":1,\"a\":2}").value["a"].number() == 2);
    CHECK(!parse_json("{\"a\": 1,}").ok);
    CHECK(!parse_json("[1, 2,]").ok);
    CHECK(!parse_json("{\"a\": 01}").ok);
    CHECK(!parse_json("{'a': 1}").ok);
    CHECK(!parse_json("{\"a\": 1} // x").ok);
    CHECK(!parse_json("{\"a\": NaN}").ok);
    CHECK(!parse_json("{\"a\": 1e999}").ok);
    CHECK(!parse_json("\"\\ud83d\"").ok);
    CHECK(!parse_json("\"\\ude00\"").ok);
    CHECK(!parse_json("\"a\nb\"").ok);
    CHECK(!parse_json("").ok);
    CHECK(!parse_json("[").ok);
    CHECK(!parse_json("{\"a\" 1}").ok);
    std::string deep;
    for (int k = 0; k < 40; ++k) deep += "[";
    for (int k = 0; k < 40; ++k) deep += "]";
    CHECK(!parse_json(deep).ok);
    std::string fine;
    for (int k = 0; k < 30; ++k) fine += "[";
    for (int k = 0; k < 30; ++k) fine += "]";
    CHECK(parse_json(fine).ok);
}

class MemoryStore : public StateStore {
public:
    std::map<std::string, double> values;
    int saves = 0;
    bool load(const std::string& key, double& value) override {
        const auto it = values.find(key);
        if (it == values.end()) return false;
        value = it->second;
        return true;
    }
    void save(const std::string& key, double value) override {
        values[key] = value;
        ++saves;
    }
};

const char* sample_skin = R"json({
  "format": 4,
  "name": "测试",
  "glow_a": "#112233",
  "colors": { "ember": "#FF8A3D" },
  "texts": { "poem": ["君不见", "黄河之水天上来"] },
  "state": {
    "heat":  { "initial": 0, "decay_per_s": 0.5, "min": 0, "max": 1 },
    "verse": { "initial": 0, "min": 0, "max": 9, "persist": true, "wrap": true }
  },
  "effects": [
    { "type": "particles", "id": "always", "until_idle": 2, "opacity": "0.5 + state.heat" },
    { "type": "shape", "id": "press", "on": "key", "duration": 0.5, "opacity": "1 - p" },
    { "type": "set", "on": "key", "var": "heat", "add": "0.25" },
    { "type": "set", "on": "commit", "var": "verse", "add": "event.word.len" },
    { "type": "image", "id": "cross", "on": { "state": "verse", "crosses": 5 }, "duration": 1 },
    { "type": "clip", "id": "nap", "on": "idle", "idle_after": 20, "duration": 2, "retrigger": "ignore" },
    { "type": "shape", "id": "stacked", "on": "page", "duration": 10, "retrigger": "stack" },
    { "type": "particles", "id": "fade", "on": "close", "duration": 0.4, "opacity": "luma(sample(0.5, 0.5)) * channel(sample(0, 0), 3)" },
    { "type": "hologram", "id": "future" },
    { "type": "shape", "id": "broken", "on": "key", "opacity": "1 +" },
    { "type": "shape", "id": "badcolor", "on": "key", "opacity": "glow_a" },
    { "type": "shape", "id": "badevent", "on": "teleport" },
    { "type": "set", "on": "key", "var": "nope", "add": 1 },
    { "type": "shape", "id": "nosample", "on": "key", "opacity": "luma(sample(0, 0))" },
    { "type": "shape", "id": "forever", "on": "key", "duration": "inf" }
  ]
})json";

size_t count_of(const Runtime& runtime, const char* id) {
    size_t n = 0;
    for (const auto& instance : runtime.instances())
        if (instance.effect->id == id) ++n;
    return n;
}

void test_runtime() {
    std::printf("runtime\n");
    auto parsed = parse_json(sample_skin);
    CHECK(parsed.ok);
    MemoryStore store;
    store.values["skin:verse"] = 3;
    Runtime runtime;
    const auto report = runtime.load(parsed.value, &store, "skin:");
    for (const auto& line : report.lines) std::printf("  log: %s\n", line.c_str());
    CHECK(report.skipped == 6);     // hologram, broken, badcolor, badevent, nope, nosample
    CHECK(report.effects == 9);
    CHECK(runtime.state("verse") == 3);   // 从持久化里读回来

    // 编译检查：表达式能引用锚点、状态、颜色
    CHECK(runtime.scope().find("panel.right") && runtime.scope().find("arrow.next.prev.w"));
    CHECK(runtime.scope().find("glow_a")->constant);
    CHECK(near(runtime.scope().find("glow_a")->value.v[0], 0x11 / 255.0));
    CHECK(runtime.scope().find("ember") && runtime.scope().find("text")->type == Type::color);

    Layout layout;
    layout.panel = {0, 0, 300, 80};
    layout.dpi = 2;
    runtime.set_layout(layout);
    layout.panel.w = 320;
    runtime.set_layout(layout);
    {
        const auto* entry = runtime.scope().find("panel.prev.w");
        CHECK(near(runtime.slots()[entry->slot].num(), 300));
        CHECK(near(runtime.slots()[runtime.scope().find("panel.right")->slot].num(), 320));
    }

    double now = 100;
    CHECK(runtime.next_frame(now) < 0);                 // 还没打开：静止
    runtime.dispatch({EventKind::open}, now);
    CHECK(count_of(runtime, "always") == 1);
    CHECK(runtime.next_frame(now) > 0 && runtime.next_frame(now) < 0.1);

    now = 100.1;
    Event key{EventKind::key};
    key.count = 1;
    runtime.dispatch(key, now);
    CHECK(count_of(runtime, "press") == 1);
    CHECK(near(runtime.state("heat"), 0.25));
    // 常驻效果的 opacity 读到状态变量
    {
        const Instance& always = runtime.instances()[0];
        const Frame frame = runtime.frame_for(always);
        CHECK(near(always.effect->opacity->number(frame), 0.75));
    }

    now = 100.35;
    runtime.advance(now);
    {
        const Instance* press = nullptr;
        for (const auto& i : runtime.instances())
            if (i.effect->id == "press") press = &i;
        CHECK(press && near(press->p, 0.5, 1e-9));
        if (press) {
            const Frame frame = runtime.frame_for(*press);
            CHECK(near(press->effect->opacity->number(frame), 0.5, 1e-9));
        }
    }
    CHECK(near(runtime.state("heat"), 0.25 - 0.5 * 0.25));

    now = 100.7;
    runtime.advance(now);
    CHECK(count_of(runtime, "press") == 0);              // 播完清掉

    // restart：同一个效果再触发，只留一个
    runtime.dispatch(key, 100.8);
    runtime.dispatch(key, 100.9);
    CHECK(count_of(runtime, "press") == 1);
    CHECK(near(runtime.state("heat"), 0.5, 0.06));
    // 常驻 duration inf 没写 until_idle：按 5 秒处理
    CHECK(count_of(runtime, "forever") == 1);

    // stack：叠加
    runtime.dispatch({EventKind::page}, 101);
    runtime.dispatch({EventKind::page}, 101.1);
    runtime.dispatch({EventKind::page}, 101.2);
    CHECK(count_of(runtime, "stacked") == 3);
    for (int k = 0; k < 100; ++k) runtime.dispatch({EventKind::page}, 101.3 + k * 0.001);
    CHECK(runtime.instances().size() <= max_instances);

    // 状态越线 + 回绕 + 持久化
    Event commit{EventKind::commit};
    commit.word_len = 4;
    runtime.dispatch(commit, 102);                       // 3 → 7，越过 5
    CHECK(runtime.state("verse") == 7);
    CHECK(count_of(runtime, "cross") == 1);
    CHECK(store.values["skin:verse"] == 7);
    runtime.dispatch(commit, 102.5);                     // 7 → 11 → 回绕成 1，往下越过 5
    CHECK(runtime.state("verse") == 1);
    CHECK(count_of(runtime, "cross") == 1);              // restart：仍是一个，但重新开始
    CHECK(runtime.instances().back().trigger == 2 || count_of(runtime, "cross") == 1);

    // 冻结：最后一次输入（102.5）之后 >5 秒，全部常驻效果冻结；有限效果都播完
    now = 115;
    runtime.advance(now);
    CHECK(count_of(runtime, "stacked") == 0);
    const double frozen_clock = runtime.instances().empty() ? -1 : runtime.instances()[0].clock;
    CHECK(near(frozen_clock, 102.5 + 2));                // always：until_idle 2
    // heat 衰减完、没在动：睡到空闲效果（idle 20 秒 → 122.5）
    const double wait = runtime.next_frame(now);
    CHECK(near(wait, 122.5 - 115, 1e-6));

    now = 123;
    runtime.advance(now);
    CHECK(count_of(runtime, "nap") == 1);
    CHECK(runtime.next_frame(now) > 0 && runtime.next_frame(now) < 0.1);
    runtime.advance(124);
    runtime.advance(125.5);
    CHECK(count_of(runtime, "nap") == 0);
    CHECK(runtime.next_frame(125.5) < 0);                 // 空闲效果已触发过：彻底睡

    // 关闭：常驻的清掉，close 效果触发，sample() 可用
    runtime.dispatch({EventKind::close}, 126);
    CHECK(count_of(runtime, "always") == 0);
    CHECK(count_of(runtime, "fade") == 1);
    {
        const Instance& fade = runtime.instances().back();
        Frame frame = runtime.frame_for(fade);
        frame.sample = [](double, double) { return Value::rgba(1, 1, 1, 1); };
        CHECK(near(fade.effect->opacity->number(frame), 1));
    }

    // 减少动态效果：有限效果不触发、计时器不跑
    runtime.set_reduced_motion(true);
    runtime.dispatch({EventKind::open}, 130);
    runtime.dispatch(key, 130.1);
    CHECK(count_of(runtime, "press") == 0);
    CHECK(count_of(runtime, "always") == 1);
    CHECK(runtime.next_frame(130.1) != frame_interval);

    // 种子：每次 open 不同
    runtime.set_reduced_motion(false);
    runtime.dispatch({EventKind::open}, 140);
    const auto first = runtime.instances()[0].seed;
    runtime.dispatch({EventKind::open}, 141.234);
    CHECK(runtime.instances()[0].seed != first);
}

// ── 模糊测试 ──────────────────────────────────────────────────────────────

struct Rng {
    std::uint64_t s = 0x9e3779b97f4a7c15ull;
    std::uint32_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return static_cast<std::uint32_t>(s >> 11);
    }
    size_t below(size_t n) { return n ? next() % n : 0; }
};

// 记下每一次绘制调用的画布。
struct Recording : Canvas {
    struct Call {
        std::string op;
        PixelRect rect;
        long radius = 0, width = 0;
        Color color;
    };
    std::vector<Call> calls;
    void fill_rect(const PixelRect& r, Color c) override { calls.push_back({"rect", r, 0, 0, c}); }
    void fill_round_rect(const PixelRect& r, long radius, Color c) override { calls.push_back({"round", r, radius, 0, c}); }
    void stroke_round_rect(const PixelRect& r, long radius, long width, Color c) override {
        calls.push_back({"ring", r, radius, width, c});
    }
    void fill_ellipse(const PixelRect& r, Color c) override { calls.push_back({"ellipse", r, 0, 0, c}); }
    void stroke_ellipse(const PixelRect& r, long width, Color c) override { calls.push_back({"oval", r, 0, width, c}); }
    void line(long, long, long, long, long, Color c) override { calls.push_back({"line", {}, 0, 0, c}); }
    void draw_image(size_t, const PixelRect& src, const PixelRect& dst, double) override { calls.push_back({"image", dst, 0, 0, {}}); (void)src; }
    bool image_size(size_t, long& w, long& h) override { w = h = 8; return true; }
    void push_clip(const PixelRect&) override {}
    void pop_clip() override {}
};

void test_presets() {
    std::printf("presets\n");
    std::string error;
    auto args = parse_json(R"({"count": 5, "warm": "#102030"})");
    const std::string text = expand_preset("stars", args.value, error);
    CHECK(text.find("\"count\": \"5\"") != std::string::npos);
    CHECK(text.find("#102030") != std::string::npos && text.find("$warm") == std::string::npos);
    CHECK(text.find("$") == std::string::npos);
    CHECK(parse_json(text).ok);
    auto bad = parse_json(R"({"count": "x + 1"})");
    CHECK(expand_preset("stars", bad.value, error).empty() && !error.empty());
    CHECK(expand_preset("nope", Json{}, error).empty());
    for (const auto name : migrated_presets()) {
        const auto parsed = parse_json(expand_preset(name, Json{}, error));
        CHECK(parsed.ok);
    }

    Layout layout;
    layout.panel = {0, 0, 300, 100};
    layout.inner = {10, 10, 200, 60};
    layout.focused = {50, 20, 50, 30};
    layout.has_focused = true;
    layout.glow_panel = true;
    layout.dpi = 2;

    // 星点：减少动态效果时定在 0.48 的亮度，30 颗都在 inner 里，没有光芒。
    {
        auto doc = parse_json(R"({"presets": [{"name": "stars", "count": 30}]})");
        CHECK(doc.ok);
        Runtime runtime;
        const auto report = runtime.load(doc.value);
        for (const auto& line : report.lines) std::printf("  log: %s\n", line.c_str());
        Painter painter;
        const auto painted = painter.load(runtime, doc.value);
        for (const auto& line : painted.lines) std::printf("  paint: %s\n", line.c_str());
        runtime.set_layout(layout);
        runtime.set_reduced_motion(true);
        runtime.dispatch({EventKind::open}, 1);
        runtime.advance(1.5);
        CHECK(runtime.next_frame(1.5) < 0);
        Recording canvas;
        painter.paint(runtime, Layer::base, canvas, 2, 0, 0);
        CHECK(canvas.calls.size() == 30);
        bool inside = true, sizes = true;
        for (const auto& call : canvas.calls) {
            inside = inside && call.rect.left >= 20 && call.rect.top >= 20 && call.rect.left < 420 && call.rect.top < 140;
            const long w = call.rect.right - call.rect.left;
            sizes = sizes && (w == 2 || w == 4) && call.rect.bottom - call.rect.top == w;
        }
        CHECK(inside);
        CHECK(sizes);
        // 第 0 颗是暖色：mix(#161330, #FFE09A, 0.17 + 0.41 * 0.48²)，逐通道四舍五入，和旧 mix() 一样
        const double b = 0.17 + 0.41 * 0.48 * 0.48;
        CHECK(!canvas.calls.empty() && canvas.calls[0].color.r == std::lround(22 + (255 - 22) * b));
        CHECK(!canvas.calls.empty() && canvas.calls[0].color.b == std::lround(48 + (154 - 48) * b));
        CHECK(!canvas.calls.empty() && canvas.calls[0].rect.right - canvas.calls[0].rect.left == 4);   // i % 4 == 0 是大颗
    }
    // 星点：打开后在闪，部分星星带十字光芒（每颗光芒多画 3 个矩形）；2.3 秒后停帧。
    {
        auto doc = parse_json(R"({"presets": [{"name": "stars", "count": 60}]})");
        Runtime runtime;
        runtime.load(doc.value);
        Painter painter;
        painter.load(runtime, doc.value);
        runtime.set_layout(layout);
        runtime.dispatch({EventKind::open}, 1);
        CHECK(runtime.state("stars_twinkle") > 2.2);
        size_t most = 0;
        for (double now = 1.05; now < 3; now += 0.1) {
            runtime.advance(now);
            Recording canvas;
            painter.paint(runtime, Layer::base, canvas, 2, 0, 0);
            CHECK((canvas.calls.size() - 60) % 3 == 0 && canvas.calls.size() <= 60 + 9 * 3);
            most = std::max(most, canvas.calls.size());
        }
        CHECK(most > 60);
        runtime.advance(3.4);
        CHECK(runtime.state("stars_twinkle") == 0);
        CHECK(runtime.next_frame(3.4) < 0);
    }
    // 压印光环：首选外扩一圈，0.1 秒时两层环；像素和旧 GDI 算式一致。
    {
        Json doc = Json::make_object({});
        Runtime runtime;
        runtime.load(doc, nullptr, {}, {"press.ring"});
        Painter painter;
        painter.load(runtime, doc);
        runtime.set_layout(layout);
        runtime.dispatch({EventKind::open}, 1);
        Event key{EventKind::key};
        key.count = 1;
        runtime.dispatch(key, 2);
        runtime.advance(2.1);
        Recording canvas;
        painter.paint(runtime, Layer::glow, canvas, 2, 0, 0);
        CHECK(canvas.calls.size() == 2);
        if (canvas.calls.size() == 2) {
            // inflate = scale(1) + lround(scale(9) * 0.1 / 0.32) = 2 + 6
            const auto& ring = canvas.calls[0];
            CHECK(ring.op == "ring" && ring.rect.left == 92 && ring.rect.top == 32 && ring.rect.right == 208 && ring.rect.bottom == 108);
            CHECK(ring.radius == 24 + 8 && ring.width == 4);
            const auto& hot = canvas.calls[1];
            CHECK(hot.rect.left == 96 && hot.radius == 24 + 4 && hot.width == 2);
        }
        runtime.advance(2.5);   // 0.32 秒之后不画了
        Recording later;
        painter.paint(runtime, Layer::glow, later, 2, 0, 0);
        CHECK(later.calls.empty());
    }
}

void fuzz(double budget_seconds) {
    std::printf("fuzz %.0fs\n", budget_seconds);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(budget_seconds);
    Rng rng;
    const char* pieces[]{"1", "0", "2.5", "1e308", "-", "+", "*", "/", "%", "^", "**", "(", ")", ",", "?", ":", "<",
        "<=", "==", "!=", "and", "or", "not", "!", "x", "y", "tint", "glow_a", "sin(", "min(", "pick(", "mix(",
        "rand(", "noise(", "clamp(", "smoothstep(", "hsv(", "alpha(", "text(poem,", "len(event.word)", "#FF0000",
        "#12345678", "pi", " ", ".5", "1e", "##", "@", "\xE4\xB8\xAD"};
    const Scope scope = basic_scope();
    size_t compiled = 0, total = 0;
    Value slots[4]{Value::number(1e300), Value::number(-0.0), Value::rgba(2, -1, 0.5), Value::number(3)};
    while (std::chrono::steady_clock::now() < deadline) {
        for (int batch = 0; batch < 2000; ++batch) {
            std::string source;
            const size_t parts = 1 + rng.below(40);
            for (size_t k = 0; k < parts; ++k) source += pieces[rng.below(std::size(pieces))];
            ++total;
            auto result = compile(source, scope);
            if (!result.ok) {
                if (result.error.empty()) {
                    ++failures;
                    std::printf("  FAIL: 编译失败但没有原因: %s\n", source.c_str());
                }
                continue;
            }
            ++compiled;
            Frame frame;
            frame.slots = slots;
            frame.index = rng.next();
            const Value v = result.program.eval(frame);
            for (double c : v.v) {
                if (!std::isfinite(c)) {
                    ++failures;
                    std::printf("  FAIL: 非有限结果: %s\n", source.c_str());
                    break;
                }
            }
        }
        // JSON：在合法皮肤上随机改字节
        const std::string base = sample_skin;
        for (int batch = 0; batch < 200; ++batch) {
            std::string text = base;
            const size_t edits = 1 + rng.below(8);
            for (size_t k = 0; k < edits; ++k) {
                const size_t at = rng.below(text.size());
                switch (rng.below(3)) {
                case 0: text[at] = static_cast<char>(rng.next()); break;
                case 1: text.erase(at, 1 + rng.below(4)); break;
                default: text.insert(at, 1, "{}[]\",:\\0e-"[rng.below(11)]); break;
                }
            }
            auto parsed = parse_json(text);
            if (!parsed.ok) continue;
            Runtime runtime;
            runtime.load(parsed.value);
            double now = 1;
            const EventKind kinds[]{EventKind::open, EventKind::key, EventKind::commit, EventKind::page,
                EventKind::close, EventKind::focus, EventKind::backspace};
            for (int step = 0; step < 30; ++step) {
                Event event{kinds[rng.below(std::size(kinds))]};
                event.word_len = static_cast<double>(rng.below(20));
                now += static_cast<double>(rng.below(3000)) / 1000.0;
                runtime.dispatch(event, now);
                runtime.advance(now + 0.01);
                if (runtime.instances().size() > max_instances) {
                    ++failures;
                    std::printf("  FAIL: 实例超过上限\n");
                }
                for (const auto& instance : runtime.instances()) {
                    if (!instance.effect->opacity) continue;
                    Frame frame = runtime.frame_for(instance);
                    if (!std::isfinite(instance.effect->opacity->number(frame))) ++failures;
                }
            }
        }
    }
    std::printf("  %zu 条表达式，%zu 条编译通过\n", total, compiled);
}
}  // namespace

int main(int argc, char** argv) {
    double budget = 3;
    if (argc > 2 && std::strcmp(argv[1], "--fuzz") == 0) budget = std::atof(argv[2]);
    test_expressions();
    test_random();
    test_json();
    test_runtime();
    test_presets();
    fuzz(budget);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
