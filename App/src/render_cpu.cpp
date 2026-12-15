// SPDX-License-Identifier: GPL-3.0-or-later
// CPU 渲染器：GDI 画两层 + 逐像素合成 + UpdateLayeredWindow（原来 CandidatePopup::present 的那套，搬过来逐像素不变）。
// 画质档位 0 像素 / 1 标准，以及 GPU 不可用时的后备（GPU 渲染器设计 §7、§8）。
#include "render.h"
#include "crash_log.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>

namespace openime::render {
namespace {
inline unsigned brightest(unsigned r, unsigned g, unsigned b) { return std::max(r, std::max(g, b)); }
double border_halo(int x, int y, int width, int height, int radius, int reach) {
    const int dx = std::max(radius - x, x - (width - 1 - radius));
    const int dy = std::max(radius - y, y - (height - 1 - radius));
    if (dx > radius + reach || dy > radius + reach) return 0;
    // 整数平方和开方：比 std::hypot 快一个数量级，整数输入下结果一样（平方和在 double 里是精确的）。
    const int ex = std::max(0, dx), ey = std::max(0, dy);
    const double edge_distance = std::sqrt(double(ex * ex + ey * ey)) - radius;
    if (edge_distance < 0 || edge_distance >= reach) return 0;
    const double fade = 1 - edge_distance / reach;
    return 0.23 * fade * fade * fade;
}
// 把 [0, count) 切成 parts 段，借系统线程池并行做，调用线程自己也领一段；全部做完才返回。
// 用系统线程池而不是自己开线程：返回时没有任何回调还在本 DLL 里跑，DLL 随时可以卸载。
// 各段互不重叠，结果和单线程逐段做完全一样。
struct ParallelJob {
    std::atomic<int> next{0};
    int parts = 1, count = 0;
    const std::function<void(int, int)>* body = nullptr;
    void run() {
        for (int part; (part = next.fetch_add(1)) < parts;)
            (*body)(static_cast<int>(static_cast<long long>(count) * part / parts),
                static_cast<int>(static_cast<long long>(count) * (part + 1) / parts));
    }
};
void CALLBACK parallel_work(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) {
    static_cast<ParallelJob*>(context)->run();
}
}  // namespace
int parallel_lanes() {
    static const int lanes = std::clamp(static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)), 1, 8);
    return lanes;
}
namespace {
}  // namespace
void parallel_for(int count, int parts, const std::function<void(int, int)>& body) {
    if (count <= 0) return;
    ParallelJob job;
    job.parts = std::clamp(parts, 1, count);
    job.count = count;
    job.body = &body;
    PTP_WORK work = job.parts > 1 ? CreateThreadpoolWork(parallel_work, &job, nullptr) : nullptr;
    if (!work) {
        body(0, count);
        return;
    }
    for (int i = 1; i < job.parts; ++i) SubmitThreadpoolWork(work);
    job.run();
    WaitForThreadpoolWorkCallbacks(work, FALSE);
    CloseThreadpoolWork(work);
}
namespace {
// side 交给线程池，here 在调用线程上做，两件都做完才返回（here 里可以放只能在本线程用的东西，比如 D2D）。
void CALLBACK side_work(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) {
    (*static_cast<const std::function<void()>*>(context))();
}
}  // namespace
void run_beside(const std::function<void()>& side, const std::function<void()>& here) {
    PTP_WORK work = parallel_lanes() > 1
        ? CreateThreadpoolWork(side_work, const_cast<std::function<void()>*>(&side), nullptr) : nullptr;
    if (!work) {
        side();
        here();
        return;
    }
    SubmitThreadpoolWork(work);
    here();
    WaitForThreadpoolWorkCallbacks(work, FALSE);
    CloseThreadpoolWork(work);
}
namespace {

void scatter_particle_shadow(const DWORD* ink, int width, int height, RECT panel, int radius,
    std::vector<unsigned char>& output) {
    output.assign(static_cast<size_t>(width) * height, 0);
    struct Tap { int x, y, weight; };
    Tap taps[121];
    int count = 0;
    const int span = (radius + 1) * (radius + 1);
    for (int dy = -radius; dy <= radius; ++dy) {
        for (int dx = -radius; dx <= radius; ++dx) {
            const int d = dx * dx + dy * dy;
            if (d && d <= radius * radius) taps[count++] = {dx, dy, (span - d) * (span - d)};
        }
    }
    const unsigned divisor = static_cast<unsigned>(span * span * 5);
    // 按权重从大到小排：亮度乘上权重一旦除下来是 0，后面的抽头也全是 0，可以直接停（结果和逐个算一样）。
    std::stable_sort(taps, taps + count, [](const Tap& a, const Tap& b) { return a.weight > b.weight; });
    // 每个抽头 × 每级亮度的投影深浅预先算成表：原来每个像素每个抽头都要做一次整数除法（除数不是常量，
    // 编译器没法换成乘法），这一项是整帧最大的开销。表里的值和原来逐个算的完全相同。
    // 半径只有 2~5 这几档，按半径缓存，线程各自一份。
    struct ShadeTable { int radius = -1; std::vector<unsigned char> shade; std::vector<int> stop; };
    thread_local ShadeTable table;
    if (table.radius != radius) {
        table.radius = radius;
        table.shade.assign(static_cast<size_t>(count) * 256, 0);
        table.stop.assign(256, 0);
        for (unsigned level = 0; level < 256; ++level) {
            int live = 0;
            for (int i = 0; i < count; ++i) {
                const unsigned strength = level * static_cast<unsigned>(taps[i].weight) / divisor;
                if (!strength) break;
                table.shade[static_cast<size_t>(i) * 256 + level] = static_cast<unsigned char>(std::min(42u, strength));
                live = i + 1;
            }
            table.stop[level] = live;   // 这一级亮度下前 live 个抽头非零，之后全是 0
        }
    }
    ptrdiff_t offsets[121];
    for (int i = 0; i < count; ++i) offsets[i] = static_cast<ptrdiff_t>(taps[i].y) * width + taps[i].x;
    const unsigned char* shade = table.shade.data();
    const int* stops = table.stop.data();
    unsigned char* out = output.data();
    const std::function<void(int, int)> rows = [&](int first_row, int end_row) {
    for (int y = first_row; y < end_row; ++y) {
        const bool through_panel = y > panel.top && y < panel.bottom;
        const bool rows_clear = y >= radius && y < height - radius;
        for (int x = 0; x < width; ++x) {
            if (through_panel && x > panel.left && x < panel.right) {
                x = static_cast<int>(panel.right) - 1;   // 面板内部不投影，整段跳过
                continue;
            }
            const size_t at = static_cast<size_t>(y) * width + x;
            const DWORD pixel = ink[at];
            if (!(pixel & 0xFFFFFF)) continue;
            const unsigned brightness = brightest(pixel & 255, (pixel >> 8) & 255, (pixel >> 16) & 255);
            if (brightness < 5) continue;
            const int live = stops[brightness];
            if (rows_clear && x >= radius && x < width - radius) {
                // 离四边都够远：抽头不会出界，省掉逐个判断。
                for (int i = 0; i < live; ++i) {
                    unsigned char& target = out[at + offsets[i]];
                    target = std::max(target, shade[static_cast<size_t>(i) * 256 + brightness]);
                }
                continue;
            }
            for (int i = 0; i < live; ++i) {
                const int dx = x + taps[i].x, dy = y + taps[i].y;
                if (dx < 0 || dx >= width || dy < 0 || dy >= height) continue;
                unsigned char& target = out[static_cast<size_t>(dy) * width + dx];
                target = std::max(target, shade[static_cast<size_t>(i) * 256 + brightness]);
            }
        }
    }
    };
    // 每一行的投影会写到上下 radius 行：按行带分单双两批，同一批的两条带之间隔着整整一条带
    // （至少 2·radius+1 行），并行写不会碰到同一个字节。取最大值与先后无关，结果和逐行做一样。
    const int band = 2 * radius + 1;
    // 带切得细一些、动态领活：星光多挤在上下两条边里，只切四八条时总有一条带拖到最后。
    const int bands = height / band;
    if (bands < 4) {
        rows(0, height);
        return;
    }
    for (int parity = 0; parity < 2; ++parity) {
        const int count = (bands - parity + 1) / 2;
        parallel_for(count, std::min(count, 3 * parallel_lanes()), [&](int first, int end) {
            for (int k = first; k < end; ++k) {
                const int index = 2 * k + parity;
                rows(static_cast<int>(static_cast<long long>(height) * index / bands),
                    static_cast<int>(static_cast<long long>(height) * (index + 1) / bands));
            }
        });
    }
}
}  // namespace

FrameSurface::~FrameSurface() {
    if (original) SelectObject(dc, original);
    if (bitmap) DeleteObject(bitmap);
    if (dc) DeleteDC(dc);
}

bool FrameSurface::ensure(int w, int h) {
    if (bitmap && width == w && height == h) return true;
    if (!dc) dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
    void* memory = nullptr;
    const auto next = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &memory, nullptr, 0);
    if (!next || !memory) return false;
    const auto old = SelectObject(dc, next);
    if (!old || old == HGDI_ERROR) {
        DeleteObject(next);
        return false;
    }
    if (bitmap) DeleteObject(bitmap);
    else original = old;
    bitmap = next;
    pixels = static_cast<DWORD*>(memory);
    width = w;
    height = h;
    return true;
}
// 调试：OPENIME_DUMP_FRAME=路径 时，把交给系统的那一帧（预乘 BGRA）原样写成 32 位 BMP，每帧覆盖。
// 屏幕截图会混进面板后面的桌面；这一张不会，改渲染器前后拿它逐像素对照。
void dump_frame(const DWORD* pixels, int w, int h) {
    static const std::string path = [] {
        char value[MAX_PATH]{};
        const DWORD length = GetEnvironmentVariableA("OPENIME_DUMP_FRAME", value, MAX_PATH);
        return length && length < MAX_PATH ? std::string(value) : std::string();
    }();
    if (path.empty() || !pixels || w <= 0 || h <= 0) return;
    FILE* file = nullptr;
    if (fopen_s(&file, path.c_str(), "wb") != 0 || !file) return;
    BITMAPINFOHEADER info{sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
    BITMAPFILEHEADER header{};
    header.bfType = 0x4D42;
    header.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    header.bfSize = header.bfOffBits + static_cast<DWORD>(w) * h * 4;
    fwrite(&header, sizeof(header), 1, file);
    fwrite(&info, sizeof(info), 1, file);
    fwrite(pixels, static_cast<size_t>(w) * h * 4, 1, file);
    fclose(file);
}
namespace {


class Compositor final : public CpuCompositor {
public:
    bool begin(int w, int h, POINT origin) override {
        if (!base_.ensure(w, h) || !ink_.ensure(w, h)) return false;
        std::fill_n(ink_.pixels, static_cast<size_t>(w) * h, DWORD{});
        SetViewportOrgEx(base_.dc, origin.x, origin.y, nullptr);
        SetViewportOrgEx(ink_.dc, origin.x, origin.y, nullptr);
        return true;
    }
    HDC base_dc() override { return base_.dc; }
    HDC ink_dc() override { return ink_.dc; }
    DWORD* ink_pixels() override { return ink_.pixels; }
    void reset_cache() override { shadow_.clear(); }
    int width() const override { return base_.width; }
    int height() const override { return base_.height; }
    DWORD* base_pixels() override { return base_.pixels; }
    HDC dc() const { return base_.dc; }

    const DWORD* compose_glow() override {
        auto& base = base_;
        auto& ink = ink_;
        const int w = base.width, h = base.height;
        GdiFlush();
        for (size_t index = 0; index < static_cast<size_t>(w) * h; ++index) {
            const DWORD rgb = ink.pixels[index] & 0xFFFFFF;
            const DWORD alpha = brightest((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
            base.pixels[index] = rgb | (alpha << 24);
        }
        return base.pixels;
    }

    const DWORD* compose(const FrameInput& input) override {
        auto& base = base_;
        auto& ink = ink_;
        const int w = base.width, h = base.height;
        const int panel_width = input.panel_width, panel_height = input.panel_height;
        const int left = input.left, top = input.top;
        const int radius = input.radius;
        const double panel_opacity = input.panel_opacity;
        const double resize_time = input.resize_time, resize_duration = input.resize_duration;
        const RECT panel{0, 0, panel_width, panel_height};
        if (input.margins) {
            const int shadow_radius = input.shadow_radius;
            const int inset = radius + shadow_radius + 1;
            const RECT interior{left + inset, top + inset,
                left + panel_width - inset, top + panel_height - inset};
            scatter_particle_shadow(ink.pixels, w, h, interior, shadow_radius, shadow_);
        }
        const int halo_reach = input.halo_reach;
        // 底板显现、描边光晕都交给效果引擎（mask 积木）；没有在播的遮罩时底板直接铺满、没有光晕。
        const auto* mask = input.mask;
        const bool background_ready = !mask || !mask->cover;
        const bool edge_halo = mask && mask->edge && !mask->halo.empty();
        // 每列不变的量先算好，再按行扫：像素在内存里是按行排的，按列扫每一步都跨一整行，缓存全废。
        columns_.resize(static_cast<size_t>(w));
        for (int col = 0; col < w; ++col) {
            const int x = col - left;
            auto& column = columns_[static_cast<size_t>(col)];
            column.border_ready = edge_halo ? mask->halo[static_cast<size_t>(std::clamp(x, 0, panel_width - 1))] : 0;
            column.hit_top = column.hit_bottom = 0;
            for (const auto& hit : input.hits) {
                if (x >= hit.left && x < hit.right) {
                    column.hit_top = static_cast<int>(hit.top);
                    column.hit_bottom = static_cast<int>(hit.bottom);
                    break;
                }
            }
            column.resize_opacity = 1.0;
            if (resize_time < resize_duration && panel.right > input.resize_from && x >= input.resize_from) {
                const double along = (x - input.resize_from) / double(panel.right - input.resize_from);
                const double coverage = std::clamp((resize_time / resize_duration - 0.58 * along) / 0.42, 0.0, 1.0);
                column.resize_opacity = coverage * coverage * (3 - 2 * coverage);
            }
            const int corner = std::max({0, radius - x, x - (panel_width - 1 - radius)});
            column.rounding = corner > radius ? h : radius - static_cast<int>(std::sqrt(radius * radius - corner * corner));
        }
        // 铺满之后（deposited 恒为 1）且不在变宽动画里，底板透明度只取决于这一点的亮度：查表，算式和下面逐点算的完全一样。
        std::array<unsigned, 256> settled{};
        for (unsigned level = 0; level < 256; ++level)
            settled[level] = static_cast<unsigned>((255 - level) * 1.0 * 1.0 * panel_opacity);
        const bool has_shadow = input.margins && (left || top);   // 看门狗关了投影时 margins 为假
        // 逐像素合成：每个像素只读两张图、只写自己，按行切给几个线程，结果和逐行做完全一样。
        parallel_for(h, parallel_lanes(), [&](int first_row, int end_row) {
        for (int row = first_row; row < end_row; ++row) {
            const int y = row - top;
            for (int col = 0; col < w; ++col) {
                const int x = col - left;
                const auto& column = columns_[static_cast<size_t>(col)];
                const double border_ready = column.border_ready;
                const double resize_opacity = column.resize_opacity;
                const int rounding = column.rounding;
                const size_t index = static_cast<size_t>(row) * w + col;
                const DWORD bg = base.pixels[index], fg = ink.pixels[index];
                const bool inside = x >= 0 && x < panel.right && y >= rounding && y < panel_height - rounding;
                // 面板外大片全透明的边：没有星光、没有阴影、没有描边光晕，结果只剩点击用的 1 级透明度。
                // 描边光晕只伸出面板 halo_reach 像素（border_halo 在更远处恒为 0）。
                const bool beyond_halo = border_ready <= 0 || x < -halo_reach || x > panel_width - 1 + halo_reach
                    || y < -halo_reach || y > panel_height - 1 + halo_reach;
                if (!inside && !(fg & 0xFFFFFF) && beyond_halo && !(has_shadow && shadow_[index])) {
                    base.pixels[index] = (y >= column.hit_top && y < column.hit_bottom ? 1u : 0u) << 24;
                    continue;
                }
                const unsigned b = fg & 255, g = (fg >> 8) & 255, r = (fg >> 16) & 255;
                unsigned alpha = brightest(r, g, b);
                unsigned beneath = 0;
                if (inside && background_ready && resize_opacity == 1.0) {
                    beneath = settled[alpha];
                } else if (inside) {
                    const double deposited = background_ready ? 1
                        : mask->coverage[static_cast<size_t>(y) * static_cast<size_t>(panel_width) + static_cast<size_t>(x)];
                    // solid 版面：铺满之后内部就是一块实心的板。这一条很关键——默认管线的
                    // 不透明度等于像素亮度，深色的字在亮底上会被当成"透明"而糊掉。实心版面
                    // 直接把内部 alpha 拉满、颜色照画稿原样输出，纸上才印得出真正的黑字。
                    // 实心版面留作后续；当前管线仍是「亮度即透明度」的发光墨。
                    beneath = static_cast<unsigned>((255 - alpha) * deposited * resize_opacity * panel_opacity);
                }
                // Layered windows pass mouse input through fully transparent pixels.
                const unsigned hit_alpha = y >= column.hit_top && y < column.hit_bottom ? 1 : 0;
                unsigned shadow = 0;
                if (has_shadow && (x < 0 || x >= panel_width || y < rounding || y >= panel_height - rounding)) {
                    const unsigned coverage = shadow_[index];
                    shadow = coverage * (255 - alpha) / 255;
                }
                unsigned halo = 0;
                if (border_ready > 0 && (x < 0 || x >= panel_width || y < rounding || y >= panel_height - rounding)) {
                    halo = static_cast<unsigned>((255 - alpha - shadow)
                        * border_halo(x, y, panel_width, panel_height, radius, halo_reach) * border_ready);
                }
                base.pixels[index] = (std::max(alpha + beneath + shadow + halo, hit_alpha) << 24)
                    | ((r + (((bg >> 16) & 255) * beneath + 205 * halo) / 255) << 16)
                    | ((g + (((bg >> 8) & 255) * beneath + 157 * halo) / 255) << 8)
                    | (b + ((bg & 255) * beneath + 255 * halo) / 255);
            }
        }
        });
        if (input.post) {
            // post 层滤镜（扫描线、撕裂……）：两层合成完以后在整帧像素上跑。
            const fx::PixelView view{reinterpret_cast<std::uint32_t*>(base.pixels), w, left, top,
                std::min(panel_width, w - left), std::min(panel_height, h - top)};
            input.post(view);
        }
        dump_frame(base.pixels, w, h);
        return base.pixels;
    }

private:
    struct ColumnScratch { double border_ready, resize_opacity; int rounding, hit_top, hit_bottom; };
    FrameSurface base_, ink_;
    std::vector<unsigned char> shadow_;
    std::vector<ColumnScratch> columns_;
};

// 分层窗口：合成好的位图交给 UpdateLayeredWindow（画质 0、1 档和后备）。
class CpuRenderer final : public Renderer {
public:
    bool begin(int w, int h, POINT origin) override { return compositor_.begin(w, h, origin); }
    HDC base_dc() override { return compositor_.base_dc(); }
    HDC ink_dc() override { return compositor_.ink_dc(); }
    DWORD* ink_pixels() override { return compositor_.ink_pixels(); }
    void reset_cache() override { compositor_.reset_cache(); }
    bool present(HWND window, POINT position, const FrameInput& input) override {
        return show(window, position, compositor_.compose(input));
    }
    bool present_glow(HWND window, POINT position) override { return show(window, position, compositor_.compose_glow()); }
    void set_opacity(HWND window, BYTE alpha) override { SetLayeredWindowAttributes(window, 0, alpha, LWA_ALPHA); }
    DWORD window_style() const override { return WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED; }

private:
    bool show(HWND window, POINT position, const DWORD*) {
        POINT origin{};
        SIZE size{compositor_.width(), compositor_.height()};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        return UpdateLayeredWindow(window, nullptr, &position, &size, compositor_.dc(), &origin, 0, &blend, ULW_ALPHA);
    }
    Compositor compositor_;
};
}  // namespace

std::unique_ptr<CpuCompositor> make_cpu_compositor() { return std::make_unique<Compositor>(); }
std::unique_ptr<Renderer> make_cpu_renderer() {
    crash::note_renderer("cpu");
    return std::make_unique<CpuRenderer>();
}

}  // namespace openime::render
