// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// 皮肤效果的表达式语言（docs/皮肤效果引擎设计.md §8）。
//
// 皮肤里几乎每个数值都可以写成表达式字符串，例如 "3 * (1 - p)"、"mix(glow_a, glow_hot, t)"。
// 加载皮肤时编译一次成直线字节码，每帧求值很多次。设计上保证安全：
//   - 没有跳转指令：三元 / and / or 都是两边都算、再挑（没有副作用，结果一样），
//     所以任何表达式的求值步数 = 指令条数，有上限，不可能死循环；
//   - 编译期做类型检查（数 / 颜色 / 文本），运行期不再检查；
//   - 结果不是有限数时一律当 0，除零、负数开方、溢出都不会把 NaN 传到绘制里。
// 平台无关：不包含 windows.h，Windows 与 macOS 共用。

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace openime::fx {

enum class Type : std::uint8_t { number, color, text };

// 一个值：数用 v[0]；颜色是 RGBA，各分量 0..1（不预乘）；文本是 (文本表编号, 下标)。
struct Value {
    double v[4]{};
    static Value number(double x) { return {{x, 0, 0, 0}}; }
    static Value rgba(double r, double g, double b, double a = 1) { return {{r, g, b, a}}; }
    double num() const { return v[0]; }
};

// 编译时的名字表：宿主（效果运行时）告诉编译器有哪些变量、常量。
// 变量在求值时从 Frame::slots 里按下标取；常量直接折进字节码。
class Scope {
public:
    struct Entry {
        std::string name;
        Type type = Type::number;
        bool constant = false;
        Value value;      // constant 时用
        std::uint16_t slot = 0;
    };
    // 声明一个变量，返回它的槽位。重名时覆盖类型、沿用旧槽位。
    std::uint16_t variable(std::string_view name, Type type = Type::number);
    void constant(std::string_view name, Value value, Type type = Type::number);
    const Entry* find(std::string_view name) const;
    std::uint16_t slot_count() const { return slots_; }

    // 只有关闭事件的积木允许 sample()（关闭时才有面板快照，§8.1）。
    bool allow_sample = false;
    // text(name, k) 的文本表名字 → 编号。
    std::vector<std::string> text_tables;

private:
    std::vector<Entry> entries_;
    std::uint16_t slots_ = 0;
};

// field 积木算出的到达时间表（cols × rows，按行存）；表达式里 field(u, v) 双线性取值。
struct Grid {
    long cols = 0, rows = 0;
    std::vector<double> values;
};

// 求值时的上下文。
struct Frame {
    const Value* slots = nullptr;       // 长度至少 Scope::slot_count()
    std::uint32_t seed = 0;             // 积木种子（open 时重取）
    std::uint32_t index = 0;            // 粒子 / 重复项下标 i
    std::uint32_t trigger = 0;          // 触发序号：每次触发的随机数不同
    const Grid* grid = nullptr;         // field(u, v) 读的表（同组的 field 积木）；没有时 field() 返回 0
    // sample(x, y)：取关闭时面板快照的颜色；没有快照时返回透明。
    std::function<Value(double, double)> sample;
};

struct Instruction {
    std::uint8_t op = 0;
    std::uint8_t mode = 0;   // 运算数类型组合 / 函数参数个数
    std::uint16_t arg = 0;   // 常量下标 / 槽位 / 函数编号
};

class Program {
public:
    // 一个常量程序（皮肤里直接写数字的字段用，不经过文本往返，避免区域设置影响小数点）。
    static Program constant_of(Value value, Type type = Type::number);
    Value eval(const Frame& frame) const;
    // 纯数字的程序（每一步都是数）走只用 double 的快路径，结果和 eval(frame).num() 完全一样。
    double number(const Frame& frame) const;
    Type type() const { return type_; }
    bool constant() const { return code_.size() == 1 && code_[0].op == 0; }
    size_t size() const { return code_.size(); }
    const std::string& source() const { return source_; }
    // GPU（GPU 渲染器 R5）：把纯数字程序翻译成 HLSL。body 收到一串语句（临时变量名以 prefix 开头），
    // result 是结果表达式；load(slot) 给出读某个槽位的 HLSL 表达式。rand / lcg 读 fx_seed、fx_index、fx_trigger
    // 三个 uint（调用方声明）。非纯数字的程序、field()、颜色 / 文本函数不支持，返回 false（调用方退回 CPU）。
    bool to_hlsl(const std::function<std::string(std::uint16_t)>& load, const std::string& prefix, std::string& body,
        std::string& result) const;

private:
    friend class Compiler;
    std::vector<Instruction> code_;
    std::vector<Value> constants_;
    std::uint16_t depth_ = 0;     // 栈最深多少
    Type type_ = Type::number;
    bool numeric_ = false;        // 所有中间值都是数（没有颜色、文本）
    std::string source_;
};

struct CompileResult {
    bool ok = false;
    Program program;
    std::string error;     // 失败时：人能看懂的原因
    size_t position = 0;   // 出错的字节位置
};

// 上限（§8.3）。
inline constexpr size_t max_tokens = 256;
inline constexpr size_t max_depth = 16;
inline constexpr size_t max_source = 2048;

CompileResult compile(std::string_view source, const Scope& scope);
// 解析 #RRGGBB / #RRGGBBAA；失败返回 false。
bool parse_color(std::string_view text, Value& out);

// 确定的随机数与平滑噪声，Python 库会实现同样的算法用于预览和校验。
double random_unit(std::uint32_t seed, std::uint32_t index, std::uint32_t trigger, double k);
double noise1(double x);
double noise2(double x, double y);
// to_hlsl 生成的代码要用的函数（fx_ 开头），和上面的 C++ 版同一套整数算法。
const char* hlsl_prelude();

}  // namespace openime::fx
