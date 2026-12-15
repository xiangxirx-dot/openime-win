// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// 积木怎么画（docs/皮肤效果引擎设计.md §9、§10）。平台无关：只调用 Canvas 接口，
// Windows（GDI）和 macOS（Core Graphics）各实现一个 Canvas。
//
// 坐标约定：表达式里的几何量都是「点」（pt），Painter 乘上 px_per_pt 变成设备像素再交给 Canvas。
// 像素取整统一用 lround，所以预设可以写 "round(9 * dpi) / dpi" 这种式子，换算回像素时一个不差，
// 和旧的 GDI 实现逐像素一致（§16 验收）。

#include "fx_runtime.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace openime::fx {

struct PixelRect {
    long left = 0, top = 0, right = 0, bottom = 0;
    long width() const { return right - left; }
    long height() const { return bottom - top; }
};

struct PixelPoint {
    long x = 0, y = 0;
};

// 光点（particles 的 dot: light）：加光画的发光点，带两段拖尾（head ← middle ← tail），像素坐标可以是小数。
// tone 是后端的四种色调：0 白、1 青、2 红、3 紫。leading = 大一号、带十字芒的前景星。
struct Light {
    float head_x = 0, head_y = 0, mid_x = 0, mid_y = 0, tail_x = 0, tail_y = 0;
    float radius = 0, intensity = 0;
    bool leading = false;
    std::uint8_t tone = 0;
};

// 颜色：不预乘的 RGBA，0..255。a == 255 时画布走不透明快路径。
struct Color {
    std::uint8_t r = 0, g = 0, b = 0, a = 255;
};
Color to_color(const Value& value);

class Canvas {
public:
    virtual ~Canvas() = default;
    virtual void fill_rect(const PixelRect& rect, Color color) = 0;
    // 圆角矩形：radius 是圆角「直径」（和 GDI CreateRoundRectRgn 一致），0 = 直角。
    virtual void fill_round_rect(const PixelRect& rect, long radius, Color color) = 0;
    // 圆角矩形描边：width 像素宽，向内收（和旧 ring() 一致）。
    virtual void stroke_round_rect(const PixelRect& rect, long radius, long width, Color color) = 0;
    virtual void fill_ellipse(const PixelRect& rect, Color color) = 0;
    virtual void stroke_ellipse(const PixelRect& rect, long width, Color color) = 0;
    // 椭圆轮廓，笔居中压在外接矩形（不含右、下边）的椭圆上（GDI 的 Ellipse + 宽笔）。
    // 默认用内收的环近似；平台画布最好自己实现。
    virtual void stroke_oval(const PixelRect& rect, long width, Color color) {
        const long half = width / 2;
        stroke_ellipse({rect.left - half, rect.top - half, rect.right - 1 + (width - half), rect.bottom - 1 + (width - half)},
            width, color);
    }
    virtual void line(long x0, long y0, long x1, long y1, long width, Color color) = 0;
    // 折线（trace 用）：圆头圆角的笔画。默认拆成一段段 line()，后端可以换成一次画完（GDI 的 Polyline）。
    virtual void polyline(const std::vector<PixelPoint>& points, long width, Color color) {
        for (size_t k = 1; k < points.size(); ++k)
            line(points[k - 1].x, points[k - 1].y, points[k].x, points[k].y, width, color);
    }
    // 贴图：asset 是 skin.assets 的下标（按 JSON 里的顺序）；src 是贴图里的像素矩形。
    // 一批光点（加光，先后顺序无所谓）。一层里的光点攒齐了一次交给后端。
    virtual void draw_lights(const std::vector<Light>& lights) = 0;
    // 贴一张预乘 BGRA（0xAARRGGBB）像素图，左上角在 (x, y)，按 alpha 合成（wash 用）。
    virtual void blend_pixels(const std::vector<std::uint32_t>& pixels, long width, long height, long x, long y) = 0;
    virtual void draw_image(size_t asset, const PixelRect& src, const PixelRect& dst, double opacity) = 0;
    // 贴图尺寸（像素）；不存在返回 false。
    virtual bool image_size(size_t asset, long& width, long& height) = 0;
    virtual void push_clip(const PixelRect& rect) = 0;
    virtual void pop_clip() = 0;
};

// text_fx（§10.5）的查询结果：宿主画第 i 个候选的文字时问一次。
struct TextFx {
    bool garbled = false;        // 有没有还没解出的部分
    size_t revealed = 0;         // 已解出的前缀字数（其余用乱码补齐）
    std::uint32_t flicker = 0;   // 乱码选字用的滚动数（随时间变）
    Color color;                 // 乱码部分的颜色
};

// 乱码选字（旧 decode 的规则）：多数时候取这个词自己的乱码 junk（宿主按平台把 UTF-8 当 GBK 读回来），
// 偶尔闪过经典的 classic（锟斤拷烫屯）。String 是任意字符串类型（Windows 用 wstring）。
template <class String>
String garble_tail(const String& word, const String& junk, const String& classic, size_t revealed, std::uint32_t flicker) {
    String out;
    if (classic.empty()) return out;
    for (size_t i = revealed; i < word.size(); ++i) {
        const std::uint32_t roll = (flicker >> ((i * 5) % 27)) + static_cast<std::uint32_t>(i) * 7919u;
        if (!junk.empty() && roll % 5 != 0) out.push_back(junk[(i + roll / 5) % junk.size()]);
        else out.push_back(classic[roll % classic.size()]);
    }
    return out;
}

// filter（§10.6）作用的像素：预乘 BGRA（0xAARRGGBB），只处理面板这块（left / top 是面板在缓冲里的位置）。
struct PixelView {
    std::uint32_t* pixels = nullptr;
    long stride = 0;                 // 每行多少个像素
    long left = 0, top = 0, width = 0, height = 0;
};
// 并行：宿主把 [0, count) 分给线程，每段调 body(first, end)（filter 按行分，mask 按列分）。不给就在本线程顺序做。
using RowRunner = std::function<void(int rows, const std::function<void(int, int)>& body)>;

// post 滤镜一遍的参数（每帧由表达式求出）。CPU 版按它逐像素改，GPU 版交给着色器（GPU 渲染器 R5）。
struct FilterPass {
    enum Kind { scanlines, band, tear } kind = scanlines;
    long unit = 1, every = 3;
    unsigned keep = 208;                 // scanlines：每 256 留多少
    double center = 0, reach = 0, amount = 0, edge = 0;   // band（像素）
    Color tint;
    struct Band { long y0, y1, shift; int tint; };
    Band bands[6]{};                     // tear：错位的横条（面板像素坐标）
    int band_count = 0;
    long split = 0;
    Color tints[3];
    double tint_amount = 0;
};

// 在整帧像素上按顺序跑这些滤镜（view 是面板那一块）。Painter::filter 就是 filter_passes + 它。
void apply_filters(const std::vector<FilterPass>& passes, const PixelView& view, const RowRunner& rows = {});

// mask 在显卡上算（GPU 渲染器 R5）：每个遮罩一段翻译好的 HLSL 和它要读的数。
// 读法：in_u / in_x（列）、in_v / in_y（行）、fx_data[fx_so + 槽位]（每帧不变的槽位）、
// fx_data[fx_co + fx_c * fx_kc + k]（每列的局部量）、fx_data[fx_ro + fx_r * fx_kr + k]（每行的局部量）。
struct MaskPass {
    std::string body, result;
    std::vector<float> shared, columns, lines;
    std::uint32_t kc = 0, kr = 0, seed = 0, index = 0, trigger = 0;
};

// mask 积木（§9.3 显现遮罩）每帧的结果，面板像素坐标。
struct MaskFrame {
    bool cover = false;              // coverage 有效：有还没铺满的遮罩（否则底板处处是 1）
    bool edge = false;               // halo 有效
    std::vector<double> coverage;    // width × height，按行存：面板内每个像素底板显现了多少（0–1）
    std::vector<double> halo;        // width：每一列描边向外的光晕强度（0–1；面板外的列取最近的边）
    // gpu：覆盖度交给显卡按 passes 算（coverage 留空，各遍结果夹到 0–1 后相乘）。只有宿主要求时才会这样。
    bool gpu = false;
    std::vector<MaskPass> passes;
    double px_per_pt = 1;            // in_x = 列 / px_per_pt
};

struct PaintReport {
    std::vector<std::string> lines;
};

// 画布层：每种积木专属字段的编译结果 + 每帧求值、出图。
class Painter {
public:
    // 在 runtime.load() 之后调用：编译每个积木的专属字段。编译失败的积木在绘制时跳过。
    PaintReport load(const Runtime& runtime, const Json& skin);
    // 画某一层上所有正在播放的实例。panel_left/top：面板左上角在画布上的像素位置。
    void paint(Runtime& runtime, Layer layer, Canvas& canvas, double px_per_pt, long panel_left, long panel_top);
    // 这一层有没有任何积木（宿主据此决定要不要准备这一层的绘制）。
    bool has_layer(Layer layer) const;
    // text_fx：第 candidate 个候选（共 count 个，词长 glyphs 字）现在该怎么显示。focused / hovered 是宿主的下标
    // （没有时传 -1）。多个 text_fx 同时作用时后面的覆盖前面的。
    TextFx text_fx(Runtime& runtime, size_t candidate, size_t count, size_t glyphs, size_t focused, size_t hovered);
    // window 积木：整个窗口的不透明度（0–1，淡入这类）。没有在播的 window 积木返回 -1。
    double window_opacity(Runtime& runtime);
    // window 积木的显卡档字段（极致 / Ultra 才用，低档位不求值）：面板绕 x / y 轴倾斜的角度（度）和泛光强度。
    struct WindowDepth {
        bool has_tilt = false, has_bloom = false;
        double tilt_x = 0, tilt_y = 0, bloom = 0;
    };
    WindowDepth window_depth(Runtime& runtime);
    // 3D 模拟（极致档以上，宿主每帧设）：开着时粒子的 z 生效——按透视缩放位置和大小、远处变暗变虚，
    // 并按「相机」偏移（像素）做视差：z 越大移得越少。关着（默认）时 z 不求值，画面和以前完全一样。
    struct Depth {
        bool on = false;
        double camera_x = 0, camera_y = 0;
    };
    void set_depth(const Depth& depth) { depth_ = depth; }
    // post 层的 filter：两张图层合成完以后，在整帧像素上按积木顺序跑一遍。
    void filter(Runtime& runtime, const PixelView& view, double px_per_pt, const RowRunner& rows = {});
    // 这一帧要跑的滤镜和参数（filter() 用的就是它）；height 是面板高度（tear 的横条落在哪）。
    std::vector<FilterPass> filter_passes(Runtime& runtime, long height, double px_per_pt);
    // mask 积木：面板（width × height 像素）底板的显现程度和描边光晕。几个遮罩一起作用时显现相乘、光晕取最大。
    // allow_gpu：可以的话不在 CPU 上逐像素算覆盖度，改成给出 HLSL（out.gpu）；有翻译不了的遮罩时照常在 CPU 上算。
    void mask(Runtime& runtime, long width, long height, double px_per_pt, MaskFrame& out, const RowRunner& rows = {},
        bool allow_gpu = false);
    // 当前帧画了多少粒子（性能统计 / 测试用）。
    size_t particles_drawn() const { return particles_drawn_; }

    struct Field {
        bool present = false;
        Program program;
    };
    struct Plan {
        bool ok = false;
        Layer layer = Layer::glow;
        std::string kind;              // shape 的形状 / particles 的点形
        std::string around;            // 锚点名（shape / image / clip 用）
        Field x, y, w, h, inflate, corner, width, color, size, alpha, count, halo_radius, halo_color;
        // 3D 模拟（极致档以上）：particles 的 z，window 的 tilt_x / tilt_y / bloom。
        Field z, tilt_x, tilt_y, bloom;
        // clip：这个积木只画在这个矩形里（点，面板坐标；光点不受影响）。
        bool clipped = false;
        Field clip_x, clip_y, clip_w, clip_h;
        // particles 的附加矩形：每个粒子画完主点后按顺序再画，坐标是绝对的（点）。
        struct Part {
            Field when, x, y, w, h, color;
        };
        std::vector<Part> parts;
        // trace：沿路径从 from 画到 to（整圈的比例），多层描边从下往上画。
        struct Stroke {
            Field width, color;
        };
        std::vector<Stroke> strokes;
        Field from, to;
        // filter：scanlines（unit / every / keep）、band（center / reach / amount / edge / color）、
        // tear（strength / split / tick / tint / tints[3]）
        std::string filter;
        Field unit, every, keep, center, reach, amount, edge, strength, split, tick, tint;
        Field tints[3];
        // wash：每行求 front（液面位置，点）和 weight（这一行的浓度），逐像素按离液面的距离衰减。
        // particles 的 dot: light
        Field tail_x, tail_y, mid_x, mid_y, leading, tone;
        Field front, weight, limit, decay, base_alpha, gain, lip, lip_alpha, cap, gamma, cool, hot;
        // field：count 个种子（x / y 在 0–1、t 是到达时间），格点的值 = min(cap, min(t + 距离 · speed))，
        // 距离 = hypot((格点 x − 种子 x) · scale_x, (格点 y − 种子 y) · scale_y)，最后做 blur 遍平滑。
        Field grid_cols, grid_rows, seed_t, scale_x, scale_y, blur;
        // mask：lets 是每列的局部量（u、x），row_lets 是每行的（v、y），cover 逐像素，halo 逐列。
        std::vector<std::pair<std::uint16_t, Program>> row_lets;
        Field cover, ready, halo;
        // cover 翻译成的 HLSL（第一次用到时翻译）：0 还没试、1 成功、-1 翻译不了
        mutable int hlsl_state = 0;
        mutable std::string hlsl_body, hlsl_result;
        std::uint16_t v = 0;
        std::uint16_t row = 0;
        // particles 的 along：沿锚点矩形（内缩 inset、圆角半径 corner）的路径，s 是弧长（点）。
        std::string along;
        Field path_inset, path_corner, path_s;
        std::uint16_t path_length = 0, path_x = 0, path_y = 0;
        // text_fx
        std::string target = "all";    // all / focused / hovered / 候选下标
        Field revealed, flicker;
        std::uint16_t glyphs = 0;
        Field x2, y2;                  // line
        Field frame, speed, scale;     // clip
        std::vector<std::pair<std::uint16_t, Program>> lets;   // 逐粒子局部量（按顺序）
        long asset = -1;
        // clip：帧表
        long cols = 1, rows = 1, frames = 1;
        double fps = 12;
        std::string loop = "once";
        long range_from = 0, range_to = -1;
        double anchor_x = 0, anchor_y = 0;
        Scope scope;                   // runtime 的 scope + 本积木的 let
    };

private:
    // field 积木算好的表：同一个实例、同样的输入（格数、种子数、面板大小）只算一次。
    struct GridCache {
        size_t effect = 0;
        std::uint32_t seed = 0, trigger = 0;
        double key[6]{};
        bool used = false;
        Grid grid;
    };
    void prepare_fields(Runtime& runtime);
    const Grid* grid_for(const Runtime& runtime, const Effect& effect) const;
    std::vector<GridCache> grids_;
    std::vector<Plan> plans_;          // 与 runtime.effects() 一一对应
    std::vector<Value> slots_;
    size_t particles_drawn_ = 0;
    std::vector<Light> lights_;   // 这一层攒的光点
    Depth depth_;
    double view_center_x_ = 0, view_center_y_ = 0;
    struct Projection {
        double scale = 1, blur = 1, bright = 1, center_x = 0, center_y = 0, shift_x = 0, shift_y = 0;
        double x(double at) const { return center_x + (at - center_x) * scale + shift_x; }
        double y(double at) const { return center_y + (at - center_y) * scale + shift_y; }
    };
    Projection project(double z) const;
};

inline constexpr size_t max_particles_per_frame = 2048;

}  // namespace openime::fx
