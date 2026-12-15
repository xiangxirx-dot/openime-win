// SPDX-License-Identifier: GPL-3.0-or-later
// 效果运行时的单元测试 + 模糊测试。平台无关：Windows build.cmd 和 macOS CI 都跑。
//   fx_test            跑全部单元测试 + 默认 3 秒模糊测试
//   fx_test --fuzz N   模糊测试跑 N 秒

#include "fx_expr.h"
#include "fx_json.h"
#include "fx_paint.h"
#include "fx_presets.h"
#include "fx_runtime.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <array>
#include <map>
#include <tuple>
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

// 画质档位（GPU 渲染器设计 §7）：像素档默认不触发粒子和 post 滤镜，min_quality 可以改，组会传下去。
void test_quality() {
    auto doc = parse_json(R"({"effects": [
        {"id": "dots", "type": "particles", "on": "key", "duration": 0.5, "count": 3, "size": 2, "color": "#FFFFFF"},
        {"id": "scan", "type": "filter", "layer": "post", "on": "key", "duration": 0.5, "kind": "scanlines"},
        {"id": "ring", "type": "shape", "on": "key", "duration": 0.5, "shape": "rect", "color": "#FFFFFF"},
        {"id": "lite", "type": "particles", "on": "key", "duration": 0.5, "min_quality": 0, "count": 1, "size": 2, "color": "#FFFFFF"},
        {"id": "deluxe", "type": "shape", "on": "key", "duration": 0.5, "min_quality": 2, "shape": "rect",
         "color": "#FFFFFF", "when": "quality * 10"},
        {"type": "group", "min_quality": 3, "repeat": 2, "effects": [
            {"id": "ultra", "type": "shape", "on": "key", "duration": 0.5, "shape": "rect", "color": "#FFFFFF"}]}
    ]})");
    CHECK(doc.ok);
    const auto count = [](Runtime& runtime, const char* id) {
        size_t n = 0;
        for (const auto& instance : runtime.instances()) n += instance.effect->id.rfind(id, 0) == 0;
        return n;
    };
    const int expect[4][6] = {{0, 0, 1, 1, 0, 0}, {1, 1, 1, 1, 0, 0}, {1, 1, 1, 1, 1, 0}, {1, 1, 1, 1, 1, 2}};
    const char* ids[6] = {"dots", "scan", "ring", "lite", "deluxe", "ultra"};
    for (int quality = 0; quality <= 3; ++quality) {
        Runtime runtime;
        CHECK(runtime.load(doc.value).skipped == 0);
        runtime.set_quality(quality);
        CHECK(runtime.quality() == quality);
        runtime.dispatch({EventKind::open}, 1);
        runtime.dispatch({EventKind::key}, 1.1);
        runtime.advance(1.2);
        for (int k = 0; k < 6; ++k) {
            const size_t got = count(runtime, ids[k]);
            if (got != static_cast<size_t>(expect[quality][k]))
                std::printf("  quality %d %s: %zu, want %d\n", quality, ids[k], got, expect[quality][k]);
            CHECK(got == static_cast<size_t>(expect[quality][k]));
        }
        if (quality >= 2) {   // 表达式里读得到 quality
            for (const auto& instance : runtime.instances()) {
                if (instance.effect->id != "deluxe") continue;
                Frame frame = runtime.frame_for(instance);
                CHECK(instance.effect->when && near(instance.effect->when->number(frame), quality * 10));
            }
        }
    }
    Runtime clamp;
    clamp.set_quality(9);
    CHECK(clamp.quality() == 3);
    clamp.set_quality(-2);
    CHECK(clamp.quality() == 0);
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
        std::vector<PixelPoint> points;
    };
    std::vector<Call> calls;
    std::vector<Light> lights;
    void draw_lights(const std::vector<Light>& l) override { lights.insert(lights.end(), l.begin(), l.end()); }
    std::vector<std::uint32_t> sheet;
    long sheet_w = 0, sheet_h = 0, sheet_x = 0, sheet_y = 0;
    void blend_pixels(const std::vector<std::uint32_t>& p, long w, long h, long x, long y) override {
        sheet = p; sheet_w = w; sheet_h = h; sheet_x = x; sheet_y = y;
        calls.push_back({"sheet", {x, y, x + w, y + h}, 0, 0, {}});
    }
    void polyline(const std::vector<PixelPoint>& p, long width, Color c) override {
        calls.push_back({"polyline", {}, 0, width, c, p});
    }
    void fill_rect(const PixelRect& r, Color c) override { calls.push_back({"rect", r, 0, 0, c}); }
    void fill_round_rect(const PixelRect& r, long radius, Color c) override { calls.push_back({"round", r, radius, 0, c}); }
    void stroke_round_rect(const PixelRect& r, long radius, long width, Color c) override {
        calls.push_back({"ring", r, radius, width, c});
    }
    void fill_ellipse(const PixelRect& r, Color c) override { calls.push_back({"ellipse", r, 0, 0, c}); }
    void stroke_ellipse(const PixelRect& r, long width, Color c) override { calls.push_back({"oval", r, 0, width, c}); }
    void line(long, long, long, long, long, Color c) override { calls.push_back({"line", {}, 0, 0, c}); }
    // 贴图的不透明度按 GDI 的常量 alpha 记成 0–255（color.a）。
    void draw_image(size_t, const PixelRect& src, const PixelRect& dst, double alpha) override {
        calls.push_back({"image", dst, 0, 0, {0, 0, 0, static_cast<std::uint8_t>(std::lround(std::clamp(alpha, 0.0, 1.0) * 255))}});
        (void)src;
    }
    bool image_size(size_t, long& w, long& h) override { w = h = 8; return true; }
    void stroke_oval(const PixelRect& r, long width, Color c) override { calls.push_back({"pen", r, 0, width, c}); }
    void push_clip(const PixelRect& r) override { calls.push_back({"clip", r, 0, 0, {}}); }
    void pop_clip() override { calls.push_back({"unclip", {}, 0, 0, {}}); }
};

// ── 旧实现的参照副本（逐矩形对照用）。scale() = MulDiv(v, dpi, 96)，mix() 逐通道 lround。
namespace legacy {
struct Rgb {
    int r, g, b;
};
struct Fill {
    long left, top, right, bottom;
    Rgb color;
};
long scale(long v, int dpi) { return std::lround(double(v) * dpi / 96.0); }
Rgb mix(Rgb from, Rgb to, double t) {
    return {int(std::lround(from.r + (to.r - from.r) * t)), int(std::lround(from.g + (to.g - from.g) * t)),
        int(std::lround(from.b + (to.b - from.b) * t))};
}
struct Glow {
    Rgb deep, a, b, c, hot;
};
void border_point(long fl, long ft, long fr, long fb, long radius, double s, long& x, long& y) {
    const double left = fl, top = ft, right = fr, bottom = fb;
    const double r = std::max(0.0, double(radius));
    const double straight_x = std::max(0.0, right - left - 2 * r);
    const double straight_y = std::max(0.0, bottom - top - 2 * r);
    const double arc = 1.5707963267948966 * r;
    double walk = s;
    const auto put = [&](double px, double py) { x = static_cast<long>(px); y = static_cast<long>(py); };
    if (walk <= straight_x) return put(left + r + walk, top);
    walk -= straight_x;
    if (walk <= arc) { const double a = -1.5707963267948966 + walk / std::max(1.0, r); return put(right - r + r * std::cos(a), top + r + r * std::sin(a)); }
    walk -= arc;
    if (walk <= straight_y) return put(right, top + r + walk);
    walk -= straight_y;
    if (walk <= arc) { const double a = walk / std::max(1.0, r); return put(right - r + r * std::cos(a), bottom - r + r * std::sin(a)); }
    walk -= arc;
    if (walk <= straight_x) return put(right - r - walk, bottom);
    walk -= straight_x;
    if (walk <= arc) { const double a = 1.5707963267948966 + walk / std::max(1.0, r); return put(left + r + r * std::cos(a), bottom - r + r * std::sin(a)); }
    walk -= arc;
    if (walk <= straight_y) return put(left, bottom - r - walk);
    walk -= straight_y;
    if (walk <= arc) { const double a = 3.1415926535897932 + walk / std::max(1.0, r); return put(left + r + r * std::cos(a), top + r + r * std::sin(a)); }
    put(left + r, top);
}
// candidate_popup.cpp 里的 runner()（巡边），只把 fill() 换成记录。
std::vector<Fill> runner(long fl, long ft, long fr, long fb, long radius, int dpi, double t, const Glow& glow) {
    std::vector<Fill> out;
    if (t <= 0 || t >= 1) return out;
    const long inset = std::max(1L, scale(4, dpi));
    fl += inset; ft += inset; fr -= inset; fb -= inset;
    const double r = std::max(0.0, double(radius));
    const double perimeter = 2 * std::max(0.0, double(fr - fl) - 2 * r) + 2 * std::max(0.0, double(fb - ft) - 2 * r)
        + 2 * 3.1415926535897932 * r;
    if (perimeter < 24) return out;
    const double head = std::fmod(t * perimeter, perimeter);
    const double fade = std::sin(t * 3.141592653589793);
    const double tail = std::max(24.0, double(scale(340, dpi)));
    const long step = std::max(1L, scale(2, dpi));
    const long core = std::max(1L, scale(2, dpi));
    for (double back = 0; back < tail; back += step) {
        double s_pos = head - back;
        if (s_pos < 0) s_pos += perimeter;
        const double k = 1.0 - back / tail;
        const double a = fade * k * k * k;
        if (a < 0.02) continue;
        long x, y;
        border_point(fl, ft, fr, fb, radius, s_pos, x, y);
        const Rgb color = mix(glow.deep, mix(glow.a, glow.hot, k), a);
        const long size = core + (k > 0.85 ? std::max(1L, scale(1, dpi)) : 0);
        out.push_back({x - size / 2, y - size / 2, x - size / 2 + size, y - size / 2 + size, color});
    }
    long x, y;
    border_point(fl, ft, fr, fb, radius, head, x, y);
    for (int i = 2; i >= 0; --i) {
        const long halo = std::max(2L, scale(4 + i * 3, dpi));
        out.push_back({x - halo / 2, y - halo / 2, x - halo / 2 + halo, y - halo / 2 + halo,
            mix(glow.deep, mix(glow.a, glow.hot, 0.75), fade * (0.16 + 0.12 * (2 - i)))});
    }
    const long dot = std::max(2L, scale(3, dpi));
    out.push_back({x - dot / 2, y - dot / 2, x - dot / 2 + dot, y - dot / 2 + dot, mix(glow.deep, glow.hot, fade)});
    return out;
}
struct Ring {
    long left, top, right, bottom, diameter, width;
    Rgb color;
};
// paint_arrows() 里 arrow_glow 那段：box 是箭头按钮（像素），press < 0 表示没在按。
std::vector<Ring> arrow_glow(const long box[4], int dpi, bool hovered, double press, const Glow& glow) {
    std::vector<Ring> out;
    const bool pressing = press >= 0;
    if (!(hovered || pressing)) return out;
    const long radius = scale(10, dpi), px = std::max(1L, scale(1, dpi));
    out.push_back({box[0] - px, box[1] - px, box[2] + px, box[3] + px, radius + px, px,
        mix(glow.a, glow.hot, hovered ? 0.30 : 0.0)});
    if (pressing) {
        const long grow = std::lround(scale(8, dpi) * press);
        out.push_back({box[0] - grow, box[1] - grow, box[2] + grow, box[3] + grow, radius + grow,
            std::max(1L, scale(2, dpi) - static_cast<long>(press * px)), mix(glow.hot, glow.c, press)});
    }
    return out;
}
// paint() 里落款的定位 + seal_stamp()。inner 是 paint() 的 bounds（面板内缩 1 像素）。
std::vector<Fill> seal(long L, long T, long R, long B, long last_right, long last_bottom, int dpi, double t, const Glow& glow) {
    std::vector<Fill> out;
    const long widest = scale(37, dpi);
    long x = last_right + scale(6, dpi), y = last_bottom + scale(2, dpi);
    const long limit_x = R - scale(5, dpi), limit_y = B - scale(2, dpi), floor_y = T + widest + scale(2, dpi);
    if (x > limit_x) x = limit_x;
    if (y > limit_y) y = limit_y;
    if (y < floor_y) y = floor_y;
    if (!(x - widest > L)) return out;
    if (t <= 0 || t >= 1) return out;
    const double press = std::clamp(t / 0.20, 0.0, 1.0);
    const double ease = 1 - std::pow(1 - press, 3);
    const double fade = t < 0.74 ? 1.0 : 1.0 - (t - 0.74) / 0.26;
    const long size = static_cast<long>(scale(27, dpi) * (1.30 - 0.30 * ease));
    const long sl = x - size, st = y - size, sr = x, sb = y;
    if (size < 8) return out;
    const Rgb ink = mix({158, 38, 30}, glow.c, 0.22);
    const long thin = std::max(1L, scale(1, dpi)), heavy = std::max(2L, scale(2, dpi));
    const auto put = [&](long l, long tp, long r, long b, Rgb c) { out.push_back({l, tp, r, b, c}); };
    put(sl, st, sr, sb, mix(glow.deep, ink, 0.86 * fade));
    const Rgb edge = mix(glow.deep, mix(ink, glow.hot, 0.55), fade);
    put(sl, st, sr, st + heavy, edge);
    put(sl, sb - heavy, sr, sb, edge);
    put(sl, st, sl + heavy, sb, edge);
    put(sr - heavy, st, sr, sb, edge);
    const Rgb carve = mix(glow.deep, mix(ink, glow.hot, 0.30), 0.55 * fade);
    const long third = size / 3;
    put(sl + third, st + heavy, sl + third + thin, sb - heavy, carve);
    put(sr - third - thin, st + heavy, sr - third, sb - heavy, carve);
    const long row = st + size / 2;
    put(sl + heavy, row, sr - heavy, row + thin, carve);
    if (t < 0.35) {
        const long bloom = std::max(1L, scale(2, dpi));
        const double heat = (0.35 - t) / 0.35;
        const Rgb halo = mix(glow.deep, glow.hot, 0.42 * heat * fade);
        put(sl - bloom, st - bloom, sr + bloom, st, halo);
        put(sl - bloom, sb, sr + bloom, sb + bloom, halo);
        put(sl - bloom, st, sl, sb, halo);
        put(sr, st, sr + bloom, sb, halo);
    }
    return out;
}
double random_unit(unsigned& state) {
    state = state * 1664525u + 1013904223u;
    return static_cast<double>(state >> 8) / 16777216.0;
}
// seam_flow()：frame 左边是 0，right 是面板宽。
std::vector<Fill> seam(long right_edge, long seam_y, int dpi, double seconds, double strength, Rgb base, const Glow& glow) {
    std::vector<Fill> out;
    const auto put = [&](long l, long t, long r, long b, Rgb c) { out.push_back({l, t, r, b, c}); };
    const long left = scale(3, dpi), right = right_edge - scale(3, dpi);
    const long span = right - left;
    if (span < 40) return out;
    const long head = left + static_cast<long>((0.5 - 0.5 * std::cos(seconds * 0.9)) * span);
    const long trail = std::max(16L, scale(54, dpi));
    const long band = std::max(1L, scale(1, dpi));
    for (long step = 0; step < trail; ++step) {
        const long x = head - step;
        if (x < left) break;
        const double fade = 1.0 - double(step) / trail;
        const double amount = fade * fade;
        const Rgb hot = mix(base, glow.hot, strength * (0.30 + 0.62 * fade));
        const Rgb warm = mix(base, glow.a, strength * (0.26 + 0.52 * fade));
        put(x, seam_y - band, x + 1, seam_y, mix(warm, hot, 0.25 + amount * 0.6));
        put(x, seam_y, x + 1, seam_y + band + 1, mix(warm, hot, amount));
        put(x, seam_y - 2 * band, x + 1, seam_y - band, mix(base, hot, amount * 0.34));
        put(x, seam_y + band + 1, x + 1, seam_y + 2 * band + 1, mix(base, warm, amount * 0.30));
    }
    unsigned random = 0x51ed2fu;
    for (int i = 0; i < 9; ++i) {
        const double along = random_unit(random);
        const double rise = random_unit(random) * (0.75 + 0.25 * std::sin(seconds * 2 + i));
        const double phase = random_unit(random);
        const long x = head - static_cast<long>(along * scale(15, dpi));
        const long y = seam_y - static_cast<long>(rise * scale(8, dpi));
        const long dot = std::max(1L, scale(phase > 0.82 ? 2 : 1, dpi));
        put(x, y, x + dot, y + dot, mix(base, glow.hot, strength * (0.26 + 0.58 * (1 - rise))));
    }
    for (int i = 0; i < 2; ++i) {
        const double slot = std::fmod(seconds * 0.55 + i * 0.5, 1.0);
        const long dx = head - scale(30 + 40 * i, dpi);
        if (dx < left || dx > right) continue;
        const double fall = slot * slot;
        const long drop = scale(2, dpi);
        const long dy = seam_y + static_cast<long>(fall * scale(26, dpi));
        const Rgb liquid = mix(base, mix(glow.c, glow.hot, 0.35), strength * (1.0 - slot) * 0.9);
        put(dx, dy, dx + drop, dy + drop + static_cast<long>(fall * drop), liquid);
    }
    return out;
}
// decoding_of() 里「解出了几个字」那段（elapsed_ms 是整数毫秒）。
size_t decode_revealed(size_t length, size_t index, double elapsed_ms) {
    if (elapsed_ms < 0 || length == 0) return length;
    const double begin = 30.0 + 22.0 * index;
    const double step = std::min(34.0, 170.0 / double(length));
    if (elapsed_ms >= begin + step * length) return length;
    return elapsed_ms < begin ? 0 : std::min(length, static_cast<size_t>((elapsed_ms - begin) / step));
}
// decoding_of() 里选乱码字那段。
std::u32string decode_garbage(const std::u32string& junk, size_t length, size_t revealed, unsigned flicker) {
    static const char32_t classic[] = U"锟斤拷烫屯";
    std::u32string out;
    for (size_t i = revealed; i < length; ++i) {
        const unsigned roll = (flicker >> ((i * 5) % 27)) + static_cast<unsigned>(i) * 7919u;
        if (!junk.empty() && roll % 5 != 0) out.push_back(junk[(i + roll / 5) % junk.size()]);
        else out.push_back(classic[roll % 5]);
    }
    return out;
}
// reveal_border() 的描边部分（density = 0：没有发光面板的皮肤星点数总是 0）。
struct Stroke {
    long width;
    Rgb color;
    std::vector<std::pair<long, long>> points;
};
std::vector<Stroke> border(long L, long T, long R, long B, long radius, int dpi, Rgb color, double phase) {
    const Rgb deep{30, 10, 84}, body{83, 24, 158}, core{148, 104, 255}, finish{220, 224, 255};
    std::vector<Stroke> out;
    const double progress = std::clamp(phase, 0.0, 1.0);
    if (progress <= 0) return out;
    const long inset = std::max(1L, scale(2, dpi));
    L += inset; T += inset; R -= inset; B -= inset;
    const long r = std::max<long>(0, std::min<long>({radius - inset, (R - L) / 2, (B - T) / 2}));
    std::vector<std::pair<long, long>> path{{(L + R) / 2, T}};
    const std::pair<long, long> centers[]{{R - r, T + r}, {R - r, B - r}, {L + r, B - r}, {L + r, T + r}};
    for (int corner = 0; corner < 4; ++corner)
        for (int part = 0; part <= 6; ++part) {
            const double angle = (corner - 1 + part / 6.0) * 1.57079632679;
            path.push_back({centers[corner].first + std::lround(r * std::cos(angle)),
                centers[corner].second + std::lround(r * std::sin(angle))});
        }
    path.push_back(path.front());
    const auto length = [](auto a, auto b) { return std::hypot(double(b.first - a.first), double(b.second - a.second)); };
    double perimeter = 0;
    for (size_t i = 1; i < path.size(); ++i) perimeter += length(path[i - 1], path[i]);
    double remaining = perimeter * progress;
    std::vector<std::pair<long, long>> trace{path.front()};
    for (size_t i = 1; i < path.size() && remaining > 0; ++i) {
        const auto previous = path[i - 1], next = path[i];
        const double segment = length(previous, next);
        const double fraction = segment > 0 ? std::min(1.0, remaining / segment) : 1;
        trace.push_back({previous.first + std::lround((next.first - previous.first) * fraction),
            previous.second + std::lround((next.second - previous.second) * fraction)});
        remaining -= segment;
    }
    out.push_back({std::max(2L, scale(9, dpi)), deep, trace});
    out.push_back({std::max(2L, scale(5, dpi)), body, trace});
    out.push_back({std::max(1L, scale(2, dpi)), mix(core, color, 0.65), trace});
    out.push_back({std::max(1L, scale(1, dpi)), finish, trace});
    return out;
}
// cyber_post()（去掉线程池，其余原样）。
struct CyberPost {
    std::uint32_t* pixels = nullptr;
    int stride = 0, left = 0, top = 0, width = 0, height = 0, dpi = 96;
    bool scanlines = false, roll = false;
    double glitch = -1;
    unsigned seed = 0;
    unsigned long long now = 0, glitch_age = 0;
    Rgb tint_a{}, tint_b{}, tint_hot{};
};
inline std::uint32_t add_light(std::uint32_t pixel, double r, double g, double b) {
    const unsigned pr = std::min(255u, static_cast<unsigned>((pixel >> 16) & 255) + static_cast<unsigned>(r));
    const unsigned pg = std::min(255u, static_cast<unsigned>((pixel >> 8) & 255) + static_cast<unsigned>(g));
    const unsigned pb = std::min(255u, static_cast<unsigned>(pixel & 255) + static_cast<unsigned>(b));
    const unsigned pa = std::max(static_cast<unsigned>(pixel >> 24), std::max(pr, std::max(pg, pb)));
    return (pa << 24) | (pr << 16) | (pg << 8) | pb;
}
void cyber_post(const CyberPost& post) {
    const int unit = std::max(1, int(scale(1, post.dpi)));
    struct Band { int y0, y1, shift; int tint; };
    Band bands[6]{};
    int band_count = 0, split = 0;
    double strength = 0;
    if (post.glitch >= 0 && post.glitch < 1) {
        strength = std::pow(1.0 - post.glitch, 1.4);
        unsigned random = post.seed ^ static_cast<unsigned>((post.glitch_age / 45 + 1) * 2654435761u);
        const auto next = [&] { random ^= random << 13; random ^= random >> 17; random ^= random << 5; return random; };
        band_count = 3 + static_cast<int>(next() % 4);
        for (int i = 0; i < band_count; ++i) {
            const int h = int(scale(2 + static_cast<int>(next() % 11), post.dpi));
            const int y0 = static_cast<int>(next() % static_cast<unsigned>(std::max(1, post.height)));
            const int magnitude = int(scale(3 + static_cast<int>(next() % 13), post.dpi));
            const int shift = static_cast<int>(std::lround(magnitude * strength)) * ((next() & 1) ? 1 : -1);
            bands[i] = {y0, std::min(post.height, y0 + h), shift, static_cast<int>(next() % 3)};
        }
        split = std::max(post.glitch < 0.55 ? 1 : 0, static_cast<int>(std::lround(scale(4, post.dpi) * strength)));
    }
    const double period = 4200.0;
    const double reach = std::max(6.0, post.height * 0.22);
    const double phase = std::fmod(double(post.now), period) / period;
    const double band_center = -reach + phase * (post.height + 2 * reach);
    const double tr = post.tint_b.r, tg = post.tint_b.g, tb = post.tint_b.b;
    std::vector<std::uint32_t> row(static_cast<size_t>(post.width));
    for (int y = 0; y < post.height; ++y) {
        std::uint32_t* line = post.pixels + static_cast<size_t>(y + post.top) * post.stride + post.left;
        const Band* band = nullptr;
        for (int i = 0; i < band_count; ++i)
            if (y >= bands[i].y0 && y < bands[i].y1) band = &bands[i];
        if (band || split) {
            std::copy(line, line + post.width, row.begin());
            const int shift = band ? band->shift : 0;
            const int spread = band ? split * 2 : split;
            const auto at = [&](int x) { return row[static_cast<size_t>(std::clamp(x, 0, post.width - 1))]; };
            for (int x = 0; x < post.width; ++x) {
                const std::uint32_t red = at(x - shift + spread), green = at(x - shift), blue = at(x - shift - spread);
                const unsigned r = (red >> 16) & 255, g = (green >> 8) & 255, b = blue & 255;
                const unsigned a = std::max({static_cast<unsigned>(red >> 24), static_cast<unsigned>(green >> 24),
                    static_cast<unsigned>(blue >> 24), r, g, b});
                if (!(row[static_cast<size_t>(x)] >> 24)) continue;
                line[x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
            if (band) {
                const Rgb tint = band->tint == 0 ? post.tint_a : band->tint == 1 ? post.tint_b : post.tint_hot;
                const double k = 0.30 * strength;
                for (int x = 0; x < post.width; ++x) {
                    if (!(line[x] >> 24)) continue;
                    line[x] = add_light(line[x], tint.r * k, tint.g * k, tint.b * k);
                }
            }
        }
        if (post.roll) {
            const double d = std::abs(y - band_center) / reach;
            if (d < 1) {
                double k = 0.075 * (1 - d) * (1 - d);
                if (y - band_center > 0 && y - band_center < unit) k += 0.16;
                for (int x = 0; x < post.width; ++x) {
                    if ((line[x] >> 24) < 8) continue;
                    line[x] = add_light(line[x], tr * k, tg * k, tb * k);
                }
            }
        }
        if (post.scanlines && (y / unit) % 3 == 2) {
            for (int x = 0; x < post.width; ++x) {
                const std::uint32_t p = line[x];
                if ((p >> 24) < 8) continue;
                const unsigned r = ((p >> 16) & 255) * 13 / 16, g = ((p >> 8) & 255) * 13 / 16, b = (p & 255) * 13 / 16;
                line[x] = (p & 0xFF000000u) | (r << 16) | (g << 8) | b;
            }
        }
    }
}
// pour()：返回贴上去的预乘图（和位置）以及之后的火星方块。
struct Pour {
    std::vector<std::uint32_t> sheet;
    long x = 0, y = 0, w = 0, h = 0;
    std::vector<Fill> sparks;
};
Pour pour(long L, long T, long R, long B, int dpi, double t, const Glow& glow) {
    Pour out;
    const int width = int(R - L), height = int(B - T);
    if (width < 16 || height < 8 || t <= 0 || t >= 1) return out;
    const int band = std::max(14, int(scale(230, dpi)));
    const double strength = std::sin(t * 3.141592653589793);
    const int head = static_cast<int>(L + t * (width + band));
    const int left = int(L);
    const int right = std::min(int(R), head);
    if (right - left < 2) return out;
    const int span_w = right - left;
    const double decay = std::max(8.0, double(band) * 0.42);
    out.sheet.assign(size_t(span_w) * height, 0);
    out.x = L; out.y = T; out.w = span_w; out.h = height;
    const double edge = std::max(2.0, height * 0.06);
    const Rgb cool = mix(glow.c, glow.deep, 0.55);
    for (int y = 0; y < height; ++y) {
        const double fy = double(y);
        const double wall = std::min(1.0, std::min(fy, height - 1 - fy) / edge);
        const double pool = std::pow(wall, 0.55);
        const double wob = (std::sin(fy * 0.055 + t * 7.0) * 0.6 + std::sin(fy * 0.017 - t * 3.3) * 0.4)
            * scale(7, dpi) * (0.35 + 0.65 * strength);
        const double front = double(head) + wob;
        for (int x = 0; x < span_w; ++x) {
            const double dist = front - double(left + x);
            if (dist < 0) continue;
            const double k = std::exp(-dist / decay);
            double alpha = (0.05 + 0.42 * k) * strength * pool;
            if (dist < scale(3, dpi)) alpha += 0.22 * strength * pool;
            alpha = std::min(0.55, std::max(0.0, alpha));
            const unsigned a = static_cast<unsigned>(255 * alpha);
            const Rgb molten = mix(cool, glow.hot, std::pow(k, 2.2));
            out.sheet[size_t(y) * span_w + x] = (a << 24) | ((unsigned(molten.r) * a / 255) << 16)
                | ((unsigned(molten.g) * a / 255) << 8) | (unsigned(molten.b) * a / 255);
        }
    }
    unsigned random = 0x2f9e1du;
    for (int i = 0; i < 10; ++i) {
        const double along = random_unit(random);
        const double up = random_unit(random);
        const double life = std::fmod(along + t * 2.2, 1.0);
        const int px = head - static_cast<int>(life * band * 0.85);
        const int py = int(T) + static_cast<int>((0.15 + 0.85 * up) * height - std::sin(life * 3.141592653589793) * scale(9, dpi));
        if (px <= L + 1 || px >= R - 2 || py <= T + 1) continue;
        const long dot = std::max(1L, scale(up > 0.8 ? 2 : 1, dpi));
        const Rgb spark = mix(glow.c, glow.hot, 0.45 + 0.5 * up);
        out.sparks.push_back({px - dot, py - dot, px + dot, py + dot, mix(glow.deep, spark, 0.30 * strength)});
        out.sparks.push_back({px, py, px + dot, py + dot, mix(glow.deep, spark, strength * (0.4 + 0.6 * up))});
    }
    return out;
}
// orbit_stars() / exit_particles() 交给 StarRenderer 的光点表。
double opening_flash(double time, double duration) {
    const double peak = 57 + std::clamp(duration * 0.16, 105.0, 240.0);
    const double phase = (time - peak) / (time < peak ? 26 : 53);
    return std::exp(-phase * phase);
}
std::uint8_t sky_color(bool large, double hue) {
    if (large || hue < 0.23) return 1;
    if (hue < 0.31) return 2;
    if (hue < 0.44) return 3;
    return 0;
}
Light light_of(float hx, float hy, float tx, float ty, float mx, float my, float radius, float intensity, bool leading,
    std::uint8_t tone) {
    Light l;
    l.head_x = hx; l.head_y = hy; l.tail_x = tx; l.tail_y = ty; l.mid_x = mx; l.mid_y = my;
    l.radius = radius; l.intensity = intensity; l.leading = leading; l.tone = tone;
    return l;
}
std::vector<Light> orbit(long width_px, long height_px, int dpi, double time, double duration, unsigned seed,
    long world_w, long world_h, long off_x, long off_y, float eased_right) {
    std::vector<Light> lights;
    if (time < 0) return lights;
    constexpr double turn = 6.283185307;
    const double seconds = time / 1000;
    const double visibility = std::min(1.0, 0.32 + 0.68 * time / 550);
    const double flash = opening_flash(time, duration);
    const float width = static_cast<float>(width_px), height = static_cast<float>(height_px);
    if (width < 8 || height < 8) return lights;
    const double sky_width = world_w > 0 ? world_w : width;
    const double sky_height = world_h > 0 ? world_h : height;
    for (int index = 0; index < 68; ++index) {
        const double phase = random_unit(seed) * turn;
        const double tilt = -0.38 + random_unit(seed) * 0.66;
        const double radius_x = sky_width * (0.13 + 0.68 * std::pow(random_unit(seed), 0.84));
        const double radius_y = sky_height * (0.24 + 0.54 * random_unit(seed));
        const double speed = scale(10, dpi) + scale(35, dpi) * random_unit(seed);
        const double angular_speed = std::clamp(speed / radius_x, 0.035, 0.42);
        const double angle = phase + seconds * angular_speed;
        const double depth = std::sin(angle);
        const auto project = [&](double theta, float& px, float& py) {
            const double z = std::sin(theta);
            const double perspective = 1 + 0.23 * z;
            const double x = radius_x * std::cos(theta);
            const double y = radius_y * z * 0.59 + x * tilt;
            px = static_cast<float>(off_x + sky_width * 0.20 + x * perspective);
            py = static_cast<float>(off_y + sky_height * 0.39 + y * perspective);
        };
        const bool foreground_star = index % 11 == 0 && depth > 0.25;
        const double twinkle = 0.5 + 0.5 * std::sin(phase + seconds * 2);
        const float size = static_cast<float>(scale(foreground_star ? 6 : 3, dpi) * (0.86 + 0.29 * depth));
        const float intensity = static_cast<float>(std::min(1.0, visibility * (0.24 + 0.30 * ((depth + 1) / 2) + 0.13 * twinkle)
            + 0.46 * flash));
        float hx, hy, tx, ty, mx, my;
        project(angle, hx, hy);
        project(angle - 0.19, tx, ty);
        project(angle - 0.09, mx, my);
        lights.push_back(light_of(hx, hy, tx, ty, mx, my, size, intensity, foreground_star,
            sky_color(index % 11 == 0, std::fmod(phase * 0.73, 1.0))));
    }
    const float inset = static_cast<float>(scale(3, dpi));
    const float top = inset, bottom = height - inset;
    const float left = inset, right = (eased_right > 0 ? eased_right : width) - inset;
    for (int index = 0; index < 92; ++index) {
        const double gate = random_unit(seed);
        const double phase = random_unit(seed) * turn;
        const double along = random_unit(seed);
        const double flutter = 0.5 + 0.5 * std::sin(seconds * (1.45 + gate) + phase);
        const float shimmer = static_cast<float>(std::min(1.0, visibility * flutter * (0.46 + 0.50 * gate) + 0.52 * flash));
        const float drift = static_cast<float>((0.25 + std::sin(seconds * (0.95 + 0.36 * gate) + phase)) * scale(7, dpi));
        const float float_along = static_cast<float>(std::clamp(along + std::sin(seconds * 0.63 + phase * 1.7) * 0.035, 0.0, 1.0));
        const float x = index % 7 == 0 ? left - drift : index % 7 == 1 ? right + drift
            : static_cast<float>(off_x + inset + float_along * (sky_width - 2 * inset));
        if (index % 7 >= 2 && (x < left - inset * 2 || x > width + inset * 2)) continue;
        const float y = index % 7 < 2 ? std::lerp(top + inset, bottom - inset, float_along)
            : index % 2 == 0 ? top - drift : bottom + drift;
        lights.push_back(light_of(x, y, x, y, x, y, static_cast<float>(scale(3, dpi) + 1.9 * flutter), shimmer, false, 3));
    }
    return lights;
}
std::vector<Light> exit_lights(long width, long height, int dpi, double elapsed, unsigned seed) {
    std::vector<Light> lights;
    const double time = std::clamp(elapsed / 470.0, 0.0, 1.0);
    const double travel = 1 - (1 - time) * (1 - time);
    const long inset = scale(3, dpi);
    const long count = std::clamp((width * 96 + dpi / 2) / dpi / 4, 35L, 108L);
    for (int i = 0; i < count; ++i) {
        const double along = random_unit(seed);
        const double speed = 0.35 + 0.65 * random_unit(seed);
        const double tangent = random_unit(seed) - 0.5;
        const bool vertical = i % 7 == 0 || i % 7 == 1;
        const double direction = i % 2 ? 1 : -1;
        const float x = static_cast<float>(vertical ? (direction > 0 ? width - inset : inset) : along * width);
        const float y = static_cast<float>(vertical ? along * height : (direction > 0 ? height - inset : inset));
        const auto point = [&](double phase, float& px, float& py) {
            const float drift = static_cast<float>(phase * scale(39, dpi) * speed);
            px = x + drift * static_cast<float>(vertical ? direction : tangent);
            py = y + drift * static_cast<float>(vertical ? tangent : direction);
        };
        const float energy = static_cast<float>((0.48 + speed * 0.43) * (1 - time) * (1 - time));
        const float radius = static_cast<float>(scale(i % 9 == 0 ? 7 : 4, dpi) * (1 - time * 0.70));
        float hx, hy, tx, ty, mx, my;
        point(travel, hx, hy);
        point(std::max(0.0, travel - 0.16), tx, ty);
        point(std::max(0.0, travel - 0.08), mx, my);
        lights.push_back(light_of(hx, hy, tx, ty, mx, my, radius, energy, i % 9 == 0, 3));
    }
    return lights;
}
// resize_stars() + white_spark()。
std::vector<Fill> resize(long from, long to, long height, int dpi, double time, unsigned seed) {
    std::vector<Fill> out;
    if (time >= 420 || !height || from == to) return out;
    const double progress = time / 420;
    const double ease = progress * progress * (3 - 2 * progress);
    const double focus = to > from ? to : from;
    unsigned random = seed;
    for (int i = 0; i < 30; ++i) {
        const double position = random_unit(random);
        const double flight = random_unit(random);
        const double phase = random_unit(random);
        if (phase < progress * 0.63) continue;
        const double spread = to > from ? 1 - ease : ease;
        const double angle = flight * 6.283;
        const double scatter = scale(22, dpi) * spread * (0.38 + 0.62 * phase);
        const long x = std::lround(focus + std::cos(angle) * scatter);
        const long y = static_cast<int>(position * (height - 8) + std::sin(angle) * scatter) + 4;
        const double pulse = std::clamp(0.48 + 0.52 * std::sin(time / 95 + phase * 6.283), 0.0, 1.0);
        const bool large = i % 12 == 0;
        const long unit = std::max(1L, scale(1, dpi));
        const long ray = std::max(2L, scale((large ? 4 : 2) + static_cast<int>(pulse * 2), dpi));
        const long inner = std::max(unit, ray / 2);
        const Rgb halo = mix({0, 0, 0}, {129, 153, 255}, 0.54 + pulse * 0.28);
        const Rgb light = mix({145, 174, 220}, {255, 255, 255}, 0.44 + pulse * 0.56);
        out.push_back({x - ray, y, x + ray + 1, y + unit, halo});
        out.push_back({x, y - ray, x + unit, y + ray + 1, halo});
        out.push_back({x - inner, y, x + inner + 1, y + unit, light});
        out.push_back({x, y - inner, x + unit, y + inner + 1, light});
        out.push_back({x, y, x + unit, y + unit, {255, 255, 255}});
    }
    return out;
}
// make_star_field() + reveal_at() + particle_reveal()（发光面板的沉积显现）。
struct Flight {
    double origin_x, origin_y, target_x, target_y, arrival, start, phase;
    bool large;
};
constexpr int deposit_columns = 49, deposit_rows = 17;
void star_field(int stars, double duration, unsigned seed, std::vector<Flight>& flights, std::vector<double>& arrivals) {
    unsigned random = seed;
    constexpr int columns = 17;
    const int per_column = std::max(3, stars * 2 / columns);
    flights.clear();
    arrivals.clear();
    for (int column = 0; column < columns; ++column) {
        const double lane = column / double(columns - 1);
        const double jitter = (random_unit(random) - 0.5) * duration * 0.055;
        const double nominal = 22 + duration * 0.66 * lane + jitter;
        for (int index = 0; index < per_column; ++index) {
            Flight star{};
            const int side = (index + static_cast<int>(random_unit(random) * 4)) % 4;
            const double offset = random_unit(random);
            const double distance = 0.025 + random_unit(random) * 0.12;
            star.origin_x = side == 0 ? -distance : side == 1 ? 1 + distance : offset;
            star.origin_y = side == 2 ? -distance : side == 3 ? 1 + distance : offset;
            star.target_x = std::clamp(lane + (random_unit(random) - 0.5) * 0.045, 0.0, 1.0);
            star.target_y = index % 4 == 0 ? 0 : index % 4 == 1 ? 1 : 0.08 + random_unit(random) * 0.84;
            if (index % 4 == 0 || index % 4 == 1) {
                star.origin_x = -2;
                star.origin_y = index % 4 == 0 ? -distance : 1 + distance;
            }
            star.arrival = std::max(34.0, nominal + duration * (0.015 + 0.095 * random_unit(random)));
            star.start = std::max(0.0, star.arrival - 145 - duration * (0.08 + 0.18 * random_unit(random)));
            star.phase = random_unit(random) * 6.283;
            star.large = random_unit(random) < 0.10;
            flights.push_back(star);
        }
    }
    for (int row = 0; row < deposit_rows; ++row) {
        const double y = row / double(deposit_rows - 1);
        for (int column = 0; column < deposit_columns; ++column) {
            const double x = column / double(deposit_columns - 1);
            double first_touch = 130 + 3 * duration;
            for (const auto& star : flights) {
                const double dx = (x - star.target_x) * 4.1;
                const double dy = (y - star.target_y) * 0.94;
                first_touch = std::min(first_touch, star.arrival + std::hypot(dx, dy) * (190 + 0.31 * duration));
            }
            arrivals.push_back(first_touch);
        }
    }
    constexpr int weights[]{1, 4, 6, 4, 1};
    std::vector<double> filtered(arrivals.size());
    for (int pass = 0; pass < 4; ++pass) {
        for (int y = 0; y < deposit_rows; ++y)
            for (int x = 0; x < deposit_columns; ++x) {
                double sum = 0;
                for (int offset = -2; offset <= 2; ++offset) {
                    const int px = std::clamp(x + (pass % 2 == 0 ? offset : 0), 0, deposit_columns - 1);
                    const int py = std::clamp(y + (pass % 2 != 0 ? offset : 0), 0, deposit_rows - 1);
                    sum += arrivals[py * deposit_columns + px] * weights[offset + 2];
                }
                filtered[y * deposit_columns + x] = sum / 16;
            }
        arrivals.swap(filtered);
    }
}
double reveal_at(double x, double y, double time, double duration, double start, const std::vector<double>& arrivals) {
    if (x <= start || start >= 1.0) return 1.0;
    x = std::clamp((x - start) / (1 - start), 0.0, 1.0);
    double arrival = 130 + duration * 0.66 * x;
    if (arrivals.size() == deposit_columns * deposit_rows) {
        const double column = x * (deposit_columns - 1);
        const double row = std::clamp(y, 0.0, 1.0) * (deposit_rows - 1);
        const int left = static_cast<int>(column), upper = static_cast<int>(row);
        const int right = std::min(left + 1, deposit_columns - 1), lower = std::min(upper + 1, deposit_rows - 1);
        const auto at = [&](int cx, int cy) { return arrivals[cy * deposit_columns + cx]; };
        const double u = column - left, v = row - upper;
        arrival = std::lerp(std::lerp(at(left, upper), at(right, upper), u), std::lerp(at(left, lower), at(right, lower), u), v);
    }
    const double fade_ms = std::clamp(duration * 0.34, 150.0, 390.0);
    const double p = std::clamp((time - arrival) / fade_ms, 0.0, 1.0);
    return p * p * (3 - 2 * p);
}
double flight_scale(double distance, double curl, double lifespan, int dpi) {
    const double peak_per_flight = 1.5 * distance + 3.14159265 * std::abs(curl) * std::hypot(1.0, 0.48);
    if (peak_per_flight <= 0) return 1;
    const double budget = 180.0 * dpi / 96.0 * lifespan / 1000;
    return std::min(1.0, budget / peak_per_flight);
}
void particle_reveal(long W, long H, long radius, int dpi, Rgb tint, double time, double duration, bool stationary,
    long immediate_width, const std::vector<Flight>& flights, const std::vector<double>& arrivals,
    bool draw_horizontal_border, const Rgb neon[4], Rgb bloom, std::vector<Fill>& out, std::vector<Light>& lights) {
    const long width = W, height = H;
    if (width < 4 || height < 4) return;
    const long inset = std::max(2L, scale(2, dpi));
    const long left = inset, right = W - inset - 1, top = inset, bottom = H - inset - 1;
    const long r = std::max(0L, std::min({radius - inset, (right - left) / 2, (bottom - top) / 2}));
    const double start = std::clamp(immediate_width / double(width - 1), 0.0, 1.0);
    const long step = std::max(1L, scale(2, dpi));
    const auto edge = [&](long x) {
        const long distance = std::max({0L, left + r - x, x - (right - r)});
        const long lift = r - static_cast<long>(std::sqrt(std::max(0L, r * r - distance * distance)));
        return std::pair{top + lift, bottom - lift};
    };
    for (long x = left; draw_horizontal_border && x <= right; x += step) {
        const double position = x / double(width - 1);
        const auto [up, down] = edge(x);
        const long halo = std::max(1L, scale(2, dpi));
        for (long y : {up, down}) {
            const double v = y / double(height - 1);
            const double amount = stationary ? 1 : reveal_at(position, v, time, duration, start, arrivals);
            if (amount <= 0.04) continue;
            const auto outer = mix({0, 0, 0}, bloom, amount * 0.49);
            const auto core = mix({0, 0, 0}, mix(neon[(x / step) % 4], tint, 0.16), amount);
            out.push_back({x, y - halo, x + step, y + halo + 1, outer});
            out.push_back({x, y, x + std::max(1L, step - 1), y + std::max(1L, step / 2), core});
        }
    }
    for (long x : {left, right}) {
        const auto [up, down] = edge(x);
        const double position = x / double(width - 1);
        for (long y = up; y <= down; y += step) {
            const double amount = stationary ? 1 : reveal_at(position, y / double(height - 1), time, duration, start, arrivals);
            if (amount <= 0.04) continue;
            out.push_back({x - 1, y, x + 2, y + std::max(1L, step - 1), mix({0, 0, 0}, neon[(y / step) % 4], amount * 0.92)});
        }
    }
    if (stationary || start >= 1 || time < 0 || time > 130 + duration + 260) return;
    for (const auto& star : flights) {
        if (time < star.start || time > star.arrival + 190) continue;
        const double lifespan = star.arrival - star.start;
        const double travel = std::clamp((time - star.start) / lifespan, 0.0, 1.0);
        const long anchor = std::clamp(static_cast<long>((start + (1 - start) * star.target_x) * (width - 1)), left, right);
        const auto [up, down] = edge(anchor);
        const double goal_y = std::lerp(double(up), double(down), star.target_y);
        const double origin_x = star.origin_x == -2 ? anchor + std::sin(star.phase) * scale(19, dpi) : star.origin_x * width;
        const double origin_y = star.origin_y * height;
        const double bend = std::sin(star.phase) * scale(star.large ? 13 : 7, dpi);
        const double speed_scale = flight_scale(std::hypot(origin_x - anchor, origin_y - goal_y), bend, lifespan, dpi);
        const double from_x = std::lerp(double(anchor), origin_x, speed_scale);
        const double from_y = std::lerp(goal_y, origin_y, speed_scale);
        const auto point = [&](double t, float& px, float& py) {
            t = std::clamp(t, 0.0, 1.0);
            const double ease = t * t * (3 - 2 * t);
            const double curl = std::sin(t * 3.14159265) * bend * speed_scale;
            px = static_cast<float>(std::lerp(from_x, double(anchor), ease) + curl);
            py = static_cast<float>(std::lerp(from_y, goal_y, ease) - curl * 0.48);
        };
        const double twinkle = 0.5 + 0.5 * std::sin(time / 105 + star.phase);
        const double afterglow = std::clamp(1 - (time - star.arrival) / 190, 0.0, 1.0);
        const bool leading = star.large;
        const double expansion = std::clamp((time - star.arrival) / 190, 0.0, 1.0);
        const float light_radius = static_cast<float>(scale(leading ? 7 : 3, dpi) * (0.86 + 0.13 * twinkle + 0.42 * expansion));
        const float intensity = static_cast<float>(std::min(1.0, (leading ? 0.47 + 0.12 * twinkle : 0.18 + 0.11 * twinkle) * afterglow
            * (draw_horizontal_border ? 1 : 1 + 1.05 * opening_flash(time, duration))));
        float hx, hy, tx, ty, mx, my;
        point(travel, hx, hy);
        point(travel - 58 / lifespan, tx, ty);
        point(travel - 27 / lifespan, mx, my);
        lights.push_back(light_of(hx, hy, tx, ty, mx, my, light_radius, intensity, leading, sky_color(leading, star.phase / 6.283185307)));
    }
}
// present() 里非裂口时的底板显现（deposited，铺满之前）。
double deposited(long x, long y, long W, long H, double time, double duration, long initial, int dpi,
    const std::vector<double>& arrivals) {
    const double span = std::max(1L, W - 1);
    double value = reveal_at(x / span, y / double(std::max(1L, H - 1)), time, duration, std::clamp(initial / span, 0.0, 1.0), arrivals);
    if (x > initial) {
        const double reach = scale(15, dpi) + std::min(1.0, time / 140.0) * scale(11, dpi);
        const double join = std::max(0.0, 1.0 - (x - initial) / reach);
        value = std::max(value, join * join);
    }
    return value;
}
// 裂口：cut_opening() / cut_edge() / draw_cut()。
double cut_opening(double x, double time, double duration) {
    const double local = time + 8.0 - 43.0 * std::clamp(x, 0.0, 1.0);
    if (local <= 22) return -1;
    const double p = std::clamp((local - 30.0) / std::clamp(duration * 0.16, 105.0, 240.0), 0.0, 1.0);
    return p * p * (3 - 2 * p);
}
double cut_edge(double opening, double distance) {
    if (opening < 0) return 0;
    const double soft = std::clamp((opening * 1.18 - std::clamp(distance, 0.0, 1.0)) / 0.17, 0.0, 1.0);
    return soft * soft * (3 - 2 * soft);
}
void draw_cut(long W, long H, long seam, int dpi, double time, double duration, long radius, unsigned seed,
    Rgb rail_halo, Rgb rail_body, Rgb rail_top, std::vector<Fill>& seam_out, std::vector<Fill>& edge_out, std::vector<Light>& lights) {
    const long inset = std::max(2L, scale(2, dpi));
    const long span = std::max(1L, W - 2 * inset);
    const long step = std::max(1L, scale(2, dpi));
    const long reach = std::max(1L, radius - inset);
    const long halo = std::max(2L, scale(3, dpi));
    const auto rail = [&](std::vector<Fill>& out, long x, long right, long at, double strength) {
        if (strength < 0.04 || right <= x) return;
        out.push_back({x, at - halo, right, at + halo + 1, mix({0, 0, 0}, rail_halo, strength * 0.34)});
        out.push_back({x, at - 1, right, at + 2, mix({0, 0, 0}, rail_body, strength * 0.64)});
        out.push_back({x, at, right, at + 1, mix({0, 0, 0}, rail_top, strength)});
    };
    const auto edge = [&](long column, bool lower) {
        const long corner = std::clamp(std::max(reach - column, column - (span - reach)), 0L, reach);
        const long lift = reach - static_cast<long>(std::sqrt(reach * reach - corner * corner));
        return lower ? H - inset - 1 - lift : inset + lift;
    };
    struct Landing { long column; double time; };
    std::vector<Landing> landings[2];
    const long count = std::clamp(span / std::max(1L, scale(7, dpi)), 18L, 64L);
    const double journey = std::clamp(duration * 0.19, 115.0, 255.0);
    const bool settled = time > 70 + 115 + journey * 1.22 + 130;
    for (int side = 0; !settled && side < 2; ++side) {
        for (long index = 0; index < count; ++index) {
            const double position = (index + 0.16 + 0.68 * random_unit(seed)) / count;
            const long column = static_cast<long>(position * span);
            const double local = time + 8.0 - 43.0 * std::clamp(position, 0.0, 1.0);
            const double departure = 22 + 49 * random_unit(seed);
            const double lifespan = journey * (0.70 + 0.52 * random_unit(seed));
            const double arrival = departure + lifespan;
            const double age = local - departure;
            const double shift = (random_unit(seed) - 0.5) * scale(31, dpi);
            const double bend = (random_unit(seed) - 0.5) * scale(24, dpi);
            landings[side].push_back({column, time - local + arrival});
            if (age < 0 || age > lifespan + 120) continue;
            const long goal = edge(column, side != 0);
            const auto point = [&](double t, float& px, float& py) {
                const double p = std::clamp(t, 0.0, 1.0);
                const double ease = p * p * (3 - 2 * p);
                px = static_cast<float>(inset + column + (1 - ease) * shift + std::sin(p * 3.14159265) * bend);
                py = static_cast<float>(std::lerp(double(seam), double(goal), ease));
            };
            const double t = age / lifespan;
            const double lifetime = std::clamp((lifespan + 120 - age) / 120, 0.0, 1.0);
            const float energy = static_cast<float>(std::min(1.0, lifetime * (0.38 + 0.30 * std::clamp(age / 75, 0.0, 1.0))
                * (1 + 0.75 * opening_flash(time, duration))));
            float hx, hy, tx, ty, mx, my;
            point(t, hx, hy);
            point(t - 0.20, tx, ty);
            point(t - 0.09, mx, my);
            lights.push_back(light_of(hx, hy, tx, ty, mx, my, static_cast<float>(scale(index % 7 == 0 ? 6 : 4, dpi)), energy,
                index % 7 == 0, 3));
        }
    }
    for (long column = 0; column < span; column += step) {
        const double local = time + 8.0 - 43.0 * std::clamp(column / double(span), 0.0, 1.0);
        if (local < 0) continue;
        const long x = inset + column;
        const long right = std::min(x + step, W - inset);
        rail(seam_out, x, right, seam, 0.42 + 0.58 * std::exp(-local / 160));
        for (int side = 0; side < 2; ++side) {
            double first = 1000000;
            for (const auto& landing : landings[side])
                first = std::min(first, landing.time + std::abs(column - landing.column) * 2.6);
            const double settle = settled ? 1.0 : std::clamp((time - first) / 108, 0.0, 1.0);
            rail(edge_out, x, right, edge(column, side != 0), 0.92 * settle * settle * (3 - 2 * settle));
        }
    }
}
}  // namespace legacy

// 新旧逐矩形比：位置、大小、颜色都要一样。
template <class Calls>
bool same_fills(const std::vector<legacy::Fill>& old, const Calls& calls, const char* what) {
    bool same = old.size() == calls.size();
    for (size_t k = 0; same && k < old.size(); ++k) {
        const auto& o = old[k];
        const auto& n = calls[k];
        same = n.op == "rect" && n.rect.left == o.left && n.rect.top == o.top && n.rect.right == o.right
            && n.rect.bottom == o.bottom && n.color.r == o.color.r && n.color.g == o.color.g && n.color.b == o.color.b;
        if (!same)
            std::printf("  %s #%zu: old %ld,%ld,%ld,%ld (%d,%d,%d) new %ld,%ld,%ld,%ld (%d,%d,%d)\n", what, k, o.left, o.top,
                o.right, o.bottom, o.color.r, o.color.g, o.color.b, n.rect.left, n.rect.top, n.rect.right, n.rect.bottom,
                n.color.r, n.color.g, n.color.b);
    }
    if (old.size() != calls.size()) std::printf("  %s: old %zu fills, new %zu\n", what, old.size(), calls.size());
    return same;
}

void test_legacy_patrol() {
    std::printf("legacy patrol\n");
    const legacy::Glow glow{{2, 8, 5}, {0x45, 0xE8, 0x8F}, {0x56, 0xD8, 0xFF}, {0xFF, 0xAE, 0x4D}, {0xF4, 0xFF, 0xE9}};
    auto doc = parse_json(R"({"glow_deep": "#020805", "glow_a": "#45E88F", "glow_b": "#56D8FF", "glow_c": "#FFAE4D",
        "glow_hot": "#F4FFE9", "presets": [{"name": "patrol", "radius": 8}]})");
    CHECK(doc.ok);
    for (const int dpi : {96, 120, 144, 192}) {
        const double s = dpi / 96.0;
        const long fl = 7, ft = 5, fw = 661, fh = 187;
        for (const double t : {0.03, 0.2, 0.37, 0.55, 0.71, 0.9, 0.98}) {
            Runtime runtime;
            const auto report = runtime.load(doc.value);
            for (const auto& line : report.lines) std::printf("  log: %s\n", line.c_str());
            Painter painter;
            const auto painted = painter.load(runtime, doc.value);
            for (const auto& line : painted.lines) std::printf("  paint: %s\n", line.c_str());
            Layout layout;
            layout.panel = {0, 0, fw / s, fh / s};
            layout.dpi = s;
            runtime.set_layout(layout);
            runtime.dispatch({EventKind::open}, 1);
            Event key{EventKind::key};
            key.count = 1;
            runtime.dispatch(key, 2);
            runtime.advance(2 + t * 1.2);
            Recording canvas;
            painter.paint(runtime, Layer::glow, canvas, s, fl, ft);
            const auto old = legacy::runner(fl, ft, fl + fw, ft + fh, legacy::scale(8, dpi), dpi, t, glow);
            char what[64];
            std::snprintf(what, sizeof(what), "patrol dpi %d t %.2f", dpi, t);
            CHECK(same_fills(old, canvas.calls, what));
        }
    }
}

void test_legacy_arrow_glow() {
    std::printf("legacy arrow_glow\n");
    const legacy::Glow glow{{2, 8, 5}, {0x45, 0xE8, 0x8F}, {0x56, 0xD8, 0xFF}, {0xFF, 0xAE, 0x4D}, {0xF4, 0xFF, 0xE9}};
    auto doc = parse_json(R"({"glow_deep": "#020805", "glow_a": "#45E88F", "glow_b": "#56D8FF", "glow_c": "#FFAE4D",
        "glow_hot": "#F4FFE9", "presets": ["arrow_glow"]})");
    CHECK(doc.ok);
    for (const int dpi : {96, 144, 192}) {
        const double s = dpi / 96.0;
        const long prev[4]{560, 70, 560 + 2 * legacy::scale(14, dpi), 70 + 2 * legacy::scale(14, dpi)};
        const long next[4]{prev[2] + 4, 70, prev[2] + 4 + 2 * legacy::scale(14, dpi), prev[3]};
        // (悬停方向, 按下方向, 按下进度)
        struct Case {
            int hover, press;
            double t;
        };
        for (const Case c : {Case{-1, 0, 0}, Case{1, 0, 0}, Case{0, 1, 0.1}, Case{1, 1, 0.1}, Case{1, 1, 0.47}, Case{1, 1, 0.53},
                 Case{-1, -1, 0.93}, Case{0, -1, 0.6}}) {
            Runtime runtime;
            runtime.load(doc.value);
            Painter painter;
            const auto painted = painter.load(runtime, doc.value);
            for (const auto& line : painted.lines) std::printf("  paint: %s\n", line.c_str());
            Layout layout;
            layout.panel = {0, 0, 700 / s, 120 / s};
            layout.dpi = s;
            layout.has_arrows = true;
            const auto pt = [&](const long b[4]) { return Rect{b[0] / s, b[1] / s, (b[2] - b[0]) / s, (b[3] - b[1]) / s}; };
            layout.arrow_prev = pt(prev);
            layout.arrow_next = pt(next);
            layout.arrow_hover = c.hover;
            runtime.set_layout(layout);
            runtime.dispatch({EventKind::open}, 1);
            if (c.press) {
                Event press{EventKind::arrow_press};
                press.direction = c.press;
                runtime.dispatch(press, 2);
                Event hover{EventKind::hover};   // 之后的事件不能改写按下那一刻的方向
                runtime.dispatch(hover, 2.01);
            }
            runtime.advance(2 + c.t * 0.18);
            Recording canvas;
            painter.paint(runtime, Layer::front, canvas, s, 0, 0);
            std::vector<legacy::Ring> old;
            for (const int direction : {-1, 1}) {
                const auto part = legacy::arrow_glow(direction < 0 ? prev : next, dpi, c.hover == direction,
                    c.press == direction ? c.t : -1, glow);
                old.insert(old.end(), part.begin(), part.end());
            }
            // 旧代码按「箭头」分组画，新的按积木顺序画；两个箭头互不重叠，按位置排序后逐个比。
            const auto key = [](long l, long t, long d) { return std::tuple(l, t, d); };
            std::sort(old.begin(), old.end(), [&](const auto& a, const auto& b) { return key(a.left, a.top, a.diameter) < key(b.left, b.top, b.diameter); });
            auto calls = canvas.calls;
            std::sort(calls.begin(), calls.end(), [&](const auto& a, const auto& b) { return key(a.rect.left, a.rect.top, a.radius) < key(b.rect.left, b.rect.top, b.radius); });
            bool same = old.size() == calls.size();
            for (size_t k = 0; same && k < old.size(); ++k) {
                const auto& o = old[k];
                const auto& n = calls[k];
                same = n.op == "ring" && n.rect.left == o.left && n.rect.top == o.top && n.rect.right == o.right
                    && n.rect.bottom == o.bottom && n.radius == o.diameter && n.width == o.width
                    && n.color.r == o.color.r && n.color.g == o.color.g && n.color.b == o.color.b;
                if (!same)
                    std::printf("  dpi %d case %d/%d/%.2f #%zu: old %ld,%ld,%ld,%ld d%ld w%ld (%d,%d,%d) new %ld,%ld,%ld,%ld d%ld w%ld (%d,%d,%d)\n",
                        dpi, c.hover, c.press, c.t, k, o.left, o.top, o.right, o.bottom, o.diameter, o.width, o.color.r,
                        o.color.g, o.color.b, n.rect.left, n.rect.top, n.rect.right, n.rect.bottom, n.radius, n.width,
                        n.color.r, n.color.g, n.color.b);
            }
            if (old.size() != calls.size())
                std::printf("  dpi %d case %d/%d/%.2f: old %zu rings, new %zu\n", dpi, c.hover, c.press, c.t, old.size(), calls.size());
            CHECK(same);
        }
    }
}

void test_group() {
    std::printf("group\n");
    auto doc = parse_json(R"json({ "effects": [
      { "type": "group", "id": "dots", "on": "key", "duration": 1, "layer": "glow", "repeat": 3,
        "delay": "i * 0.2", "when": "p < 0.9",
        "effects": [
          { "type": "shape", "id": "box", "x": "10 + i * 20", "y": 5, "w": 4, "h": "group.n", "color": "#FF0000",
            "opacity": 0.5 },
          { "type": "particles", "id": "pair", "count": 2, "x": "100 + group.i * 10 + i", "y": "rand(1) * 0", "color": "#00FF00",
            "when": "group.i != 1" },
          { "type": "group", "effects": [] } ] },
      { "type": "group", "repeat": 1000, "effects": [ { "type": "shape", "id": "lone", "on": "open", "static": true,
        "x": 0, "y": 0, "w": 1, "h": 1, "color": "#0000FF", "layer": "front" } ] }
    ] })json");
    CHECK(doc.ok);
    Runtime runtime;
    const auto report = runtime.load(doc.value);
    for (const auto& line : report.lines) std::printf("  log: %s\n", line.c_str());
    CHECK(report.effects == 6 + 64);   // 3 份 × 2 个子积木；repeat 夹到 64
    CHECK(runtime.effects().size() > 2 && runtime.effects()[0].id == "dots/box" && runtime.effects()[2].copy == 1);
    CHECK(near(runtime.effects()[2].delay, 0.2) && near(runtime.effects()[4].delay, 0.4));
    Painter painter;
    const auto painted = painter.load(runtime, doc.value);
    for (const auto& line : painted.lines) std::printf("  paint: %s\n", line.c_str());
    Layout layout;
    layout.panel = {0, 0, 300, 100};
    layout.dpi = 1;
    runtime.set_layout(layout);
    runtime.dispatch({EventKind::open}, 1);
    Event key{EventKind::key};
    key.count = 1;
    runtime.dispatch(key, 2);
    runtime.advance(2.3);   // 份 0、1 已开始，份 2 还在 delay 里
    Recording canvas;
    painter.paint(runtime, Layer::glow, canvas, 1, 0, 0);
    // 份 0：box(10) + pair(100, 101)；份 1：box(30)，pair 被 when 挡掉
    std::vector<long> lefts;
    for (const auto& call : canvas.calls) lefts.push_back(call.rect.left);
    CHECK((lefts == std::vector<long>{10, 100, 101, 30}));
    CHECK(!canvas.calls.empty() && canvas.calls[0].rect.bottom == 8 && canvas.calls[0].color.a == 128);
    runtime.advance(2.5);
    Recording later;
    painter.paint(runtime, Layer::glow, later, 1, 0, 0);
    CHECK(later.calls.size() == 7);   // 三份都在画：3 个 box + 份 0、2 的 pair（各 2 个粒子）
    // 组里同一份的积木共用种子
    const Instance* a = nullptr;
    const Instance* b = nullptr;
    for (const auto& instance : runtime.instances()) {
        if (instance.effect->id == "dots/box" && instance.effect->copy == 0) a = &instance;
        if (instance.effect->id == "dots/pair" && instance.effect->copy == 0) b = &instance;
    }
    CHECK(a && b && a->seed == b->seed);
}

void test_legacy_seal_seam() {
    std::printf("legacy seal / seam\n");
    const legacy::Glow glow{{2, 8, 5}, {0x45, 0xE8, 0x8F}, {0x56, 0xD8, 0xFF}, {0xFF, 0xAE, 0x4D}, {0xF4, 0xFF, 0xE9}};
    const legacy::Rgb border{0x3E, 0x9E, 0x6C};
    auto doc = parse_json(R"({"glow_deep": "#020805", "glow_a": "#45E88F", "glow_b": "#56D8FF", "glow_c": "#FFAE4D",
        "glow_hot": "#F4FFE9", "presets": ["seal", "seam"]})");
    CHECK(doc.ok);
    for (const int dpi : {96, 120, 144, 192}) {
        const double s = dpi / 96.0;
        const long W = 661, H = 187;
        // 两种末尾位置：一种正常贴在词后，一种被夹到右下角
        for (const long last_right : {420L, 655L}) {
            const long last_bottom = 120, seam_y = 64;
            for (const double t : {0.04, 0.15, 0.3, 0.5, 0.8, 0.97}) {
                Runtime runtime;
                const auto report = runtime.load(doc.value);
                for (const auto& line : report.lines) std::printf("  log: %s\n", line.c_str());
                Painter painter;
                const auto painted = painter.load(runtime, doc.value);
                for (const auto& line : painted.lines) std::printf("  paint: %s\n", line.c_str());
                Layout layout;
                layout.panel = {0, 0, W / s, H / s};
                layout.inner = {1 / s, 1 / s, (W - 2) / s, (H - 2) / s};
                layout.last = {300 / s, 70 / s, (last_right - 300) / s, (last_bottom - 70) / s};
                layout.seam = {20 / s, seam_y / s, (W - 40) / s, 1 / s};
                layout.count = 4;
                layout.dpi = s;
                runtime.set_layout(layout);
                runtime.set_color("border", Value::rgba(border.r / 255.0, border.g / 255.0, border.b / 255.0));
                runtime.dispatch({EventKind::open}, 1);
                Event key{EventKind::key};
                key.count = 1;
                runtime.dispatch(key, 2);
                char what[80];
                // 落款：0.64 秒
                runtime.advance(2 + t * 0.64);
                Recording base, glow_layer;
                painter.paint(runtime, Layer::base, base, s, 0, 0);
                const auto old_seal = legacy::seal(1, 1, W - 1, H - 1, last_right, last_bottom, dpi, t, glow);
                std::snprintf(what, sizeof(what), "seal dpi %d last %ld t %.2f", dpi, last_right, t);
                CHECK(same_fills(old_seal, base.calls, what));
                // 熔线：1.5 秒，光层（落款在光层也有一份，先画；熔线是另一个时刻，单独取）
                Runtime flow;
                flow.load(doc.value);
                Painter flow_painter;
                flow_painter.load(flow, doc.value);
                flow.set_layout(layout);
                flow.set_color("border", Value::rgba(border.r / 255.0, border.g / 255.0, border.b / 255.0));
                flow.dispatch({EventKind::open}, 1);
                flow.dispatch(key, 2);
                const double seconds = t * 1.5;
                flow.advance(2 + seconds + 0.7);   // 落款 0.64 秒后已经画完，光层里只剩熔线
                Recording seam_calls;
                flow_painter.paint(flow, Layer::glow, seam_calls, s, 0, 0);
                const double at = seconds + 0.7;
                const double strength = std::min({1.0, at / 0.16, (1.5 - at) / 0.25});
                const auto old_seam = at < 1.5 ? legacy::seam(W, seam_y, dpi, at, strength, border, glow) : std::vector<legacy::Fill>{};
                // 新的把每列 4 块写成「主点 + 3 个 parts」，顺序和旧的一样
                std::snprintf(what, sizeof(what), "seam dpi %d t %.2f", dpi, at);
                CHECK(same_fills(old_seam, seam_calls.calls, what));
                (void)glow_layer;
            }
        }
    }
}

void test_legacy_decode() {
    std::printf("legacy decode\n");
    auto doc = parse_json(R"({"presets": ["decode"]})");
    Runtime runtime;
    runtime.load(doc.value);
    Painter painter;
    const auto painted = painter.load(runtime, doc.value);
    for (const auto& line : painted.lines) std::printf("  paint: %s\n", line.c_str());
    runtime.dispatch({EventKind::open}, 10);
    bool same = true;
    // 时间取半毫秒处：旧代码是整数毫秒，新的是秒，正好落在整数毫秒上时浮点会差一点点
    for (int ms = 0; ms < 420 && same; ++ms) {
        runtime.advance(10 + (ms + 0.5) / 1000.0);
        for (size_t length = 1; length <= 7 && same; ++length)
            for (size_t index = 0; index < 5 && same; ++index) {
                const auto style = painter.text_fx(runtime, index, 5, length, 0, size_t(-1));
                const size_t old = legacy::decode_revealed(length, index, ms + 0.5);
                const size_t now = style.garbled ? style.revealed : length;
                if (now != old) {
                    std::printf("  decode ms %d len %zu index %zu: old %zu new %zu\n", ms, length, index, old, now);
                    same = false;
                }
            }
    }
    CHECK(same);
    runtime.advance(10.5);   // 0.42 秒后不再乱码
    CHECK(!painter.text_fx(runtime, 0, 5, 4, 0, 0).garbled);
    // 选字规则和旧代码一模一样
    const std::u32string junk = U"鍏叡浜ら€";
    const std::u32string classic = U"锟斤拷烫屯";
    const std::u32string word = U"公共交通汽车";
    std::uint32_t state = 7;
    bool rule = true;
    for (int k = 0; k < 2000; ++k) {
        state = state * 1664525u + 1013904223u;
        const size_t revealed = k % 7;
        for (const auto& j : {junk, std::u32string{}})
            rule = rule && garble_tail(word, j, classic, std::min(revealed, word.size()), state)
                == legacy::decode_garbage(j, word.size(), std::min(revealed, word.size()), state);
    }
    CHECK(rule);
}

void test_legacy_border() {
    std::printf("legacy border\n");
    const legacy::Rgb border{0x3E, 0x9E, 0x6C};
    auto doc = parse_json(R"({"presets": [{"name": "border", "radius": 10, "seconds": 0.9}]})");
    for (const int dpi : {96, 120, 144, 192}) {
        const double s = dpi / 96.0;
        const long W = 640, H = 120;
        for (const double phase : {0.0, 0.03, 0.2, 0.49, 0.77, 0.999, 1.5}) {
            Runtime runtime;
            const auto report = runtime.load(doc.value);
            for (const auto& line : report.lines) std::printf("  log: %s\n", line.c_str());
            Painter painter;
            const auto painted = painter.load(runtime, doc.value);
            for (const auto& line : painted.lines) std::printf("  paint: %s\n", line.c_str());
            Layout layout;
            layout.panel = {0, 0, W / s, H / s};
            layout.inner = {1 / s, 1 / s, (W - 2) / s, (H - 2) / s};
            layout.dpi = s;
            runtime.set_layout(layout);
            runtime.set_color("border", Value::rgba(border.r / 255.0, border.g / 255.0, border.b / 255.0));
            runtime.dispatch({EventKind::open}, 1);
            runtime.advance(1 + phase * 0.9);
            Recording calls;
            painter.paint(runtime, Layer::content, calls, s, 0, 0);
            // 静止后（1.5）画满；旧代码 phase 2 也是画满
            const auto old = legacy::border(0, 0, W, H, legacy::scale(10, dpi), dpi, border, phase);
            bool same = old.size() == calls.calls.size();
            for (size_t k = 0; same && k < old.size(); ++k) {
                const auto& call = calls.calls[k];
                same = call.op == "polyline" && call.width == old[k].width && call.color.r == old[k].color.r
                    && call.color.g == old[k].color.g && call.color.b == old[k].color.b
                    && call.points.size() == old[k].points.size();
                for (size_t j = 0; same && j < call.points.size(); ++j)
                    same = call.points[j].x == old[k].points[j].first && call.points[j].y == old[k].points[j].second;
            }
            if (!same) std::printf("  border dpi %d phase %.3f: old %zu strokes, new %zu\n", dpi, phase, old.size(), calls.calls.size());
            CHECK(same);
        }
    }
}

void test_legacy_post() {
    std::printf("legacy scanlines / glitch\n");
    const legacy::Glow glow{{2, 8, 5}, {0x45, 0xE8, 0x8F}, {0x56, 0xD8, 0xFF}, {0xFF, 0xAE, 0x4D}, {0xF4, 0xFF, 0xE9}};
    auto doc = parse_json(R"({"glow_deep": "#020805", "glow_a": "#45E88F", "glow_b": "#56D8FF", "glow_c": "#FFAE4D",
        "glow_hot": "#F4FFE9", "presets": ["glitch", "scanlines"]})");
    std::uint32_t random = 99;
    const auto next = [&] { random = random * 1664525u + 1013904223u; return random >> 8; };
    for (const int dpi : {96, 144, 192}) {
        const double s = dpi / 96.0;
        const int W = 300, H = 90, margin = 7, stride = W + 2 * margin, rows = H + 2 * margin;
        for (const double t : {0.0, 0.1, 0.2, 0.3, 0.33, 0.6}) {
            std::vector<std::uint32_t> source(static_cast<size_t>(stride) * rows);
            for (auto& p : source) {
                const unsigned a = next() % 5 == 0 ? 0 : next() % 256;
                const unsigned r = a ? next() % (a + 1) : 0, g = a ? next() % (a + 1) : 0, b = a ? next() % (a + 1) : 0;
                p = (a << 24) | (r << 16) | (g << 8) | b;
            }
            Runtime runtime;
            runtime.load(doc.value);
            Painter painter;
            const auto painted = painter.load(runtime, doc.value);
            for (const auto& line : painted.lines) std::printf("  paint: %s\n", line.c_str());
            Layout layout;
            layout.panel = {0, 0, W / s, H / s};
            layout.dpi = s;
            runtime.set_layout(layout);
            const double start = 8.4;   // 4.2 秒的整数倍：光带相位从 0 开始，和旧的毫秒钟对得上
            runtime.dispatch({EventKind::open}, start);
            runtime.advance(start + t);
            std::uint32_t seed = 0;
            for (const auto& instance : runtime.instances())
                if (instance.effect->id == "glitch.open") seed = instance.seed;
            auto mine = source;
            painter.filter(runtime, {mine.data(), stride, margin, margin, W, H}, s);
            auto old = source;
            legacy::CyberPost post;
            post.pixels = old.data();
            post.stride = stride;
            post.left = post.top = margin;
            post.width = W;
            post.height = H;
            post.dpi = dpi;
            post.scanlines = post.roll = true;
            post.now = static_cast<unsigned long long>(std::llround((start + t) * 1000)) % 4200;
            post.glitch = t < 0.34 ? (t * 1000) / 340.0 : -1;
            post.glitch_age = static_cast<unsigned long long>(std::llround(t * 1000));
            post.seed = seed;
            post.tint_a = glow.a;
            post.tint_b = glow.b;
            post.tint_hot = glow.hot;
            legacy::cyber_post(post);
            size_t differ = 0;
            for (size_t k = 0; k < old.size(); ++k) differ += old[k] != mine[k];
            if (differ) {
                std::printf("  post dpi %d t %.2f: %zu pixels differ; rows:", dpi, t, differ);
                for (int y = 0; y < rows; ++y)
                    for (int x = 0; x < stride; ++x)
                        if (old[size_t(y) * stride + x] != mine[size_t(y) * stride + x]) { std::printf(" %d", y - margin); break; }
                std::printf("\n");
            }
            CHECK(differ == 0);
        }
    }
}

void test_legacy_pour() {
    std::printf("legacy pour\n");
    const legacy::Glow glow{{2, 8, 5}, {0x45, 0xE8, 0x8F}, {0x56, 0xD8, 0xFF}, {0xFF, 0xAE, 0x4D}, {0xF4, 0xFF, 0xE9}};
    auto doc = parse_json(R"({"glow_deep": "#020805", "glow_a": "#45E88F", "glow_b": "#56D8FF", "glow_c": "#FFAE4D",
        "glow_hot": "#F4FFE9", "presets": ["pour"]})");
    for (const int dpi : {96, 120, 144, 192}) {
        const double s = dpi / 96.0;
        const long W = 661, H = 187;
        for (const double t : {0.05, 0.2, 0.37, 0.53, 0.71, 0.93}) {   // 避开 0.5：液面头正好落在整数上，浮点差一点就差一列
            Runtime runtime;
            runtime.load(doc.value);
            Painter painter;
            const auto painted = painter.load(runtime, doc.value);
            for (const auto& line : painted.lines) std::printf("  paint: %s\n", line.c_str());
            Layout layout;
            layout.panel = {0, 0, W / s, H / s};
            layout.inner = {1 / s, 1 / s, (W - 2) / s, (H - 2) / s};
            layout.dpi = s;
            runtime.set_layout(layout);
            runtime.dispatch({EventKind::open}, 1);
            Event key{EventKind::key};
            key.count = 1;
            runtime.dispatch(key, 2);
            runtime.advance(2 + t * 0.76);
            Recording calls;
            painter.paint(runtime, Layer::base, calls, s, 0, 0);
            const auto old = legacy::pour(1, 1, W - 1, H - 1, dpi, t, glow);
            size_t differ = old.sheet.size() == calls.sheet.size() ? 0 : 1;
            for (size_t k = 0; !differ && k < old.sheet.size(); ++k) differ += old.sheet[k] != calls.sheet[k];
            const bool placed = old.x == calls.sheet_x && old.y == calls.sheet_y && old.w == calls.sheet_w && old.h == calls.sheet_h;
            if (differ || !placed)
                std::printf("  pour dpi %d t %.2f: sheet %ldx%ld vs %ldx%ld, %zu pixels differ\n", dpi, t, old.w, old.h,
                    calls.sheet_w, calls.sheet_h, differ);
            CHECK(placed && differ == 0);
            Recording sparks;
            for (const auto& call : calls.calls) if (call.op != "sheet") sparks.calls.push_back(call);
            char what[64];
            std::snprintf(what, sizeof(what), "pour sparks dpi %d t %.2f", dpi, t);
            CHECK(same_fills(old.sparks, sparks.calls, what));
        }
    }
}

bool same_lights(const std::vector<Light>& old, const std::vector<Light>& mine, const char* what) {
    if (old.size() != mine.size()) {
        std::printf("  %s: old %zu lights, new %zu\n", what, old.size(), mine.size());
        return false;
    }
    for (size_t k = 0; k < old.size(); ++k) {
        const Light& a = old[k];
        const Light& b = mine[k];
        const float d = std::max({std::abs(a.head_x - b.head_x), std::abs(a.head_y - b.head_y), std::abs(a.tail_x - b.tail_x),
            std::abs(a.tail_y - b.tail_y), std::abs(a.mid_x - b.mid_x), std::abs(a.mid_y - b.mid_y), std::abs(a.radius - b.radius)});
        if (d > 0.01f || std::abs(a.intensity - b.intensity) > 1e-4f || a.leading != b.leading || a.tone != b.tone) {
            std::printf("  %s #%zu: old (%.3f,%.3f r%.3f i%.4f L%d T%d) new (%.3f,%.3f r%.3f i%.4f L%d T%d)\n", what, k,
                a.head_x, a.head_y, a.radius, a.intensity, a.leading, a.tone, b.head_x, b.head_y, b.radius, b.intensity,
                b.leading, b.tone);
            return false;
        }
    }
    return true;
}

void test_legacy_orbit_exit() {
    std::printf("legacy orbit / exit\n");
    auto doc = parse_json(R"({"presets": [{"name": "orbit", "duration": 900}, "exit"]})");
    for (const int dpi : {96, 120, 144, 192}) {
        const double s = dpi / 96.0;
        const long W = 661, H = 187, world_w = 840, world_h = 190, off_x = -12, off_y = -2;
        const float eased = 640.5f;
        for (const double t : {0.05, 0.31, 0.9, 2.7, 13.4}) {
            Runtime runtime;
            const auto report = runtime.load(doc.value);
            for (const auto& line : report.lines) std::printf("  log: %s\n", line.c_str());
            Painter painter;
            const auto painted = painter.load(runtime, doc.value);
            for (const auto& line : painted.lines) std::printf("  paint: %s\n", line.c_str());
            Layout layout;
            layout.panel = {0, 0, W / s, H / s};
            layout.world = {off_x / s, off_y / s, world_w / s, world_h / s};
            layout.smooth = {0, 0, eased / s, H / s};
            layout.dpi = s;
            runtime.set_layout(layout);
            runtime.dispatch({EventKind::open}, 1);
            runtime.advance(1 + t);
            std::uint32_t seed = 0;
            for (const auto& instance : runtime.instances())
                if (instance.effect->id.rfind("orbit/", 0) == 0) seed = instance.seed;
            Recording calls;
            painter.paint(runtime, Layer::glow, calls, s, 0, 0);
            const auto old = legacy::orbit(W, H, dpi, t * 1000, 900, seed, world_w, world_h, off_x, off_y, eased);
            char what[64];
            std::snprintf(what, sizeof(what), "orbit dpi %d t %.2f", dpi, t);
            CHECK(same_lights(old, calls.lights, what));
            if (t > 3) continue;
            // 关闭：常驻的星轨停掉，飞散开始
            runtime.dispatch({EventKind::close}, 1 + t);
            const double age = 0.04 + t * 0.12;
            runtime.advance(1 + t + age);
            std::uint32_t exit_seed = 0;
            for (const auto& instance : runtime.instances())
                if (instance.effect->id == "exit") exit_seed = instance.seed;
            Recording gone;
            painter.paint(runtime, Layer::glow, gone, s, 0, 0);
            std::snprintf(what, sizeof(what), "exit dpi %d age %.3f", dpi, age);
            CHECK(same_lights(legacy::exit_lights(W, H, dpi, age * 1000, exit_seed), gone.lights, what));
        }
    }
}

std::string hex(legacy::Rgb c) {
    char text[8];
    std::snprintf(text, sizeof(text), "#%02X%02X%02X", c.r, c.g, c.b);
    return text;
}

// 旧 paint_layers + draw_mist 的参照副本：每次 AlphaBlend 记成一条调用（裁剪是图层矩形 ∩ 稳定画布上的底图区域）。
namespace legacy {
long mul_div(long a, long b, long c) {   // Windows MulDiv：四舍五入（.5 远离 0）
    const long long n = static_cast<long long>(a) * b;
    const long long q = (std::llabs(n) * 2 + c) / (2LL * c);
    return static_cast<long>(n < 0 ? -q : q);
}
std::vector<Recording::Call> layers(const std::vector<LayerSpec>& specs, long W, long H, double seconds, long space_w,
    long space_h, long off_x, long off_y) {
    std::vector<Recording::Call> out;
    const long cl = 1, ct = 1, width = W - 2, height = H - 2;
    for (const auto& layer : specs) {
        if (!layer.opacity) continue;
        const long x = cl + mul_div(layer.x, width, 10000), y = ct + mul_div(layer.y, height, 10000);
        const long w = std::max(1L, mul_div(layer.w, width, 10000)), h = std::max(1L, mul_div(layer.h, height, 10000));
        const auto op = static_cast<std::uint8_t>(layer.opacity);
        if (layer.kind == LayerSpec::Kind::image) {
            if (seconds < 0) {
                out.push_back({"image", {x, y, x + w, y + h}, 0, 0, {0, 0, 0, op}});
                continue;
            }
            const long sw = mul_div(layer.w, space_w, 10000), sh = mul_div(layer.h, space_h, 10000);
            const long left = x + off_x, top = y + off_y;
            const PixelRect clip{std::max(x, left), std::max(y, top), std::min(x + w, left + sw), std::min(y + h, top + sh)};
            if (clip.width() <= 0 || clip.height() <= 0) continue;
            const long pad_x = std::max(1L, sw / 18), pad_y = std::max(1L, sh / 7);
            const double breath = 0.5 + 0.5 * std::sin(seconds * 0.54 + 0.8);
            const long far_x = std::lround(pad_x * 0.75 * std::sin(seconds * 0.34));
            const long far_y = std::lround(pad_y * 0.56 * std::sin(seconds * 0.46));
            const long near_x = std::lround(pad_x * 0.88 * std::sin(seconds * 0.42 + 2.1));
            const long near_y = std::lround(pad_y * 0.74 * std::sin(seconds * 0.37 + 1.2));
            const auto blit = [&](long dx, long dy, long px, long py, double amount) {
                const long l = left - px + dx, t = top - py + dy;
                out.push_back({"clip", clip, 0, 0, {}});
                out.push_back({"image", {l, t, l + sw + px * 2, t + sh + py * 2}, 0, 0,
                    {0, 0, 0, static_cast<std::uint8_t>(std::lround(op * amount))}});
                out.push_back({"unclip", {}, 0, 0, {}});
            };
            blit(far_x, far_y, pad_x, pad_y, 1);
            blit(near_x, near_y, pad_x + pad_x / 2, pad_y + pad_y / 3, 0.25 + 0.15 * breath);
        } else if (layer.kind == LayerSpec::Kind::ellipse) {
            // 旧代码：裁到 CreateEllipticRgn(x, y, x + w, y + h) 再铺；画布的椭圆含右下边，所以是 (x, y, x + w - 1, y + h - 1)。
            if (w > 1 && h > 1)
                out.push_back({"ellipse", {x, y, x + w - 1, y + h - 1}, 0, 0, {layer.r, layer.g, layer.b, op}});
        } else {
            out.push_back({"rect", {x, y, x + w, y + h}, 0, 0, {layer.r, layer.g, layer.b, op}});
        }
    }
    return out;
}
}  // namespace legacy

void test_legacy_layers() {
    std::printf("legacy layers / mist\n");
    {
        // 70 个静止图层（通电有 60 个）不占实例名额：敲键的短效果照样能触发。
        std::vector<LayerSpec> many(70);
        for (size_t k = 0; k < many.size(); ++k) many[k].x = static_cast<int>(k * 100);
        auto blocks = layer_effects(many, false, "skin.image");
        blocks.push_back(Json::make_object({{"type", Json::make_string("shape")}, {"on", Json::make_string("key")},
            {"duration", Json::make_number(0.5)}, {"x", Json::make_number(0)}, {"y", Json::make_number(0)},
            {"w", Json::make_number(4)}, {"h", Json::make_number(4)}, {"color", Json::make_string("#FFFFFF")}}));
        Runtime runtime;
        const auto report = runtime.load(Json::make_object({{"effects", Json::make_array(std::move(blocks))}}));
        CHECK(report.skipped == 0);
        runtime.dispatch({EventKind::open}, 1);
        for (int k = 0; k < 80; ++k) runtime.dispatch({EventKind::key}, 1.1 + k * 0.01);
        size_t layers = 0, keys = 0;
        for (const auto& instance : runtime.instances()) (instance.effect->still ? layers : keys) += 1;
        CHECK(layers == 70 && keys == 1);
    }
    using K = LayerSpec::Kind;
    const std::vector<std::vector<LayerSpec>> skins{
        // 离析：底图在最下面，上面压一堆纯色块
        {{K::image, 0, 0, 10000, 10000, 240}, {K::rect, 0, 0, 3788, 2308, 70, 5, 2, 3}, {K::rect, 76, 385, 333, 154, 220, 244, 246, 255},
         {K::rect, 9894, 8769, 30, 846, 220, 244, 246, 255}, {K::rect, 2273, 9615, 4848, 77, 140, 45, 226, 230},
         {K::rect, 7955, 9154, 15, 538, 170, 244, 246, 255}},
        // 简约女巫：负坐标的椭圆、局部底图
        {{K::rect, 0, 0, 10000, 600, 255, 109, 92, 232}, {K::ellipse, 6000, -5000, 6400, 11800, 59, 185, 175, 248},
         {K::ellipse, -800, 4500, 3300, 7800, 48, 120, 212, 227}, {K::image, 8800, 800, 600, 3200, 255}},
        // 通电：底图在最上面、很淡
        {{K::rect, 0, 0, 10000, 104, 50, 4, 17, 11}, {K::ellipse, 228, 100, 91, 240, 150, 232, 179, 102},
         {K::ellipse, 250, 158, 47, 125, 230, 4, 17, 11}, {K::image, 0, 0, 10000, 10000, 40}},
    };
    for (size_t which = 0; which < skins.size(); ++which) {
        for (const bool mist : {false, true}) {
            Json doc = Json::make_object({{"effects", Json::make_array(layer_effects(skins[which], mist, "skin.image"))},
                {"assets", Json::make_object({{"skin.image", Json::make_string("AAAA")}})}});
            for (const int dpi : {96, 120, 144, 192}) {
                const double s = dpi / 96.0;
                for (const auto& [W, H, space_w, space_h, off_x, off_y] : {std::array<long, 6>{661, 187, 840, 190, -12, -2},
                         std::array<long, 6>{401, 93, 401, 93, 0, 0}, std::array<long, 6>{938, 260, 1200, 300, 7, -31}}) {
                    for (const bool still : {false, true}) {
                        for (const double t : {0.0, 0.37, 2.9, 11.6, 47.25}) {
                            Runtime runtime;
                            const auto report = runtime.load(doc);
                            for (const auto& line : report.lines) std::printf("  log: %s\n", line.c_str());
                            Painter painter;
                            const auto painted = painter.load(runtime, doc);
                            for (const auto& line : painted.lines) std::printf("  paint: %s\n", line.c_str());
                            CHECK(report.skipped == 0 && painted.lines.empty());
                            Layout layout;
                            layout.panel = {0, 0, W / s, H / s};
                            layout.inner = {1 / s, 1 / s, (W - 2) / s, (H - 2) / s};
                            layout.world = {off_x / s, off_y / s, space_w / s, space_h / s};
                            layout.dpi = s;
                            runtime.set_layout(layout);
                            runtime.set_reduced_motion(still);
                            runtime.dispatch({EventKind::open}, 1);
                            runtime.advance(1 + t);
                            Recording calls;
                            painter.paint(runtime, Layer::base, calls, s, 0, 0);
                            const auto old = legacy::layers(skins[which], W, H, mist && !still ? t : -1, space_w, space_h, off_x, off_y);
                            bool same = old.size() == calls.calls.size();
                            for (size_t k = 0; same && k < old.size(); ++k) {
                                const auto& a = old[k];
                                const auto& b = calls.calls[k];
                                same = a.op == b.op && a.rect.left == b.rect.left && a.rect.top == b.rect.top
                                    && a.rect.right == b.rect.right && a.rect.bottom == b.rect.bottom && a.color.r == b.color.r
                                    && a.color.g == b.color.g && a.color.b == b.color.b && a.color.a == b.color.a;
                                if (!same)
                                    std::printf("  #%zu 旧 %s (%ld,%ld,%ld,%ld) a%d / 新 %s (%ld,%ld,%ld,%ld) a%d\n", k, a.op.c_str(),
                                        a.rect.left, a.rect.top, a.rect.right, a.rect.bottom, a.color.a, b.op.c_str(), b.rect.left,
                                        b.rect.top, b.rect.right, b.rect.bottom, b.color.a);
                            }
                            if (!same)
                                std::printf("  FAIL layers skin %zu mist %d dpi %d %ldx%ld still %d t %.2f: 旧 %zu 条 / 新 %zu 条\n", which,
                                    mist, dpi, W, H, still, t, old.size(), calls.calls.size());
                            CHECK(same);
                        }
                    }
                }
            }
        }
    }
}

// 旧 paint_sonar 的参照副本（声呐），线段换成等价的 1 像素宽矩形，Ellipse + 宽笔记成 pen。
namespace legacy {
struct Sonar {
    long long start = 0, until = 0, echo = 0;   // 毫秒；0 = 没有
    int dir = 1;
    long echo_x = 0;
};
std::vector<Recording::Call> sonar(long W, long H, int dpi, int pad, size_t letters, long long now, const Sonar& st,
    bool enabled, bool closing, Rgb surface, Rgb border) {
    static constexpr double trench[25]{.26, .22, .29, .25, .37, .33, .40, .39, .58, .88, .95, .89, .77, .80, .74, .46, .28,
        .31, .24, .51, .83, .76, .38, .32, .36};
    std::vector<Recording::Call> out;
    const auto put = [&](const char* op, long l, long t, long r, long b, Rgb c, long width = 0) {
        out.push_back({op, {l, t, r, b}, 0, width,
            {static_cast<std::uint8_t>(c.r), static_cast<std::uint8_t>(c.g), static_cast<std::uint8_t>(c.b), 255}});
    };
    const long bl = 1, bt = 1, br = W - 1, bb = H - 1;
    const long left = bl + scale(pad, dpi), right = br - scale(pad, dpi), rail = bb - scale(12, dpi);
    const long dot = std::max(1L, scale(1, dpi)), step = std::max(1L, scale(12, dpi));
    if (left >= right) return out;
    const Rgb trace{68, 230, 206}, warm{255, 206, 125};
    put("rect", left, rail, right, rail + dot, mix(surface, border, .35));
    const double trail = now < st.until ? std::min(1.0, double(st.until - now) / 112.0) : 0;
    const bool echoing = st.echo && now - st.echo < 220;
    const double age = echoing ? double(now - st.echo) : 0;
    const long origin = std::clamp(st.echo_x, left, right - 1);
    const auto radius_at = [&](int delay) {
        const double t = std::clamp((age - delay) / (220 - delay), 0.0, 1.0);
        return step + static_cast<long>((right - left) * .73 * (1 - (1 - t) * (1 - t)));
    };
    const long first_radius = echoing ? radius_at(0) : 0;
    const long second_radius = echoing && age >= 42 ? radius_at(42) : 0;
    const double remaining = st.until > now ? std::min(1.0, double(st.until - now) / 264.0) : 0;
    const double sampled = double(std::min<size_t>(letters, 24)) - remaining * remaining;
    const double extent = enabled ? 1.0 - .9 * std::exp(-.16 * std::max(0.0, sampled)) : 1.0;
    const long frontier = right - static_cast<long>((right - left) * extent);
    const long shelf = rail - scale(19, dpi), relief = scale(14, dpi);
    const long stride = std::max(2L, scale(3, dpi));
    for (long x = left; x <= right; x += stride) {
        const double u = (x - left) / double(right - left);
        const double sample = u * 24;
        const size_t i = std::min(static_cast<size_t>(sample), size_t(23));
        const double f = sample - double(i);
        const double slope = trench[i + 1] - trench[i];
        const double depth = trench[i] + slope * f * f * (3 - 2 * f);
        const long y = shelf + static_cast<long>(relief * depth);
        if (x < frontier) {
            if ((x - left) / stride % 8 == 0) put("rect", x, y, x + 1, y + 1, mix(surface, trace, .36));
            continue;
        }
        const double distance = std::abs(double(x - origin));
        const double hit = echoing ? std::max(0.0, 1 - std::abs(distance - first_radius) / (step * 3.0)) : 0;
        const double glint = hit * std::min(1.0, .28 + 3 * std::abs(slope));
        const double sweep = trail * std::max(0.0, 1 - (x - frontier) / (step * 2.0));
        const Rgb crest = mix(trace, {239, 255, 247}, glint);
        put("rect", x, y, x + 1, rail - dot, mix(surface, crest, .15 + .48 * glint));
        const Rgb lit = mix(surface, crest, std::min(1.0, .48 + .52 * glint + .40 * sweep));
        const long x2 = std::min(right, x + stride);
        if (x2 > x) put("rect", x, y, x2, y + 1, lit);
        if (glint > .25) put("rect", x, y - static_cast<long>(scale(5, dpi) * glint), x + 1, y + dot, lit);
    }
    const double phase = double((now - st.start) % 264) / 264.0;
    const double head = st.dir > 0 ? phase : 1.0 - phase;
    for (long x = left, index = 0; x < right; x += step, ++index) {
        const double position = (x - left) / double(right - left);
        const double behind = (head - position) * st.dir;
        const double light = behind >= 0.0 && behind < .27 ? trail * (1.0 - behind / .27) : 0;
        const long from_origin = std::abs(x - origin);
        const double wake = echoing ? std::max(0.0, 1.0 - std::abs(double(from_origin - first_radius)) / (3.0 * step)) : 0;
        const double afterglow = second_radius
            ? std::max(0.0, 1.0 - std::abs(double(from_origin - second_radius)) / (2.0 * step)) : 0;
        const double response = std::max(wake, .55 * afterglow) * (1 - age / 220);
        const Rgb ink = mix(surface, mix(trace, warm, .65 * response), .22 + .78 * std::max(light, response));
        const long tick = (index % 4 == 0 ? 4 : 2) + static_cast<long>(2 * response);
        put("rect", x, rail - dot * tick, x + dot, rail + dot, ink);
    }
    if (trail > 0) {
        const long x = left + static_cast<long>((right - left - dot) * head);
        put("rect", x, rail - 5 * dot, x + dot, rail + 3 * dot, mix(surface, trace, trail));
    }
    if (!echoing) return out;
    const long center = closing ? (bt + bb) / 2 : rail - dot;
    const long depth = closing ? std::max(1L, (bb - bt) / 2 - scale(5, dpi)) : scale(6, dpi);
    const PixelRect clip{left, closing ? bt : rail - depth, right, bb};
    const auto clipped = [&](auto draw) {
        out.push_back({"clip", clip, 0, 0, {}});
        draw();
        out.push_back({"unclip", {}, 0, 0, {}});
    };
    for (int delay : {42, 0}) {
        if (age < delay) continue;
        const double progress = (age - delay) / (220 - delay);
        const double travel = 1 - (1 - progress) * (1 - progress);
        const long rx = delay ? second_radius : first_radius;
        const long ry = dot + static_cast<long>((depth - dot) * travel);
        const Rgb hue = delay ? border : trace;
        const double energy = (1 - progress) * (delay ? .72 : 1.0);
        clipped([&] { put("pen", origin - rx, center - ry, origin + rx + 1, center + ry + 1, mix(surface, hue, .25 * energy),
                          (delay ? 3 : 5) * dot); });
        clipped([&] { put("pen", origin - rx, center - ry, origin + rx + 1, center + ry + 1,
                          mix(surface, mix(hue, {234, 255, 249}, .40), energy), dot); });
    }
    const double flash = std::max(0.0, 1 - age / 115);
    const long reach = (2 + static_cast<long>(3 * flash)) * dot;
    const Rgb beacon = mix(surface, warm, .88 * (1 - age / 220));
    clipped([&] {
        for (long y = -reach; y <= reach; y += dot) {
            const long half = reach - std::abs(y);
            put("rect", origin - half, center + y, origin + half + dot, center + y + dot, beacon);
        }
    });
    if (flash > 0) {
        const long distance = 7 * dot + static_cast<long>((1 - flash) * 8 * dot);
        const Rgb flare = mix(surface, warm, flash);
        clipped([&] {
            put("rect", origin - distance - 4 * dot, center, origin - distance, center + dot, flare);
            put("rect", origin + distance, center, origin + distance + 4 * dot, center + dot, flare);
            put("rect", origin, center - distance, origin + dot, center - distance + 3 * dot, flare);
            put("rect", origin, center + distance - 3 * dot, origin + dot, center + distance, flare);
        });
    }
    return out;
}
}  // namespace legacy

bool same_calls(const std::vector<Recording::Call>& old, const std::vector<Recording::Call>& now, const char* what) {
    bool same = old.size() == now.size();
    bool printed = false;
    for (size_t k = 0; k < std::min(old.size(), now.size()) && !printed; ++k) {
        const auto& a = old[k];
        const auto& b = now[k];
        const bool equal = a.op == b.op && a.rect.left == b.rect.left && a.rect.top == b.rect.top && a.rect.right == b.rect.right
            && a.rect.bottom == b.rect.bottom && a.width == b.width && a.color.r == b.color.r && a.color.g == b.color.g
            && a.color.b == b.color.b && a.color.a == b.color.a;
        same = same && equal;
        printed = !equal;
        if (!equal)
            std::printf("  #%zu 旧 %s (%ld,%ld,%ld,%ld) w%ld %02X%02X%02X%02X / 新 %s (%ld,%ld,%ld,%ld) w%ld %02X%02X%02X%02X\n", k,
                a.op.c_str(), a.rect.left, a.rect.top, a.rect.right, a.rect.bottom, a.width, a.color.r, a.color.g, a.color.b,
                a.color.a, b.op.c_str(), b.rect.left, b.rect.top, b.rect.right, b.rect.bottom, b.width, b.color.r, b.color.g,
                b.color.b, b.color.a);
    }
    if (!same) std::printf("  FAIL %s: 旧 %zu 条 / 新 %zu 条\n", what, old.size(), now.size());
    return same;
}

void test_legacy_sonar() {
    std::printf("legacy sonar\n");
    const legacy::Rgb surface{20, 33, 55}, border{118, 220, 217};
    const int pad = 15;
    for (const bool enabled : {true, false}) {
        for (const int dpi : {96, 120, 144, 192}) {
            const double s = dpi / 96.0;
            for (const auto& [W, H] : {std::array<long, 2>{520, 118}, std::array<long, 2>{361, 97}}) {
                Json args = Json::make_object({{"pad", Json::make_number(pad)}});
                std::string error;
                auto extra = parse_json(expand_preset("sonar.layers", args, error));
                CHECK(extra.ok);
                std::vector<LayerSpec> layers{{LayerSpec::Kind::image, 0, 0, 10000, 10000, 235}};
                Json doc = Json::make_object({{"effects", Json::make_array(layer_effects(layers, false, "skin.image", &extra.value))},
                    {"assets", Json::make_object({{"skin.image", Json::make_string("AAAA")}})},
                    {"presets", Json::make_array({Json::make_object({{"name", Json::make_string("sonar")}, {"pad", Json::make_number(pad)}})})}});
                Runtime runtime;
                const auto report = runtime.load(doc);
                for (const auto& line : report.lines) std::printf("  log: %s\n", line.c_str());
                Painter painter;
                const auto painted = painter.load(runtime, doc);
                for (const auto& line : painted.lines) std::printf("  paint: %s\n", line.c_str());
                CHECK(report.skipped == 0 && painted.lines.empty());
                runtime.set_color("background", Value::rgba(surface.r / 255.0, surface.g / 255.0, surface.b / 255.0, 1));
                runtime.set_color("border", Value::rgba(border.r / 255.0, border.g / 255.0, border.b / 255.0, 1));
                runtime.set_reduced_motion(!enabled);
                legacy::Sonar st;
                size_t letters = 3;
                bool closing = false;
                const auto layout_now = [&] {
                    Layout layout;
                    layout.panel = {0, 0, W / s, H / s};
                    layout.inner = {1 / s, 1 / s, (W - 2) / s, (H - 2) / s};
                    layout.world = layout.panel;
                    layout.dpi = s;
                    layout.letters = double(letters);
                    layout.closing = closing;
                    runtime.set_layout(layout);
                };
                layout_now();
                // 旧宿主的状态机：敲键 / 删字 / 翻页 / 上屏（只在开着动效时动）
                const auto scan = [&](long long now, int dir, bool page) {
                    if (!enabled) return;
                    if (page || now >= st.until || dir != st.dir) st.start = now;
                    st.dir = dir;
                    st.until = now + 264;
                };
                const auto send = [&](long long ms, Event event) {
                    layout_now();
                    runtime.dispatch(event, ms / 1000.0);
                };
                const auto look = [&](long long ms, const char* label) {
                    layout_now();
                    runtime.advance(ms / 1000.0);
                    Recording calls;
                    painter.paint(runtime, Layer::base, calls, s, 0, 0);
                    // 图层：按勘测进度裁掉左边（关着动效时不裁）
                    std::vector<Recording::Call> old;
                    const long IL = 1, IR = W - 1;
                    const double remaining = st.until > ms ? std::min(1.0, double(st.until - ms) / 264.0) : 0;
                    const double extent = 1.0 - .9 * std::exp(-.16 * std::max(0.0, double(std::min<size_t>(letters, 24)) - remaining * remaining));
                    const long cut = enabled ? IR - static_cast<long>((IR - IL) * extent) : IL;
                    old.push_back({"clip", {cut, 1, IR, H - 1}, 0, 0, {}});
                    old.push_back({"image", {1, 1, W - 1, H - 1}, 0, 0, {0, 0, 0, 235}});
                    old.push_back({"unclip", {}, 0, 0, {}});
                    const auto sonar = legacy::sonar(W, H, dpi, pad, letters, ms, st, enabled, closing, surface, border);
                    old.insert(old.end(), sonar.begin(), sonar.end());
                    char what[96];
                    std::snprintf(what, sizeof(what), "sonar %s dpi %d %ldx%ld %s @%lld", enabled ? "on" : "off", dpi, W, H, label, ms);
                    CHECK(same_calls(old, calls.calls, what));
                };
                send(1000, {EventKind::open});
                scan(1000, 1, true);
                for (const long long dt : {0, 50, 130, 263, 400}) look(1000 + dt, "open");
                letters = 4;
                send(1100, {EventKind::key});
                scan(1100, 1, false);
                look(1150, "key");
                letters = 5;
                send(1180, {EventKind::key});
                scan(1180, 1, false);
                for (const long long dt : {0, 33, 200, 290}) look(1180 + dt, "key2");
                letters = 4;
                send(1500, {EventKind::backspace});
                scan(1500, -1, false);
                for (const long long dt : {10, 140}) look(1500 + dt, "backspace");
                Event page{EventKind::page};
                page.direction = 1;
                send(1900, page);
                scan(1900, 1, true);
                look(1977, "page");
                // 上屏（不关面板）：回声从选中的词发出
                Event commit{EventKind::commit};
                commit.x = 140 / s;
                commit.w = 61 / s;
                send(2300, commit);
                if (enabled) {
                    st.echo = 2300;
                    st.echo_x = (140 + 201) / 2;
                }
                for (const long long dt : {0, 20, 41, 42, 43, 100, 219, 220, 260}) look(2300 + dt, "echo");
                // 上屏并关掉面板：回声挪到面板中线，窗口淡出
                commit.x = 300 / s;
                commit.w = 44 / s;
                commit.committed = true;
                send(2700, commit);
                if (enabled) {
                    st.echo = 2700;
                    st.echo_x = (300 + 344) / 2;
                    st.until = 0;
                }
                closing = true;
                for (const long long dt : {0, 30, 71, 72, 150, 219}) {
                    look(2700 + dt, "closing");
                    const double raw = painter.window_opacity(runtime);
                    const double opacity = raw < 0 ? 1 : raw;   // 没有窗口积木在作用：宿主当不透明
                    const long long expect = enabled ? 255 * (148 - (std::max<long long>(dt, 72) - 72)) / 148 : 255;
                    if (std::lround(opacity * 255) != expect)
                        std::printf("  FAIL sonar fade dpi %d @%lld: %.4f vs %lld\n", dpi, dt, opacity * 255, expect);
                    CHECK(std::lround(opacity * 255) == expect);
                }
            }
        }
    }
}

void test_legacy_reveal_cut() {
    std::printf("legacy reveal / cut\n");
    const legacy::Glow glow{{8, 4, 28}, {148, 104, 255}, {89, 193, 255}, {245, 115, 245}, {255, 245, 199}};
    const legacy::Rgb neon[4]{glow.a, glow.b, legacy::mix(glow.a, glow.hot, 0.45), legacy::mix(glow.c, glow.hot, 0.40)};
    const legacy::Rgb bloom = legacy::mix(glow.a, glow.deep, 0.62);
    const legacy::Rgb tint{70, 85, 104};
    const legacy::Rgb rail_halo = legacy::mix(glow.a, glow.deep, 0.55), rail_body = glow.a,
        rail_top = legacy::mix(glow.a, glow.hot, 0.62);
    for (const int orbit : {0, 1}) {
        const double D = orbit ? 760 : 1100;
        const int stars = orbit ? 40 : 64;
        char json[1024];
        std::snprintf(json, sizeof(json),
            R"({"presets": [{"name": "reveal", "ms": %g, "stars": %d, "radius": 9, "orbit": %d, "seconds": %g, "flight": %g,)"
            R"( "settle": %g, "n0": "%s", "n1": "%s", "n2": "%s", "n3": "%s", "bloom": "%s"}%s)"
            R"( {"name": "cut", "ms": %g, "radius": 9, "halo_c": "%s", "body_c": "%s", "top_c": "%s"}]})",
            D, stars, orbit, (D + 790) / 1000, (130 + D + 260) / 1000, (130 + 3 * D + 400) / 1000, hex(neon[0]).c_str(),
            hex(neon[1]).c_str(), hex(neon[2]).c_str(), hex(neon[3]).c_str(), hex(bloom).c_str(), orbit ? "," : "], \"x\": [", D, hex(rail_halo).c_str(),
            hex(rail_body).c_str(), hex(rail_top).c_str());
        auto doc = parse_json(json);
        CHECK(doc.ok);
        for (const int dpi : {96, 144, 192}) {
            const double s = dpi / 96.0;
            const long W = 2 * (233 + 7 * (dpi / 48)) + 1, H = 2 * (61 + dpi / 24);
            const long first_right = 141 + dpi / 3, seam = 47 + dpi / 12;
            const long initial = first_right + legacy::scale(5, dpi);
            for (const double t : {0.0, 0.037, 0.12, 0.29, 0.53, 0.91, 1.37, 2.9, 4.4}) {
                Runtime runtime;
                const auto report = runtime.load(doc.value);
                for (const auto& line : report.lines) std::printf("  log: %s\n", line.c_str());
                Painter painter;
                const auto painted = painter.load(runtime, doc.value);
                for (const auto& line : painted.lines) std::printf("  paint: %s\n", line.c_str());
                Layout layout;
                layout.panel = {0, 0, W / s, H / s};
                layout.first = {20 / s, 60 / s, (first_right - 20) / s, 30 / s};
                layout.seam = {10 / s, seam / s, (W - 20) / s, 1 / s};
                layout.glow_panel = true;
                layout.dpi = s;
                runtime.set_color("border", Value::rgba(tint.r / 255.0, tint.g / 255.0, tint.b / 255.0));
                runtime.set_layout(layout);
                runtime.dispatch({EventKind::open}, 1);
                runtime.advance(1 + t);
                std::uint32_t reveal_seed = 0, cut_seed = 0;
                for (const auto& instance : runtime.instances()) {
                    if (instance.effect->id.rfind("reveal/", 0) == 0) reveal_seed = instance.seed;
                    if (instance.effect->id.rfind("cut/", 0) == 0) cut_seed = instance.seed;
                }
                const double ms = t * 1000;
                char what[96];
                // 沉积显现：描边 + 飞星（content 层）
                std::vector<legacy::Flight> flights;
                std::vector<double> arrivals;
                legacy::star_field(stars, D, reveal_seed, flights, arrivals);
                std::vector<legacy::Fill> fills;
                std::vector<Light> lights;
                legacy::particle_reveal(W, H, legacy::scale(9, dpi), dpi, tint, ms, D, false, initial, flights, arrivals,
                    orbit == 0, neon, bloom, fills, lights);
                Recording content;
                painter.paint(runtime, Layer::content, content, s, 0, 0);
                std::snprintf(what, sizeof(what), "reveal orbit %d dpi %d t %.3f", orbit, dpi, t);
                CHECK(same_fills(fills, content.calls, what));
                std::vector<Light> visible;
                for (const auto& light : lights) if (light.intensity > 0) visible.push_back(light);
                CHECK(same_lights(visible, content.lights, what));
                // 底板显现 + 描边光晕
                MaskFrame mask;
                painter.mask(runtime, W, H, s, mask);
                const bool split = orbit == 1;
                const bool ready = split ? ms >= 420 : ms > D + 790;
                CHECK(mask.cover == !ready);
                CHECK(mask.edge == split);
                double worst = 0;
                long wx = 0, wy = 0;
                for (long y = 0; mask.cover && y < H; ++y)
                    for (long x = 0; x < W; ++x) {
                        double old;
                        if (split) {
                            const double distance = y < seam ? (seam - y) / double(seam) : (y - seam) / double(std::max(1L, H - seam - 1));
                            old = legacy::cut_edge(legacy::cut_opening(x / double(W - 1), ms, D), distance);
                        } else {
                            old = legacy::deposited(x, y, W, H, ms, D, initial, dpi, arrivals);
                        }
                        const double diff = std::abs(old - mask.coverage[static_cast<size_t>(y * W + x)]);
                        if (diff > worst) { worst = diff; wx = x; wy = y; }
                    }
                if (worst > 1e-9) std::printf("  %s mask: worst %.3g at %ld,%ld\n", what, worst, wx, wy);
                CHECK(worst <= 1e-9);
                double halo_worst = 0;
                for (long x = 0; split && x < W; ++x)
                    halo_worst = std::max(halo_worst, std::abs(legacy::cut_edge(legacy::cut_opening(x / double(W - 1), std::min(ms, 420.0), D), 0.94)
                        - mask.halo[static_cast<size_t>(x)]));
                if (halo_worst > 1e-9) std::printf("  %s halo: worst %.3g\n", what, halo_worst);
                CHECK(halo_worst <= 1e-9);
                if (!split) continue;
                // 裂口：接缝轨道、上下边轨、光点（glow 层）
                std::vector<legacy::Fill> seam_fills, edge_fills;
                std::vector<Light> cut_lights;
                legacy::draw_cut(W, H, seam, dpi, std::min(ms, 1600.0), D, legacy::scale(9, dpi), cut_seed ^ 0xb12eau, rail_halo,
                    rail_body, rail_top, seam_fills, edge_fills, cut_lights);
                seam_fills.insert(seam_fills.end(), edge_fills.begin(), edge_fills.end());
                Recording glow_calls;
                painter.paint(runtime, Layer::glow, glow_calls, s, 0, 0);
                std::snprintf(what, sizeof(what), "cut dpi %d t %.3f", dpi, t);
                CHECK(same_fills(seam_fills, glow_calls.calls, what));
                std::vector<Light> shown;
                for (const auto& light : cut_lights) if (light.intensity > 0) shown.push_back(light);
                CHECK(same_lights(shown, glow_calls.lights, what));
            }
        }
    }
}

// 遮罩的耗时：和旧的逐像素 reveal_at 比（单线程，只打印，不判）。
void bench_mask() {
    auto doc = parse_json(R"({"presets": [{"name": "reveal", "ms": 900, "stars": 40}]})");
    Runtime runtime;
    runtime.load(doc.value);
    Painter painter;
    painter.load(runtime, doc.value);
    const double s = 1.5;
    const long W = 690, H = 260;
    Layout layout;
    layout.panel = {0, 0, W / s, H / s};
    layout.first = {10, 30, 90, 20};
    layout.glow_panel = true;
    layout.dpi = s;
    runtime.set_layout(layout);
    runtime.dispatch({EventKind::open}, 1);
    runtime.advance(1.4);
    MaskFrame mask;
    painter.mask(runtime, W, H, s, mask);
    const auto begin = std::chrono::steady_clock::now();
    for (int k = 0; k < 10; ++k) painter.mask(runtime, W, H, s, mask);
    const double mine = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() / 10;
    std::vector<legacy::Flight> flights;
    std::vector<double> arrivals;
    legacy::star_field(40, 900, 7, flights, arrivals);
    double sink = 0;
    const auto old_begin = std::chrono::steady_clock::now();
    for (int k = 0; k < 10; ++k)
        for (long y = 0; y < H; ++y)
            for (long x = 0; x < W; ++x) sink += legacy::deposited(x, y, W, H, 400 + k, 900, 150, 144, arrivals);
    const double old = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - old_begin).count() / 10;
    std::printf("bench mask %ldx%ld: engine %.2f ms, legacy %.2f ms per frame (%g)\n", W, H, mine, old, sink > 0 ? 1.0 : 0.0);
}

void test_legacy_resize_fade() {
    std::printf("legacy resize / fade\n");
    auto doc = parse_json(R"({"presets": ["resize", {"name": "fade", "ms": 90, "seconds": 0.09}]})");
    for (const int dpi : {96, 120, 144, 192}) {
        const double s = dpi / 96.0;
        for (const long from : {420L, 700L}) {
            const long to = 560, H = 120;
            for (const double t : {0.03, 0.11, 0.2, 0.33, 0.41}) {
                Runtime runtime;
                runtime.load(doc.value);
                Painter painter;
                const auto painted = painter.load(runtime, doc.value);
                for (const auto& line : painted.lines) std::printf("  paint: %s\n", line.c_str());
                Layout layout;
                layout.panel = {0, 0, to / s, H / s};
                layout.dpi = s;
                runtime.set_layout(layout);
                runtime.dispatch({EventKind::open}, 1);
                Event resize{EventKind::resize};
                resize.dw = (to - from) / s;
                runtime.dispatch(resize, 2);
                runtime.advance(2 + t);
                std::uint32_t seed = 0;
                for (const auto& instance : runtime.instances())
                    if (instance.effect->id == "resize") seed = instance.seed;
                Recording calls;
                painter.paint(runtime, Layer::glow, calls, s, 0, 0);
                char what[64];
                std::snprintf(what, sizeof(what), "resize dpi %d from %ld t %.2f", dpi, from, t);
                CHECK(same_fills(legacy::resize(from, to, H, dpi, t * 1000, seed), calls.calls, what));
            }
        }
    }
    // 淡入：旧的是 96 + elapsed·159 / 时长（整数毫秒）
    Runtime runtime;
    runtime.load(doc.value);
    Painter painter;
    painter.load(runtime, doc.value);
    runtime.dispatch({EventKind::open}, 5);
    bool same = true;
    for (int ms = 0; ms <= 100 && same; ++ms) {
        runtime.advance(5 + ms / 1000.0);
        const double opacity = painter.window_opacity(runtime);
        const int old = ms >= 90 ? 255 : 96 + ms * 159 / 90;
        const int now = opacity < 0 ? 255 : static_cast<int>(std::lround(opacity * 255));
        if (old != now) {
            std::printf("  fade ms %d: old %d new %d\n", ms, old, now);
            same = false;
        }
    }
    CHECK(same);
}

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
        // 每个预设都要能整段加载、编译：运行时和画家都不能报错。
        // 带素材的预设（mist）默认用名为 image 的素材。
        auto doc = parse_json("{\"assets\": {\"image\": \"AAAA\"}, \"presets\": [{\"name\": \"" + std::string(name) + "\"}]}");
        Runtime runtime;
        const auto report = runtime.load(doc.value);
        Painter painter;
        const auto painted = painter.load(runtime, doc.value);
        for (const auto& line : report.lines) std::printf("  %s log: %s\n", std::string(name).c_str(), line.c_str());
        for (const auto& line : painted.lines) std::printf("  %s paint: %s\n", std::string(name).c_str(), line.c_str());
        CHECK(report.skipped == 0 && painted.lines.empty());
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
        "#12345678", "pi", " ", ".5", "1e", "##", "@", "\xE4\xB8\xAD", "field(", "lcg(", "abs(", "floor(", "lerp(",
        "max(", "sqrt("};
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
            // 数字快路径必须和完整求值逐位一致。
            if (result.program.type() == Type::number) {
                const double fast = result.program.number(frame);
                if (!(fast == v.v[0] || (std::isnan(fast) && std::isnan(v.v[0])))) {
                    ++failures;
                    std::printf("  FAIL: 快路径 %.17g ≠ 完整求值 %.17g: %s\n", fast, v.v[0], source.c_str());
                }
            }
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
                if (static_cast<size_t>(std::count_if(runtime.instances().begin(), runtime.instances().end(),
                        [](const Instance& i) { return !(i.effect->persistent && i.effect->still); })) > max_instances) {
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
    test_quality();
    test_presets();
    test_legacy_patrol();
    test_group();
    test_legacy_arrow_glow();
    test_legacy_seal_seam();
    test_legacy_decode();
    test_legacy_border();
    test_legacy_post();
    test_legacy_pour();
    test_legacy_orbit_exit();
    test_legacy_resize_fade();
    test_legacy_reveal_cut();
    test_legacy_layers();
    test_legacy_sonar();
    bench_mask();
    fuzz(budget);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
