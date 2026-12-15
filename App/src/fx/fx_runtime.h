// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// 皮肤效果运行时（docs/皮肤效果引擎设计.md §7、§10）。平台无关，Windows / macOS 共用。
//
// 职责：
//   - 读 v4 皮肤的 effects / state / colors / texts，编译所有表达式，不认识的积木跳过并记日志；
//   - 接收宿主转发的输入事件（开、关、敲键、翻页、上屏……），按积木的 on 触发实例；
//   - 维护每个实例的局部时间 t、进度 p、种子、触发序号；维护状态变量（衰减、越线事件、持久化）；
//   - 告诉宿主下一帧要隔多久（画面静止时返回"不用再画"，停掉计时器，不占 CPU）。
// 不负责画：每种积木怎么画由画布层（后续阶段）按 instances() 去画。

#include "fx_expr.h"
#include "fx_json.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace openime::fx {

enum class EventKind : std::uint8_t {
    open, close, key, backspace, focus, page, commit, hover, unhover, arrow_press, idle, state, resize,
};
const char* event_name(EventKind kind);
std::optional<EventKind> event_of(std::string_view name);

struct Event {
    EventKind kind = EventKind::open;
    double count = 0;        // key：这次敲了几个字母
    double speed = 0;        // key：最近一秒的键速（个 / 秒）
    double direction = 0;    // page / arrow_press：±1
    double index = 0;        // commit / hover / unhover：候选下标
    double from = 0, to = 0; // focus
    double dw = 0, dh = 0;   // resize
    double word_len = 0;     // commit：上屏词的字数
    double removed_len = 0;  // backspace：删掉几个字母
    bool committed = false;  // close：是不是因为上屏而关闭；commit：这次上屏会关掉面板
    double x = 0, y = 0, w = 0, h = 0;   // commit / hover / unhover：那个候选的矩形（点，面板坐标）
};

struct Rect {
    double x = 0, y = 0, w = 0, h = 0;
};

// 宿主每帧（排版变了时）提供的锚点，面板坐标，单位是点（§6）。
struct Layout {
    Rect panel, inner, code, seam, row, focused, hovered, last, arrow_prev, arrow_next;
    // world：稳定画布（面板坐标）——这次弹出里面板最大会多大，星空按它铺，面板变宽时不跳。
    // smooth：面板外框，但宽度变化时右边缘按宿主的缓动走（星轨的边星跟着它）。
    Rect world, smooth;
    Rect first;   // 第一个候选（没有候选时同 code）

    double caret_x = 0, caret_y = 0;
    bool has_focused = false, has_hovered = false, has_arrows = false;
    bool glow_panel = false;   // 发光面板（§9.3 glow 合成）：老预设靠它区分要不要画
    double arrow_hover = 0;    // 鼠标停在哪个翻页箭头上：-1 上一页、1 下一页、0 都没有（翻不了的那边不算）
    double count = 0;   // 本页候选数
    double page = 0;    // 第几页（从 0 开始）
    double focus = 0;   // 聚焦的候选下标
    double letters = 0; // 拼音（编码）有几个字母
    bool closing = false;   // 上屏后面板正在关闭（宿主留着窗口把 hold 的积木播完）
    double dpi = 1;     // 每点多少像素
};

// 持久化的状态变量（诗签进度这类）存在哪里由宿主决定：Windows 注册表、macOS UserDefaults。
// 只存数字，不存文字（§4）。
class StateStore {
public:
    virtual ~StateStore() = default;
    virtual bool load(const std::string& key, double& value) = 0;
    virtual void save(const std::string& key, double value) = 0;
};

enum class Retrigger : std::uint8_t { restart, stack, ignore };
enum class Layer : std::uint8_t { behind, base, content, glow, front, post };
enum class Blend : std::uint8_t { normal, add, screen, multiply };

// 一个积木的定义（皮肤加载时建好，之后只读）。
struct Effect {
    std::string type;          // shape / particles / trace / image / text_fx / filter / group / set / scene / clip / native
    std::string id;
    size_t index = 0;          // 在 effects 里的位置（日志、种子用）
    // group 展开出来的积木：第几组的第几份（§10.7）。不在组里时 group = -1。
    long group = -1;
    double copy = 0, copies = 1;
    EventKind on = EventKind::open;
    std::vector<EventKind> also;   // "on": ["key", "backspace"] 时其余的事件
    bool persistent = false;   // 没写 on：打开时开始、常驻
    double idle_after = 0;     // on: idle 时，空闲多少秒触发
    std::string state_name;    // on: state 时，看哪个变量
    double crosses = 0;        //            越过哪个值
    double duration = 1;       // 秒；无穷大 = 常驻
    double delay = 0;
    double until_idle = 0;     // 常驻效果：距最后一次输入多少秒后冻结（0 = 不冻结，配合 still）
    bool still = false;        // "static": true —— 只画一次
    bool hold = false;         // "hold": true —— 上屏关闭面板时，宿主留着窗口把它播完（on: commit 的积木）
    int min_quality = 0;       // 画质档位低于它就不触发；没写时 particles / filter 为 1，其余为 0
    double settle = 0;         // >0：开始后这么多秒定格不再动（clip 的 hold：播完停在最后一帧）
    Retrigger retrigger = Retrigger::restart;
    Layer layer = Layer::glow;
    Blend blend = Blend::normal;
    int priority = 0;
    std::optional<Program> opacity;
    std::optional<Program> when;
    // set 积木
    std::string var;
    std::optional<Program> add, value, mul;
    // 原始 JSON：各积木的专属字段由画布层在后续阶段解析。
    Json raw;
};

struct StateVar {
    std::string name;
    double initial = 0, decay_per_s = 0, min = 0, max = 1;
    bool persist = false, wrap = false;
    double value = 0;
    std::uint16_t slot = 0;
};

// 一个正在播放的积木实例。
struct Instance {
    const Effect* effect = nullptr;
    double start = 0;            // 触发时刻（全局秒，已加 delay）
    std::uint32_t seed = 0;
    std::uint32_t trigger = 0;   // 这个积木第几次触发
    double t = 0, p = 0;         // 最近一次 advance() 算出的局部时间、进度
    double clock = 0;            // 这个实例看到的全局时钟（常驻效果空闲冻结时停在冻结那一刻）
    bool started = false;        // delay 已过
    double event[15]{};          // 触发它的那个事件的 event.* 参数（之后的事件不会改写）
};

struct LoadReport {
    std::vector<std::string> lines;   // 给人看的日志：跳过了什么、为什么
    size_t effects = 0;               // 成功加载的积木数
    size_t skipped = 0;               // 跳过的积木数
};

// 上限（§12）。
inline constexpr size_t max_effects = 128;
inline constexpr size_t max_instances = 64;
inline constexpr size_t max_state_vars = 16;
inline constexpr size_t max_persisted = 4;
inline constexpr double frame_interval = 1.0 / 60.0;

class Runtime {
public:
    // skin 是整个 v4 皮肤 JSON。store 可以为空（不持久化）。store_prefix 区分不同皮肤。
    // presets：宿主额外要装的内置预设（老皮肤的 modules 换算来的），和皮肤自己写的 "presets" 合并。
    LoadReport load(const Json& skin, StateStore* store = nullptr, std::string store_prefix = {},
        const std::vector<std::string>& presets = {});

    // 宿主通知：排版（锚点）变了。会更新 prev 值，必要时宿主再发 resize 事件。
    void set_layout(const Layout& layout);
    const Layout& layout() const { return layout_; }
    // 宿主通知：当前主题下的配色（background / text / selected_background ……）。
    void set_color(std::string_view name, Value color);
    // 系统"减少动态效果" / 关闭动画：所有积木直接跳到静止状态（§7.3、§13）。
    void set_reduced_motion(bool on) { reduced_motion_ = on; }
    // 画质档位（GPU 渲染器设计 §7）：0 像素、1 标准、2 极致、3 Ultra。低于积木 min_quality 的不触发。
    void set_quality(int quality) { quality_ = quality < 0 ? 0 : (quality > 3 ? 3 : quality); }
    int quality() const { return quality_; }
    // 对照截图 / 调试：每个实例都定格在自己的局部时间 t = seconds（< 0 取消）。定格时实例不会播完、不出帧。
    void set_freeze(double seconds) { freeze_ = seconds; }

    // 输入事件。now 是单调递增的秒数（宿主的时钟）。
    void dispatch(const Event& event, double now);
    // 推进到 now：更新实例的 t / p、清掉播完的、状态变量衰减、触发到时的 idle 事件。
    void advance(double now);
    // 下一帧要隔多少秒；< 0 表示画面已经静止，可以停掉计时器直到下一个事件。
    double next_frame(double now) const;

    const std::vector<Instance>& instances() const { return instances_; }
    const std::vector<Effect>& effects() const { return effects_; }
    const Scope& scope() const { return scope_; }
    double state(std::string_view name) const;

    // 给求值准备一个 Frame：填好 t、p、now、i 等槽位。粒子 / 重复项再改 index 和 i 的槽位。
    Frame frame_for(const Instance& instance, std::uint32_t index = 0);
    // 槽位数组（画布层在逐粒子求值前写 i / u / x / y 等）。
    Value* slots() { return slots_.data(); }
    struct Slots {
        std::uint16_t t, p, now, i, n, u, x, y, dpi, motion, quality, group_i, group_n;
    };
    const Slots& slot_of() const { return slot_; }
    // 编译一条属于某个积木的表达式（画布层在后续阶段解析专属字段时用）。
    CompileResult compile_for(const Effect& effect, std::string_view source) const;

private:
    void declare_scope(const Json& skin);
    void write_layout();
    void write_state();
    void trigger(const Effect& effect, double now);
    void apply_set(const Effect& effect, double now, int depth);
    void set_state(StateVar& var, double value, double now, int depth);
    bool animating(double now) const;

    Scope scope_;
    Scope close_scope_;            // 允许 sample() 的版本（on: close 的积木用）
    std::vector<Effect> effects_;
    std::vector<StateVar> states_;
    std::vector<Instance> instances_;
    std::vector<Value> slots_;
    std::vector<std::uint32_t> triggers_;   // 每个积木的触发计数
    std::vector<bool> idle_fired_;
    Slots slot_{};
    struct Anchor {
        std::uint16_t x, y, w, h, left, top, right, bottom, cx, cy, px, py, pw, ph;
    };
    void fire(EventKind kind, double now, const std::string* state_name, double old_value, double new_value,
        int depth);
    double last_advance_ = -1;
    std::vector<std::pair<Rect Layout::*, Anchor>> anchors_;
    std::uint16_t glow_panel_ = 0;
    std::uint16_t caret_x_ = 0, caret_y_ = 0, has_focused_ = 0, has_hovered_ = 0, count_ = 0, page_ = 0,
        focus_ = 0, has_arrows_ = 0, arrow_hover_ = 0, letters_ = 0, closing_ = 0;
    std::uint16_t event_slots_[15]{};
    Layout layout_{}, prev_{};
    bool has_layout_ = false;
    StateStore* store_ = nullptr;
    std::string prefix_;
    std::uint32_t seed_ = 0x51ed270bu;
    double epoch_ = -1;            // 第一次事件的时刻；now 变量 = 全局时钟 - epoch
    double last_input_ = 0;
    double last_state_change_ = -1e9;
    bool reduced_motion_ = false;
    int quality_ = 1;
    bool open_ = false;
    double freeze_ = -1;
};

}  // namespace openime::fx
