// SPDX-License-Identifier: GPL-3.0-or-later
#include "candidate_popup.h"
#include "fx/fx_paint.h"
#include "fx/fx_presets.h"
#include "render.h"
#include <cstdio>
#include <filesystem>

#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <vector>
#include <string_view>
#include <utility>
#include <wincodec.h>
#include <wincrypt.h>
#include <windowsx.h>
#include <wrl/client.h>

namespace {
// StarRenderer 写在文件最前，用不了下面匿名命名空间里的 mix，这里自备一份。
COLORREF shade(COLORREF from, COLORREF to, double amount) {
    amount = std::clamp(amount, 0.0, 1.0);
    return RGB(static_cast<int>(std::lround(GetRValue(from) + (GetRValue(to) - GetRValue(from)) * amount)),
        static_cast<int>(std::lround(GetGValue(from) + (GetGValue(to) - GetGValue(from)) * amount)),
        static_cast<int>(std::lround(GetBValue(from) + (GetBValue(to) - GetBValue(from)) * amount)));
}

D2D1_COLOR_F tint_of(COLORREF color) {
    return D2D1::ColorF(GetRValue(color) / 255.0f, GetGValue(color) / 255.0f, GetBValue(color) / 255.0f, 1.0f);
}

// ── 特效帧节拍 ──────────────────────────────────────────────────────────────
// 以前特效靠 SetTimer 驱动，时间用 GetTickCount64。两者在 Windows 上都是 15.6 ms 一跳，
// 实测：SetTimer 15→64 fps，16→40 fps（错过一跳要等下一跳），24→32 fps，33→21 fps；
// timeBeginPeriod(1) 对 SetTimer 也无效，64 fps 就是它的天花板。
// 现在改由一个高精度可等待定时器线程按真实间隔往窗口投帧消息，时间改用性能计数器，
// 每种特效的帧率都是原来实测值的两倍；但不超过屏幕刷新率——超出的帧屏幕根本显示不出来。
constexpr UINT kPacerTick = WM_APP + 0x51;
constexpr UINT kGpuLost = WM_APP + 0x52;     // 显卡渲染器交不出帧：关掉窗口，下次弹出重选渲染器
constexpr double kFadeFrameMs = 7.8;    // 原 SetTimer 15 ms，实测 64 fps → 128 fps
constexpr double kFastFrameMs = 12.5;   // 原 16 ms，实测 40 fps → 80 fps
constexpr double kMidFrameMs = 15.6;    // 原 24 ms，实测 32 fps → 64 fps
constexpr double kSlowFrameMs = 23.4;   // 原 33 ms，实测 21 fps → 43 fps

double precise_ms() {
    static const LONGLONG frequency = [] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return f.QuadPart; }();
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    return double(counter.QuadPart) * 1000.0 / double(frequency);
}

// 动画用的毫秒时钟（性能计数器，1 ms 精度）。GetTickCount64 是 15.6 ms 一跳：帧率一过 64，
// 相邻两帧会拿到同一个时间，画面就是重复帧加跳帧。本文件里所有动画时间都走它，起点一致。
ULONGLONG frame_clock() {
    static const LONGLONG frequency = [] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return f.QuadPart; }();
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    return ULONGLONG(counter.QuadPart / frequency) * 1000 + ULONGLONG(counter.QuadPart % frequency) * 1000 / ULONGLONG(frequency);
}

// 窗口所在显示器一帧多少毫秒；拿不到按 60 Hz。每次按键都会 start 特效，查显示模式不便宜，
// 所以按显示器缓存 2 秒——笔记本插拔电源切 60/180 Hz 时，最多 2 秒后跟上。
double refresh_period_ms(HWND window) {
    static std::mutex cache_lock;
    static HMONITOR cached_monitor = nullptr;
    static double cached_period = 1000.0 / 60.0, cached_at = -1e9;
    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    const double now = precise_ms();
    {
        std::lock_guard<std::mutex> lock(cache_lock);
        if (monitor == cached_monitor && now - cached_at < 2000) return cached_period;
    }
    double period = 1000.0 / 60.0;
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (monitor && GetMonitorInfoW(monitor, &info) && EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode)
        && mode.dmDisplayFrequency > 1)
        period = 1000.0 / double(mode.dmDisplayFrequency);
    std::lock_guard<std::mutex> lock(cache_lock);
    cached_monitor = monitor, cached_period = period, cached_at = now;
    return period;
}

// 进程内一个节拍线程，给所有候选窗口投帧。接口照着 SetTimer/KillTimer：start 已在跑就只改间隔。
// 线程只在有特效时活着，空闲 2 秒自己退出；运行期间持有本 DLL 的一次引用，退出走
// FreeLibraryAndExitThread——宿主进程里卸载输入法时不会留下跑在已卸载代码里的线程。
// 对象本身故意不析构（DllMain 里等线程会死锁）。
class FramePacer {
public:
    static FramePacer& instance() {
        static FramePacer* pacer = new FramePacer();
        return *pacer;
    }
    bool start(HWND window, UINT id, double interval_ms) {
        if (!window) return false;
        // 极致 / Ultra（GPU 渲染器）：特效帧跟屏幕刷新率走（最高 240），不再用各自的间隔。
        const double refresh = refresh_period_ms(window);
        const double wanted = fast_.load() ? std::max(refresh, 1000.0 / 240.0) : std::max(interval_ms, refresh);
        const double period = std::max(wanted, floor_ms_.load());
        std::lock_guard<std::mutex> lock(mutex_);
        const double now = precise_ms();
        auto at = find(window, id);
        if (at != slots_.end()) {
            at->period = period;
            at->due = std::min(at->due, now + period);
        } else {
            slots_.push_back({window, id, period, now + period, false});
        }
        if (!ensure_thread()) {
            slots_.erase(find(window, id));
            return false;
        }
        SetEvent(wake_);
        return true;
    }
    // 画质档位的帧间隔下限（像素档 30 fps）：所有特效帧都不比它快。
    void set_floor(double ms) { floor_ms_ = ms; }
    void set_fast(bool fast) { fast_ = fast; }
    void stop(HWND window, UINT id) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto at = find(window, id);
        if (at != slots_.end()) slots_.erase(at);
    }
    void stop_all(HWND window) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::erase_if(slots_, [window](const Slot& slot) { return slot.window == window; });
    }
    // 窗口收到一帧时调用：清掉「已投未取」标记。已 stop 的返回 false，这一帧应丢弃
    // （等同 KillTimer 会顺手清掉队列里还没取走的 WM_TIMER）。
    bool ack(HWND window, UINT id) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto at = find(window, id);
        if (at == slots_.end()) return false;
        at->pending = false;
        return true;
    }
    // 画完一帧后调用：这个窗口的下一帧至少要等画这一帧花掉的那么久。
    // 特效跑在宿主程序的界面线程上，帧画得慢时不能一帧接一帧地占满它——
    // 那样按键、宿主自己的重绘都得排在特效后面，就是「卡一下」。这样特效最多占一半。
    void rest(HWND window, double busy_ms) {
        if (busy_ms <= 0) return;
        std::lock_guard<std::mutex> lock(mutex_);
        const double earliest = precise_ms() + busy_ms;
        for (auto& slot : slots_)
            if (slot.window == window) slot.due = std::max(slot.due, earliest);
    }

private:
    struct Slot {
        HWND window;
        UINT id;
        double period, due;
        bool pending;   // 已投递、窗口还没处理：界面线程忙时不堆积消息
    };
    FramePacer() : wake_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {}
    std::vector<Slot>::iterator find(HWND window, UINT id) {
        return std::find_if(slots_.begin(), slots_.end(),
                            [&](const Slot& slot) { return slot.window == window && slot.id == id; });
    }
    bool ensure_thread() {
        if (running_) return true;
        if (!wake_) return false;
        HMODULE module = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                reinterpret_cast<LPCWSTR>(&FramePacer::run), &module))
            return false;
        HANDLE thread = CreateThread(nullptr, 0, &FramePacer::run, this, 0, nullptr);
        if (!thread) {
            FreeLibrary(module);
            return false;
        }
        CloseHandle(thread);
        module_ = module;
        running_ = true;
        return true;
    }
    static DWORD WINAPI run(void* argument) {
        auto* self = static_cast<FramePacer*>(argument);
        HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        double idle_since = -1;
        HMODULE module = nullptr;
        for (;;) {
            double wait_ms = 0;
            bool idle = false;
            {
                std::lock_guard<std::mutex> lock(self->mutex_);
                const double now = precise_ms();
                std::erase_if(self->slots_, [](const Slot& slot) { return !IsWindow(slot.window); });
                for (auto& slot : self->slots_) {
                    if (slot.due > now) continue;
                    if (!slot.pending && PostMessageW(slot.window, kPacerTick, slot.id, 0)) slot.pending = true;
                    slot.due += slot.period;
                    if (slot.due <= now) slot.due = now + slot.period;   // 落后了就重新对齐，不补帧
                }
                if (self->slots_.empty()) {
                    if (idle_since < 0) idle_since = now;
                    if (now - idle_since >= 2000 || !timer) {
                        self->running_ = false;
                        module = self->module_;
                        break;
                    }
                    idle = true;
                    wait_ms = 2000 - (now - idle_since) + 1;
                } else {
                    idle_since = -1;
                    double next = self->slots_.front().due;
                    for (const auto& slot : self->slots_) next = std::min(next, slot.due);
                    wait_ms = std::max(0.0, next - now);
                }
            }
            if (idle) {
                WaitForSingleObject(self->wake_, static_cast<DWORD>(wait_ms));
                continue;
            }
            LARGE_INTEGER due{};
            due.QuadPart = -static_cast<LONGLONG>(wait_ms * 10000.0);   // 相对时间，100 ns 单位
            SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            const HANDLE handles[2]{timer, self->wake_};
            WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        }
        if (timer) CloseHandle(timer);
        FreeLibraryAndExitThread(module, 0);
    }

    std::mutex mutex_;
    std::atomic<double> floor_ms_{0};
    std::atomic<bool> fast_{false};
    std::vector<Slot> slots_;
    HANDLE wake_ = nullptr;
    HMODULE module_ = nullptr;
    bool running_ = false;
};

FramePacer& pacer() { return FramePacer::instance(); }
using openime::render::parallel_for;
using openime::render::parallel_lanes;
using openime::render::run_beside;

// 三个通道里最亮的一个。别用 std::max({r, g, b})：MSVC 会把它编成一次向量化库函数调用，
// 每像素一次，光这一项就占了整帧 3%。
inline unsigned brightest(unsigned r, unsigned g, unsigned b) { return std::max(r, std::max(g, b)); }
}

bool StarRenderer::initialize() {
    if (target_ && brushes_.ready()) return true;
    if (!factory_ && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()))) return false;
    // 软件光栅：画完马上要回读到 DIB 里合成，走显卡就是每帧上传 + 回读一整张图，
    // 实测反而更慢（每次 2.9 ms 对 1.9 ms），而且第一次弹框还要多花 60 ms 建显卡设备。
    // （极致 / Ultra 档的光点在显卡渲染器里直接画在显卡纹理上，见 render_d2d.cpp。）
    if (!target_) {
        const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
        if (FAILED(factory_->CreateDCRenderTarget(&properties, target_.ReleaseAndGetAddressOf()))) return false;
    }
    if (make_brushes(target_.Get(), brushes_)) return true;
    brushes_.reset();
    return false;
}

bool StarRenderer::make_brushes(ID2D1RenderTarget* target, Brushes& out) const {
    D2D1_GRADIENT_STOP stops[5]{
        {0.00f, {1.00f, 0.99f, 1.00f, 0.97f}},
        {0.15f, {0.92f, 0.96f, 1.00f, 0.95f}},
        {0.36f, {0.51f, 0.62f, 1.00f, 0.39f}},
        {0.67f, {0.39f, 0.17f, 0.99f, 0.09f}},
        {1.00f, {0.24f, 0.13f, 0.68f, 0.00f}},
    };
    D2D1_GRADIENT_STOP violet_stops[4]{
        {0.00f, {0.98f, 0.84f, 1.00f, 1.00f}},
        {0.19f, {0.79f, 0.39f, 1.00f, 0.91f}},
        {0.46f, {0.61f, 0.20f, 1.00f, 0.43f}},
        {1.00f, {0.31f, 0.06f, 0.66f, 0.00f}},
    };
    D2D1_GRADIENT_STOP teal_stops[4]{
        {0.00f, {0.84f, 1.00f, 0.98f, 1.00f}},
        {0.16f, {0.27f, 0.97f, 0.89f, 0.94f}},
        {0.43f, {0.06f, 0.73f, 0.77f, 0.44f}},
        {1.00f, {0.04f, 0.44f, 0.64f, 0.00f}},
    };
    D2D1_GRADIENT_STOP red_stops[4]{
        {0.00f, {0.79f, 0.50f, 0.49f, 0.90f}},
        {0.15f, {0.75f, 0.23f, 0.25f, 0.73f}},
        {0.42f, {0.61f, 0.09f, 0.18f, 0.31f}},
        {1.00f, {0.54f, 0.04f, 0.21f, 0.00f}},
    };
    D2D1_GRADIENT_STOP pink_stops[4]{
        {0.00f, {1.00f, 0.81f, 0.90f, 0.97f}},
        {0.18f, {0.94f, 0.43f, 0.71f, 0.86f}},
        {0.48f, {0.75f, 0.20f, 0.55f, 0.34f}},
        {1.00f, {0.52f, 0.09f, 0.42f, 0.00f}},
    };
    out.tint_white = D2D1::ColorF(0.86f, 0.94f, 1.00f, 1.0f);
    out.tint_teal = D2D1::ColorF(0.53f, 1.00f, 0.93f, 1.0f);
    out.tint_red = D2D1::ColorF(1.00f, 0.50f, 0.44f, 1.0f);
    out.tint_violet = D2D1::ColorF(0.83f, 0.54f, 1.00f, 1.0f);
    if (glow_set_ && glow_theme_.custom) {
        // 皮肤给了自己的辉光配色：用它的五个颜色重铺渐变，色相跟着皮肤走。
        const auto set = [](D2D1_GRADIENT_STOP* target, COLORREF core, COLORREF tail) {
            const auto bright = tint_of(shade(core, RGB(255, 255, 255), 0.42));
            const auto solid = tint_of(core);
            const auto fade = tint_of(shade(core, tail, 0.30));
            const auto out = tint_of(tail);
            target[0] = {0.00f, {bright.r, bright.g, bright.b, 1.00f}};
            target[1] = {0.19f, {solid.r, solid.g, solid.b, 0.92f}};
            target[2] = {0.46f, {fade.r, fade.g, fade.b, 0.43f}};
            target[3] = {1.00f, {out.r, out.g, out.b, 0.00f}};
        };
        set(violet_stops, glow_theme_.a, glow_theme_.deep);
        set(teal_stops, glow_theme_.b, glow_theme_.deep);
        set(red_stops, glow_theme_.c, glow_theme_.deep);
        set(pink_stops, shade(glow_theme_.c, glow_theme_.hot, 0.55), glow_theme_.deep);
        const auto halo_core = tint_of(glow_theme_.hot);
        const auto halo_mid = tint_of(shade(glow_theme_.a, glow_theme_.hot, 0.30));
        const auto halo_outer = tint_of(shade(glow_theme_.a, glow_theme_.deep, 0.35));
        const auto halo_tail = tint_of(shade(glow_theme_.a, glow_theme_.deep, 0.72));
        const auto halo_end = tint_of(glow_theme_.deep);
        stops[0] = {0.00f, {halo_core.r, halo_core.g, halo_core.b, 0.97f}};
        stops[1] = {0.15f, {halo_mid.r, halo_mid.g, halo_mid.b, 0.95f}};
        stops[2] = {0.36f, {halo_outer.r, halo_outer.g, halo_outer.b, 0.39f}};
        stops[3] = {0.67f, {halo_tail.r, halo_tail.g, halo_tail.b, 0.09f}};
        stops[4] = {1.00f, {halo_end.r, halo_end.g, halo_end.b, 0.00f}};
        out.tint_white = tint_of(glow_theme_.hot);
        out.tint_teal = tint_of(glow_theme_.b);
        out.tint_red = tint_of(glow_theme_.c);
        out.tint_violet = tint_of(glow_theme_.a);
    }
    const auto make_brush = [&](const auto& values, auto& brush) {
        Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> gradient;
        return SUCCEEDED(target->CreateGradientStopCollection(values, ARRAYSIZE(values), D2D1_GAMMA_1_0,
                   D2D1_EXTEND_MODE_CLAMP, &gradient))
            && SUCCEEDED(target->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(
                   D2D1::Point2F(), D2D1::Point2F(), 1, 1), gradient.Get(), brush.ReleaseAndGetAddressOf()));
    };
    return make_brush(stops, out.glow) && make_brush(violet_stops, out.violet)
        && make_brush(teal_stops, out.teal) && make_brush(red_stops, out.red) && make_brush(pink_stops, out.pink)
        && SUCCEEDED(target->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), out.line.ReleaseAndGetAddressOf()));
}

void StarRenderer::set_glow(const SkinGlow& glow) {
    const bool same = glow_set_ && glow.custom == glow_theme_.custom
        && (!glow.custom
            || (glow.deep == glow_theme_.deep && glow.a == glow_theme_.a && glow.b == glow_theme_.b
                && glow.c == glow_theme_.c && glow.hot == glow_theme_.hot));
    if (same) return;
    glow_theme_ = glow;
    glow_set_ = true;
    ++theme_version_;
    // 掉所有渐变，下一次 initialize() 会照新颜色重建。D2D 资源只在皮肤换色时重建一次。
    brushes_.reset();
}

StarRenderer::~StarRenderer() {
    brushes_.reset();
    target_.Reset();
    if (original_bitmap_) SelectObject(surface_, original_bitmap_);
    if (bitmap_) DeleteObject(bitmap_);
    if (surface_) DeleteDC(surface_);
}

bool StarRenderer::size_surface(int width, int height) {
    if (bitmap_ && width == width_ && height == height_) return true;
    if (!surface_) surface_ = CreateCompatibleDC(nullptr);
    if (!surface_) return false;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB};
    void* memory = nullptr;
    const auto next = CreateDIBSection(surface_, &info, DIB_RGB_COLORS, &memory, nullptr, 0);
    if (!next || !memory) return false;
    const auto old = SelectObject(surface_, next);
    if (!old || old == HGDI_ERROR) {
        DeleteObject(next);
        return false;
    }
    if (bitmap_) DeleteObject(bitmap_);
    else original_bitmap_ = old;
    bitmap_ = next;
    pixels_ = static_cast<DWORD*>(memory);
    width_ = width;
    height_ = height;
    return true;
}
namespace {
struct EdgeFade { float opacity, size; };

EdgeFade star_edge_fade(float distance, float margin, bool large) {
    if (distance <= 0 || margin <= 0) return {1, 1};
    const float limit = margin * (large ? 0.94f : 0.69f);
    const float start = limit * 0.57f;
    const float t = std::clamp((distance - start) / (limit - start), 0.0f, 1.0f);
    const float ease = t * t * (3 - 2 * t);
    return {1 - ease, 1 - 0.86f * ease};
}
}
RECT StarRenderer::reach(const std::vector<ParticleLight>& lights, POINT origin, int width, int height) {
    // 只碰星光实际覆盖的那块：清屏、回读、叠加都只做这一块。整窗一千多像素宽，
    // 一条接缝上的星光却只有几十像素高，以前每次都整张清、整张抄、整张加。
    float low_x = FLT_MAX, low_y = FLT_MAX, high_x = -FLT_MAX, high_y = -FLT_MAX;
    for (const auto& star : lights) {
        const float reach = star.radius * 1.3f + 2.0f;   // 外圈辉光最大 1.3 倍半径，再留抗锯齿
        for (const auto& point : {star.head, star.middle, star.tail}) {
            low_x = std::min(low_x, point.x - reach);
            low_y = std::min(low_y, point.y - reach);
            high_x = std::max(high_x, point.x + reach);
            high_y = std::max(high_y, point.y + reach);
        }
    }
    const RECT viewport{
        std::clamp(static_cast<LONG>(std::floor(low_x)) + origin.x - 2, LONG{0}, LONG(width)),
        std::clamp(static_cast<LONG>(std::floor(low_y)) + origin.y - 2, LONG{0}, LONG(height)),
        std::clamp(static_cast<LONG>(std::ceil(high_x)) + origin.x + 2, LONG{0}, LONG(width)),
        std::clamp(static_cast<LONG>(std::ceil(high_y)) + origin.y + 2, LONG{0}, LONG(height))};
    if (viewport.right <= viewport.left || viewport.bottom <= viewport.top) return {};
    return viewport;
}

void StarRenderer::render(ID2D1RenderTarget* target, const Brushes& brushes, RECT frame, POINT origin,
    const std::vector<ParticleLight>& lights) {
    const auto outside_distance = [&](const ParticleLight& star) {
        if (!origin.x && !origin.y) return 0.0f;
        return std::max({0.0f, frame.left - star.head.x, frame.top - star.head.y,
            star.head.x - frame.right, star.head.y - frame.bottom});
    };
    const float margin = static_cast<float>(std::min(origin.x, origin.y));
    const auto fade = [&](const ParticleLight& star) {
        const bool large = star.leading || star.radius > margin * 0.145f;
        return star_edge_fade(outside_distance(star), margin, large);
    };
    const auto outer_glow = [&](const ParticleLight& star) {
        return std::clamp(outside_distance(star) / std::max(1.5f, star.radius * 0.60f), 0.0f, 1.0f);
    };
    const auto tint = [&](StarColor color, float alpha) {
        const auto& base = color == StarColor::teal ? brushes.tint_teal
            : color == StarColor::red ? brushes.tint_red
            : color == StarColor::violet ? brushes.tint_violet : brushes.tint_white;
        return D2D1::ColorF(base.r, base.g, base.b, alpha);
    };
    // Render trails before the star cores so bright heads stay crisp.
    for (const auto& star : lights) {
        if (!star.leading) continue;
        const auto edge = fade(star);
        if (edge.opacity <= 0) continue;
        const float radius = star.radius * edge.size;
        const float intensity = star.intensity * edge.opacity;
        const auto join = D2D1::Point2F(
            std::lerp(star.middle.x, star.head.x, 0.60f), std::lerp(star.middle.y, star.head.y, 0.60f));
        brushes.line->SetColor(tint(star.color, intensity * 0.12f));
        target->DrawLine(star.tail, star.middle, brushes.line.Get(), radius * 0.31f);
        target->DrawLine(star.middle, star.head, brushes.line.Get(), radius * 0.43f);
        const float outer = outer_glow(star);
        brushes.line->SetColor(tint(star.color, intensity * (0.38f - outer * 0.12f)));
        target->DrawLine(star.middle, join, brushes.line.Get(), radius * 0.12f);
        brushes.line->SetColor(tint(star.color, intensity * 0.58f));
        target->DrawLine(join, star.head, brushes.line.Get(), radius * 0.17f);
    }
    for (const auto& star : lights) {
        const auto edge = fade(star);
        if (edge.opacity <= 0) continue;
        const float radius = star.radius * edge.size;
        const float intensity = star.intensity * edge.opacity;
        const float outer = outer_glow(star);
        const auto draw_glow = [&](ID2D1RadialGradientBrush* brush, float radius, float intensity) {
            brush->SetCenter(star.head);
            brush->SetRadiusX(radius);
            brush->SetRadiusY(radius);
            brush->SetOpacity(std::clamp(intensity, 0.0f, 1.0f));
            target->FillEllipse(D2D1::Ellipse(star.head, radius, radius), brush);
        };
        ID2D1RadialGradientBrush* brush = brushes.glow.Get();
        switch (star.color) {
        case StarColor::teal: brush = brushes.teal.Get(); break;
        case StarColor::red: brush = brushes.red.Get(); break;
        case StarColor::violet: brush = brushes.violet.Get(); break;
        default: break;
        }
        const bool red = star.color == StarColor::red;
        draw_glow(brush, radius, intensity * (1.0f - outer * (red ? 0.85f : 0.34f)));
        if (outer > 0) {
            draw_glow(red ? brushes.pink.Get() : brush, radius * (1 + outer * 0.30f),
                outer * intensity * (red ? 0.76f : 0.28f));
        }
        if (star.leading) {
            const float ray = radius * 0.60f;
            brushes.line->SetColor(tint(star.color, intensity * 0.36f));
            target->DrawLine({star.head.x - ray, star.head.y}, {star.head.x + ray, star.head.y}, brushes.line.Get(), 0.68f);
            target->DrawLine({star.head.x, star.head.y - ray}, {star.head.x, star.head.y + ray}, brushes.line.Get(), 0.68f);
        }
    }
}

bool StarRenderer::draw(HDC dc, RECT frame, const std::vector<ParticleLight>& lights) {
    if (lights.empty()) return true;
    DIBSECTION destination{};
    POINT origin{};
    if (frame.left != 0 || frame.top != 0 ||
        GetObjectW(GetCurrentObject(dc, OBJ_BITMAP), sizeof(destination), &destination) != sizeof(destination) ||
        !destination.dsBm.bmBits || destination.dsBm.bmBitsPixel != 32 ||
        !GetViewportOrgEx(dc, &origin)) return false;
    const int width = destination.dsBm.bmWidth;
    const int height = destination.dsBm.bmHeight;
    if (width <= 0 || height <= 0) return false;
    const RECT viewport = reach(lights, origin, width, height);
    if (IsRectEmpty(&viewport)) return true;
    if (!initialize() || !size_surface(width, height)
        || FAILED(target_->BindDC(surface_, &viewport))) return false;
    target_->BeginDraw();
    target_->Clear(D2D1::ColorF(D2D1::ColorF::Black));
    target_->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(origin.x - viewport.left),
        static_cast<float>(origin.y - viewport.top)));
    target_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    render(target_.Get(), brushes_, frame, origin, lights);
    const auto hr = target_->EndDraw();
    if (FAILED(hr)) {
        brushes_.reset();
        target_.Reset();
        return false;
    }
    GdiFlush();
    const size_t stride = destination.dsBm.bmWidthBytes / sizeof(DWORD);
    auto* output = static_cast<DWORD*>(destination.dsBm.bmBits);
    for (int y = viewport.top; y < viewport.bottom; ++y) {
        for (int x = viewport.left; x < viewport.right; ++x) {
            const DWORD light = pixels_[static_cast<size_t>(y) * width + x];
            if (!(light & 0xFFFFFF)) continue;
            DWORD& current = output[static_cast<size_t>(y) * stride + x];
            const auto add = [&](unsigned shift) {
                return std::min<DWORD>(255, ((current >> shift) & 255) + ((light >> shift) & 255)) << shift;
            };
            current = add(16) | add(8) | add(0);
        }
    }
    return true;
}
namespace {
bool high_contrast() {
    HIGHCONTRASTW contrast{sizeof(contrast)};
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0)
        && (contrast.dwFlags & HCF_HIGHCONTRASTON);
}

// 设置面板里的「明暗」：0 跟随系统 / 1 浅色 / 2 深色。
// 面板把它写进 HKCU\\Software\\XiangLocalPinyinSettings\\themeMode，这里读完就忘，
// 所以改完设置下一次弹出候选框就换过来，不用重启输入法。
int theme_mode() {
    DWORD value = 0, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\\\XiangLocalPinyinSettings", L"themeMode",
            RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
        return 0;
    return value > 2 ? 0 : static_cast<int>(value);
}

// 设置面板里的「画质」滑块（GPU 渲染器设计 §7）：0 像素 / 1 标准 / 2 极致 / 3 Ultra，默认 1。
// 和明暗一样每次弹出读一次，改完下一次弹出生效。OPENIME_QUALITY 环境变量优先（调试、录屏用）。
int quality_setting() {
    char forced[4]{};
    if (GetEnvironmentVariableA("OPENIME_QUALITY", forced, sizeof(forced)) > 0 && forced[0] >= '0' && forced[0] <= '3')
        return forced[0] - '0';
    DWORD value = 1, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\XiangLocalPinyinSettings", L"quality",
            RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
        return 1;
    return value > 3 ? 1 : static_cast<int>(value);
}

SkinPalette palette(const CandidateSkin& skin) {
    if (high_contrast()) {
        return {GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_HIGHLIGHTTEXT), GetSysColor(COLOR_HIGHLIGHT),
            GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_HOTLIGHT)};
    }
    // 两套配色实际一样（只差几个色号）就按单形态走：明暗开关切了也不变色，
    // 免得用户以为设置没生效。
    if (!skin.dual()) return skin.light;
    // 皮肤作者和截图流程要一次看两套明暗，允许用环境变量强制：
    // OPENIME_FORCE_THEME=light / dark（不设就照系统设置）。
    char* forced = nullptr;
    size_t forced_size = 0;
    if (_dupenv_s(&forced, &forced_size, "OPENIME_FORCE_THEME") == 0 && forced) {
        const bool light = std::string_view(forced) == "light";
        const bool dark = std::string_view(forced) == "dark";
        free(forced);
        if (light) return skin.light;
        if (dark) return skin.dark;
    }
    // 设置面板选过的明暗优先于系统设置；0 才是「跟随系统」。
    const int mode = theme_mode();
    if (mode == 1) return skin.light;
    if (mode == 2) return skin.dark;
    DWORD light = 1;
    DWORD size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    return light ? skin.light : skin.dark;
}

HBITMAP decode_png(const std::string& data, SIZE& size) {
    using Microsoft::WRL::ComPtr;
    DWORD bytes = 0;
    if (data.empty() || !CryptStringToBinaryA(data.data(), static_cast<DWORD>(data.size()),
        CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT, nullptr, &bytes, nullptr, nullptr)
        || bytes < 8 || bytes > 131072) return nullptr;
    std::vector<BYTE> png(bytes);
    if (!CryptStringToBinaryA(data.data(), static_cast<DWORD>(data.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT,
        png.data(), &bytes, nullptr, nullptr)) return nullptr;
    constexpr BYTE signature[]{137,80,78,71,13,10,26,10};
    if (!std::equal(std::begin(signature), std::end(signature), png.begin())) return nullptr;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> convert;
    UINT width = 0, height = 0;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))
        || FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(png.data(), bytes))
        || FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder))
        || FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height))
        || !width || !height || width > 512 || height > 512
        || FAILED(factory->CreateFormatConverter(&convert))
        || FAILED(convert->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return nullptr;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), static_cast<LONG>(width), -static_cast<LONG>(height),
        1, 32, BI_RGB};
    void* pixels = nullptr;
    HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!bitmap) return nullptr;
    if (FAILED(convert->CopyPixels(nullptr, width * 4, width * height * 4, static_cast<BYTE*>(pixels)))) {
        DeleteObject(bitmap);
        return nullptr;
    }
    size = {static_cast<LONG>(width), static_cast<LONG>(height)};
    return bitmap;
}
// 皮肤只给「向右」那只箭头的贴图，向左的按行镜像一份。
HBITMAP mirrored(HBITMAP source, SIZE size) {
    DIBSECTION dib{};
    if (!source || GetObjectW(source, sizeof(dib), &dib) != sizeof(dib) || !dib.dsBm.bmBits) return nullptr;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), size.cx, -size.cy, 1, 32, BI_RGB};
    void* pixels = nullptr;
    HBITMAP copy = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!copy) return nullptr;
    const auto* from = static_cast<const DWORD*>(dib.dsBm.bmBits);
    auto* to = static_cast<DWORD*>(pixels);
    for (LONG y = 0; y < size.cy; ++y)
        for (LONG x = 0; x < size.cx; ++x) to[y * size.cx + x] = from[y * size.cx + size.cx - 1 - x];
    return copy;
}
constexpr ULONGLONG kArrowPressMs = 180;   // 点翻页箭头的按下反馈时长
constexpr UINT_PTR kArrowTimer = 9;
constexpr UINT text_flags = DT_NOPREFIX | DT_WORDBREAK;

int scale(int value, int dpi) { return MulDiv(value, dpi, 96); }

RECT measure(HDC dc, const std::wstring& text, int width) {
    RECT rect{0, 0, width, 0};
    DrawTextW(dc, text.c_str(), -1, &rect, text_flags | DT_CALCRECT);
    return rect;
}

void fill(HDC dc, const RECT& rect, COLORREF color) {
    const auto previous = SetDCBrushColor(dc, color);
    FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    SetDCBrushColor(dc, previous);
}
void round_box(HDC dc, const RECT& rect, int radius, COLORREF color) {
    if (radius <= 0) { fill(dc, rect, color); return; }
    if (HRGN region = CreateRoundRectRgn(rect.left, rect.top, rect.right + 1, rect.bottom + 1, radius, radius)) {
        if (HBRUSH brush = CreateSolidBrush(color)) {
            FillRgn(dc, region, brush);
            DeleteObject(brush);
        }
        DeleteObject(region);
    }
}

void apply_clip(HDC dc, HRGN region) {
    POINT origin{};
    if (GetViewportOrgEx(dc, &origin)) OffsetRgn(region, origin.x, origin.y);
    ExtSelectClipRgn(dc, region, RGN_AND);
}

void paint_layers(HDC dc, RECT canvas, const std::vector<SkinLayer>& layers, HBITMAP image, SIZE image_size) {
    if (layers.empty()) return;
    HDC source = CreateCompatibleDC(dc);
    if (!source) return;
    // 纯色图层用的 1x1 位图：用到才建。只有图片层的皮肤（多数星空皮肤）每帧都白建白删一次。
    void* pixel = nullptr;
    HBITMAP solid = nullptr;
    bool solid_tried = false;
    const auto ensure_solid = [&] {
        if (solid_tried) return solid != nullptr;
        solid_tried = true;
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), 1, -1, 1, 32, BI_RGB};
        solid = CreateDIBSection(source, &info, DIB_RGB_COLORS, &pixel, nullptr, 0);
        return solid != nullptr;
    };
    const int width = canvas.right - canvas.left;
    const int height = canvas.bottom - canvas.top;
    for (const auto& layer : layers) {
        if (!layer.opacity) continue;
        const int x = canvas.left + MulDiv(layer.x, width, 10000);
        const int y = canvas.top + MulDiv(layer.y, height, 10000);
        const int w = std::max(1, MulDiv(layer.width, width, 10000));
        const int h = std::max(1, MulDiv(layer.height, height, 10000));
        if (layer.kind == SkinLayerKind::image) {
            if (!image) continue;
            const auto old = SelectObject(source, image);
            AlphaBlend(dc, x, y, w, h, source, 0, 0, image_size.cx, image_size.cy,
                BLENDFUNCTION{AC_SRC_OVER, 0, static_cast<BYTE>(layer.opacity), AC_SRC_ALPHA});
            SelectObject(source, old);
        } else if (ensure_solid()) {
            const int state = SaveDC(dc);
            if (!state) continue;
            if (layer.kind == SkinLayerKind::ellipse) {
                if (HRGN shape = CreateEllipticRgn(x, y, x + w, y + h)) {
                    apply_clip(dc, shape);
                    DeleteObject(shape);
                }
            }
            *static_cast<DWORD*>(pixel) = (GetRValue(layer.fill) << 16) |
                (GetGValue(layer.fill) << 8) | GetBValue(layer.fill);
            const auto old = SelectObject(source, solid);
            AlphaBlend(dc, x, y, w, h, source, 0, 0, 1, 1,
                BLENDFUNCTION{AC_SRC_OVER, 0, static_cast<BYTE>(layer.opacity), 0});
            SelectObject(source, old);
            RestoreDC(dc, state);
        }
    }
    if (solid) DeleteObject(solid);
    DeleteDC(source);
}
COLORREF mix(COLORREF from, COLORREF to, double progress) {
    return RGB(
        std::lround(GetRValue(from) + (GetRValue(to) - GetRValue(from)) * progress),
        std::lround(GetGValue(from) + (GetGValue(to) - GetGValue(from)) * progress),
        std::lround(GetBValue(from) + (GetBValue(to) - GetBValue(from)) * progress));
}


constexpr double resize_duration = 420.0;

void ring(HDC dc, RECT box, int radius, int width, COLORREF color) {
    if (box.right - box.left < 4 || box.bottom - box.top < 4) return;
    HRGN outer = CreateRoundRectRgn(box.left, box.top, box.right + 1, box.bottom + 1, radius, radius);
    HRGN inner = CreateRoundRectRgn(box.left + width, box.top + width, box.right + 1 - width,
        box.bottom + 1 - width, std::max(0, radius - width), std::max(0, radius - width));
    HBRUSH brush = CreateSolidBrush(color);
    if (outer && inner && brush && CombineRgn(outer, outer, inner, RGN_DIFF) != ERROR)
        FillRgn(dc, outer, brush);
    if (brush) DeleteObject(brush);
    if (inner) DeleteObject(inner);
    if (outer) DeleteObject(outer);
}

void draw(HDC dc, const wchar_t* text, RECT rect, COLORREF color, UINT flags) {
    SetTextColor(dc, color);
    DrawTextW(dc, text, -1, &rect, flags);
}
// 乱码（text_fx garble，decode 预设用）：把词按 UTF-8 编码、再当 GBK 读回来——这就是真实世界里
// 「锟斤拷」「鏂囨湰」那种乱码的来历。逐字解出的节奏、选哪个乱码字由效果引擎决定，这里只负责编码转换。
std::wstring mojibake_of(const std::wstring& word) {
    if (word.empty()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, word.c_str(), static_cast<int>(word.size()), nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string utf8(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, word.c_str(), static_cast<int>(word.size()), utf8.data(), bytes, nullptr, nullptr);
    const int chars = MultiByteToWideChar(936, 0, utf8.data(), bytes, nullptr, 0);
    if (chars <= 0) return {};
    std::wstring wide(static_cast<size_t>(chars), L'\0');
    MultiByteToWideChar(936, 0, utf8.data(), bytes, wide.data(), chars);
    std::wstring clean;
    for (const wchar_t ch : wide)
        if (ch >= 0x4E00 && ch <= 0x9FFF) clean.push_back(ch);   // 只留看起来像字的部分
    return clean;
}
}

namespace {
thread_local CandidatePopup* warm_owner = nullptr;

HWND create_candidate_window(DWORD style, int x, int y, int width, int height, HWND owner = nullptr) {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    static const bool registered = [instance]() {
        WNDCLASSW info{};
        info.lpfnWndProc = DefWindowProcW;
        info.hInstance = instance;
        info.lpszClassName = L"OpenIMECandidateSurface";
        return RegisterClassW(&info) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }();
    if (!registered) return nullptr;
    return CreateWindowExW(style, L"OpenIMECandidateSurface", L"", WS_POPUP,
        x, y, width, height, owner, nullptr, instance, nullptr);
}

}

// ── 效果积木的宿主（App/src/fx，docs/皮肤效果引擎设计.md） ─────────────────────
// Runtime 管事件和时间，Painter 管每种积木怎么画；这里提供 GDI 画布、转发输入事件、
// 把候选框的排版换算成锚点。老皮肤的 press / embers 在这里换成同等效果的预设，
// 对应的旧手写代码由 fx_uses() 关掉。

namespace {
// 不透明的直接走 GDI；半透明的先把形状变成区域当裁剪，再用一个 1×1 像素拉伸 AlphaBlend 上去。
class GdiCanvas final : public openime::fx::Canvas {
public:
    GdiCanvas(HDC dc, const std::vector<HBITMAP>& images, const std::vector<SIZE>& sizes,
        StarRenderer* stars = nullptr, RECT frame = {})
        : dc_(dc), images_(images), sizes_(sizes), stars_(stars), frame_(frame) {}
    ~GdiCanvas() override {
        if (pixel_dc_) {
            SelectObject(pixel_dc_, old_pixel_);
            DeleteDC(pixel_dc_);
        }
        if (pixel_) DeleteObject(pixel_);
    }
    void fill_rect(const openime::fx::PixelRect& r, openime::fx::Color c) override {
        const RECT rect{r.left, r.top, r.right, r.bottom};
        if (c.a == 255) return fill(dc_, rect, RGB(c.r, c.g, c.b));
        if (HRGN region = CreateRectRgn(rect.left, rect.top, rect.right, rect.bottom)) blend(region, rect, c);
    }
    void fill_round_rect(const openime::fx::PixelRect& r, long radius, openime::fx::Color c) override {
        const RECT rect{r.left, r.top, r.right, r.bottom};
        if (c.a == 255) return round_box(dc_, rect, radius, RGB(c.r, c.g, c.b));
        if (HRGN region = radius > 0 ? CreateRoundRectRgn(rect.left, rect.top, rect.right + 1, rect.bottom + 1, radius, radius)
                                     : CreateRectRgn(rect.left, rect.top, rect.right, rect.bottom))
            blend(region, rect, c);
    }
    void stroke_round_rect(const openime::fx::PixelRect& r, long radius, long width, openime::fx::Color c) override {
        const RECT rect{r.left, r.top, r.right, r.bottom};
        if (c.a == 255) return ring(dc_, rect, radius, width, RGB(c.r, c.g, c.b));
        if (rect.right - rect.left < 4 || rect.bottom - rect.top < 4) return;
        HRGN outer = CreateRoundRectRgn(rect.left, rect.top, rect.right + 1, rect.bottom + 1, radius, radius);
        HRGN inner = CreateRoundRectRgn(rect.left + width, rect.top + width, rect.right + 1 - width,
            rect.bottom + 1 - width, std::max(0L, radius - width), std::max(0L, radius - width));
        if (outer && inner && CombineRgn(outer, outer, inner, RGN_DIFF) != ERROR) {
            blend(outer, rect, c);
            outer = nullptr;
        }
        if (inner) DeleteObject(inner);
        if (outer) DeleteObject(outer);
    }
    void fill_ellipse(const openime::fx::PixelRect& r, openime::fx::Color c) override {
        const RECT rect{r.left, r.top, r.right, r.bottom};
        if (HRGN region = CreateEllipticRgn(rect.left, rect.top, rect.right + 1, rect.bottom + 1)) {
            if (c.a == 255) {
                if (HBRUSH brush = CreateSolidBrush(RGB(c.r, c.g, c.b))) {
                    FillRgn(dc_, region, brush);
                    DeleteObject(brush);
                }
                DeleteObject(region);
            } else {
                blend(region, rect, c);
            }
        }
    }
    void stroke_ellipse(const openime::fx::PixelRect& r, long width, openime::fx::Color c) override {
        const RECT rect{r.left, r.top, r.right, r.bottom};
        HRGN outer = CreateEllipticRgn(rect.left, rect.top, rect.right + 1, rect.bottom + 1);
        HRGN inner = CreateEllipticRgn(rect.left + width, rect.top + width, rect.right + 1 - width, rect.bottom + 1 - width);
        if (outer && inner && CombineRgn(outer, outer, inner, RGN_DIFF) != ERROR) {
            if (c.a == 255) {
                if (HBRUSH brush = CreateSolidBrush(RGB(c.r, c.g, c.b))) {
                    FillRgn(dc_, outer, brush);
                    DeleteObject(brush);
                }
            } else {
                blend(outer, rect, c);
                outer = nullptr;
            }
        }
        if (inner) DeleteObject(inner);
        if (outer) DeleteObject(outer);
    }
    void stroke_oval(const openime::fx::PixelRect& r, long width, openime::fx::Color c) override {
        // GDI 的 Ellipse + 宽笔（笔压在椭圆线上居中），不填充。半透明时把笔画的路径加宽成区域再铺。
        const int state = SaveDC(dc_);
        if (!state) return;
        SelectObject(dc_, GetStockObject(NULL_BRUSH));
        if (HPEN pen = CreatePen(PS_SOLID, static_cast<int>(width), c.a == 255 ? RGB(c.r, c.g, c.b) : 0)) {
            SelectObject(dc_, pen);
            if (c.a == 255) {
                Ellipse(dc_, r.left, r.top, r.right, r.bottom);
                RestoreDC(dc_, state);
            } else {
                BeginPath(dc_);
                Ellipse(dc_, r.left, r.top, r.right, r.bottom);
                EndPath(dc_);
                WidenPath(dc_);
                HRGN region = PathToRegion(dc_);
                RestoreDC(dc_, state);
                RECT box{};
                if (region && GetRgnBox(region, &box) != ERROR) blend(region, box, c);
                else if (region) DeleteObject(region);
            }
            DeleteObject(pen);
        } else {
            RestoreDC(dc_, state);
        }
    }
    void line(long x0, long y0, long x1, long y1, long width, openime::fx::Color c) override {
        if (c.a == 255) {
            if (HPEN pen = CreatePen(PS_SOLID, static_cast<int>(width), RGB(c.r, c.g, c.b))) {
                const auto old = SelectObject(dc_, pen);
                MoveToEx(dc_, x0, y0, nullptr);
                LineTo(dc_, x1, y1);
                SelectObject(dc_, old);
                DeleteObject(pen);
            }
            return;
        }
        HPEN pen = CreatePen(PS_SOLID, static_cast<int>(width), 0);
        if (!pen) return;
        const auto old = SelectObject(dc_, pen);
        BeginPath(dc_);
        MoveToEx(dc_, x0, y0, nullptr);
        LineTo(dc_, x1, y1);
        EndPath(dc_);
        WidenPath(dc_);
        HRGN region = PathToRegion(dc_);
        SelectObject(dc_, old);
        DeleteObject(pen);
        RECT box{};
        if (region && GetRgnBox(region, &box) != ERROR) blend(region, box, c);
        else if (region) DeleteObject(region);
    }
    void blend_pixels(const std::vector<std::uint32_t>& pixels, long width, long height, long x, long y) override {
        if (width <= 0 || height <= 0 || pixels.size() < static_cast<size_t>(width) * height) return;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        HDC source = CreateCompatibleDC(dc_);
        if (!source) return;
        void* bits{};
        if (HBITMAP sheet = CreateDIBSection(source, &info, DIB_RGB_COLORS, &bits, nullptr, 0)) {
            std::memcpy(bits, pixels.data(), pixels.size() * sizeof(std::uint32_t));
            const auto old = SelectObject(source, sheet);
            AlphaBlend(dc_, x, y, width, height, source, 0, 0, width, height, BLENDFUNCTION{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
            SelectObject(source, old);
            DeleteObject(sheet);
        }
        DeleteDC(source);
    }
    void draw_lights(const std::vector<openime::fx::Light>& lights) override {
        // 光点交给星光渲染器（D2D / 显卡）：加光画，和其它星光一起合批。
        if (!stars_ || lights.empty()) return;
        static constexpr StarColor tones[]{StarColor::white, StarColor::teal, StarColor::red, StarColor::violet};
        std::vector<ParticleLight> batch;
        batch.reserve(lights.size());
        for (const auto& l : lights)
            batch.push_back({D2D1::Point2F(l.head_x, l.head_y), D2D1::Point2F(l.tail_x, l.tail_y),
                D2D1::Point2F(l.mid_x, l.mid_y), l.radius, l.intensity, l.leading, tones[std::min<int>(l.tone, 3)]});
        stars_->draw(dc_, frame_, batch);
    }
    void polyline(const std::vector<openime::fx::PixelPoint>& points, long width, openime::fx::Color c) override {
        if (points.size() < 2) return;
        std::vector<POINT> line(points.size());
        for (size_t k = 0; k < points.size(); ++k) line[k] = {points[k].x, points[k].y};
        if (c.a == 255) {
            if (HPEN pen = CreatePen(PS_SOLID, static_cast<int>(width), RGB(c.r, c.g, c.b))) {
                const auto old = SelectObject(dc_, pen);
                Polyline(dc_, line.data(), static_cast<int>(line.size()));
                SelectObject(dc_, old);
                DeleteObject(pen);
            }
            return;
        }
        HPEN pen = CreatePen(PS_SOLID, static_cast<int>(width), 0);
        if (!pen) return;
        const auto old = SelectObject(dc_, pen);
        BeginPath(dc_);
        Polyline(dc_, line.data(), static_cast<int>(line.size()));
        EndPath(dc_);
        WidenPath(dc_);
        HRGN region = PathToRegion(dc_);
        SelectObject(dc_, old);
        DeleteObject(pen);
        RECT box{};
        if (region && GetRgnBox(region, &box) != ERROR) blend(region, box, c);
        else if (region) DeleteObject(region);
    }
    void draw_image(size_t asset, const openime::fx::PixelRect& src, const openime::fx::PixelRect& dst,
        double opacity) override {
        if (asset >= images_.size() || !images_[asset]) return;
        HDC source = CreateCompatibleDC(dc_);
        if (!source) return;
        const auto old = SelectObject(source, images_[asset]);
        AlphaBlend(dc_, dst.left, dst.top, dst.width(), dst.height(), source, src.left, src.top, src.width(),
            src.height(), BLENDFUNCTION{AC_SRC_OVER, 0, static_cast<BYTE>(std::lround(std::clamp(opacity, 0.0, 1.0) * 255)),
                AC_SRC_ALPHA});
        SelectObject(source, old);
        DeleteDC(source);
    }
    bool image_size(size_t asset, long& width, long& height) override {
        if (asset >= images_.size() || !images_[asset]) return false;
        width = sizes_[asset].cx;
        height = sizes_[asset].cy;
        return true;
    }
    void push_clip(const openime::fx::PixelRect& r) override {
        states_.push_back(SaveDC(dc_));
        IntersectClipRect(dc_, r.left, r.top, r.right, r.bottom);
    }
    void pop_clip() override {
        if (states_.empty()) return;
        RestoreDC(dc_, states_.back());
        states_.pop_back();
    }

private:
    // 拿 region 当裁剪，铺一层半透明的颜色。region 由这里负责删除。
    void blend(HRGN region, const RECT& bounds, openime::fx::Color c) {
        if (!pixel_dc_) {
            BITMAPINFO info{};
            info.bmiHeader = {sizeof(BITMAPINFOHEADER), 1, 1, 1, 32, BI_RGB};
            void* bits = nullptr;
            pixel_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
            pixel_dc_ = pixel_ ? CreateCompatibleDC(dc_) : nullptr;
            if (!pixel_dc_) {
                DeleteObject(region);
                return;
            }
            old_pixel_ = SelectObject(pixel_dc_, pixel_);
            bits_ = static_cast<DWORD*>(bits);
        }
        *bits_ = (DWORD(255) << 24) | (DWORD(c.r) << 16) | (DWORD(c.g) << 8) | c.b;
        GdiFlush();
        const int state = SaveDC(dc_);
        apply_clip(dc_, region);
        DeleteObject(region);
        AlphaBlend(dc_, bounds.left, bounds.top, std::max(1L, bounds.right - bounds.left + 1),
            std::max(1L, bounds.bottom - bounds.top + 1), pixel_dc_, 0, 0, 1, 1,
            BLENDFUNCTION{AC_SRC_OVER, 0, c.a, 0});
        RestoreDC(dc_, state);
    }

    HDC dc_;
    const std::vector<HBITMAP>& images_;
    const std::vector<SIZE>& sizes_;
    StarRenderer* stars_ = nullptr;
    RECT frame_{};
    std::vector<int> states_;
    HBITMAP pixel_{};
    HDC pixel_dc_{};
    HGDIOBJ old_pixel_{};
    DWORD* bits_{};
};

// GDI 画面（CPU 渲染器和 WM_PAINT 用）：每个方法就是原来直接写在 paint() 里的那几行 GDI 调用。
class GdiSurface final : public openime::render::Surface {
public:
    explicit GdiSurface(HDC dc) : dc_(dc) {}
    HDC gdi() override { return dc_; }
    HGDIOBJ select_font(HGDIOBJ font) override { return SelectObject(dc_, font); }
    void fill(const RECT& rect, COLORREF color) override { ::fill(dc_, rect, color); }
    void round_box(const RECT& rect, int diameter, COLORREF color) override { ::round_box(dc_, rect, diameter, color); }
    void text(const wchar_t* text, RECT rect, COLORREF color, UINT flags) override { draw(dc_, text, rect, color, flags); }
    long text_width(const std::wstring& text) override {
        SIZE extent{};
        GetTextExtentPoint32W(dc_, text.c_str(), static_cast<int>(text.size()), &extent);
        return extent.cx;
    }
    void image(HBITMAP bitmap, SIZE size, const RECT& dst, BYTE alpha) override {
        if (HDC source = CreateCompatibleDC(dc_)) {
            const auto old = SelectObject(source, bitmap);
            AlphaBlend(dc_, dst.left, dst.top, dst.right - dst.left, dst.bottom - dst.top, source, 0, 0, size.cx, size.cy,
                BLENDFUNCTION{AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA});
            SelectObject(source, old);
            DeleteDC(source);
        }
    }
    void chevron(const POINT* points, int width, COLORREF color) override {
        LOGBRUSH brush{BS_SOLID, color, 0};
        if (HPEN pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND, width, &brush, 0, nullptr)) {
            const auto old = SelectObject(dc_, pen);
            Polyline(dc_, points, 3);
            SelectObject(dc_, old);
            DeleteObject(pen);
        }
    }
    bool push_round_clip(const RECT& rect, int diameter) override {
        const int state = SaveDC(dc_);
        if (!state) return false;
        auto clip = diameter ? CreateRoundRectRgn(rect.left, rect.top, rect.right, rect.bottom, diameter, diameter)
            : CreateRectRgn(rect.left, rect.top, rect.right, rect.bottom);
        if (!clip) {
            RestoreDC(dc_, state);
            return false;
        }
        apply_clip(dc_, clip);
        DeleteObject(clip);
        states_.push_back(state);
        return true;
    }
    void pop_clip() override {
        if (states_.empty()) return;
        RestoreDC(dc_, states_.back());
        states_.pop_back();
    }
    std::unique_ptr<openime::fx::Canvas> canvas(const openime::render::CanvasAssets& assets) override {
        return std::make_unique<GdiCanvas>(dc_, *assets.images, *assets.sizes, assets.stars, assets.frame);
    }

private:
    HDC dc_;
    std::vector<int> states_;
};

double fx_seconds(ULONGLONG ms) { return double(ms) / 1000.0; }
}  // namespace

// 效果时钟。调试 / 对照截图：OPENIME_FX_AT=秒 —— 定格在最近一次事件之后这么多秒（绘制和停帧判断都用它）。
static double fx_clock(const FxHost& host, ULONGLONG ms);

struct FxHost {
    openime::fx::Runtime runtime;
    openime::fx::Painter painter;
    // 3D 模拟（极致档以上）的默认动画：最近一次弹出、翻页的效果时间（秒）和翻页方向。
    double opened_at = -1e9, paged_at = -1e9, page_direction = 0;
    std::vector<std::string> presets;   // 装了哪些内置预设（fx_uses 查）
    std::vector<HBITMAP> images;
    std::vector<SIZE> sizes;
    bool active = false;
    double last_event = 0;              // 秒；OPENIME_FX_AT 定格用
    double freeze = -1;                 // OPENIME_FX_AT
    openime::fx::MaskFrame mask;        // present() 每帧问一次：底板显现、描边光晕
    openime::fx::MaskFrame mask_reference;   // 对照测试：同一帧在 CPU 上算的遮罩
    bool layers = false;                // 皮肤图层列表已经换成 base 层积木（宿主不再自己画）
    // present() 把底板（线程池）和光层（本线程）同时画：两边的 fx_paint 都要改 Runtime 的槽位，
    // 所以所有碰 Runtime / Painter 的地方都串行。每层的积木很少，锁的时间很短。
    std::mutex lock;
    ~FxHost() {
        for (HBITMAP image : images)
            if (image) DeleteObject(image);
    }
};

static double fx_clock(const FxHost&, ULONGLONG ms) { return fx_seconds(ms); }

void CandidatePopup::load_fx() {
    fx_.reset();
    // 对照截图用：OPENIME_FX_OFF=1 完全不装效果积木，所有模块走旧的手写实现。
    char off[4]{};
    if (GetEnvironmentVariableA("OPENIME_FX_OFF", off, sizeof(off)) > 0 && off[0] == '1') return;
    auto host = std::make_shared<FxHost>();
    char at[32]{};
    if (GetEnvironmentVariableA("OPENIME_FX_AT", at, sizeof(at)) > 0) host->freeze = std::max(0.0, std::atof(at));
    openime::fx::Json doc;
    if (!skin_.fx_source.empty()) {
        auto parsed = openime::fx::parse_json(skin_.fx_source);
        if (parsed.ok) doc = std::move(parsed.value);
    }
    // 老模块 → 已迁移的预设（§15）。带参数的预设只在老皮肤上自动换算；v4 皮肤自己在 "presets" 里写。
    using openime::fx::Json;
    std::vector<std::string> plain;
    std::vector<Json> legacy;
    if (skin_.on("press")) {
        plain.push_back("pour");        // 浇铸先画（底板），光环在光层
        plain.push_back("press.ring");
    }
    if (skin_.on("embers")) plain.push_back("embers");
    if (skin_.on("arrow_glow")) plain.push_back("arrow_glow");
    if (skin_.on("seal")) plain.push_back("seal");
    if (skin_.on("decode")) plain.push_back("decode");
    // 后处理按顺序跑：先撕裂再扫描线（和旧的逐行顺序一致）。
    if (skin_.on("glitch")) plain.push_back("glitch");
    if (skin_.on("scanlines")) plain.push_back("scanlines");
    if (!doc.is_object()) {
        const auto hex = [](COLORREF c) {
            char text[8];
            std::snprintf(text, sizeof(text), "#%02X%02X%02X", GetRValue(c), GetGValue(c), GetBValue(c));
            return Json::make_string(text);
        };
        if (const int count = skin_.amount("stars", skin_.sparkles)) {
            // 老皮肤没写 glow_* 时星点用原来的深蓝底 + 金银青（预设的默认值）。
            std::vector<std::pair<std::string, Json>> args{{"name", Json::make_string("stars")},
                {"count", Json::make_number(count)}, {"orbit", Json::make_number(skin_.on("orbit") ? 1 : 0)}};
            if (skin_.glow.custom) {
                args.emplace_back("base", hex(skin_.glow.deep));
                args.emplace_back("warm", hex(skin_.glow.hot));
                args.emplace_back("middle", hex(skin_.glow.a));
                args.emplace_back("cool", hex(skin_.glow.b));
            }
            legacy.push_back(Json::make_object(std::move(args)));
            host->presets.push_back("stars");
        }
        if (skin_.border_reveal_ms && !skin_.amount("stars", skin_.sparkles)) {
            // 描边显形（有星点的皮肤走发光面板，描边由 reveal 预设画）。
            std::vector<std::pair<std::string, Json>> args{{"name", Json::make_string("border")},
                {"radius", Json::make_number(skin_.radius)}, {"seconds", Json::make_number(skin_.border_reveal_ms / 1000.0)}};
            if (skin_.glow.custom) {
                args.emplace_back("deep", hex(skin_.glow.deep));
                args.emplace_back("body", hex(mix(skin_.glow.deep, skin_.glow.a, 0.42)));
                args.emplace_back("core", hex(skin_.glow.a));
                args.emplace_back("finish", hex(mix(skin_.glow.a, skin_.glow.hot, 0.72)));
            }
            legacy.push_back(Json::make_object(std::move(args)));
            host->presets.push_back("border");
        }
        const bool glow_panel = skin_.border_reveal_ms && skin_.amount("stars", skin_.sparkles);
        if (glow_panel) {
            legacy.push_back(Json::make_string("resize"));   // 发光面板变宽时的星屑
            host->presets.push_back("resize");
        } else if (skin_.fade_ms && !scene_skin()) {
            legacy.push_back(Json::make_object({{"name", Json::make_string("fade")},
                {"ms", Json::make_number(skin_.fade_ms)}, {"seconds", Json::make_number(skin_.fade_ms / 1000.0)}}));
            host->presets.push_back("fade");
        }
        if (glow_panel) {
            // 发光面板的沉积显现（+ 环绕皮肤的裂口）：颜色按旧代码的规则先算好（没写 glow_* 的老皮肤用原来的紫）。
            const auto& glow = skin_.glow;
            const double ms = skin_.border_reveal_ms;
            const int orbit = skin_.on("orbit") ? 1 : 0;
            legacy.push_back(Json::make_object({{"name", Json::make_string("reveal")}, {"ms", Json::make_number(ms)},
                {"stars", Json::make_number(skin_.amount("stars", skin_.sparkles))},
                {"radius", Json::make_number(skin_.radius)}, {"orbit", Json::make_number(orbit)},
                {"seconds", Json::make_number((ms + 790) / 1000)}, {"flight", Json::make_number((130 + ms + 260) / 1000)},
                {"settle", Json::make_number((130 + 3 * ms + 400) / 1000)},
                {"n0", hex(glow.custom ? glow.a : RGB(235, 188, 255))}, {"n1", hex(glow.custom ? glow.b : RGB(211, 146, 255))},
                {"n2", hex(glow.custom ? mix(glow.a, glow.hot, 0.45) : RGB(248, 210, 255))},
                {"n3", hex(glow.custom ? mix(glow.c, glow.hot, 0.40) : RGB(221, 164, 255))},
                {"bloom", hex(glow.custom ? mix(glow.a, glow.deep, 0.62) : RGB(173, 64, 255))}}));
            host->presets.push_back("reveal");
            if (orbit) {
                legacy.push_back(Json::make_object({{"name", Json::make_string("cut")}, {"ms", Json::make_number(ms)},
                    {"radius", Json::make_number(skin_.radius)},
                    {"halo_c", hex(glow.custom ? mix(glow.a, glow.deep, 0.55) : RGB(129, 41, 235))},
                    {"body_c", hex(glow.custom ? glow.a : RGB(179, 91, 255))},
                    {"top_c", hex(glow.custom ? mix(glow.a, glow.hot, 0.62) : RGB(238, 194, 255))}}));
                host->presets.push_back("cut");
            }
        }
        if (skin_.on("orbit") && skin_.border_reveal_ms) {
            // 星轨画在发光面板的光层上（没有星点就没有发光面板，也就没有星轨）；关闭飞散跟着星轨。
            if (skin_.amount("stars", skin_.sparkles)) {
                legacy.push_back(Json::make_object({{"name", Json::make_string("orbit")},
                    {"duration", Json::make_number(skin_.border_reveal_ms)}}));
                host->presets.push_back("orbit");
            }
            legacy.push_back(Json::make_string("exit"));
            host->presets.push_back("exit");
        }
        if (skin_.on("seam") && skin_.on("orbit") && skin_.border_reveal_ms) {   // 熔线也只在环绕皮肤的光层上
            legacy.push_back(Json::make_string("seam"));
            host->presets.push_back("seam");
        }
        if (skin_.on("patrol") && skin_.on("orbit") && skin_.border_reveal_ms) {   // 巡边只画在环绕皮肤的光层上
            legacy.push_back(Json::make_object({{"name", Json::make_string("patrol")},
                {"radius", Json::make_number(skin_.radius)}}));
            host->presets.push_back("patrol");
        }
        if (skin_.on("sonar")) {   // 声呐画在底板最上面（星点之后）
            legacy.push_back(Json::make_object({{"name", Json::make_string("sonar")}, {"pad", Json::make_number(skin_.padding)}}));
            host->presets.push_back("sonar");
        }
        // 老皮肤：主题辉光作为 glow_* 常量交给预设。
        doc = Json::make_object({{"glow_deep", hex(skin_.glow.deep)}, {"glow_a", hex(skin_.glow.a)},
            {"glow_b", hex(skin_.glow.b)}, {"glow_c", hex(skin_.glow.c)}, {"glow_hot", hex(skin_.glow.hot)},
            {"presets", Json::make_array(std::move(legacy))}});
    }
    host->presets.insert(host->presets.end(), plain.begin(), plain.end());
    // 皮肤图层列表 → base 层积木，排在皮肤自己的积木前面（先于星点、浇铸）。位置是 inner 里的万分比，
    // 先在像素上按 MulDiv 取整再除以 dpi，和旧 paint_layers 逐像素一致。底图开了 mist 时换成 mist 预设
    // （就地展开，仍夹在原来的位置）。声呐皮肤的图层要按扫描进度裁切，仍由宿主画。
    if (!skin_.layers.empty()) {
        using openime::fx::Json;
        const bool has_image = !skin_.image.empty();
        const auto str = [](std::string v) { return Json::make_string(std::move(v)); };
        std::vector<openime::fx::LayerSpec> specs;
        for (const auto& layer : skin_.layers) {
            if (layer.kind == SkinLayerKind::image && !has_image) continue;
            openime::fx::LayerSpec spec;
            spec.kind = layer.kind == SkinLayerKind::image ? openime::fx::LayerSpec::Kind::image
                : layer.kind == SkinLayerKind::ellipse ? openime::fx::LayerSpec::Kind::ellipse
                                                       : openime::fx::LayerSpec::Kind::rect;
            spec.x = layer.x;
            spec.y = layer.y;
            spec.w = layer.width;
            spec.h = layer.height;
            spec.opacity = layer.opacity;
            spec.r = GetRValue(layer.fill);
            spec.g = GetGValue(layer.fill);
            spec.b = GetBValue(layer.fill);
            specs.push_back(spec);
        }
        // 声呐皮肤：图层按勘测进度裁切（sonar.layers 合进每个图层积木）。
        Json extra;
        if (skin_.on("sonar")) {
            std::string error;
            auto parsed = openime::fx::parse_json(openime::fx::expand_preset("sonar.layers",
                Json::make_object({{"pad", Json::make_number(skin_.padding)}}), error));
            if (parsed.ok) extra = std::move(parsed.value);
        }
        std::vector<Json> blocks = openime::fx::layer_effects(specs, skin_.on("mist") && skin_.border_reveal_ms, "skin.image",
            extra.is_object() ? &extra : nullptr);
        std::vector<std::pair<std::string, Json>> members;
        bool has_assets = false, has_effects = false;
        for (const auto& [key, value] : doc.members()) {
            if (key == "effects") {
                has_effects = true;
                std::vector<Json> merged = blocks;
                merged.insert(merged.end(), value.items().begin(), value.items().end());
                members.emplace_back(key, Json::make_array(std::move(merged)));
            } else if (key == "assets" && has_image) {
                has_assets = true;
                auto assets = value.members();
                assets.emplace_back("skin.image", str(skin_.image));
                members.emplace_back(key, Json::make_object(std::move(assets)));
            } else {
                members.emplace_back(key, value);
            }
        }
        if (!has_effects) members.emplace_back("effects", Json::make_array(std::move(blocks)));
        if (!has_assets && has_image) members.emplace_back("assets", Json::make_object({{"skin.image", str(skin_.image)}}));
        doc = Json::make_object(std::move(members));
        host->layers = true;
    }
    host->runtime.load(doc, nullptr, {}, plain);
    host->painter.load(host->runtime, doc);
    if (host->runtime.effects().empty()) return;
    if (!high_contrast()) {
        for (const auto& [name, asset] : doc["assets"].members()) {
            const std::string& data = asset.is_string() ? asset.string() : asset["png"].string();
            SIZE size{};
            host->images.push_back(decode_png(data, size));
            host->sizes.push_back(size);
        }
    }
    host->runtime.set_freeze(host->freeze);
    host->active = true;
    fx_ = std::move(host);
}

CandidatePopup::Decoding CandidatePopup::fx_text(size_t index, const std::wstring& word, COLORREF& color) const {
    Decoding out;
    out.revealed = word.size();
    if (!fx_ || !fx_->active || high_contrast() || word.empty()) return out;
    const std::lock_guard<std::mutex> guard(fx_->lock);
    const auto style = fx_->painter.text_fx(fx_->runtime, index, candidates_.size(), word.size(), focus_, hover_);
    if (!style.garbled) return out;
    out.revealed = style.revealed;
    static const std::wstring classic = L"锟斤拷烫屯";
    out.garbage = openime::fx::garble_tail(word, mojibake_of(word), classic, style.revealed, style.flicker);
    color = RGB(style.color.r, style.color.g, style.color.b);
    return out;
}

double CandidatePopup::fx_window_opacity(ULONGLONG now) const {
    if (!fx_ || !fx_->active || high_contrast()) return -1;
    const std::lock_guard<std::mutex> guard(fx_->lock);
    fx_->runtime.advance(fx_clock(*fx_, now));
    return fx_->painter.window_opacity(fx_->runtime);
}

double CandidatePopup::fx_close_ms() const {
    // 关闭时要播多久：on: close 的积木里最长的那个（delay + duration）。
    if (!fx_ || !fx_->active || high_contrast()) return 0;
    double longest = 0;
    for (const auto& effect : fx_->runtime.effects())
        if (effect.on == openime::fx::EventKind::close && std::isfinite(effect.duration))
            longest = std::max(longest, (effect.delay + effect.duration) * 1000);
    return longest;
}

double CandidatePopup::fx_hold_ms() const {
    // 上屏关闭时要留多久：on: commit 且 hold 的积木里最长的那个。
    if (!fx_ || !fx_->active || high_contrast()) return 0;
    double longest = 0;
    for (const auto& effect : fx_->runtime.effects())
        if (effect.hold && effect.on == openime::fx::EventKind::commit && std::isfinite(effect.duration))
            longest = std::max(longest, (effect.delay + effect.duration) * 1000);
    return longest;
}

void CandidatePopup::fx_commit(size_t index, RECT box, bool closing) {
    if (!fx_ || !fx_->active) return;
    const double px = dpi_ ? dpi_ / 96.0 : 1.0;
    openime::fx::Event event;
    event.kind = openime::fx::EventKind::commit;
    event.index = double(index);
    event.word_len = index < candidates_.size() ? double(candidates_[index].word.size()) : 0;
    event.committed = closing;
    event.x = box.left / px;
    event.y = box.top / px;
    event.w = (box.right - box.left) / px;
    event.h = (box.bottom - box.top) / px;
    {
        const std::lock_guard<std::mutex> guard(fx_->lock);
        fx_->runtime.set_reduced_motion(!effects_enabled_);
        fx_->runtime.set_quality(quality_);
        const double now = fx_seconds(frame_clock());
        fx_->last_event = now;
        fx_->runtime.dispatch(event, now);
    }
    fx_kick();
}

bool CandidatePopup::fx_uses(const char* preset) const {
    if (!fx_) return false;
    return std::find(fx_->presets.begin(), fx_->presets.end(), preset) != fx_->presets.end();
}

void CandidatePopup::fx_event(int kind, double a, double b) {
    if (!fx_ || !fx_->active) return;
    openime::fx::Event event;
    event.kind = static_cast<openime::fx::EventKind>(kind);
    switch (event.kind) {
    case openime::fx::EventKind::key: event.count = a; break;
    case openime::fx::EventKind::backspace: event.removed_len = a; break;
    case openime::fx::EventKind::focus: event.from = a; event.to = b; break;
    case openime::fx::EventKind::page:
    case openime::fx::EventKind::arrow_press: event.direction = a; break;
    case openime::fx::EventKind::hover:
    case openime::fx::EventKind::unhover:
    case openime::fx::EventKind::commit: event.index = a; event.word_len = b; break;
    case openime::fx::EventKind::resize: event.dw = a; event.dh = b; break;
    default: break;
    }
    {
        const std::lock_guard<std::mutex> guard(fx_->lock);
        fx_->runtime.set_reduced_motion(!effects_enabled_);
        fx_->runtime.set_quality(quality_);
        const double now = fx_seconds(frame_clock());
        fx_->last_event = now;
        if (event.kind == openime::fx::EventKind::open) fx_->opened_at = now;
        if (event.kind == openime::fx::EventKind::page) {
            fx_->paged_at = now;
            fx_->page_direction = a < 0 ? -1 : 1;
        }
        fx_->runtime.dispatch(event, now);
    }
    fx_kick();
}

// 3D 模拟（极致档以上）的默认动画，按效果时钟算（定格调试时也定格）：
// 弹出时面板从向后仰着立起来、一道高光扫过，粒子按深度错开（视差）；翻页时面板朝翻页方向偏一下。
// 皮肤的 window 积木写了 tilt_x / tilt_y 时用皮肤的，不叠默认动画。
CandidatePopup::DepthMotion CandidatePopup::depth_motion(double now) const {
    DepthMotion out;
    if (!fx_ || !effects_enabled_) return out;
    if (fx_->freeze >= 0) now = fx_->last_event + fx_->freeze;   // 定格调试：和效果运行时定在同一刻
    const auto fall = [](double t, double duration) {   // 从 1 落到 0 的缓出
        const double p = std::clamp(t / duration, 0.0, 1.0);
        return (1 - p) * (1 - p) * (1 - p);
    };
    const double px = dpi_ ? dpi_ / 96.0 : 1.0;
    const double opened = now - fx_->opened_at, paged = now - fx_->paged_at;
    out.tilt_x = -26 * fall(opened, 0.42);
    out.camera_y = 16 * px * fall(opened, 0.6);
    if (opened >= 0.12 && opened <= 0.92) out.highlight = (opened - 0.12) / 0.8;
    out.tilt_y = -7 * fx_->page_direction * fall(paged, 0.32);
    out.camera_x = -20 * px * fx_->page_direction * fall(paged, 0.5);
    return out;
}

// 有动画就开计时器 2（和其它特效共用的那条节拍）；只在等空闲效果时，用一次性定时器 8 睡到那一刻。
void CandidatePopup::fx_kick() {
    if (!fx_ || !fx_->active || !window_) return;
    double wait;
    {
        const std::lock_guard<std::mutex> guard(fx_->lock);
        const double now = fx_clock(*fx_, frame_clock());
        wait = fx_->runtime.next_frame(now);
        if (depth_animating(now)) wait = 0;
        if (fx_->freeze >= 0) wait = -1;   // 定格调试：时间不走，不用出帧
    }
    if (wait < 0) return;
    if (wait <= openime::fx::frame_interval) {
        pacer().start(window_, 2, kSlowFrameMs);
    } else {
        SetTimer(window_, 8, static_cast<UINT>(std::min(wait * 1000.0 + 1, 86400000.0)), nullptr);
    }
}

bool CandidatePopup::fx_idle(ULONGLONG now) const {
    if (!fx_ || !fx_->active) return true;
    const std::lock_guard<std::mutex> guard(fx_->lock);
    const double seconds = fx_clock(*fx_, now);
    fx_->runtime.advance(seconds);
    if (fx_->freeze < 0 && depth_animating(seconds)) return false;
    return fx_->freeze >= 0 || fx_->runtime.next_frame(seconds) != openime::fx::frame_interval;
}

// 3D 模拟的默认动画还在播（弹出后 1 秒内、翻页后半秒内）：要接着出帧。调用方持有 fx_->lock。
bool CandidatePopup::depth_animating(double now) const {
    if (!fx_ || quality_ < 2 || !effects_enabled_ || !renderer_ || !renderer_->gpu()) return false;
    return now - fx_->opened_at < 1.0 || now - fx_->paged_at < 0.55;
}

void CandidatePopup::fx_paint(openime::render::Surface& surface, RECT frame, int layer, ULONGLONG now) const {
    // 关掉动效时照样画：常驻效果（星点）有静止的画法，有限时长的效果在减少动态时本来就不触发。
    if (!fx_ || !fx_->active || high_contrast()) return;   // 高对比度下不画任何装饰效果（§13）
    if (!fx_->painter.has_layer(static_cast<openime::fx::Layer>(layer))) return;
    const std::lock_guard<std::mutex> guard(fx_->lock);
    const double px = dpi_ ? dpi_ / 96.0 : 1.0;
    const auto rect = [&](const RECT& r) {
        return openime::fx::Rect{(r.left - frame.left) / px, (r.top - frame.top) / px, (r.right - r.left) / px,
            (r.bottom - r.top) / px};
    };
    openime::fx::Layout layout;
    layout.dpi = px;
    layout.panel = rect(frame);
    RECT inner = frame;
    InflateRect(&inner, -1, -1);
    layout.inner = rect(inner);
    layout.code = rect(code_bounds_);
    const int rule_y = code_bounds_.bottom + scale(skin_.gap, dpi_);
    layout.seam = rect(RECT{frame.left + scale(skin_.padding, dpi_), rule_y, frame.right - scale(skin_.padding, dpi_), rule_y + 1});
    layout.glow_panel = skin_.border_reveal_ms && skin_.amount("stars", skin_.sparkles);
    layout.count = static_cast<double>(candidates_.size());
    layout.page = static_cast<double>(page_);
    layout.focus = static_cast<double>(focus_);
    layout.letters = static_cast<double>(code_.size());
    layout.closing = closing_hold_;
    layout.first = rect(candidates_.empty() ? code_bounds_ : candidates_.front().bounds);
    if (!candidates_.empty()) {
        RECT row = candidates_.front().bounds;
        for (const auto& choice : candidates_) UnionRect(&row, &row, &choice.bounds);
        layout.row = rect(row);
        layout.last = rect(candidates_.back().bounds);
        if (focus_ < candidates_.size()) {
            layout.focused = rect(candidates_[focus_].bounds);
            layout.has_focused = true;
        }
        if (hover_ < candidates_.size()) {
            layout.hovered = rect(candidates_[hover_].bounds);
            layout.has_hovered = true;
        }
    }
    if (arrows_) {
        layout.has_arrows = true;
        layout.arrow_prev = rect(arrow_prev_);
        layout.arrow_next = rect(arrow_next_);
        layout.arrow_hover = arrow_hover_ && can_page(arrow_hover_) ? arrow_hover_ : 0;
    }
    // 稳定画布：这次弹出里面板最大会多大（星空按它铺，面板变宽时不跳）；smooth 的右边缘跟着变宽缓动。
    layout.world = effect_space_.cx > 0
        ? openime::fx::Rect{effect_offset_.x / px, effect_offset_.y / px, effect_space_.cx / px, effect_space_.cy / px}
        : layout.panel;
    {
        const double resize = resize_started_ ? std::clamp(double(now - resize_started_) / resize_duration, 0.0, 1.0) : 1.0;
        const double eased = resize * resize * (3 - 2 * resize);
        const double right = resize < 1 ? std::lerp(effect_right_from_, double(frame.right - frame.left), eased)
                                        : double(frame.right - frame.left);
        layout.smooth = {0, 0, static_cast<float>(right) / px, layout.panel.h};
    }
    fx_->runtime.set_layout(layout);
    // 面板配色（随深浅色主题变）：background / border / text …… 是表达式里的颜色变量。
    const auto colors = palette(skin_);
    const auto put = [&](const char* name, COLORREF c) {
        fx_->runtime.set_color(name, openime::fx::Value::rgba(GetRValue(c) / 255.0, GetGValue(c) / 255.0, GetBValue(c) / 255.0, 1));
    };
    put("background", colors.surface);
    put("border", colors.border);
    put("text", colors.primary);
    put("muted_text", colors.muted);
    put("selected_text", colors.accent);
    put("selected_background", colors.selected);
    put("badge_background", colors.badge);
    put("badge_text", colors.badge_text);
    fx_->runtime.advance(fx_clock(*fx_, now));
    openime::fx::Painter::Depth depth;
    if (quality_ >= 2 && renderer_ && renderer_->gpu()) {
        const DepthMotion motion = depth_motion(fx_clock(*fx_, now));
        depth.on = true;
        depth.camera_x = motion.camera_x;
        depth.camera_y = motion.camera_y;
    }
    fx_->painter.set_depth(depth);
    const auto canvas = surface.canvas({&fx_->images, &fx_->sizes, &star_renderer_, frame});
    fx_->painter.paint(fx_->runtime, static_cast<openime::fx::Layer>(layer), *canvas, px, frame.left, frame.top);
}

void CALLBACK CandidatePopup::warm_timer(HWND, UINT, UINT_PTR id, DWORD) {
    KillTimer(nullptr, id);
    if (!warm_owner || warm_owner->warm_timer_ != id) return;
    auto* owner = std::exchange(warm_owner, nullptr);
    owner->warm_timer_ = 0;
    owner->warmed_ = true;
    owner->warm_up_now();
}

void CandidatePopup::warm_up_now() {
    // 第一次弹出时的一次性开销全挪到这里（输入法激活后的空闲时刻），与皮肤内容无关：
    // 读皮肤 + 解码图片、按系统 DPI 建字体并让 GDI 载入字形、窗口类和第一次建窗、
    // 渲染器的 Direct2D / DirectWrite 设备。真正弹出时这些都已就绪。
    if (window_) return;
    refresh_skin();
    star_renderer_.warm_up();
    // 极致 / Ultra：显卡设备、D2D / DirectWrite 也在这里建好，第一次弹出不等。
    if (!renderer_ && want_gpu()) renderer_ = openime::render::make_gpu_renderer();
    const UINT system_dpi = GetDpiForSystem();
    const int dpi = system_dpi ? static_cast<int>(system_dpi) : 96;
    ensure_font(dpi);
    TEXTMETRICW metrics{};
    if (HDC dc = CreateCompatibleDC(nullptr)) {
        const auto old_font = SelectObject(dc, font_ ? font_ : GetStockObject(DEFAULT_GUI_FONT));
        RECT text{};
        DrawTextW(dc, L"你好拼音 nihao 123", -1, &text, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        GetTextMetricsW(dc, &metrics);
        SelectObject(dc, old_font);
        DeleteDC(dc);
    }
    if (HWND probe = create_candidate_window(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED,
            -32000, -32000, 1, 1, nullptr))
        DestroyWindow(probe);
    if (scene_skin() && !high_contrast()) {
        scene();
        LOGFONTW font{};
        const float px = font_ && GetObjectW(font_, sizeof(font), &font) ? static_cast<float>(std::abs(font.lfHeight))
                                                                       : 18.0f * dpi / 96;
        // 按真实排版的算法估出面板高度，背景缓存在第一帧就能直接复用。
        const int line = std::max(1, static_cast<int>(metrics.tmHeight));
        InkView view;
        view.dpi = dpi;
        view.font_px = px;
        view.padding = scale(skin_.padding, dpi);
        view.gap = scale(skin_.gap, dpi);
        view.colors = palette(skin_);
        view.glow = skin_.glow;
        const int item = std::max(line, scale(19, dpi)) + 2 * scale(6, dpi);
        view.panel_height = view.padding + line + 2 * view.gap + item + view.padding
            + (skin_.on("sonar") ? scale(12, dpi) : 0);
        view.panel_width = std::max(scale(200, dpi), scale(skin_.max_width, dpi));
        view.left = view.top = scale(34, dpi);
        view.width = view.panel_width + 2 * view.left;
        view.height = view.panel_height + 2 * view.top;
        view.code = L"ni";
        view.code_bounds = {view.padding, view.padding, view.padding + 4 * line, view.padding + line};
        const int y = view.padding + line + 2 * view.gap;
        view.items.push_back({L"你", {view.padding, y, view.padding + 3 * line, y + item}});
        scene().warm_up(view);
    }
}

void CandidatePopup::warm_up_soon() {
    if (warmed_ || warm_timer_ || warm_owner) return;
    warm_timer_ = SetTimer(nullptr, 0, 250, warm_timer);
    if (warm_timer_) warm_owner = this;
}

namespace {
LRESULT CALLBACK stage_window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* self = reinterpret_cast<CandidatePopup*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wparam, lparam);
    return self->stage_proc(window, message, wparam, lparam);
}
}  // namespace

void CandidatePopup::destroy_stage() {
    if (stage_window_) DestroyWindow(std::exchange(stage_window_, nullptr));
    if (stage_bitmap_) DeleteObject(std::exchange(stage_bitmap_, nullptr));
    stage_actions_.clear();
    for (auto& hot : stage_hot_) if (hot) DestroyWindow(std::exchange(hot, nullptr));
    stage_hot_.clear();
    stage_previous_ = nullptr;
}

void CandidatePopup::paint_stage() {
    const int width = stage_size_.cx;
    const int height = stage_size_.cy;
    if (width <= 1 || height <= 1) return;
    const HINSTANCE instance = reinterpret_cast<HINSTANCE>(GetModuleHandleW(nullptr));
    static const ATOM stage_class = []() -> ATOM {
        WNDCLASSEXW info{};
        info.cbSize = sizeof(info);
        info.style = CS_HREDRAW | CS_VREDRAW;
        info.lpfnWndProc = stage_window_proc;
        info.hInstance = reinterpret_cast<HINSTANCE>(GetModuleHandleW(nullptr));
        info.lpszClassName = L"OpenIMEStage";
        return RegisterClassExW(&info);
    }();
    if (!stage_class) return;

    // 把一组图层画进一个分层窗口：黑底画完按亮度反推 alpha，再一次性交给 DWM。
    auto compose = [&](HWND window, HBITMAP& bitmap, POINT origin, SIZE size,
                       const std::vector<SkinLayer>& layers) {
        if (bitmap) DeleteObject(std::exchange(bitmap, nullptr));
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = size.cx;
        info.bmiHeader.biHeight = -size.cy;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* pixels = nullptr;
        HDC screen = GetDC(nullptr);
        HDC dc = CreateCompatibleDC(screen);
        bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!bitmap || !pixels) {
            if (bitmap) DeleteObject(std::exchange(bitmap, nullptr));
            DeleteDC(dc);
            ReleaseDC(nullptr, screen);
            return;
        }
        HGDIOBJ previous = SelectObject(dc, bitmap);
        const RECT canvas{stage_origin_.x - origin.x, stage_origin_.y - origin.y,
            stage_origin_.x - origin.x + width, stage_origin_.y - origin.y + height};
        fill(dc, RECT{0, 0, size.cx, size.cy}, RGB(0, 0, 0));
        paint_layers(dc, canvas, layers, image_, image_size_);
        GdiFlush();
        auto* pixel = static_cast<DWORD*>(pixels);
        for (int i = 0; i < size.cx * size.cy; ++i) {
            const DWORD color = pixel[i];
            const unsigned r = color & 0xFF;
            const unsigned g = (color >> 8) & 0xFF;
            const unsigned b = (color >> 16) & 0xFF;
            // 图层里的 opacity 是 GDI 的暗淡而不是真 alpha，这里把亮度放大回可用的发光强度。
            const unsigned alpha = std::min(255u, brightest(r, g, b) * 3u);
            if (!alpha) {
                pixel[i] = 0;
                continue;
            }
            pixel[i] = (alpha << 24) | (((b * alpha / 255) & 0xFF) << 16) | (((g * alpha / 255) & 0xFF) << 8)
                | ((r * alpha / 255) & 0xFF);
        }
        POINT destination{origin.x, origin.y};
        SIZE layered{size.cx, size.cy};
        POINT source{0, 0};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UpdateLayeredWindow(window, screen, &destination, &layered, dc, &source, 0, &blend, ULW_ALPHA);
        ShowWindow(window, SW_SHOWNOACTIVATE);
        SetWindowPos(window, HWND_TOPMOST, origin.x, origin.y, size.cx, size.cy,
            SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SelectObject(dc, previous);
        DeleteDC(dc);
        ReleaseDC(nullptr, screen);
    };

    // 静态装饰：整屏一块，永远点击穿透。
    if (!stage_window_) {
        const DWORD style = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED
            | WS_EX_TRANSPARENT;
        stage_window_ = CreateWindowExW(style, L"OpenIMEStage", L"", WS_POPUP,
            stage_origin_.x, stage_origin_.y, width, height, nullptr, nullptr, instance, this);
        if (!stage_window_) return;
    }
    std::vector<SkinLayer> plain;
    for (const auto& layer : skin_.layers) {
        if (layer.action.empty()) plain.push_back(layer);
    }
    compose(stage_window_, stage_bitmap_, stage_origin_, {width, height}, plain);

    // 带动作的装饰各自一块窗口：它自己就是可点的那块画面，点击落在透明处照样穿透。
    stage_actions_.clear();
    for (auto& hot : stage_hot_) if (hot) DestroyWindow(std::exchange(hot, nullptr));
    stage_hot_.clear();
    for (const auto& layer : skin_.layers) {
        if (layer.action.empty()) continue;
        RECT box{stage_origin_.x + MulDiv(layer.x, width, 10000),
            stage_origin_.y + MulDiv(layer.y, height, 10000), 0, 0};
        box.right = box.left + std::max<LONG>(1, MulDiv(layer.width, width, 10000));
        box.bottom = box.top + std::max<LONG>(1, MulDiv(layer.height, height, 10000));
        stage_actions_.emplace_back(box, layer.action);
        HWND hot = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED,
            L"OpenIMEStage", L"", WS_POPUP, box.left, box.top, box.right - box.left, box.bottom - box.top,
            nullptr, nullptr, instance, this);
        if (!hot) continue;
        HBITMAP bitmap = nullptr;
        compose(hot, bitmap, {box.left, box.top}, {box.right - box.left, box.bottom - box.top},
            std::vector<SkinLayer>{layer});
        if (bitmap) DeleteObject(bitmap);
        stage_hot_.push_back(hot);
    }
}

bool CandidatePopup::run_stage_action(const std::string& action) {
    if (action == "settings") {
        // 面板和 DLL 的相对位置会随部署方式变，按常见层级逐个试。
        wchar_t path[MAX_PATH]{};
        HMODULE owner = nullptr;
        static const char anchor = 0;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&anchor), &owner)) return false;
        if (!GetModuleFileNameW(owner, path, MAX_PATH)) return false;
        std::wstring base{path};
        const auto cut = base.find_last_of(L"\\/");
        if (cut != std::wstring::npos) base.erase(cut + 1);
        const wchar_t* const suffixes[] = {L"settings\\OpenIMESettings.exe",
            L"..\\settings\\OpenIMESettings.exe", L"..\\..\\settings\\OpenIMESettings.exe",
            L"..\\..\\..\\settings\\OpenIMESettings.exe"};
        for (const wchar_t* suffix : suffixes) {
            const std::wstring candidate = base + suffix;
            if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
            ShellExecuteW(nullptr, L"open", candidate.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return true;
        }
        return false;
    }
    if (stage_action_) {
        stage_action_(action);
        return true;
    }
    return false;
}

LRESULT CandidatePopup::stage_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_LBUTTONDOWN) {
        for (const auto& [box, action] : stage_actions_) {
            const POINT origin = [&] { POINT p{0, 0}; ClientToScreen(window, &p); return p; }();
            if (!PtInRect(&box, origin)) continue;
            run_stage_action(action);
            return 0;
        }
        return 0;
    }
    switch (message) {
    case WM_NCHITTEST: {
        // 只有贴着动作的装饰才吃点击，其余位置照旧穿透到下面的程序。
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        for (const auto& [box, action] : stage_actions_)
            if (PtInRect(&box, point)) return HTCLIENT;
        return HTTRANSPARENT;
    }
    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT) {
            SetCursor(LoadCursor(nullptr, IDC_HAND));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: {
        const POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        for (const auto& [box, action] : stage_actions_) {
            if (!PtInRect(&box, point)) continue;
            run_stage_action(action);
            return 0;
        }
        return 0;
    }
    default:
        break;
    }
    return stage_previous_ ? CallWindowProcW(stage_previous_, window, message, wparam, lparam)
        : DefWindowProcW(window, message, wparam, lparam);
}

void CandidatePopup::show(const std::string& code, const std::vector<pinyin::Choice>& choices,
    size_t page, const std::wstring& hint) {
    std::vector<std::wstring> words;
    words.reserve(choices.size());
    for (const auto& choice : choices) {
        // Rime comments are dictionary annotations, not text the user can select.
        words.push_back(choice.word);
    }
    show(code, words, page, hint);
}

void CandidatePopup::flash_text(const std::wstring& title, const std::wstring& detail, const char*) {
    hide();
    show("", std::vector<std::wstring>{}, 0, title + (detail.empty() || detail == title ? L"" : L"  " + detail));
    if (window_ && !(flashing_ = SetTimer(window_, 5, 850, nullptr) != 0)) hide();
}

void CandidatePopup::flash_mode(bool chinese) {
    flash_text(chinese ? L"中文" : L"英文", L"", "");
}
CandidatePopup::CandidatePopup(ChoiceHandler handler, void* owner, DismissHandler dismiss)
    : handler_(handler), owner_(owner), dismiss_(dismiss) {}

CandidatePopup::~CandidatePopup() {
    if (warm_timer_) KillTimer(nullptr, warm_timer_);
    if (warm_owner == this) warm_owner = nullptr;
    hide();
    for (HBITMAP* image : {&arrow_image_, &arrow_image_left_})
        if (*image) DeleteObject(std::exchange(*image, nullptr));
}

void CandidatePopup::confirm_sonar(size_t index, bool closing) {
    if (scene_skin()) {
        // 墨韵的上屏：朱砂印砸在选中的词上。
        if (ink_ && effects_enabled_ && window_ && index >= first_index_ && index - first_index_ < candidates_.size()) {
            const auto& choice = candidates_[index - first_index_];
            ink_->commit(frame_clock(), choice.bounds, choice.word, closing);
            pacer().start(window_, 7, kFastFrameMs);
            InvalidateRect(window_, nullptr, FALSE);
        }
        return;
    }
    if (!effects_enabled_ || !window_ || index < first_index_ || index - first_index_ >= candidates_.size()) return;
    // 上屏事件带上选中候选的矩形（声呐回声从那里发出）。会关掉面板、又有 hold 的积木时先留着窗口播完。
    fx_commit(index - first_index_, candidates_[index - first_index_].bounds, closing);
    if (!closing) return;
    hold_ms_ = fx_hold_ms();
    if (hold_ms_ <= 0 || !pacer().start(window_, 6, kMidFrameMs)) return;
    closing_hold_ = true;
    hold_start_ = frame_clock();
    candidates_.clear();
    SetWindowLongPtrW(window_, GWL_EXSTYLE, GetWindowLongPtrW(window_, GWL_EXSTYLE) | WS_EX_TRANSPARENT);
    InvalidateRect(window_, nullptr, FALSE);
}

void CandidatePopup::hide(bool animate) {
    if (animate && closing_hold_) return;
    if (scene_skin() && ink_) {
        if (animate && ink_->closing()) return;
        if (animate && window_ && effects_enabled_ && !flashing_ && !candidates_.empty()) {
            // 收卷：窗口改为鼠标穿透，动画放完由定时器 7 真正销毁。
            ink_->close(frame_clock());
            SetWindowLongPtrW(window_, GWL_EXSTYLE, GetWindowLongPtrW(window_, GWL_EXSTYLE) | WS_EX_TRANSPARENT);
            if (pacer().start(window_, 7, kFastFrameMs)) return;
        }
        if (window_) pacer().stop(window_, 7);
        ink_->reset();
    }
    if (window_) pacer().stop(window_, 6);
    closing_hold_ = false;
    fx_event(static_cast<int>(openime::fx::EventKind::close));
    fx_code_length_ = 0;
    if (window_) KillTimer(window_, 8);
    // 有 on: close 的效果（关闭飞散……）就先留着窗口把它播完。
    if (animate && window_ && !exit_started_ && !flashing_ && effects_enabled_ && fx_close_ms() > 0
        && !candidates_.empty() && pacer().start(window_, 4, kFastFrameMs)) {
        exit_started_ = frame_clock();
        pacer().stop(window_, 2);
        if (present()) return;
    }
    if (skin_.stage && skin_.persistent && window_ && !flashing_) {
        // 常驻皮肤：输入结束只是回到「只有装饰」的状态，窗口留着继续画。
        pacer().stop(window_, 1);
        pacer().stop(window_, 2);
        pacer().stop(window_, 4);
        exit_started_ = 0;
        flashing_ = false;
        stage_idle_ = true;
        candidates_.clear();
        code_.clear();
        page_label_.clear();
        layout_width_ = layout_height_ = 0;
        border_start_ = 0;
        InvalidateRect(window_, nullptr, FALSE);
        return;
    }
    exit_started_ = 0;
    if (resize_echo_) resize_echo_->hide();
    flashing_ = false;
    if (!skin_.stage) destroy_stage();
    if (window_) pacer().stop_all(window_);
    if (window_) DestroyWindow(std::exchange(window_, nullptr));
    if (font_) DeleteObject(std::exchange(font_, nullptr));
    dpi_ = 0;
    original_foreground_ = nullptr;
    border_start_ = 0;
    effects_enabled_ = false;
    layout_width_ = layout_height_ = resize_from_ = effect_margin_ = 0;
    effect_space_ = {};
    effect_origin_ = effect_offset_ = {};
    resize_started_ = 0;
    effect_right_from_ = 0;
    if (image_) DeleteObject(std::exchange(image_, nullptr));
    candidates_.clear();
    hover_ = SIZE_MAX;
    focus_ = 0;
    arrows_ = false;
    arrow_hover_ = arrow_press_ = 0;
    if (window_) KillTimer(window_, kArrowTimer);
    first_index_ = page_ = page_count_ = 0;
}

void CandidatePopup::start_resize_echo() {
    RECT old{};
    if (!GetWindowRect(window_, &old) || !layout_width_ || !layout_height_) return;
    if (!resize_echo_) resize_echo_ = std::make_unique<CandidatePopup>();
    auto& echo = *resize_echo_;
    echo.hide();
    constexpr DWORD style = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST
        | WS_EX_LAYERED | WS_EX_TRANSPARENT;
    const int width = layout_width_ + 2 * effect_margin_;
    const int height = layout_height_ + 2 * effect_margin_;
    echo.window_ = create_candidate_window(style, old.left, old.top, width, height, host_window_);
    if (!echo.window_) return;
    SetWindowLongPtrW(echo.window_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&echo));
    echo.original_proc_ = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(echo.window_, GWLP_WNDPROC,
        reinterpret_cast<LONG_PTR>(window_proc)));
    if (!echo.original_proc_) {
        echo.hide();
        return;
    }
    echo.dpi_ = dpi_;
    echo.layout_width_ = layout_width_;
    echo.layout_height_ = layout_height_;
    echo.effect_margin_ = effect_margin_;
    // 回声窗口只播关闭飞散：装上同一套效果积木，打开再立刻关闭，on: close 的积木就开始播。
    echo.skin_ = skin_;
    echo.effects_enabled_ = true;
    echo.load_fx();
    if (echo.fx_ && echo.fx_->active) {
        const std::lock_guard<std::mutex> guard(echo.fx_->lock);
        const double now = fx_seconds(frame_clock());
        echo.fx_->runtime.dispatch({openime::fx::EventKind::open}, now);
        echo.fx_->runtime.dispatch({openime::fx::EventKind::close}, now);
    }
    echo.exit_started_ = frame_clock();
    if (!pacer().start(echo.window_, 4, kMidFrameMs) || !echo.present()) {
        echo.hide();
        return;
    }
    SetWindowPos(echo.window_, HWND_TOPMOST, old.left, old.top, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}
void CandidatePopup::ensure_font(int dpi) {
    if (dpi_ == dpi && font_) return;
    NONCLIENTMETRICSW metrics{sizeof(metrics)};
    if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi)) {
        if (skin_.on("wine")) {
            // 将进酒用衬线宋体，字号放大四成：排版量宽和 DirectWrite 绘制用同一款字。
            metrics.lfMessageFont.lfHeight = metrics.lfMessageFont.lfHeight * 7 / 5;
            metrics.lfMessageFont.lfWidth = 0;
            wcscpy_s(metrics.lfMessageFont.lfFaceName, wine_font_family());
        } else if (skin_.on("ink")) {
            // 墨韵用楷体，字号放大一半：排版量宽和 DirectWrite 绘制用同一款字。
            metrics.lfMessageFont.lfHeight = metrics.lfMessageFont.lfHeight * 3 / 2;
            metrics.lfMessageFont.lfWidth = 0;
            wcscpy_s(metrics.lfMessageFont.lfFaceName, L"KaiTi");
        }
        if (HFONT font = CreateFontIndirectW(&metrics.lfMessageFont)) {
            if (font_) DeleteObject(font_);
            font_ = font;
        }
    }
    dpi_ = dpi;
}

void CandidatePopup::refresh_skin() {
    const std::wstring file = candidate_skin_file();
    if (file.empty()) return;
    std::error_code error;
    const auto stamp = std::filesystem::last_write_time(file, error);
    // 高对比度开关也算进去：它决定要不要解码皮肤图片。
    const long long value = error ? -1
        : static_cast<long long>(stamp.time_since_epoch().count()) * 2 + (high_contrast() ? 1 : 0);
    if (value == skin_stamp_) return;
    skin_stamp_ = value;
    std::string report;
    skin_ = load_candidate_skin(&report);
    if (!window_) dpi_ = 0;   // 预热时按旧皮肤建的字体作废，弹出时按新皮肤重建
    if (image_) {
        DeleteObject(image_);
        image_ = nullptr;
    }
    if (!high_contrast()) image_ = decode_png(skin_.image, image_size_);
    for (HBITMAP* old : {&arrow_image_, &arrow_image_left_})
        if (*old) DeleteObject(std::exchange(*old, nullptr));
    if (!high_contrast()) {
        arrow_image_ = decode_png(skin_.arrow_image, arrow_image_size_);
        arrow_image_left_ = mirrored(arrow_image_, arrow_image_size_);
        if (!arrow_image_left_ && arrow_image_) DeleteObject(std::exchange(arrow_image_, nullptr));
    }
    star_renderer_.set_glow(skin_.glow);
    load_fx();
    // The shadow buffer is sized and shaded from the old palette; drop it so the
    // next frame rebuilds against the new border radius.
    if (renderer_) renderer_->reset_cache();
    if (stage_window_) paint_stage();
    if (window_) InvalidateRect(window_, nullptr, FALSE);
}

void CandidatePopup::show(const std::string& code, const std::vector<std::wstring>& words, size_t page,
    const std::wstring& hint) {
    if (stage_idle_) stage_idle_ = false;
    if (exit_started_ || flashing_ || closing_hold_ || (ink_ && ink_->closing())) hide();
    GUITHREADINFO info{sizeof(info)};
    GetGUIThreadInfo(view_window_ ? GetWindowThreadProcessId(view_window_, nullptr) : GetCurrentThreadId(), &info);
    POINT point{};
    HWND anchor = info.hwndCaret ? info.hwndCaret : info.hwndFocus;
    if (!anchor) anchor = view_window_ ? view_window_ : host_window_;
    if (!anchor) anchor = GetForegroundWindow();
    if (has_caret_position_) {
        point = caret_position_;
    } else if (info.hwndCaret) {
        point = {info.rcCaret.left, info.rcCaret.bottom};
        ClientToScreen(info.hwndCaret, &point);
    } else if (anchor) {
        point = {8, 24};
        ClientToScreen(anchor, &point);
    }
    MONITORINFO monitor{sizeof(monitor)};
    const bool have_monitor = GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST), &monitor);
    const UINT window_dpi = anchor ? GetDpiForWindow(anchor) : GetDpiForSystem();
    const int dpi = window_dpi ? static_cast<int>(window_dpi) : 96;

    const bool opening = !window_;
    if (opening) {
        // 皮肤文件没变就不重读：以前每次弹出都重新解析 + 解码图片 + 写 skin.log，约 5 ms。
        refresh_skin();
        // 画质 2、3 档（或 OPENIME_RENDER=gpu）且这套皮肤走合成路径时用显卡渲染器；建不起来就退回 CPU。
        const bool gpu = want_gpu();
        if (!renderer_ || renderer_->gpu() != gpu) {
            // 要显卡但建不起来（远程桌面、没有硬件设备）：手上已有 CPU 渲染器就接着用，不每次弹出都重建。
            auto chosen = gpu ? openime::render::make_gpu_renderer() : nullptr;
            if (chosen) renderer_ = std::move(chosen);
            else if (!renderer_ || renderer_->gpu()) renderer_ = openime::render::make_cpu_renderer();
        }
        window_ = create_candidate_window(renderer_->window_style(), point.x, point.y, 0, 0, host_window_);
        if (!window_) {
            hide();
            return;
        }
        SetWindowLongPtrW(window_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        original_proc_ = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(window_, GWLP_WNDPROC,
            reinterpret_cast<LONG_PTR>(window_proc)));
        if (!original_proc_) {
            hide();
            return;
        }
    }
    ensure_font(dpi);

    HDC dc = GetDC(window_);
    if (!dc) return;
    const auto old_font = SelectObject(dc, font_ ? font_ : GetStockObject(DEFAULT_GUI_FONT));
    const int padding = scale(skin_.padding, dpi);
    const int spacing = scale(skin_.gap, dpi);
    const int inset = scale(6, dpi);
    const int badge_width = scale(19, dpi);
    const int maximum = have_monitor ? std::min(scale(skin_.max_width, dpi), static_cast<int>(monitor.rcWork.right - monitor.rcWork.left))
        : scale(skin_.max_width, dpi);
    const int line_width = std::max(1, maximum - 2 * padding);
    const int word_width = std::max(1, line_width - badge_width - 3 * inset - 2);

    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    const int height_per_item = std::max(static_cast<int>(metrics.tmHeight), badge_width) + 2 * inset;
    struct Page { size_t start; std::vector<Candidate> items; };
    std::vector<Page> pages;
    const auto paginate = [&](int row_width) {
        pages.assign(1, Page{0, {}});
        const int widest = std::max(1, std::min(word_width, row_width - badge_width - 3 * inset - 2));
        int x = padding;
        for (size_t i = 0; i < words.size(); ++i) {
            RECT text{};
            DrawTextW(dc, words[i].c_str(), -1, &text, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
            const int width = std::min(widest, static_cast<int>(text.right)) + badge_width + 3 * inset + 2;
            if (x > padding && x + width > padding + row_width) {
                pages.push_back({i, {}});
                x = padding;
            }
            pages.back().items.push_back({words[i], {x, 0, x + width, height_per_item}});
            x += width + spacing;
        }
    };
    // 翻页箭头：一页放不下（或输入法说后面还有）才出现，占候选行最右端，所以要先让出位置再排一遍。
    const int arrow_width = scale(skin_.arrow_size, dpi);
    const int arrow_gap = scale(2, dpi);
    const int arrows_width = 2 * arrow_width + arrow_gap;
    paginate(line_width);
    arrows_ = !words.empty() && (pages.size() > 1 || more_);
    if (arrows_) paginate(std::max(1, line_width - arrows_width - spacing));

    const size_t previous_page = page_;
    page_count_ = pages.size();
    page_ = std::min(page, page_count_ - 1);
    first_index_ = pages[page_].start;
    const bool had_candidates = !candidates_.empty();
    candidates_ = std::move(pages[page_].items);
    hover_ = SIZE_MAX;
    focus_ = 0;
    arrow_hover_ = 0;
    page_label_ = page_count_ > 1 ? std::to_wstring(page_ + 1) + L"/" + std::to_wstring(page_count_) : L"";
    const int page_width = page_label_.empty() || arrows_ ? 0 : scale(38, dpi);
    const int image_slot = image_ && skin_.layers.empty() ? scale(32, dpi) : 0;
    std::wstring new_code(code.begin(), code.end());
    if (!hint.empty()) new_code += new_code.empty() ? hint : L"   " + hint;
    const bool code_changed = code_ != new_code;
    code_ = new_code;
    code_bounds_ = measure(dc, code_, std::max(1, line_width - page_width - image_slot));
    OffsetRect(&code_bounds_, padding, padding);
    const int y = code_bounds_.bottom + 2 * spacing;
    int right = code_bounds_.right + page_width + image_slot;
    for (auto& candidate : candidates_) {
        OffsetRect(&candidate.bounds, 0, y);
        right = std::max(right, static_cast<int>(candidate.bounds.right));
    }
    if (arrows_) {
        const int row_end = candidates_.empty() ? padding : static_cast<int>(candidates_.back().bounds.right);
        right = std::max(right, row_end + spacing + arrows_width);
    }
    const int bottom = candidates_.empty() ? code_bounds_.bottom : y + height_per_item;
    SelectObject(dc, old_font);
    ReleaseDC(window_, dc);

    const int width = std::min(maximum, std::max(scale(200, dpi), right + padding));
    const int height = bottom + padding + (skin_.on("sonar") ? scale(12, dpi) : 0);
    if (arrows_) {
        // 贴着面板右边：翻页前后面板宽度会变，箭头跟着右边走，不会在字中间跳。
        const int edge = width - padding;
        arrow_next_ = {edge - arrow_width, y, edge, y + height_per_item};
        arrow_prev_ = {arrow_next_.left - arrow_gap - arrow_width, y, arrow_next_.left - arrow_gap, y + height_per_item};
    }
    if (image_slot) {
        const int side = std::min(scale(24, dpi), static_cast<int>(code_bounds_.bottom - code_bounds_.top));
        const int longest = std::max(image_size_.cx, image_size_.cy);
        const int w = std::max(1, MulDiv(side, image_size_.cx, longest));
        const int h = std::max(1, MulDiv(side, image_size_.cy, longest));
        const int right_edge = width - padding - page_width;
        const int top = code_bounds_.top + (code_bounds_.bottom - code_bounds_.top - h) / 2;
        image_bounds_ = {right_edge - w, top, right_edge, top + h};
    }
    if (opening) {
        original_foreground_ = dismiss_ ? GetForegroundWindow() : nullptr;
        if (original_foreground_) SetTimer(window_, 3, 50, nullptr);
    }
    update_effects(opening);
    // 淡入要在打开事件之后问效果引擎（发光面板和场景皮肤用逐像素透明度，不走整窗淡入）。
    if (opening && !(skin_.border_reveal_ms && skin_.amount("stars", skin_.sparkles)) && !scene_skin()) start_fade();
    // 翻页先于敲键发：敲键把页码打回第一页时，声呐的方向跟着敲键走（翻页先重置扫描，敲键再定方向）。
    if (!opening && page_ != previous_page)
        fx_event(static_cast<int>(openime::fx::EventKind::page), page_ > previous_page ? 1 : -1);
    if (code_changed) {
        const bool shorter = code.size() < fx_code_length_;
        const double letters = std::abs(double(code.size()) - double(fx_code_length_));
        fx_event(static_cast<int>(shorter ? openime::fx::EventKind::backspace : openime::fx::EventKind::key), letters);
    }
    fx_code_length_ = code.size();
    const bool particle_panel = skin_.border_reveal_ms && skin_.amount("stars", skin_.sparkles);
    const bool candidate_row_disappeared = had_candidates && candidates_.empty() && height < layout_height_;
    if (!opening && effects_enabled_ && particle_panel && skin_.on("orbit") && candidate_row_disappeared)
        start_resize_echo();
    // 面板变宽 / 变窄：交给效果引擎（变宽星屑……）。宽度回声窗口在播的时候不撒，免得两层叠在一起。
    if (!opening && layout_width_ && (layout_width_ != width || layout_height_ != height)
        && (!resize_echo_ || !resize_echo_->window_)) {
        const double px = dpi / 96.0;
        fx_event(static_cast<int>(openime::fx::EventKind::resize), (width - layout_width_) / px,
            (height - layout_height_) / px);
    }
    if (!opening && effects_enabled_ && particle_panel && layout_width_ && layout_width_ != width) {
        const auto now = frame_clock();
        const double previous = resize_started_ ? std::clamp(double(now - resize_started_) / resize_duration, 0.0, 1.0) : 1.0;
        const double ease = previous * previous * (3 - 2 * previous);
        effect_right_from_ = std::lerp(effect_right_from_, double(layout_width_), ease);
        resize_from_ = layout_width_;
        resize_started_ = frame_clock();
        pacer().start(window_, 2, kSlowFrameMs);
    }
    layout_width_ = width;
    layout_height_ = height;
    const int panel_width = resize_started_ ? std::min(maximum, std::max(width, resize_from_)) : width;
    effect_margin_ = particle_panel && effects_enabled_ ? scale(49, dpi) : 0;
    // 墨韵：卷轴的轴头、溅出的墨点和收卷的墨烟都画在面板外，留一圈边。
    if (scene_skin()) effect_margin_ = scale(skin_.on("wine") ? 40 : 34, dpi);
    // stage 皮肤把窗口铺满虚拟屏幕：图层坐标就是屏幕坐标，面板自己决定落在哪。
    int window_x = point.x;
    int window_y = point.y;
    int window_width = panel_width + 2 * effect_margin_;
    int window_height = height + 2 * effect_margin_;
    if (skin_.stage) {
        // 舞台皮肤只决定面板落在哪：完全按皮肤给的屏幕坐标，不夹紧、不避让。
        stage_origin_ = {GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN)};
        stage_size_ = {std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN)),
            std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN))};
        const int want_x = skin_.panel_x >= 0 ? skin_.panel_x : point.x;
        const int want_y = skin_.panel_y >= 0 ? skin_.panel_y : point.y + scale(7, dpi);
        window_x = want_x - effect_margin_;
        window_y = want_y - effect_margin_;
        margin_left_ = margin_top_ = margin_right_ = margin_bottom_ = effect_margin_;
        if (!stage_window_ && !high_contrast()) paint_stage();
    } else {
        margin_left_ = margin_top_ = effect_margin_;
    }
    margin_right_ = std::max(0, window_width - margin_left_ - panel_width);
    margin_bottom_ = std::max(0, window_height - margin_top_ - height);
    const int radius = scale(2 * skin_.radius, dpi);
    if (!particle_panel && !scene_skin()) {
        if (HRGN shape = radius > 0 ? CreateRoundRectRgn(0, 0, width + 1, height + 1, radius, radius)
                                   : CreateRectRgn(0, 0, width, height)) {
            if (!SetWindowRgn(window_, shape, FALSE)) DeleteObject(shape);
        }
    }
    std::wstring description = code_;
    for (size_t i = 0; i < candidates_.size(); ++i)
        description += L"  " + std::to_wstring(i + 1) + L"  " + candidates_[i].word;
    SetWindowTextW(window_, description.c_str());

    const int gap = scale(7, dpi);
    if (!skin_.stage) {
        // 工作区四条边取成 int：rcWork 的字段是 LONG，直接和 int 混用会推导不出 max/clamp 的模板参数。
        const int work_left = have_monitor ? static_cast<int>(monitor.rcWork.left) : 0;
        const int work_top = have_monitor ? static_cast<int>(monitor.rcWork.top) : 0;
        const int work_right = have_monitor ? static_cast<int>(monitor.rcWork.right) : 0;
        const int work_bottom = have_monitor ? static_cast<int>(monitor.rcWork.bottom) : 0;
        const int window_height_total = height + 2 * effect_margin_;
        window_x = point.x - effect_margin_;
        // 上翻的判据看的是「整个窗口」而不是面板：特效边距有 34-69 px，只看面板会算出贴着
        // 屏幕顶边、把地址栏整个盖住的位置（资源管理器里就是这么被盖住的）。
        int anchor_y = point.y;
        // 有些宿主给的光标坐标落在工作区外（地址栏那种非客户区），这时别拿它当基准，
        // 退回到工作区上沿，至少不会把输入位置压在候选窗底下。
        if (have_monitor && (anchor_y < work_top || anchor_y > work_bottom)) anchor_y = work_top;
        // 宿主没给光标（资源管理器地址栏那种非客户区编辑框）时，锚点会被压到窗口顶边，
        // 候选窗就正好盖住地址栏。这种情况往下让出一条工具带的高度。
        if (have_monitor && !has_caret_position_)
            anchor_y = std::max(anchor_y, work_top + scale(52, dpi));
        const int below = anchor_y + gap - effect_margin_;                        // 面板顶边贴光标下方
        const int above = anchor_y - gap - window_height_total + effect_margin_;  // 面板底边贴光标上方
        int y = below;
        if (have_monitor) {
            const int lowest = work_bottom - window_height_total;
            if (below > lowest) {
                // 下面放不下：上面放得下就上翻，两边都放不下就压到能放下的最低位置。
                y = above >= work_top - effect_margin_ ? above : std::max(lowest, work_top - effect_margin_);
            }
            window_x = std::clamp(window_x, work_left - effect_margin_, work_right + effect_margin_ - window_width);
            y = std::max(y, work_top - effect_margin_);
        }
        window_y = y;
    }
    const POINT panel_origin{window_x + margin_left_, window_y + margin_top_};
    if (particle_panel) {
        if (opening || !effect_space_.cx) {
            effect_origin_ = panel_origin;
            effect_space_ = {std::max(maximum, scale(420, dpi)), std::max(height, scale(75, dpi))};
        }
        effect_offset_ = {effect_origin_.x - panel_origin.x, effect_origin_.y - panel_origin.y};
        const RECT frame{window_x, window_y, window_x + window_width, window_y + window_height};
        const double started = precise_ms();
        if (present(&frame) && !IsWindowVisible(window_)) ShowWindow(window_, SW_SHOWNOACTIVATE);
        pacer().rest(window_, precise_ms() - started);   // 按键时同步画的这一帧也算进特效的占用
        return;
    }
    SetWindowPos(window_, HWND_TOPMOST, window_x, window_y, window_width, window_height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(window_, nullptr, FALSE);
}

void CandidatePopup::start_fade() {
    // 窗口淡入由效果引擎的 window 积木给出（fade 预设）；没有就直接不透明。
    const double opacity = fx_window_opacity(frame_clock());
    if (opacity >= 0 && pacer().start(window_, 1, kFadeFrameMs)) {
        set_window_alpha(static_cast<BYTE>(std::lround(opacity * 255)));
        return;
    }
    set_window_alpha(255);
}
void CandidatePopup::update_effects(bool opening) {
    if (opening) {
        BOOL enabled = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
        effects_enabled_ = allow_effects_ && enabled && !high_contrast();
        // 极致 / Ultra 要显卡渲染器：这套皮肤没走显卡（不是发光面板、显卡不可用、远程桌面）就按标准档画。
        quality_ = quality_setting();
        if (quality_ >= 2 && !(renderer_ && renderer_->gpu())) quality_ = 1;
        pacer().set_floor(quality_ == 0 ? 1000.0 / 30.0 : 0.0);
        pacer().set_fast(quality_ >= 2);
        slow_frames_ = 0;
        shed_ = 0;
        fx_event(static_cast<int>(openime::fx::EventKind::open));
        if (skin_.border_reveal_ms && effects_enabled_) border_start_ = frame_clock();
    }
    if (effects_enabled_ && opening && border_start_) pacer().start(window_, 2, kSlowFrameMs);
}
void CandidatePopup::paint(openime::render::Surface& surface, RECT bounds, int pass, ULONGLONG frame_time) const {
    const auto colors = palette(skin_);
    const bool decorative = !high_contrast();
    const bool reveal = decorative && skin_.border_reveal_ms > 0;
    const auto now = frame_time ? frame_time : frame_clock();
    const RECT frame = bounds;
    const bool background = pass != 2;
    const bool foreground = pass != 1;
    const bool glow = pass == 2 && decorative;
    if (background) {
    surface.fill(bounds, reveal ? colors.surface : colors.border);
    InflateRect(&bounds, -1, -1);
    surface.round_box(bounds, scale(2 * skin_.radius, dpi_), colors.surface);
    if (decorative && (!skin_.layers.empty() || skin_.amount("stars", skin_.sparkles)
            || (fx_ && fx_->painter.has_layer(openime::fx::Layer::base)))) {
        if (surface.push_round_clip(bounds, scale(2 * skin_.radius, dpi_))) {
            // 图层列表一般已经换成 base 层积木（load_fx）；没装上效果时宿主自己画（只有 GDI 版，GPU 档不走这条路）。
            if (!fx_ || !fx_->layers)
                if (HDC dc = surface.gdi()) paint_layers(dc, bounds, skin_.layers, image_, image_size_);
            fx_paint(surface, frame, static_cast<int>(openime::fx::Layer::base), now);
            surface.pop_clip();
        }
    }
    } else InflateRect(&bounds, -1, -1);
    if (foreground) fx_paint(surface, frame, static_cast<int>(openime::fx::Layer::content), now);
    const auto old_font = surface.select_font(font_ ? font_ : GetStockObject(DEFAULT_GUI_FONT));
    if (closing_hold_) {
        surface.select_font(old_font);
        return;
    }
    HDC const dc = surface.gdi();
    const int old_mode = dc ? SetBkMode(dc, TRANSPARENT) : 0;
    if (foreground) surface.text(code_.c_str(), code_bounds_, colors.muted, text_flags);
    if (background && image_ && skin_.layers.empty() && !high_contrast())
        surface.image(image_, image_size_, image_bounds_, 255);
    if (foreground && !page_label_.empty() && !arrows_) {
        const int right = bounds.right + 1 - scale(skin_.padding, dpi_);
        surface.text(page_label_.c_str(), {right - scale(32, dpi_), code_bounds_.top, right, code_bounds_.bottom},
            colors.muted, DT_SINGLELINE | DT_RIGHT | DT_VCENTER);
    }
    const bool split = skin_.on("orbit") && effects_enabled_ && border_start_;
    if (background && !candidates_.empty() && !split) {
        const int rule_y = code_bounds_.bottom + scale(skin_.gap, dpi_);
        surface.fill({scale(skin_.padding, dpi_), rule_y, bounds.right + 1 - scale(skin_.padding, dpi_), rule_y + 1}, colors.border);
    }
    if (glow || pass == 0) fx_paint(surface, frame, static_cast<int>(openime::fx::Layer::glow), now);
    const int inset = scale(6, dpi_);
    const int badge_size = scale(19, dpi_);
    for (size_t i = 0; i < candidates_.size(); ++i) {
        const auto& choice = candidates_[i];
        const RECT box = choice.bounds;
        const bool first = i == focus_;   // 「选中」跟着键盘焦点走，方向键挪到哪里亮在哪里
        const bool hovered = !first && i == hover_;
        if (background && first) surface.round_box(box, scale(12, dpi_), colors.selected);
        // 鼠标悬停：同样的圆角底，换成弱一档的悬停色；序号圆片照画，和首选区分开。
        if (background && hovered) surface.round_box(box, scale(12, dpi_), colors.hover_fill());
        const int badge_y = box.top + (box.bottom - box.top - badge_size) / 2;
        const RECT badge{box.left + inset, badge_y, box.left + inset + badge_size, badge_y + badge_size};
        if (background && !first) surface.round_box(badge, scale(8, dpi_), colors.badge);
        if (!foreground) continue;
        const wchar_t number[] = {static_cast<wchar_t>(L'1' + i), L'\0'};
        surface.text(number, badge, first ? colors.accent : colors.badge_text, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
        const RECT text{badge.right + inset, box.top, box.right - inset, box.bottom};
        COLORREF garbage_color = skin_.glow.a;
        const Decoding decoding = fx_text(i, choice.word, garbage_color);
        const std::wstring shown = choice.word.substr(0, decoding.revealed) + decoding.garbage;
        if (glow) {
            const POINT directions[]{{-1,0},{1,0},{0,-1},{0,1},{-1,-1},{1,1},{-1,1},{1,-1}};
            const int stroke = std::max(1, scale(1, dpi_));
            // 文字的描边晕也是皮肤的一部分：跟着辉光主题走，别人换成熔金它就烧成金边。
            // 亮底用浅色晕（像纸上的压痕），暗底用暖金晕（像烧红的边）。反过来字就糊了。
            const double paper = (GetRValue(colors.surface) * 0.30 + GetGValue(colors.surface) * 0.59
                + GetBValue(colors.surface) * 0.11) / 255.0;
            // 亮底上不能用亮晕（合成时亮像素会盖住字），只用比纸略深的一点压边当"刻痕"。
            const COLORREF halo = !skin_.glow.custom ? RGB(86, 61, 154)
                : paper > 0.5 ? mix(colors.surface, RGB(20, 12, 4), 0.30)
                              : mix(skin_.glow.deep, skin_.glow.a, 0.52);
            for (const POINT direction : directions) {
                RECT outline = text;
                OffsetRect(&outline, direction.x * stroke, direction.y * stroke);
                surface.text(shown.c_str(), outline, halo,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
            }
        }
        if (decoding.garbage.empty()) {
            surface.text(choice.word.c_str(), text, first ? colors.accent : hovered ? colors.hover_ink() : colors.primary,
                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        } else {
            // 已解出的前缀用正常字色，后面还在乱码的部分用主题主色，像信号还没校验过。
            const std::wstring head = choice.word.substr(0, decoding.revealed);
            long extent = 0;
            if (!head.empty()) {
                surface.text(head.c_str(), text, first ? colors.accent : hovered ? colors.hover_ink() : colors.primary,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
                extent = surface.text_width(head);
            }
            RECT tail = text;
            tail.left += extent;
            surface.text(decoding.garbage.c_str(), tail, garbage_color,
                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        }
    }
    if (foreground) fx_paint(surface, frame, static_cast<int>(openime::fx::Layer::front), now);
    paint_arrows(surface, pass, now);
    if (dc) SetBkMode(dc, old_mode);
    surface.select_font(old_font);
}

void CandidatePopup::paint(HDC dc, RECT bounds, int pass, ULONGLONG frame_time) const {
    GdiSurface surface(dc);
    paint(surface, bounds, pass, frame_time);
}

bool CandidatePopup::can_page(int direction) const {
    return direction < 0 ? page_ > 0 : page_ + 1 < page_count_ || more_;
}

void CandidatePopup::paint_arrows(openime::render::Surface& surface, int pass, ULONGLONG now) const {
    if (!arrows_ || candidates_.empty()) return;
    const auto colors = palette(skin_);
    const bool background = pass != 2;
    const bool foreground = pass != 1;
    const int radius = scale(10, dpi_);
    const int px = std::max(1, scale(1, dpi_));
    for (const int direction : {-1, 1}) {
        const RECT box = direction < 0 ? arrow_prev_ : arrow_next_;
        const bool enabled = can_page(direction);
        const bool hovered = enabled && arrow_hover_ == direction;
        // 按下：0 → 1。底色先深到选中色再退回悬停色，按钮往里收一点，箭头往翻页方向顶一下。
        const double press = arrow_press_ == direction && now < arrow_press_at_ + kArrowPressMs
            ? double(now - arrow_press_at_) / double(kArrowPressMs) : -1;
        const bool pressing = press >= 0;
        RECT face = box;
        if (pressing) InflateRect(&face, -px, -px);
        if (background && (hovered || pressing)) {
            surface.round_box(face, radius, pressing ? mix(colors.selected, colors.arrow_fill(), press) : colors.arrow_fill());
        }
        const int nudge = pressing ? direction * px : 0;
        if (arrow_image_ && arrow_image_left_) {
            if (!background) continue;
            // 贴图：按比例放进按钮中间七成的方框里，翻不了的那边淡掉。
            const int room = std::max(1, static_cast<int>(std::min(face.right - face.left, face.bottom - face.top)) * 7 / 10);
            const int longest = std::max(arrow_image_size_.cx, arrow_image_size_.cy);
            const int w = std::max(1, MulDiv(room, arrow_image_size_.cx, longest));
            const int h = std::max(1, MulDiv(room, arrow_image_size_.cy, longest));
            const int left = (face.left + face.right - w) / 2 + nudge, top = (face.top + face.bottom - h) / 2;
            surface.image(direction < 0 ? arrow_image_left_ : arrow_image_, arrow_image_size_, {left, top, left + w, top + h},
                static_cast<BYTE>(enabled ? 255 : 90));
            continue;
        }
        if (!foreground) continue;
        const COLORREF ink = enabled ? colors.arrow_ink() : mix(colors.arrow_ink(), colors.surface, 0.62);
        const int cx = (box.left + box.right) / 2 + nudge, cy = (box.top + box.bottom) / 2;
        const int half = scale(5, dpi_), reach = scale(3, dpi_);
        const POINT chevron[3]{{cx - direction * reach, cy - half}, {cx + direction * reach, cy},
                               {cx - direction * reach, cy + half}};
        surface.chevron(chevron, std::max(1, scale(2, dpi_)), ink);
    }
}

const openime::fx::MaskFrame* CandidatePopup::fx_mask(ULONGLONG now, int width, int height) const {
    // mask 积木（发光面板的沉积显现、星轨的裂口）：底板每个像素显现了多少、每列描边外的光晕。
    if (!fx_ || !fx_->active || high_contrast()) return nullptr;
    const std::lock_guard<std::mutex> guard(fx_->lock);
    fx_->runtime.advance(fx_clock(*fx_, now));
    // GPU 渲染器：覆盖度交给显卡（翻译成 HLSL 的遮罩程序）；对照测试时 CPU 再算一份给它比。
    const bool gpu = renderer_ && renderer_->gpu();
    const auto rows = [](int count, const std::function<void(int, int)>& body) { parallel_for(count, parallel_lanes(), body); };
    const double px = dpi_ ? dpi_ / 96.0 : 1.0;
    fx_->painter.mask(fx_->runtime, width, height, px, fx_->mask, rows, gpu);
    char verify[4]{};
    if (fx_->mask.gpu && GetEnvironmentVariableA("OPENIME_RENDER_VERIFY", verify, sizeof(verify)) > 0)
        fx_->painter.mask(fx_->runtime, width, height, px, fx_->mask_reference, rows, false);
    return &fx_->mask;
}

bool CandidatePopup::present(const RECT* frame) {
    // 看门狗（GPU 渲染器设计 §8）：只管极致档。连续 30 帧超过 8 ms，先关粒子阴影和 post 滤镜，还慢就降到 30 帧。
    // 标准档不变（和原来逐像素一样），Ultra 档不降级；定格调试（OPENIME_FX_AT）时也不降，结果才可复现。
    const double started = precise_ms();
    const bool ok = present_frame(frame);
    if (quality_ == 2 && ok && !(fx_ && fx_->freeze >= 0)) {
        slow_frames_ = precise_ms() - started > 8.0 ? slow_frames_ + 1 : 0;
        if (slow_frames_ >= 30 && shed_ < 2) {
            ++shed_;
            slow_frames_ = 0;
            if (shed_ == 2) pacer().set_floor(1000.0 / 30.0);
        }
    }
    return ok;
}

bool CandidatePopup::present_frame(const RECT* frame) {
    RECT screen{};
    if (frame) screen = *frame;
    else GetWindowRect(window_, &screen);
    const int w = screen.right - screen.left, h = screen.bottom - screen.top;
    if (w <= 0 || h <= 0) return false;
    if (!renderer_) renderer_ = openime::render::make_cpu_renderer();
    const double panel_opacity = high_contrast() ? 1.0
        : (skin_.opacity >= 0 ? skin_.opacity / 100.0 : (skin_.on("orbit") ? 0.91 : 0.68));
    const auto frame_time = frame_clock();
    const int left = margin_left_, top = margin_top_;
    const int panel_height = h - top - margin_bottom_;
    const int panel_ceiling = w - left - margin_right_;
    if (panel_height <= 0 || panel_ceiling <= 0) return false;
    RECT panel{0, 0, std::min(panel_ceiling, layout_width_ ? layout_width_ : panel_ceiling), panel_height};
    if (!renderer_->begin(w, h, {left, top})) return false;
    HDC base_dc = renderer_->base_dc(), ink_dc = renderer_->ink_dc();
    GdiSurface base_gdi(base_dc), ink_gdi(ink_dc);
    // GPU 渲染器给的是两张 D2D 画面（显卡纹理），CPU 渲染器给 GDI 位图。
    openime::render::Surface* base_layer = renderer_->layer_surface(0);
    openime::render::Surface* ink_layer = renderer_->layer_surface(1);
    const bool direct = base_layer && ink_layer;
    if (!direct) {
        base_layer = &base_gdi;
        ink_layer = &ink_gdi;
    }
    const POINT position{screen.left, screen.top};
    if (exit_started_) {
        fx_paint(*ink_layer, panel, static_cast<int>(openime::fx::Layer::glow), frame_time);   // on: close 的效果（关闭飞散）
        return presented(renderer_->present_glow(window_, position));
    }
    // 底板和光层画在两张独立的位图上，互不依赖：底板交给线程池，光层（星光要用 D2D）留在本线程，同时画。
    const double resize_time = resize_started_ ? double(frame_time - resize_started_) : resize_duration;
    if (direct) {
        // D2D 的设备上下文只能在一个线程上用：两层依次画（显卡画得快，不需要分线程）。
        paint(*base_layer, panel, 1, frame_time);
        paint(*ink_layer, panel, 2, frame_time);
    } else {
    run_beside([&] {
        paint(base_gdi, panel, 1, frame_time);
        GdiFlush();   // GDI 按线程攒批，各自线程交账
    }, [&] {
        paint(ink_gdi, panel, 2, frame_time);
        GdiFlush();
    });
    }
    const int panel_width = static_cast<int>(panel.right);
    openime::render::FrameInput input;
    input.left = left;
    input.top = top;
    input.margins = (left || top || margin_right_ || margin_bottom_) && shed_ == 0;
    input.shadow_radius = std::clamp(scale(3, dpi_), 2, 5);
    input.radius = std::min({scale(skin_.radius, dpi_), panel_width / 2, panel_height / 2});
    input.halo_reach = std::max(1, scale(13, dpi_));
    input.panel_width = panel_width;
    input.panel_height = panel_height;
    input.panel_opacity = panel_opacity;
    input.mask = fx_mask(frame_time, panel_width, panel_height);
    if (input.mask && input.mask->gpu && !fx_->mask_reference.coverage.empty()) input.mask_reference = &fx_->mask_reference;
    input.resize_time = resize_time;
    input.resize_duration = resize_duration;
    input.resize_from = resize_from_;
    if (handler_)
        for (const auto& choice : candidates_)
            input.hits.push_back({choice.bounds.left, choice.bounds.right, choice.bounds.top, choice.bounds.bottom});
    if (shed_ > 0) {
        // 看门狗降级：不跑 post 滤镜
    } else if (fx_ && fx_->active && !high_contrast() && fx_->painter.has_layer(openime::fx::Layer::post) && renderer_->gpu()) {
        const std::lock_guard<std::mutex> guard(fx_->lock);
        input.filters = fx_->painter.filter_passes(fx_->runtime, std::min(panel_height, h - top), dpi_ / 96.0);
    } else if (fx_ && fx_->active && !high_contrast() && fx_->painter.has_layer(openime::fx::Layer::post)) {
        input.post = [this](const openime::fx::PixelView& view) {
            const std::lock_guard<std::mutex> guard(fx_->lock);
            fx_->painter.filter(fx_->runtime, view, dpi_ / 96.0,
                [](int rows, const std::function<void(int, int)>& body) { parallel_for(rows, parallel_lanes(), body); });
        };
    }
    if (quality_ >= 2 && renderer_->gpu() && fx_ && fx_->active && !high_contrast()) {
        // 3D 模拟的最后一遍：倾斜、高光、泛光。皮肤的 window 积木可以接管倾斜和泛光。
        const std::lock_guard<std::mutex> guard(fx_->lock);
        const DepthMotion motion = depth_motion(fx_clock(*fx_, frame_time));
        const auto skin_depth = fx_->painter.window_depth(fx_->runtime);
        input.stage.tilt_x = skin_depth.has_tilt ? skin_depth.tilt_x : motion.tilt_x;
        input.stage.tilt_y = skin_depth.has_tilt ? skin_depth.tilt_y : motion.tilt_y;
        input.stage.highlight = skin_depth.has_tilt ? -1 : motion.highlight;
        // 泛光：极致 0.5、Ultra 0.85（光晕也更开）；看门狗降级时关掉。
        input.stage.bloom = shed_ > 0 ? 0 : skin_depth.has_bloom ? skin_depth.bloom : quality_ >= 3 ? 0.85 : 0.5;
        input.stage.spread = quality_ >= 3 ? 2.2 : 1.4;
        if (std::abs(input.stage.tilt_x) < 0.05) input.stage.tilt_x = 0;
        if (std::abs(input.stage.tilt_y) < 0.05) input.stage.tilt_y = 0;
    }
    return presented(renderer_->present(window_, position, input));
}

bool CandidatePopup::want_gpu() const {
    char forced[8]{};
    if (GetEnvironmentVariableA("OPENIME_RENDER", forced, sizeof(forced)) > 0) return std::string(forced) == "gpu";
    // 现在只有合成路径（发光面板：描边揭示 + 星光）交给渲染器；其余皮肤还是 GDI 直接画窗口（R4 统一）。
    // 没装上效果时的老图层列表只有 GDI 画法（paint_layers），这种皮肤留在 CPU。
    return quality_setting() >= 2 && !scene_skin() && skin_.border_reveal_ms && skin_.amount("stars", skin_.sparkles)
        && (skin_.layers.empty() || (fx_ && fx_->layers));
}

void CandidatePopup::set_window_alpha(BYTE alpha) {
    if (!window_) return;
    if (renderer_) renderer_->set_opacity(window_, alpha);
    else SetLayeredWindowAttributes(window_, 0, alpha, LWA_ALPHA);
}

// 显卡这一帧没交出去（设备丢失、驱动重置）：窗口不是分层窗口，CPU 没法接着往上画；
// 先关掉，下一次弹出按新的情况选渲染器（连坏几次以后本进程一直用 CPU）。
bool CandidatePopup::presented(bool ok) {
    if (!ok && renderer_ && renderer_->gpu() && window_) {
        renderer_.reset();
        PostMessageW(window_, kGpuLost, 0, 0);
    }
    return ok;
}
PopupScene& CandidatePopup::scene() {
    const bool wine = skin_.on("wine");
    if (!ink_ || ink_is_wine_ != wine) {
        if (wine) ink_ = std::make_unique<WineScene>();
        else ink_ = std::make_unique<InkScene>();
        ink_is_wine_ = wine;
    }
    return *ink_;
}

void CandidatePopup::present_ink() {
    if (!window_) return;
    scene();
    RECT client{};
    GetClientRect(window_, &client);
    InkView view;
    view.width = client.right;
    view.height = client.bottom;
    view.left = margin_left_;
    view.top = margin_top_;
    view.panel_width = layout_width_ ? layout_width_ : client.right - margin_left_ - margin_right_;
    view.panel_height = client.bottom - margin_top_ - margin_bottom_;
    view.dpi = dpi_ ? dpi_ : 96;
    LOGFONTW font{};
    view.font_px = font_ && GetObjectW(font_, sizeof(font), &font) ? static_cast<float>(std::abs(font.lfHeight))
                                                                 : 18.0f * view.dpi / 96;
    view.padding = scale(skin_.padding, view.dpi);
    view.gap = scale(skin_.gap, view.dpi);
    view.colors = palette(skin_);
    view.glow = skin_.glow;
    view.animate = effects_enabled_;
    view.plain = high_contrast();
    view.code = code_;
    view.code_bounds = code_bounds_;
    view.page_label = page_label_;
    view.items.reserve(candidates_.size());
    for (const auto& choice : candidates_) view.items.push_back({choice.word, choice.bounds});
    view.hover = hover_;
    view.focus = focus_;
    view.arrows = arrows_;
    view.arrow_prev = arrow_prev_;
    view.arrow_next = arrow_next_;
    view.can_prev = can_page(-1);
    view.can_next = can_page(1);
    view.arrow_hover = arrow_hover_;
    {
        const auto at = frame_clock();
        view.arrow_press = arrow_press_ && at < arrow_press_at_ + kArrowPressMs ? arrow_press_ : 0;
        view.arrow_press_t = view.arrow_press ? float(at - arrow_press_at_) / float(kArrowPressMs) : 0.0f;
    }
    const auto now = frame_clock();
    scene().present(window_, view, now);
    // ink 自己给的是旧的 16/33 ms 两档（忙/闲），按同样的规则翻倍。
    if (const UINT interval = ink_->interval(now)) pacer().start(window_, 7, interval <= 16 ? kFastFrameMs : kSlowFrameMs);
}
size_t CandidatePopup::hit_test(POINT point) const {
    if (exit_started_ || flashing_) return candidates_.size();
    point.x -= margin_left_;
    point.y -= margin_top_;
    for (size_t i = 0; i < candidates_.size(); ++i) {
        if (PtInRect(&candidates_[i].bounds, point)) return i;
    }
    return candidates_.size();
}
int CandidatePopup::arrow_at(POINT point) const {
    if (!arrows_ || exit_started_ || flashing_) return 0;
    point.x -= margin_left_;
    point.y -= margin_top_;
    if (PtInRect(&arrow_prev_, point)) return -1;
    if (PtInRect(&arrow_next_, point)) return 1;
    return 0;
}
void CandidatePopup::set_arrow_hover(int direction) {
    if (direction == arrow_hover_) return;
    arrow_hover_ = direction;
    if (window_) InvalidateRect(window_, nullptr, FALSE);
}
void CandidatePopup::set_focus(size_t index) {
    if (candidates_.empty()) return;
    index = std::min(index, candidates_.size() - 1);
    if (index == focus_) return;
    fx_event(static_cast<int>(openime::fx::EventKind::focus), double(focus_), double(index));
    focus_ = index;
    if (window_) InvalidateRect(window_, nullptr, FALSE);
}
void CandidatePopup::set_hover(size_t index) {
    if (index >= candidates_.size()) index = SIZE_MAX;
    if (index == hover_) return;
    if (index != SIZE_MAX) fx_event(static_cast<int>(openime::fx::EventKind::hover), double(index));
    else fx_event(static_cast<int>(openime::fx::EventKind::unhover), double(hover_));
    hover_ = index;
    if (window_) InvalidateRect(window_, nullptr, FALSE);
}
LRESULT CALLBACK CandidatePopup::window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* self = reinterpret_cast<CandidatePopup*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wparam, lparam);
    switch (message) {
    case WM_NCHITTEST: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window, &point);
        return self->handler_ && (self->hit_test(point) < self->candidates_.size() || self->arrow_at(point))
            ? HTCLIENT : HTTRANSPARENT;
    }
    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT) {
            SetCursor(LoadCursor(nullptr, IDC_HAND));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: {
        if (self->original_foreground_ && GetForegroundWindow() != self->original_foreground_) {
            self->dismiss_(self->owner_);
            return 0;
        }
        if (const int direction = self->arrow_at({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)})) {
            if (self->can_page(direction) && self->page_handler_) {
                self->arrow_press_ = direction;
                self->arrow_press_at_ = frame_clock();
                self->fx_event(static_cast<int>(openime::fx::EventKind::arrow_press), direction);
                SetTimer(window, kArrowTimer, 16, nullptr);
                self->page_handler_(self->owner_, direction);
            }
            return 0;
        }
        const size_t index = self->hit_test({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
        if (self->handler_ && index < self->candidates_.size()) {
            self->handler_(self->owner_, self->first_index_ + index);
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        // 悬停反馈：只在候选上才收得到（其余位置 WM_NCHITTEST 已经穿透），
        // 离开候选或窗口时靠 WM_MOUSELEAVE 熄掉。
        if (!self->mouse_tracked_) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window, 0};
            self->mouse_tracked_ = TrackMouseEvent(&track) != FALSE;
        }
        self->set_hover(self->hit_test({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}));
        self->set_arrow_hover(self->arrow_at({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}));
        return 0;
    }
    case WM_MOUSELEAVE:
        self->mouse_tracked_ = false;
        self->set_hover(SIZE_MAX);
        self->set_arrow_hover(0);
        return 0;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case kGpuLost:
        self->hide();
        return 0;
    case kPacerTick:
        // 节拍线程投来的一帧：已经 stop 的丢掉，其余和 WM_TIMER 走同一套处理。
        if (!pacer().ack(window, static_cast<UINT>(wparam))) return 0;
        [[fallthrough]];
    case WM_TIMER:
        if (wparam == kArrowTimer) {
            if (frame_clock() >= self->arrow_press_at_ + kArrowPressMs) {
                KillTimer(window, kArrowTimer);
                self->arrow_press_ = 0;
            }
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        if (wparam == 8) {
            KillTimer(window, 8);
            self->fx_kick();
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        if (wparam == 7) {
            const auto now = frame_clock();
            if (self->ink_ && self->ink_->exit_done(now)) {
                self->hide();
                return 0;
            }
            if (!self->ink_ || !self->ink_->interval(now)) pacer().stop(window, 7);
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        if (wparam == 6) {
            // 上屏关闭时留着窗口播 hold 的积木：到时间就真正关掉，期间按 window 积木淡出。
            if (!self->closing_hold_) {
                pacer().stop(window, 6);
                return 0;
            }
            const auto now = frame_clock();
            if (double(now - self->hold_start_) >= self->hold_ms_) {
                self->hide();
            } else {
                const double opacity = self->fx_window_opacity(now);
                if (opacity >= 0) self->set_window_alpha(static_cast<BYTE>(std::lround(opacity * 255)));
                InvalidateRect(window, nullptr, FALSE);
            }
            return 0;
        }
        if (wparam == 4) {
            if (self->exit_started_ && double(frame_clock() - self->exit_started_) < self->fx_close_ms())
                InvalidateRect(window, nullptr, FALSE);
            else self->hide();
            return 0;
        }
        if (wparam == 5) {
            self->hide();
            return 0;
        }
        if (wparam == 3) {
            if (self->original_foreground_ && GetForegroundWindow() != self->original_foreground_) {
                self->dismiss_(self->owner_);
            }
            return 0;
        }
        if (wparam == 2) {
            const auto now = frame_clock();
            if (self->resize_started_ && now - self->resize_started_ >= resize_duration) {
                self->resize_started_ = 0;
                RECT frame{};
                if (GetWindowRect(window, &frame)) {
                    frame.right = frame.left + self->layout_width_ + 2 * self->effect_margin_;
                    if (self->present(&frame)) return 0;
                }
            }
            InvalidateRect(window, nullptr, FALSE);
            if ((!self->border_start_ || now - self->border_start_ >= static_cast<ULONGLONG>(self->skin_.border_reveal_ms + 790))
                && !self->resize_started_ && self->fx_idle(now)) {
                pacer().stop(window, 2);
                self->fx_kick();   // 只剩空闲效果在等：改用定时器 8 睡到那一刻
            }
            return 0;
        }
        if (wparam == 1) {
            const double opacity = self->fx_window_opacity(frame_clock());
            const BYTE alpha = opacity < 0 ? 255 : static_cast<BYTE>(std::lround(opacity * 255));
            self->set_window_alpha(alpha);
            if (alpha == 255) pacer().stop(window, 1);
            return 0;
        }
        break;
    case WM_PRINTCLIENT: {
        RECT bounds{};
        GetClientRect(window, &bounds);
        self->paint(reinterpret_cast<HDC>(wparam), bounds);
        return 0;
    }
    case WM_PAINT: {
        // 不管走哪条画法，画完都按这一帧的耗时推迟下一帧（见 FramePacer::rest）。
        struct RestAfterFrame {
            HWND window;
            double started = precise_ms();
            ~RestAfterFrame() { pacer().rest(window, precise_ms() - started); }
        } rest_after_frame{window};
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(window, &ps);
        if (self->scene_skin() && !self->exit_started_) {
            EndPaint(window, &ps);
            self->present_ink();
            return 0;
        }
        if (self->exit_started_ || (self->skin_.border_reveal_ms && self->skin_.amount("stars", self->skin_.sparkles))) {
            EndPaint(window, &ps);
            self->present();
            return 0;
        }
        RECT bounds{};
        GetClientRect(window, &bounds);
        HDC buffer = CreateCompatibleDC(dc);
        HBITMAP bitmap = buffer ? CreateCompatibleBitmap(dc, bounds.right, bounds.bottom) : nullptr;
        if (bitmap) {
            const auto old_bitmap = SelectObject(buffer, bitmap);
            self->paint(buffer, bounds);
            BitBlt(dc, 0, 0, bounds.right, bounds.bottom, buffer, 0, 0, SRCCOPY);
            SelectObject(buffer, old_bitmap);
            DeleteObject(bitmap);
        } else {
            self->paint(dc, bounds);
        }
        if (buffer) DeleteDC(buffer);
        EndPaint(window, &ps);
        return 0;
    }
    default: break;
    }
    return CallWindowProcW(self->original_proc_, window, message, wparam, lparam);
}































































