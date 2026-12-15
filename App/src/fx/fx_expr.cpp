// SPDX-License-Identifier: GPL-3.0-or-later
#include "fx_expr.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace openime::fx {

// ── 名字表 ────────────────────────────────────────────────────────────────

std::uint16_t Scope::variable(std::string_view name, Type type) {
    for (auto& entry : entries_) {
        if (entry.name != name) continue;
        entry.type = type;
        if (entry.constant) {
            entry.constant = false;
            entry.slot = slots_++;
        }
        return entry.slot;
    }
    Entry entry;
    entry.name = std::string(name);
    entry.type = type;
    entry.slot = slots_++;
    entries_.push_back(std::move(entry));
    return entries_.back().slot;
}

void Scope::constant(std::string_view name, Value value, Type type) {
    for (auto& entry : entries_) {
        if (entry.name != name) continue;
        entry.constant = true;
        entry.type = type;
        entry.value = value;
        return;
    }
    Entry entry;
    entry.name = std::string(name);
    entry.type = type;
    entry.constant = true;
    entry.value = value;
    entries_.push_back(std::move(entry));
}

const Scope::Entry* Scope::find(std::string_view name) const {
    for (const auto& entry : entries_)
        if (entry.name == name) return &entry;
    return nullptr;
}

// ── 随机数与噪声 ──────────────────────────────────────────────────────────
// 只用 32 位整数运算，任何平台、任何编译器结果都一样。

namespace {
std::uint32_t mix32(std::uint32_t h) {
    h ^= h >> 16;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;
    return h;
}
double unit_of(std::uint32_t h) { return static_cast<double>(h >> 8) / 16777216.0; }

// 把任意 double 稳定地变成整数格点：先夹到 ±1e9，避免转整数溢出。
std::int64_t lattice(double x) {
    if (!std::isfinite(x)) return 0;
    return static_cast<std::int64_t>(std::floor(std::clamp(x, -1e9, 1e9)));
}
double lattice_value(std::int64_t a, std::int64_t b) {
    std::uint32_t h = mix32(static_cast<std::uint32_t>(a) * 0x9e3779b1u ^ 0x68e31da4u);
    h = mix32(h ^ (static_cast<std::uint32_t>(b) * 0x85ebca77u));
    return unit_of(h);
}
double fade(double f) { return f * f * (3 - 2 * f); }
}  // namespace

double random_unit(std::uint32_t seed, std::uint32_t index, std::uint32_t trigger, double k) {
    const auto key = static_cast<std::uint32_t>(lattice(k * 256.0));
    std::uint32_t h = mix32(seed ^ 0x2545f491u);
    h = mix32(h ^ (index * 0x9e3779b1u));
    h = mix32(h ^ (trigger * 0x7feb352du));
    h = mix32(h ^ (key * 0x846ca68bu));
    return unit_of(h);
}

double noise1(double x) {
    if (!std::isfinite(x)) return 0;
    x = std::clamp(x, -1e9, 1e9);
    const auto i = lattice(x);
    const double f = x - static_cast<double>(i);
    const double a = lattice_value(i, 0), b = lattice_value(i + 1, 0);
    return a + (b - a) * fade(f);
}

double noise2(double x, double y) {
    if (!std::isfinite(x) || !std::isfinite(y)) return 0;
    x = std::clamp(x, -1e9, 1e9);
    y = std::clamp(y, -1e9, 1e9);
    const auto i = lattice(x), j = lattice(y);
    const double u = fade(x - static_cast<double>(i)), v = fade(y - static_cast<double>(j));
    const double a = lattice_value(i, j), b = lattice_value(i + 1, j);
    const double c = lattice_value(i, j + 1), d = lattice_value(i + 1, j + 1);
    const double top = a + (b - a) * u, bottom = c + (d - c) * u;
    return top + (bottom - top) * v;
}

bool parse_color(std::string_view text, Value& out) {
    if (text.size() != 7 && text.size() != 9) return false;
    if (text[0] != '#') return false;
    unsigned channels[4]{0, 0, 0, 255};
    for (size_t c = 0; c < (text.size() - 1) / 2; ++c) {
        unsigned value = 0;
        for (size_t k = 0; k < 2; ++k) {
            const char ch = text[1 + c * 2 + k];
            unsigned digit;
            if (ch >= '0' && ch <= '9') digit = ch - '0';
            else if (ch >= 'a' && ch <= 'f') digit = ch - 'a' + 10;
            else if (ch >= 'A' && ch <= 'F') digit = ch - 'A' + 10;
            else return false;
            value = value * 16 + digit;
        }
        channels[c] = value;
    }
    out = Value::rgba(channels[0] / 255.0, channels[1] / 255.0, channels[2] / 255.0, channels[3] / 255.0);
    return true;
}

// ── 指令与函数 ────────────────────────────────────────────────────────────

namespace {
enum Op : std::uint8_t {
    op_const, op_load, op_neg, op_not,
    op_add, op_sub, op_mul, op_div, op_mod, op_pow,
    op_lt, op_le, op_gt, op_ge, op_eq, op_ne,
    op_and, op_or, op_select, op_call,
};
// 二元运算的类型组合（Instruction::mode）
enum Mix : std::uint8_t { nn, cc, cn, nc };

enum Fn : std::uint16_t {
    fn_sin, fn_cos, fn_tan, fn_sqrt, fn_exp, fn_log, fn_abs, fn_floor, fn_ceil, fn_round, fn_fract,
    fn_atan2, fn_pow, fn_mod, fn_step,
    fn_min, fn_max, fn_clamp, fn_lerp, fn_smoothstep,
    fn_noise, fn_rand, fn_lcg, fn_pick, fn_field,
    fn_mix, fn_alpha, fn_rgb, fn_hsv, fn_sample, fn_text, fn_luma, fn_channel, fn_snap,
};

struct FnInfo {
    const char* name;
    Fn id;
    std::uint8_t min_args, max_args;
    bool pure;   // 参数全是常量时能不能在编译期算掉
};
constexpr FnInfo functions[]{
    {"sin", fn_sin, 1, 1, true}, {"cos", fn_cos, 1, 1, true}, {"tan", fn_tan, 1, 1, true},
    {"sqrt", fn_sqrt, 1, 1, true}, {"exp", fn_exp, 1, 1, true}, {"log", fn_log, 1, 1, true},
    {"abs", fn_abs, 1, 1, true}, {"floor", fn_floor, 1, 1, true}, {"ceil", fn_ceil, 1, 1, true},
    {"round", fn_round, 1, 1, true}, {"fract", fn_fract, 1, 1, true},
    {"atan2", fn_atan2, 2, 2, true}, {"pow", fn_pow, 2, 2, true}, {"mod", fn_mod, 2, 2, true},
    {"step", fn_step, 2, 2, true},
    {"min", fn_min, 2, 8, true}, {"max", fn_max, 2, 8, true}, {"clamp", fn_clamp, 3, 3, true},
    {"lerp", fn_lerp, 3, 3, true}, {"smoothstep", fn_smoothstep, 3, 3, true},
    {"noise", fn_noise, 1, 2, true}, {"rand", fn_rand, 0, 1, false}, {"lcg", fn_lcg, 1, 2, false}, {"pick", fn_pick, 2, 17, true},
    {"field", fn_field, 2, 2, false},
    {"mix", fn_mix, 3, 3, true}, {"alpha", fn_alpha, 2, 2, true}, {"rgb", fn_rgb, 3, 4, true},
    {"hsv", fn_hsv, 3, 4, true}, {"sample", fn_sample, 2, 2, false}, {"text", fn_text, 2, 2, true},
    {"luma", fn_luma, 1, 1, true}, {"channel", fn_channel, 2, 2, true},
    {"snap", fn_snap, 1, 1, true},
};

const FnInfo* find_function(std::string_view name) {
    for (const auto& info : functions)
        if (name == info.name) return &info;
    return nullptr;
}

double finite(double x) { return std::isfinite(x) ? x : 0.0; }
double safe_mod(double a, double b) {
    if (b == 0 || !std::isfinite(a) || !std::isfinite(b)) return 0;
    const double r = std::fmod(a, b);
    return r < 0 ? r + std::abs(b) : r;   // 结果和除数同号习惯不同，统一成非负（i % 5 永远 0..4）
}
double clamp01(double x) { return std::clamp(finite(x), 0.0, 1.0); }

Value hsv_color(double h, double s, double v, double a) {
    h = safe_mod(h, 360.0) / 60.0;
    s = clamp01(s);
    v = clamp01(v);
    const int sector = static_cast<int>(h) % 6;
    const double f = h - std::floor(h);
    const double p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
    switch (sector) {
    case 0: return Value::rgba(v, t, p, a);
    case 1: return Value::rgba(q, v, p, a);
    case 2: return Value::rgba(p, v, t, a);
    case 3: return Value::rgba(p, q, v, a);
    case 4: return Value::rgba(t, p, v, a);
    default: return Value::rgba(v, p, q, a);
    }
}

Value binary(std::uint8_t op, std::uint8_t mode, const Value& a, const Value& b) {
    Value out;
    if (mode == nn) {
        const double x = a.v[0], y = b.v[0];
        double r = 0;
        switch (op) {
        case op_add: r = x + y; break;
        case op_sub: r = x - y; break;
        case op_mul: r = x * y; break;
        case op_div: r = y == 0 ? 0 : x / y; break;
        case op_mod: r = safe_mod(x, y); break;
        case op_pow: r = std::pow(x, y); break;
        case op_lt: r = x < y; break;
        case op_le: r = x <= y; break;
        case op_gt: r = x > y; break;
        case op_ge: r = x >= y; break;
        case op_eq: r = x == y; break;
        case op_ne: r = x != y; break;
        case op_and: r = (x != 0) && (y != 0); break;
        case op_or: r = (x != 0) || (y != 0); break;
        }
        out.v[0] = finite(r);
        return out;
    }
    for (int k = 0; k < 4; ++k) {
        const double x = mode == nc ? a.v[0] : a.v[k];
        const double y = mode == cn ? b.v[0] : b.v[k];
        double r = 0;
        switch (op) {
        case op_add: r = x + y; break;
        case op_sub: r = x - y; break;
        case op_mul: r = x * y; break;
        case op_div: r = y == 0 ? 0 : x / y; break;
        }
        out.v[k] = finite(r);
    }
    // 颜色乘 / 除一个数时只缩放 RGB，不动透明度（"亮一倍"不该把半透明变成不透明）。
    if (mode == cn || mode == nc) out.v[3] = mode == cn ? a.v[3] : b.v[3];
    return out;
}

// field(u, v)：和旧 reveal_at 一样，u、v 夹到 0–1，落到网格上双线性插值。没有表时是 0。
double field_at(const Frame* frame, double u, double v) {
    if (!frame || !frame->grid) return 0;
    const Grid& grid = *frame->grid;
    if (grid.cols < 1 || grid.rows < 1 || grid.values.size() != static_cast<size_t>(grid.cols * grid.rows)) return 0;
    const double column = std::clamp(u, 0.0, 1.0) * double(grid.cols - 1);
    const double row = std::clamp(v, 0.0, 1.0) * double(grid.rows - 1);
    const long left = static_cast<long>(column), upper = static_cast<long>(row);
    const long right = std::min(left + 1, grid.cols - 1), lower = std::min(upper + 1, grid.rows - 1);
    const auto at = [&](long cx, long cy) { return grid.values[static_cast<size_t>(cy * grid.cols + cx)]; };
    const double du = column - double(left), dv = row - double(upper);
    return std::lerp(std::lerp(at(left, upper), at(right, upper), du), std::lerp(at(left, lower), at(right, lower), du), dv);
}

Value call(Fn fn, std::uint8_t argc, const Value* x, const Frame* frame) {
    const auto n = [&](int k) { return x[k].v[0]; };
    switch (fn) {
    case fn_sin: return Value::number(std::sin(n(0)));
    case fn_cos: return Value::number(std::cos(n(0)));
    case fn_tan: return Value::number(finite(std::tan(n(0))));
    case fn_sqrt: return Value::number(n(0) > 0 ? std::sqrt(n(0)) : 0);
    case fn_exp: return Value::number(finite(std::exp(std::min(n(0), 700.0))));
    case fn_log: return Value::number(n(0) > 0 ? std::log(n(0)) : 0);
    case fn_abs: return Value::number(std::abs(n(0)));
    case fn_floor: return Value::number(std::floor(n(0)));
    case fn_ceil: return Value::number(std::ceil(n(0)));
    case fn_round: return Value::number(std::round(n(0)));
    case fn_fract: return Value::number(n(0) - std::floor(n(0)));
    case fn_atan2: return Value::number(std::atan2(n(0), n(1)));
    case fn_pow: return Value::number(finite(std::pow(n(0), n(1))));
    case fn_mod: return Value::number(safe_mod(n(0), n(1)));
    case fn_step: return Value::number(n(1) >= n(0) ? 1 : 0);
    case fn_min: {
        double r = n(0);
        for (int k = 1; k < argc; ++k) r = std::min(r, n(k));
        return Value::number(r);
    }
    case fn_max: {
        double r = n(0);
        for (int k = 1; k < argc; ++k) r = std::max(r, n(k));
        return Value::number(r);
    }
    case fn_clamp: return Value::number(std::max(n(1), std::min(n(2), n(0))));
    case fn_lerp: return Value::number(n(0) + (n(1) - n(0)) * n(2));
    case fn_smoothstep: {
        const double span = n(1) - n(0);
        const double t = span == 0 ? (n(2) >= n(1) ? 1.0 : 0.0) : std::clamp((n(2) - n(0)) / span, 0.0, 1.0);
        return Value::number(t * t * (3 - 2 * t));
    }
    case fn_noise: return Value::number(argc == 1 ? noise1(n(0)) : noise2(n(0), n(1)));
    case fn_rand: {
        const double k = argc ? n(0) : 0.0;
        return frame ? Value::number(random_unit(frame->seed, frame->index, frame->trigger, k)) : Value::number(0);
    }
    case fn_lcg: {
        // 从积木种子出发的线性同余序列（state = state·1664525 + 1013904223）的第 n 个数，0–1。
        // 旧代码的随机布局都是这么一个接一个取的；按 n 直接跳过去（O(log n)），不用逐帧模拟。
        if (!frame) return Value::number(0);
        auto steps = static_cast<std::uint64_t>(std::clamp(std::floor(n(0)), 0.0, 1e9));
        std::uint32_t mul = 1, add = 0, a = 1664525u, c = 1013904223u;
        while (steps) {
            if (steps & 1) { mul *= a; add = add * a + c; }
            c = c * a + c;
            a *= a;
            steps >>= 1;
        }
        // 第二个参数是盐：和种子异或，同一个实例里取几条互不相干的序列（旧代码的 seed ^ 常数）。
        const std::uint32_t salt = argc > 1 ? static_cast<std::uint32_t>(std::clamp(std::floor(n(1)), 0.0, 4294967295.0)) : 0u;
        const std::uint32_t state = (frame->seed ^ salt) * mul + add;
        return Value::number(static_cast<double>(state >> 8) / 16777216.0);
    }
    case fn_field: return Value::number(field_at(frame, n(0), n(1)));
    case fn_pick: {
        const int options = argc - 1;
        const auto chosen = static_cast<int>(safe_mod(std::floor(n(0)), options));
        return x[1 + std::clamp(chosen, 0, options - 1)];
    }
    case fn_mix: {
        const double t = n(2);
        Value out;
        for (int k = 0; k < 4; ++k) out.v[k] = x[0].v[k] + (x[1].v[k] - x[0].v[k]) * t;
        return out;
    }
    case fn_alpha: {
        Value out = x[0];
        out.v[3] = clamp01(n(1));
        return out;
    }
    case fn_rgb:
        return Value::rgba(clamp01(n(0) / 255.0), clamp01(n(1) / 255.0), clamp01(n(2) / 255.0),
            argc > 3 ? clamp01(n(3)) : 1.0);
    case fn_hsv: return hsv_color(n(0), n(1), n(2), argc > 3 ? clamp01(n(3)) : 1.0);
    case fn_sample:
        return frame && frame->sample ? frame->sample(n(0), n(1)) : Value::rgba(0, 0, 0, 0);
    case fn_text: return Value{{n(0), std::floor(n(1)), 0, 0}};
    case fn_luma: return Value::number(0.299 * x[0].v[0] + 0.587 * x[0].v[1] + 0.114 * x[0].v[2]);
    case fn_channel: {
        const int k = static_cast<int>(safe_mod(std::floor(n(1)), 4));
        return Value::number(x[0].v[std::clamp(k, 0, 3)]);
    }
    case fn_snap: {   // 每个通道取整到 8 位（和旧 GDI 代码里逐步 lround 的 mix 对齐）
        // 旧代码在 0–255 上算 a + (b − a)·t 再 lround，正好 x.5 时进位；这里在 0–1 上算、乘回 255 时
        // 可能差一点点落到 x.4999…，所以加一个远小于 1/255 精度的偏移，让平局同样进位。
        Value out = x[0];
        for (double& v : out.v) v = std::round(clamp01(v) * 255.0 + 1e-9) / 255.0;
        return out;
    }
    }
    return {};
}

Value unary(std::uint8_t op, std::uint8_t mode, const Value& a) {
    if (op == op_not) return Value::number(a.v[0] == 0 ? 1 : 0);
    Value out = a;
    if (mode == cc) {
        for (int k = 0; k < 3; ++k) out.v[k] = -a.v[k];
    } else {
        out.v[0] = -a.v[0];
    }
    return out;
}

Value sanitize(Value value, Type type) {
    for (auto& c : value.v) c = finite(c);
    if (type == Type::color)
        for (auto& c : value.v) c = std::clamp(c, 0.0, 1.0);
    return value;
}
}  // namespace

Program Program::constant_of(Value value, Type type) {
    Program program;
    program.constants_.push_back(value);
    program.code_.push_back({0, 0, 0});
    program.depth_ = 1;
    program.type_ = type;
    program.numeric_ = type == Type::number;
    return program;
}

// ── 求值 ──────────────────────────────────────────────────────────────────

Value Program::eval(const Frame& frame) const {
    // 编译器保证 depth_ <= 64。
    // 不清零（每个像素都可能求一次值，2 KB 清零比算式本身还贵）；只读写到 top 以内。
    alignas(Value) unsigned char storage[sizeof(Value) * 64];
    Value* stack = reinterpret_cast<Value*>(storage);
    size_t top = 0;
    for (const auto& in : code_) {
        switch (in.op) {
        case op_const: stack[top++] = constants_[in.arg]; break;
        case op_load: stack[top++] = frame.slots ? frame.slots[in.arg] : Value{}; break;
        case op_neg:
        case op_not: stack[top - 1] = unary(in.op, in.mode, stack[top - 1]); break;
        case op_select: {
            const bool pick_a = stack[top - 3].v[0] != 0;
            stack[top - 3] = pick_a ? stack[top - 2] : stack[top - 1];
            top -= 2;
            break;
        }
        case op_call: {
            top -= in.mode;
            stack[top] = call(static_cast<Fn>(in.arg), in.mode, &stack[top], &frame);
            ++top;
            break;
        }
        default:
            stack[top - 2] = binary(in.op, in.mode, stack[top - 2], stack[top - 1]);
            --top;
            break;
        }
    }
    return top ? sanitize(stack[0], type_) : Value{};
}

double Program::number(const Frame& frame) const {
    if (!numeric_) return eval(frame).num();
    double stack[64];
    size_t top = 0;
    for (const auto& in : code_) {
        switch (in.op) {
        case op_const: stack[top++] = constants_[in.arg].v[0]; break;
        case op_load: stack[top++] = frame.slots ? frame.slots[in.arg].v[0] : 0.0; break;
        case op_neg: stack[top - 1] = -stack[top - 1]; break;
        case op_not: stack[top - 1] = stack[top - 1] == 0 ? 1 : 0; break;
        case op_select:
            stack[top - 3] = stack[top - 3] != 0 ? stack[top - 2] : stack[top - 1];
            top -= 2;
            break;
        case op_call: {
            top -= in.mode;
            const double* x = stack + top;
            double r;
            // 常用的几个函数直接算（和 call() 里的写法逐字一样）；其余的打包成 Value 交给 call()。
            switch (in.arg) {
            case fn_abs: r = std::abs(x[0]); break;
            case fn_floor: r = std::floor(x[0]); break;
            case fn_sqrt: r = x[0] > 0 ? std::sqrt(x[0]) : 0; break;
            case fn_min: r = x[0]; for (int k = 1; k < in.mode; ++k) r = std::min(r, x[k]); break;
            case fn_max: r = x[0]; for (int k = 1; k < in.mode; ++k) r = std::max(r, x[k]); break;
            case fn_clamp: r = std::max(x[1], std::min(x[2], x[0])); break;
            case fn_lerp: r = x[0] + (x[1] - x[0]) * x[2]; break;
            case fn_field: r = field_at(&frame, x[0], x[1]); break;
            case fn_smoothstep: {
                const double span = x[1] - x[0];
                const double t = span == 0 ? (x[2] >= x[1] ? 1.0 : 0.0) : std::clamp((x[2] - x[0]) / span, 0.0, 1.0);
                r = t * t * (3 - 2 * t);
                break;
            }
            default: {
                Value args[17];
                for (int k = 0; k < in.mode; ++k) args[k] = Value::number(x[k]);
                r = call(static_cast<Fn>(in.arg), in.mode, args, &frame).v[0];
                break;
            }
            }
            stack[top++] = r;
            break;
        }
        default: {
            const double x = stack[top - 2], y = stack[top - 1];
            double r = 0;
            switch (in.op) {
            case op_add: r = x + y; break;
            case op_sub: r = x - y; break;
            case op_mul: r = x * y; break;
            case op_div: r = y == 0 ? 0 : x / y; break;
            case op_mod: r = safe_mod(x, y); break;
            case op_pow: r = std::pow(x, y); break;
            case op_lt: r = x < y; break;
            case op_le: r = x <= y; break;
            case op_gt: r = x > y; break;
            case op_ge: r = x >= y; break;
            case op_eq: r = x == y; break;
            case op_ne: r = x != y; break;
            case op_and: r = (x != 0) && (y != 0); break;
            case op_or: r = (x != 0) || (y != 0); break;
            }
            stack[top - 2] = finite(r);
            --top;
            break;
        }
        }
    }
    return top ? finite(stack[0]) : 0.0;
}

// ── 翻译成 HLSL（GPU 渲染器 R5） ──────────────────────────────────────────
// 栈机器逐条翻成临时变量：每条指令一个 float。语义照抄上面的 number()：除零得 0、二元运算结果非有限数得 0……
// GPU 上是 32 位浮点，结果和 CPU 的双精度只差舍入（GPU 档的验收是「原理一样」）。

const char* hlsl_prelude() {
    return R"HLSL(
uint fx_mix32(uint h) { h ^= h >> 16; h *= 0x85ebca6bu; h ^= h >> 13; h *= 0xc2b2ae35u; h ^= h >> 16; return h; }
float fx_unit(uint h) { return (float)(h >> 8) / 16777216.0; }
int fx_lattice(float x) { return isfinite(x) ? (int)floor(clamp(x, -1e9, 1e9)) : 0; }
float fx_lv(int a, int b) {
    uint h = fx_mix32((uint)a * 0x9e3779b1u ^ 0x68e31da4u);
    h = fx_mix32(h ^ ((uint)b * 0x85ebca77u));
    return fx_unit(h);
}
float fx_fade(float f) { return f * f * (3 - 2 * f); }
float fx_fin(float x) { return isfinite(x) ? x : 0; }
float fx_noise1(float x) {
    if (!isfinite(x)) return 0;
    x = clamp(x, -1e9, 1e9);
    int i = fx_lattice(x);
    float a = fx_lv(i, 0), b = fx_lv(i + 1, 0);
    return a + (b - a) * fx_fade(x - (float)i);
}
float fx_noise2(float x, float y) {
    if (!isfinite(x) || !isfinite(y)) return 0;
    x = clamp(x, -1e9, 1e9);
    y = clamp(y, -1e9, 1e9);
    int i = fx_lattice(x), j = fx_lattice(y);
    float u = fx_fade(x - (float)i), v = fx_fade(y - (float)j);
    float a = fx_lv(i, j), b = fx_lv(i + 1, j), c = fx_lv(i, j + 1), d = fx_lv(i + 1, j + 1);
    float top = a + (b - a) * u, bottom = c + (d - c) * u;
    return top + (bottom - top) * v;
}
float fx_rand(uint seed, uint index, uint trigger, float k) {
    uint key = (uint)fx_lattice(k * 256.0);
    uint h = fx_mix32(seed ^ 0x2545f491u);
    h = fx_mix32(h ^ (index * 0x9e3779b1u));
    h = fx_mix32(h ^ (trigger * 0x7feb352du));
    h = fx_mix32(h ^ (key * 0x846ca68bu));
    return fx_unit(h);
}
float fx_lcg(uint seed, float n, float salt_value) {
    uint steps = (uint)clamp(floor(n), 0.0, 1e9);
    uint mul = 1, add = 0, a = 1664525u, c = 1013904223u;
    [loop] while (steps != 0) {
        if (steps & 1) { mul *= a; add = add * a + c; }
        c = c * a + c;
        a *= a;
        steps >>= 1;
    }
    uint salt = (uint)clamp(floor(salt_value), 0.0, 4294967040.0);
    uint state = (seed ^ salt) * mul + add;
    return (float)(state >> 8) / 16777216.0;
}
float fx_mod(float a, float b) {
    // 结果落在 [0, |b|)，和 C++ 版一致。不用 fmod：显卡上 fmod(-8, 3) 会得 -2.0000002，加 3 后取整成了 0。
    if (b == 0 || !isfinite(a) || !isfinite(b)) return 0;
    float m = abs(b);
    float r = a - m * floor(a / m);
    if (r >= m) r -= m;
    if (r < 0) r += m;
    return r;
}
float fx_round(float x) { return x < 0 ? -floor(-x + 0.5) : floor(x + 0.5); }
float fx_pow(float x, float y) {
    if (x >= 0) return pow(x, y);
    if (floor(y) != y) return 0;
    float r = pow(-x, y);
    return fmod(abs(y), 2.0) == 1.0 ? -r : r;
}
float fx_smoothstep(float a, float b, float x) {
    float span = b - a;
    float t = span == 0 ? (x >= b ? 1.0 : 0.0) : saturate((x - a) / span);
    return t * t * (3 - 2 * t);
}
)HLSL";
}

namespace {
std::string hlsl_number(double value) {
    if (!std::isfinite(value)) return "0.0";
    char text[48];
    std::snprintf(text, sizeof(text), "%.9g", value);
    std::string out = text;
    if (out.find_first_of(".e") == std::string::npos) out += ".0";
    return out;
}
}  // namespace

bool Program::to_hlsl(const std::function<std::string(std::uint16_t)>& load, const std::string& prefix, std::string& body,
    std::string& result) const {
    if (!numeric_ || code_.empty()) return false;
    std::vector<std::string> stack;
    size_t temp = 0;
    const auto push = [&](const std::string& expression) {
        const std::string name = prefix + std::to_string(temp++);
        body += "    float " + name + " = " + expression + ";\n";
        stack.push_back(name);
    };
    const auto pop = [&] {
        std::string top = stack.back();
        stack.pop_back();
        return top;
    };
    for (const auto& in : code_) {
        switch (in.op) {
        case op_const: push(hlsl_number(constants_[in.arg].v[0])); break;
        case op_load: push(load(in.arg)); break;
        case op_neg: push("-" + pop()); break;
        case op_not: push("(" + pop() + " == 0 ? 1.0 : 0.0)"); break;
        case op_select: {
            const std::string b = pop(), a = pop(), c = pop();
            push("(" + c + " != 0 ? " + a + " : " + b + ")");
            break;
        }
        case op_call: {
            if (stack.size() < in.mode) return false;
            std::vector<std::string> x(stack.end() - in.mode, stack.end());
            stack.resize(stack.size() - in.mode);
            const auto arg = [&](size_t k) { return k < x.size() ? x[k] : std::string("0.0"); };
            std::string r;
            switch (in.arg) {
            case fn_sin: r = "sin(" + arg(0) + ")"; break;
            case fn_cos: r = "cos(" + arg(0) + ")"; break;
            case fn_tan: r = "fx_fin(tan(" + arg(0) + "))"; break;
            case fn_sqrt: r = "(" + arg(0) + " > 0 ? sqrt(" + arg(0) + ") : 0.0)"; break;
            case fn_exp: r = "fx_fin(exp(min(" + arg(0) + ", 700.0)))"; break;
            case fn_log: r = "(" + arg(0) + " > 0 ? log(" + arg(0) + ") : 0.0)"; break;
            case fn_abs: r = "abs(" + arg(0) + ")"; break;
            case fn_floor: r = "floor(" + arg(0) + ")"; break;
            case fn_ceil: r = "ceil(" + arg(0) + ")"; break;
            case fn_round: r = "fx_round(" + arg(0) + ")"; break;
            case fn_fract: r = "(" + arg(0) + " - floor(" + arg(0) + "))"; break;
            case fn_atan2: r = "atan2(" + arg(0) + ", " + arg(1) + ")"; break;
            case fn_pow: r = "fx_fin(fx_pow(" + arg(0) + ", " + arg(1) + "))"; break;
            case fn_mod: r = "fx_mod(" + arg(0) + ", " + arg(1) + ")"; break;
            case fn_step: r = "(" + arg(1) + " >= " + arg(0) + " ? 1.0 : 0.0)"; break;
            case fn_min:
            case fn_max: {
                r = arg(0);
                for (size_t k = 1; k < x.size(); ++k) r = std::string(in.arg == fn_min ? "min(" : "max(") + r + ", " + x[k] + ")";
                break;
            }
            case fn_clamp: r = "max(" + arg(1) + ", min(" + arg(2) + ", " + arg(0) + "))"; break;
            case fn_lerp: r = "(" + arg(0) + " + (" + arg(1) + " - " + arg(0) + ") * " + arg(2) + ")"; break;
            case fn_smoothstep: r = "fx_smoothstep(" + arg(0) + ", " + arg(1) + ", " + arg(2) + ")"; break;
            case fn_noise: r = x.size() == 1 ? "fx_noise1(" + arg(0) + ")" : "fx_noise2(" + arg(0) + ", " + arg(1) + ")"; break;
            case fn_rand: r = "fx_rand(fx_seed, fx_index, fx_trigger, " + (x.empty() ? std::string("0.0") : arg(0)) + ")"; break;
            case fn_lcg: r = "fx_lcg(fx_seed, " + arg(0) + ", " + (x.size() > 1 ? arg(1) : std::string("0.0")) + ")"; break;
            case fn_pick: {
                // 下标 = mod(floor(n), 选项数)，夹到范围内；选项按顺序比较。
                const size_t options = x.size() - 1;
                const std::string chosen = "clamp((int)fx_mod(floor(" + arg(0) + "), " + hlsl_number(double(options)) + "), 0, "
                    + std::to_string(options - 1) + ")";
                const std::string index = prefix + std::to_string(temp++);
                body += "    int " + index + " = " + chosen + ";\n";
                r = x.back();
                for (size_t k = options - 1; k-- > 0;) r = "(" + index + " == " + std::to_string(k) + " ? " + x[1 + k] + " : " + r + ")";
                break;
            }
            default: return false;   // field、颜色 / 文本函数
            }
            push(r);
            break;
        }
        default: {
            if (stack.size() < 2) return false;
            const std::string y = pop(), x = pop();
            std::string r;
            switch (in.op) {
            case op_add: r = "fx_fin(" + x + " + " + y + ")"; break;
            case op_sub: r = "fx_fin(" + x + " - " + y + ")"; break;
            case op_mul: r = "fx_fin(" + x + " * " + y + ")"; break;
            case op_div: r = "(" + y + " == 0 ? 0.0 : fx_fin(" + x + " / " + y + "))"; break;
            case op_mod: r = "fx_mod(" + x + ", " + y + ")"; break;
            case op_pow: r = "fx_fin(fx_pow(" + x + ", " + y + "))"; break;
            case op_lt: r = "(" + x + " < " + y + " ? 1.0 : 0.0)"; break;
            case op_le: r = "(" + x + " <= " + y + " ? 1.0 : 0.0)"; break;
            case op_gt: r = "(" + x + " > " + y + " ? 1.0 : 0.0)"; break;
            case op_ge: r = "(" + x + " >= " + y + " ? 1.0 : 0.0)"; break;
            case op_eq: r = "(" + x + " == " + y + " ? 1.0 : 0.0)"; break;
            case op_ne: r = "(" + x + " != " + y + " ? 1.0 : 0.0)"; break;
            case op_and: r = "((" + x + " != 0 && " + y + " != 0) ? 1.0 : 0.0)"; break;
            case op_or: r = "((" + x + " != 0 || " + y + " != 0) ? 1.0 : 0.0)"; break;
            default: return false;
            }
            push(r);
            break;
        }
        }
    }
    if (stack.size() != 1) return false;
    result = "fx_fin(" + stack.back() + ")";
    return true;
}

// ── 词法 ──────────────────────────────────────────────────────────────────

namespace {
enum class Tok { number, color, name, op, end };
struct Token {
    Tok kind;
    std::string_view text;
    size_t pos;
    double number = 0;
};

bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool is_digit(char c) { return c >= '0' && c <= '9'; }

// 自己解析数字：strtod 受系统区域设置影响（有的地区小数点是逗号），from_chars 在老 libc++ 上没有。
bool read_number(std::string_view s, size_t& pos, double& out) {
    const size_t start = pos;
    double mantissa = 0;
    int scale = 0, digits = 0;
    while (pos < s.size() && is_digit(s[pos])) {
        if (digits < 18) {
            mantissa = mantissa * 10 + (s[pos] - '0');
            ++digits;
        } else {
            ++scale;
        }
        ++pos;
    }
    if (pos < s.size() && s[pos] == '.') {
        ++pos;
        while (pos < s.size() && is_digit(s[pos])) {
            if (digits < 18) {
                mantissa = mantissa * 10 + (s[pos] - '0');
                ++digits;
                --scale;
            }
            ++pos;
        }
    }
    if (pos == start || (pos == start + 1 && s[start] == '.')) return false;
    if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
        size_t look = pos + 1;
        int sign = 1;
        if (look < s.size() && (s[look] == '+' || s[look] == '-')) sign = s[look++] == '-' ? -1 : 1;
        if (look < s.size() && is_digit(s[look])) {
            int exponent = 0;
            while (look < s.size() && is_digit(s[look])) {
                exponent = std::min(exponent * 10 + (s[look] - '0'), 9999);
                ++look;
            }
            scale += sign * exponent;
            pos = look;
        }
    }
    out = finite(mantissa * std::pow(10.0, std::clamp(scale, -400, 400)));
    return true;
}

bool lex(std::string_view s, std::vector<Token>& tokens, std::string& error, size_t& where) {
    size_t pos = 0;
    while (pos < s.size()) {
        const char c = s[pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            ++pos;
            continue;
        }
        if (tokens.size() >= max_tokens) {
            error = "表达式太长（最多 256 个记号）";
            where = pos;
            return false;
        }
        const size_t start = pos;
        if (is_digit(c) || (c == '.' && pos + 1 < s.size() && is_digit(s[pos + 1]))) {
            Token token{Tok::number, {}, start};
            read_number(s, pos, token.number);
            token.text = s.substr(start, pos - start);
            tokens.push_back(token);
            continue;
        }
        if (c == '#') {
            ++pos;
            while (pos < s.size() && (is_digit(s[pos]) || is_alpha(s[pos]))) ++pos;
            tokens.push_back({Tok::color, s.substr(start, pos - start), start});
            continue;
        }
        if (is_alpha(c)) {
            // 名字里可以带点：panel.w、state.heat、event.speed。点后面必须是字母。
            ++pos;
            while (pos < s.size()) {
                if (is_alpha(s[pos]) || is_digit(s[pos])) {
                    ++pos;
                } else if (s[pos] == '.' && pos + 1 < s.size() && is_alpha(s[pos + 1])) {
                    ++pos;
                } else {
                    break;
                }
            }
            tokens.push_back({Tok::name, s.substr(start, pos - start), start});
            continue;
        }
        static constexpr std::string_view two[]{"<=", ">=", "==", "!=", "&&", "||", "**"};
        bool matched = false;
        for (auto op : two) {
            if (s.substr(pos, 2) == op) {
                tokens.push_back({Tok::op, s.substr(pos, 2), start});
                pos += 2;
                matched = true;
                break;
            }
        }
        if (matched) continue;
        if (std::string_view("+-*/%^()<>,?:!").find(c) != std::string_view::npos) {
            tokens.push_back({Tok::op, s.substr(pos, 1), start});
            ++pos;
            continue;
        }
        error = "不认识的字符";
        where = pos;
        return false;
    }
    tokens.push_back({Tok::end, {}, s.size()});
    return true;
}

// ── 语法树 ────────────────────────────────────────────────────────────────

struct Node {
    std::uint8_t op = op_const;
    std::uint8_t mode = 0;
    std::uint16_t arg = 0;
    Type type = Type::number;
    Value value;               // op_const
    std::vector<int> kids;
    size_t pos = 0;
};

const char* type_name(Type t) {
    switch (t) {
    case Type::number: return "数";
    case Type::color: return "颜色";
    case Type::text: return "文本";
    }
    return "?";
}
}  // namespace

class Compiler {
public:
    Compiler(std::string_view source, const Scope& scope) : source_(source), scope_(scope) {}

    CompileResult run() {
        CompileResult result;
        if (source_.size() > max_source) return fail(result, "表达式太长（最多 2048 字节）", 0);
        if (!lex(source_, tokens_, error_, error_pos_)) return fail(result, error_, error_pos_);
        const int root = ternary();
        if (root < 0) return fail(result, error_, error_pos_);
        if (peek().kind != Tok::end) return fail(result, "表达式后面多了东西", peek().pos);
        Program program;
        program.type_ = nodes_[root].type;
        program.source_ = std::string(source_);
        int depth = 0, deepest = 0;
        emit(root, program, depth, deepest);
        if (deepest > 64) return fail(result, "表达式嵌套太深", 0);
        program.depth_ = static_cast<std::uint16_t>(deepest);
        program.numeric_ = all_numbers(root);
        result.ok = true;
        result.program = std::move(program);
        return result;
    }

private:
    bool all_numbers(int node) const {
        if (nodes_[node].type != Type::number) return false;
        for (const int kid : nodes_[node].kids)
            if (!all_numbers(kid)) return false;
        return true;
    }
    CompileResult& fail(CompileResult& result, const std::string& error, size_t pos) {
        result.ok = false;
        result.error = error;
        result.position = pos;
        return result;
    }
    int error(const std::string& message, size_t pos) {
        if (error_.empty()) {
            error_ = message;
            error_pos_ = pos;
        }
        return -1;
    }
    const Token& peek() const { return tokens_[cursor_]; }
    bool accept(std::string_view op) {
        if (peek().kind == Tok::op && peek().text == op) {
            ++cursor_;
            return true;
        }
        return false;
    }
    bool accept_word(std::string_view word) {
        if (peek().kind == Tok::name && peek().text == word) {
            ++cursor_;
            return true;
        }
        return false;
    }
    int add(Node node) {
        nodes_.push_back(std::move(node));
        return static_cast<int>(nodes_.size() - 1);
    }

    // 两个运算数的类型组合合不合法；合法时返回 mode。
    bool combine(std::uint8_t op, Type a, Type b, std::uint8_t& mode, Type& out) {
        out = Type::number;
        if (a == Type::text || b == Type::text) return false;
        if (a == Type::number && b == Type::number) {
            mode = nn;
            return true;
        }
        if (op == op_add || op == op_sub) {
            if (a == Type::color && b == Type::color) {
                mode = cc;
                out = Type::color;
                return true;
            }
            return false;
        }
        if (op == op_mul) {
            out = Type::color;
            if (a == Type::color && b == Type::color) mode = cc;
            else mode = a == Type::color ? cn : nc;
            return true;
        }
        if (op == op_div && a == Type::color && b == Type::number) {
            mode = cn;
            out = Type::color;
            return true;
        }
        return false;
    }

    int make_binary(std::uint8_t op, int left, int right, size_t pos) {
        if (left < 0 || right < 0) return -1;
        Node node;
        node.op = op;
        node.pos = pos;
        if (!combine(op, nodes_[left].type, nodes_[right].type, node.mode, node.type))
            return error(std::string("这个运算不能用在") + type_name(nodes_[left].type) + "和"
                + type_name(nodes_[right].type) + "上", pos);
        node.kids = {left, right};
        return add(std::move(node));
    }

    int enter(size_t pos) {
        if (++nesting_ > static_cast<int>(max_depth)) return error("括号 / 函数嵌套太深（最多 16 层）", pos);
        return 0;
    }

    int ternary() {
        const size_t pos = peek().pos;
        if (enter(pos) < 0) return -1;
        int cond = logic_or();
        if (cond >= 0 && accept("?")) {
            const int a = ternary();
            if (a < 0) return -1;
            if (!accept(":")) return error("三元表达式缺少 :", peek().pos);
            const int b = ternary();
            if (b < 0) return -1;
            if (nodes_[cond].type != Type::number) return error("? 前面的条件必须是数", pos);
            if (nodes_[a].type != nodes_[b].type) return error("? : 两边的类型不一样", pos);
            Node node;
            node.op = op_select;
            node.type = nodes_[a].type;
            node.kids = {cond, a, b};
            node.pos = pos;
            cond = add(std::move(node));
        }
        --nesting_;
        return cond;
    }

    int logic_or() {
        int left = logic_and();
        while (left >= 0) {
            const size_t pos = peek().pos;
            if (!accept_word("or") && !accept("||")) break;
            left = make_binary(op_or, left, logic_and(), pos);
        }
        return left;
    }

    int logic_and() {
        int left = logic_not();
        while (left >= 0) {
            const size_t pos = peek().pos;
            if (!accept_word("and") && !accept("&&")) break;
            left = make_binary(op_and, left, logic_not(), pos);
        }
        return left;
    }

    int logic_not() {
        const size_t pos = peek().pos;
        if (accept_word("not")) {
            if (++chain_ > 64) return error("连续的取反太多", pos);
            const int inner = logic_not();
            --chain_;
            return make_unary(op_not, inner, pos);
        }
        return comparison();
    }

    int comparison() {
        const int left = additive();
        if (left < 0) return -1;
        static constexpr std::pair<std::string_view, Op> ops[]{
            {"<=", op_le}, {">=", op_ge}, {"==", op_eq}, {"!=", op_ne}, {"<", op_lt}, {">", op_gt}};
        for (const auto& [text, op] : ops) {
            const size_t pos = peek().pos;
            if (accept(text)) return make_binary(op, left, additive(), pos);
        }
        return left;
    }

    int additive() {
        int left = multiplicative();
        while (left >= 0) {
            const size_t pos = peek().pos;
            if (accept("+")) left = make_binary(op_add, left, multiplicative(), pos);
            else if (accept("-")) left = make_binary(op_sub, left, multiplicative(), pos);
            else break;
        }
        return left;
    }

    int multiplicative() {
        int left = unary_expr();
        while (left >= 0) {
            const size_t pos = peek().pos;
            if (accept("*")) left = make_binary(op_mul, left, unary_expr(), pos);
            else if (accept("/")) left = make_binary(op_div, left, unary_expr(), pos);
            else if (accept("%")) left = make_binary(op_mod, left, unary_expr(), pos);
            else break;
        }
        return left;
    }

    int make_unary(std::uint8_t op, int inner, size_t pos) {
        if (inner < 0) return -1;
        const Type type = nodes_[inner].type;
        if (op == op_not && type != Type::number) return error("not 只能用在数上", pos);
        if (op == op_neg && type == Type::text) return error("文本不能取负", pos);
        Node node;
        node.op = op;
        node.mode = type == Type::color ? cc : nn;
        node.type = op == op_not ? Type::number : type;
        node.kids = {inner};
        node.pos = pos;
        return add(std::move(node));
    }

    int unary_expr() {
        const size_t pos = peek().pos;
        if (accept("-")) {
            if (++chain_ > 64) return error("连续的正负号太多", pos);
            const int inner = unary_expr();
            --chain_;
            return make_unary(op_neg, inner, pos);
        }
        if (accept("+")) {
            if (++chain_ > 64) return error("连续的正负号太多", pos);
            const int inner = unary_expr();
            --chain_;
            return inner;
        }
        if (accept("!")) {
            if (++chain_ > 64) return error("连续的取反太多", pos);
            const int inner = unary_expr();
            --chain_;
            return make_unary(op_not, inner, pos);
        }
        return power();
    }

    int power() {
        const int base = primary();
        const size_t pos = peek().pos;
        if (base >= 0 && (accept("^") || accept("**"))) {
            if (++chain_ > 64) return error("连续的乘方太多", pos);
            const int exponent = unary_expr();   // 右结合：2^3^2 = 2^(3^2)；2^-1 也能写
            --chain_;
            return make_binary(op_pow, base, exponent, pos);
        }
        return base;
    }

    int constant_node(Value value, Type type, size_t pos) {
        Node node;
        node.op = op_const;
        node.value = value;
        node.type = type;
        node.pos = pos;
        return add(std::move(node));
    }

    int primary() {
        const Token token = peek();
        switch (token.kind) {
        case Tok::number:
            ++cursor_;
            return constant_node(Value::number(token.number), Type::number, token.pos);
        case Tok::color: {
            ++cursor_;
            Value color;
            if (!parse_color(token.text, color)) return error("颜色要写成 #RRGGBB 或 #RRGGBBAA", token.pos);
            return constant_node(color, Type::color, token.pos);
        }
        case Tok::name:
            ++cursor_;
            if (accept("(")) return function(token);
            return name(token);
        case Tok::op:
            if (accept("(")) {
                const int inner = ternary();
                if (inner < 0) return -1;
                if (!accept(")")) return error("缺少 )", peek().pos);
                return inner;
            }
            return error("这里应该是一个值", token.pos);
        case Tok::end:
            return error("表达式不完整", token.pos);
        }
        return -1;
    }

    int name(const Token& token) {
        if (token.text == "and" || token.text == "or" || token.text == "not")
            return error("这里应该是一个值", token.pos);
        if (token.text == "pi") return constant_node(Value::number(3.14159265358979323846), Type::number, token.pos);
        const auto* entry = scope_.find(token.text);
        if (!entry) return error("不认识的名字：" + std::string(token.text), token.pos);
        if (entry->constant) return constant_node(entry->value, entry->type, token.pos);
        Node node;
        node.op = op_load;
        node.arg = entry->slot;
        node.type = entry->type;
        node.pos = token.pos;
        return add(std::move(node));
    }

    int function(const Token& token) {
        if (enter(token.pos) < 0) return -1;
        // len(event.word) → 宿主提供的 event.word.len 变量。
        if (token.text == "len") {
            const Token arg = peek();
            if (arg.kind != Tok::name) return error("len() 里只能写一个名字", arg.pos);
            ++cursor_;
            if (!accept(")")) return error("len() 只有一个参数", peek().pos);
            --nesting_;
            const auto* entry = scope_.find(std::string(arg.text) + ".len");
            if (!entry) return error("不能对 " + std::string(arg.text) + " 取长度", arg.pos);
            if (entry->constant) return constant_node(entry->value, entry->type, arg.pos);
            Node node;
            node.op = op_load;
            node.arg = entry->slot;
            node.type = Type::number;
            node.pos = arg.pos;
            return add(std::move(node));
        }
        const auto* info = find_function(token.text);
        if (!info) return error("没有这个函数：" + std::string(token.text), token.pos);
        if (info->id == fn_sample && !scope_.allow_sample)
            return error("sample() 只能用在 on: close 的效果里", token.pos);
        std::vector<int> args;
        if (info->id == fn_text) {
            // 第一个参数是文本表的名字，编译期换成编号。
            const Token table = peek();
            if (table.kind != Tok::name) return error("text() 的第一个参数是文本表的名字", table.pos);
            ++cursor_;
            const auto& tables = scope_.text_tables;
            const auto found = std::find(tables.begin(), tables.end(), table.text);
            if (found == tables.end()) return error("没有这个文本表：" + std::string(table.text), table.pos);
            args.push_back(constant_node(Value::number(static_cast<double>(found - tables.begin())),
                Type::number, table.pos));
            if (!accept(",")) return error("text() 需要两个参数", peek().pos);
        }
        if (!accept(")")) {
            do {
                const int arg = ternary();
                if (arg < 0) return -1;
                args.push_back(arg);
            } while (accept(","));
            if (!accept(")")) return error("函数调用缺少 )", peek().pos);
        }
        --nesting_;
        if (args.size() < info->min_args || args.size() > info->max_args)
            return error(std::string(info->name) + "() 的参数个数不对", token.pos);
        // 参数类型
        Type result = Type::number;
        const auto want = [&](size_t k, Type type) {
            return nodes_[args[k]].type == type;
        };
        bool ok = true;
        switch (info->id) {
        case fn_pick: {
            ok = want(0, Type::number);
            const Type first = nodes_[args[1]].type;
            for (size_t k = 2; k < args.size(); ++k) ok = ok && want(k, first);
            result = first;
            break;
        }
        case fn_mix:
            if (want(0, Type::number) && want(1, Type::number) && want(2, Type::number)) {
                result = Type::number;
            } else {
                ok = want(0, Type::color) && want(1, Type::color) && want(2, Type::number);
                result = Type::color;
            }
            break;
        case fn_alpha:
            ok = want(0, Type::color) && want(1, Type::number);
            result = Type::color;
            break;
        case fn_rgb:
        case fn_hsv:
        case fn_sample:
            for (size_t k = 0; k < args.size(); ++k) ok = ok && want(k, Type::number);
            result = Type::color;
            break;
        case fn_text:
            ok = want(1, Type::number);
            result = Type::text;
            break;
        case fn_luma:
            ok = want(0, Type::color);
            break;
        case fn_channel:
            ok = want(0, Type::color) && want(1, Type::number);
            break;
        case fn_snap:
            ok = want(0, Type::color);
            result = Type::color;
            break;
        default:
            for (size_t k = 0; k < args.size(); ++k) ok = ok && want(k, Type::number);
            result = Type::number;
            break;
        }
        if (!ok) return error(std::string(info->name) + "() 的参数类型不对", token.pos);
        Node node;
        node.op = op_call;
        node.arg = info->id;
        node.mode = static_cast<std::uint8_t>(args.size());
        node.type = result;
        node.kids = std::move(args);
        node.pos = token.pos;
        return add(std::move(node));
    }

    bool pure(const Node& node) const {
        if (node.op == op_load) return false;
        if (node.op != op_call) return true;
        for (const auto& info : functions)
            if (info.id == node.arg) return info.pure;
        return false;
    }

    // 生成字节码；子节点全是常量、运算本身又是纯的，就在这里直接算掉（常量折叠）。
    void emit(int index, Program& program, int& depth, int& deepest) {
        const Node& node = nodes_[index];
        if (node.op == op_const) {
            push_constant(node.value, program, depth, deepest);
            return;
        }
        if (node.op == op_load) {
            program.code_.push_back({op_load, 0, node.arg});
            deepest = std::max(deepest, ++depth);
            return;
        }
        const size_t mark = program.code_.size();
        for (int kid : node.kids) emit(kid, program, depth, deepest);
        bool folded = pure(node);
        for (size_t k = 0; folded && k < node.kids.size(); ++k) {
            const auto& in = program.code_[mark + k];
            folded = in.op == op_const;
        }
        folded = folded && program.code_.size() == mark + node.kids.size();
        if (folded) {
            std::array<Value, 17> args;
            for (size_t k = 0; k < node.kids.size(); ++k) args[k] = program.constants_[program.code_[mark + k].arg];
            Value value;
            if (node.op == op_call) value = call(static_cast<Fn>(node.arg), node.mode, args.data(), nullptr);
            else if (node.op == op_neg || node.op == op_not) value = unary(node.op, node.mode, args[0]);
            else if (node.op == op_select) value = args[0].v[0] != 0 ? args[1] : args[2];
            else value = binary(node.op, node.mode, args[0], args[1]);
            program.code_.resize(mark);
            depth -= static_cast<int>(node.kids.size());
            push_constant(value, program, depth, deepest);
            return;
        }
        program.code_.push_back({node.op, node.mode, node.arg});
        depth -= static_cast<int>(node.kids.size());
        deepest = std::max(deepest, ++depth);
    }

    void push_constant(const Value& value, Program& program, int& depth, int& deepest) {
        auto& constants = program.constants_;
        size_t slot = constants.size();
        for (size_t k = 0; k < constants.size(); ++k) {
            if (std::memcmp(constants[k].v, value.v, sizeof value.v) == 0) {
                slot = k;
                break;
            }
        }
        if (slot == constants.size()) constants.push_back(value);
        program.code_.push_back({op_const, 0, static_cast<std::uint16_t>(slot)});
        deepest = std::max(deepest, ++depth);
    }

    std::string_view source_;
    const Scope& scope_;
    std::vector<Token> tokens_;
    std::vector<Node> nodes_;
    size_t cursor_ = 0;
    int nesting_ = 0;
    int chain_ = 0;
    std::string error_;
    size_t error_pos_ = 0;
};

CompileResult compile(std::string_view source, const Scope& scope) {
    return Compiler(source, scope).run();
}

}  // namespace openime::fx
