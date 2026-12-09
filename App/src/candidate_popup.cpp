// SPDX-License-Identifier: GPL-3.0-or-later
#include "candidate_popup.h"
#include "gpu_stars.h"
#include "fx/fx_paint.h"
#include "fx/fx_presets.h"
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
        const double period = std::max(interval_ms, refresh_period_ms(window));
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
    std::vector<Slot> slots_;
    HANDLE wake_ = nullptr;
    HMODULE module_ = nullptr;
    bool running_ = false;
};

FramePacer& pacer() { return FramePacer::instance(); }

// 三个通道里最亮的一个。别用 std::max({r, g, b})：MSVC 会把它编成一次向量化库函数调用，
// 每像素一次，光这一项就占了整帧 3%。
inline unsigned brightest(unsigned r, unsigned g, unsigned b) { return std::max(r, std::max(g, b)); }
}

bool StarRenderer::initialize() {
    if (target_ && brushes_.ready()) return true;
    if (!factory_ && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()))) return false;
    // 软件光栅：画完马上要回读到 DIB 里合成，走显卡就是每帧上传 + 回读一整张图，
    // 实测反而更慢（每次 2.9 ms 对 1.9 ms），而且第一次弹框还要多花 60 ms 建显卡设备。
    // （显卡路径见 GpuStars：星光先记下、整帧画完后一次画完一次读回，不是每次 draw 都来回。）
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
    if (record_) {
        // 显卡路径：整帧画完再统一画星光（星光是加光，和后画的文字、描边谁先谁后肉眼看不出）。
        record_->push_back({frame, origin, lights});
        if (record_gpu_) record_gpu_->add(record_->back());
        return true;
    }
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

void draw_mist(HDC dc, HDC source, RECT area, SIZE image, BYTE opacity, double seconds) {
    const int width = area.right - area.left, height = area.bottom - area.top;
    const int padding_x = std::max(1, width / 18), padding_y = std::max(1, height / 7);
    const double breath = 0.5 + 0.5 * std::sin(seconds * 0.54 + 0.8);
    const int far_x = static_cast<int>(std::lround(padding_x * 0.75 * std::sin(seconds * 0.34)));
    const int far_y = static_cast<int>(std::lround(padding_y * 0.56 * std::sin(seconds * 0.46)));
    const int near_x = static_cast<int>(std::lround(padding_x * 0.88 * std::sin(seconds * 0.42 + 2.1)));
    const int near_y = static_cast<int>(std::lround(padding_y * 0.74 * std::sin(seconds * 0.37 + 1.2)));
    const int state = SaveDC(dc);
    if (!state) return;
    IntersectClipRect(dc, area.left, area.top, area.right, area.bottom);
    const auto layer = [&](int x, int y, int pad_x, int pad_y, double amount) {
        AlphaBlend(dc, area.left - pad_x + x, area.top - pad_y + y, width + pad_x * 2, height + pad_y * 2,
            source, 0, 0, image.cx, image.cy, BLENDFUNCTION{AC_SRC_OVER, 0,
                static_cast<BYTE>(std::lround(opacity * amount)), AC_SRC_ALPHA});
    };
    layer(far_x, far_y, padding_x, padding_y, 1);
    layer(near_x, near_y, padding_x + padding_x / 2, padding_y + padding_y / 3, 0.25 + 0.15 * breath);
    RestoreDC(dc, state);
}
void paint_layers(HDC dc, RECT canvas, const std::vector<SkinLayer>& layers, HBITMAP image, SIZE image_size,
    double mist_seconds = -1, SIZE mist_space = {}, POINT mist_offset = {}) {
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
            if (mist_seconds >= 0) {
                const int state = SaveDC(dc);
                if (state) {
                    IntersectClipRect(dc, x, y, x + w, y + h);
                    const int steady_w = mist_space.cx > 0 ? MulDiv(layer.width, mist_space.cx, 10000) : w;
                    const int steady_h = mist_space.cy > 0 ? MulDiv(layer.height, mist_space.cy, 10000) : h;
                    const int left = x + mist_offset.x, top = y + mist_offset.y;
                    draw_mist(dc, source, {left, top, left + steady_w, top + steady_h}, image_size,
                        static_cast<BYTE>(layer.opacity), mist_seconds);
                    RestoreDC(dc, state);
                }
            } else {
                AlphaBlend(dc, x, y, w, h, source, 0, 0, image_size.cx, image_size.cy,
                    BLENDFUNCTION{AC_SRC_OVER, 0, static_cast<BYTE>(layer.opacity), AC_SRC_ALPHA});
            }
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


void reveal_border(HDC dc, RECT bounds, int radius, int dpi, COLORREF color, double phase, int density,
    const SkinGlow& glow) {
    COLORREF deep = RGB(30, 10, 84), body = RGB(83, 24, 158), core = RGB(148, 104, 255), finish = RGB(220, 224, 255);
    COLORREF neon[5]{RGB(182, 97, 255), RGB(89, 193, 255), RGB(245, 115, 245), RGB(149, 247, 255),
        RGB(255, 219, 156)};
    if (glow.custom) {
        deep = glow.deep;
        body = mix(glow.deep, glow.a, 0.42);
        core = glow.a;
        finish = mix(glow.a, glow.hot, 0.72);
        neon[0] = glow.a;
        neon[1] = glow.b;
        neon[2] = glow.c;
        neon[3] = mix(glow.b, glow.hot, 0.55);
        neon[4] = glow.hot;
    }
    const double progress = std::clamp(phase, 0.0, 1.0);
    if (progress <= 0) return;
    const int inset = std::max(1, scale(2, dpi));
    InflateRect(&bounds, -inset, -inset);
    const int r = std::max<LONG>(0, std::min<LONG>({radius - inset, (bounds.right - bounds.left) / 2,
        (bounds.bottom - bounds.top) / 2}));
    std::vector<POINT> path{{(bounds.left + bounds.right) / 2, bounds.top}};
    const POINT centers[]{{bounds.right - r, bounds.top + r}, {bounds.right - r, bounds.bottom - r},
        {bounds.left + r, bounds.bottom - r}, {bounds.left + r, bounds.top + r}};
    for (int corner = 0; corner < 4; ++corner) {
        for (int part = 0; part <= 6; ++part) {
            const double angle = (corner - 1 + part / 6.0) * 1.57079632679;
            path.push_back({centers[corner].x + std::lround(r * std::cos(angle)),
                centers[corner].y + std::lround(r * std::sin(angle))});
        }
    }
    path.push_back(path.front());
    const auto length = [](POINT a, POINT b) { return std::hypot(double(b.x - a.x), double(b.y - a.y)); };
    std::vector<double> distances(path.size());
    for (size_t i = 1; i < path.size(); ++i)
        distances[i] = distances[i - 1] + length(path[i - 1], path[i]);
    const double perimeter = distances.back();
    double remaining = perimeter * progress;
    std::vector<POINT> trace{path.front()};
    for (size_t i = 1; i < path.size() && remaining > 0; ++i) {
        const auto previous = path[i - 1];
        const auto next = path[i];
        const double segment = length(previous, next);
        const double fraction = segment > 0 ? std::min(1.0, remaining / segment) : 1;
        trace.push_back({previous.x + std::lround((next.x - previous.x) * fraction),
            previous.y + std::lround((next.y - previous.y) * fraction)});
        remaining -= segment;
    }
    const auto stroke = [&](int width, COLORREF ink) {
        if (HPEN pen = CreatePen(PS_SOLID, width, ink)) {
            const auto old = SelectObject(dc, pen);
            Polyline(dc, trace.data(), static_cast<int>(trace.size()));
            SelectObject(dc, old);
            DeleteObject(pen);
        }
    };
    stroke(std::max(2, scale(9, dpi)), deep);
    stroke(std::max(2, scale(5, dpi)), body);
    stroke(std::max(1, scale(2, dpi)), mix(core, color, 0.65));
    stroke(std::max(1, scale(1, dpi)), finish);

    if (density && phase < 1.42 && trace.size() > 1 && perimeter > 0) {
        const auto point_at = [&](double distance) {
            auto segment = std::upper_bound(distances.begin(), distances.end(), distance);
            const size_t next = std::min(path.size() - 1, static_cast<size_t>(segment - distances.begin()));
            const size_t previous = next - 1;
            const double span = distances[next] - distances[previous];
            const double ratio = span > 0 ? (distance - distances[previous]) / span : 0;
            return POINT{path[previous].x + std::lround((path[next].x - path[previous].x) * ratio),
                path[previous].y + std::lround((path[next].y - path[previous].y) * ratio)};
        };
        unsigned state = 0xcb98f39u;
        const auto random = [&] {
            state = state * 1664525u + 1013904223u;
            return static_cast<double>(state >> 8) / 16777216.0;
        };
        const double head = perimeter * progress;
        const double tail = std::min(head, perimeter * 0.49);
        const double afterglow = std::clamp((1.42 - phase) / 0.42, 0.0, 1.0);
        for (int i = 0; i < density * 3; ++i) {
            const double age = random();
            const auto anchor = point_at(head - tail * age);
            const double angle = random() * 6.283 + phase * (i % 2 ? 2 : -2);
            const double drift = scale(27, dpi) * random() * (0.18 + 0.82 * age);
            const auto x = anchor.x + std::lround(drift * std::cos(angle));
            const auto y = anchor.y + std::lround(drift * std::sin(angle));
            const double intensity = (0.15 + 0.85 * random()) * (1 - 0.55 * age) * afterglow;
            const auto dot_color = mix(glow.custom ? glow.deep : RGB(8, 4, 28), neon[i % 5], intensity);
            const int dot = std::max(1, scale(i % 11 == 0 ? 2 : 1, dpi));
            if (i % 9 == 0 && intensity > 0.20) {
                const int ray = std::max(2, scale(i % 18 == 0 ? 5 : 3, dpi));
                const auto halo_color = mix(glow.custom ? glow.deep : RGB(8, 4, 28), dot_color, 0.52);
                fill(dc, {x - ray, y, x + ray + 1, y + dot}, halo_color);
                fill(dc, {x, y - ray, x + dot, y + ray + 1}, halo_color);
            }
            fill(dc, {x, y, x + dot, y + dot}, dot_color);
        }
        if (phase < 1) {
            const auto tip = trace.back();
            const int arm = std::max(3, scale(7, dpi));
            const COLORREF tail = glow.custom ? mix(glow.a, glow.hot, 0.45) : RGB(164, 112, 255);
            const COLORREF spark = glow.custom ? glow.hot : RGB(255, 245, 199);
            fill(dc, {tip.x - arm, tip.y - 1, tip.x + arm + 1, tip.y + 2}, tail);
            fill(dc, {tip.x - 1, tip.y - arm, tip.x + 2, tip.y + arm + 1}, tail);
            fill(dc, {tip.x - arm / 2, tip.y, tip.x + arm / 2 + 1, tip.y + 1}, spark);
            fill(dc, {tip.x, tip.y - arm / 2, tip.x + 1, tip.y + arm / 2 + 1}, spark);
        }
    }
}
constexpr double reveal_delay = 130.0;
constexpr double reveal_sweep = 0.66;
constexpr double reveal_feather = 1 - reveal_sweep;

unsigned fresh_seed() {
    // 对照截图用：OPENIME_SEED=n 让星点等随机布局每次都一样，新旧实现才能逐像素比。
    char fixed[16]{};
    if (GetEnvironmentVariableA("OPENIME_SEED", fixed, sizeof(fixed)) > 0)
        return static_cast<unsigned>(std::strtoul(fixed, nullptr, 10));
    static std::atomic<unsigned> sequence{0};
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    return static_cast<unsigned>(counter.QuadPart) ^ (sequence.fetch_add(1, std::memory_order_relaxed) * 0x9e3779b9u)
        ^ GetCurrentProcessId();
}

double random_unit(unsigned& state) {
    state = state * 1664525u + 1013904223u;
    return static_cast<double>(state >> 8) / 16777216.0;
}

constexpr int deposit_columns = 49;
constexpr int deposit_rows = 17;

double reveal_at(double x, double y, double time, double duration, double start, const std::vector<double>& arrivals) {
    if (x <= start || start >= 1.0) return 1.0;
    x = std::clamp((x - start) / (1 - start), 0.0, 1.0);
    double arrival = reveal_delay + duration * reveal_sweep * x;
    if (arrivals.size() == deposit_columns * deposit_rows) {
        const double column = x * (deposit_columns - 1);
        const double row = std::clamp(y, 0.0, 1.0) * (deposit_rows - 1);
        const int left = static_cast<int>(column), upper = static_cast<int>(row);
        const int right = std::min(left + 1, deposit_columns - 1), lower = std::min(upper + 1, deposit_rows - 1);
        const auto at = [&](int cx, int cy) { return arrivals[cy * deposit_columns + cx]; };
        const double u = column - left, v = row - upper;
        arrival = std::lerp(std::lerp(at(left, upper), at(right, upper), u),
            std::lerp(at(left, lower), at(right, lower), u), v);
    }
    const double fade_ms = std::clamp(duration * 0.34, 150.0, 390.0);
    const double p = std::clamp((time - arrival) / fade_ms, 0.0, 1.0);
    return p * p * (3 - 2 * p);
}
double cut_time(double x, double time) {
    return time + 8.0 - 43.0 * std::clamp(x, 0.0, 1.0);
}

double spread_at(double local, double duration) {
    const double p = std::clamp((local - 30.0) / std::clamp(duration * 0.16, 105.0, 240.0), 0.0, 1.0);
    return p * p * (3 - 2 * p);
}

// 裂口在这一列张开了多少；还没裂到这一列返回 -1。只和列有关，逐像素合成时每列算一次就够。
double cut_opening(double x, double time, double duration) {
    const double local = cut_time(x, time);
    if (local <= 22) return -1;
    return spread_at(local, duration);
}
double cut_edge(double opening, double distance) {
    if (opening < 0) return 0;
    const double soft_edge = std::clamp((opening * 1.18 - std::clamp(distance, 0.0, 1.0)) / 0.17, 0.0, 1.0);
    return soft_edge * soft_edge * (3 - 2 * soft_edge);
}
double cut_coverage(double x, double distance, double time, double duration) {
    return cut_edge(cut_opening(x, time, duration), distance);
}

double opening_flash(double time, double duration) {
    const double peak = 57 + std::clamp(duration * 0.16, 105.0, 240.0);
    const double phase = (time - peak) / (time < peak ? 26 : 53);
    return std::exp(-phase * phase);
}
void draw_cut(HDC dc, RECT frame, int seam, int dpi, double time, double duration, int radius,
    unsigned seed, StarRenderer& renderer, const SkinGlow& glow) {
    const COLORREF rail_halo = glow.custom ? mix(glow.a, glow.deep, 0.55) : RGB(129, 41, 235);
    const COLORREF rail_body = glow.custom ? glow.a : RGB(179, 91, 255);
    const COLORREF rail_top = glow.custom ? mix(glow.a, glow.hot, 0.62) : RGB(238, 194, 255);
    const int inset = std::max(2, scale(2, dpi));
    const int span = std::max(1, static_cast<int>(frame.right - frame.left - 2 * inset));
    const int step = std::max(1, scale(2, dpi));
    const int reach = std::max(1, radius - inset);
    const int halo = std::max(2, scale(3, dpi));
    // 三条轨道（接缝 + 上下边）每条三层，每 2 像素一列就是 9 次 FillRect，一帧五千多次 GDI 调用。
    // 相邻列颜色、高度一样就并成一长条再画。各列的 x 互不重叠，只有同一列里的几层会叠；
    // 所以只要有任何一层接不上，就把所有攒着的条按原来的先后顺序一起画掉——像素和逐列画完全一样。
    struct Strip { RECT rect; COLORREF color; bool live; };
    std::array<Strip, 9> strips{};
    std::array<Strip, 9> next{};
    const auto flush = [&] {
        for (auto& strip : strips) {
            if (strip.live) fill(dc, strip.rect, strip.color);
            strip.live = false;
        }
    };
    const auto commit = [&] {
        bool joins = true;
        for (size_t i = 0; i < strips.size() && joins; ++i) {
            const auto& have = strips[i];
            const auto& want = next[i];
            if (!have.live) continue;   // 这一层之前没在攒：从这一列开始攒，不影响别的层
            joins = want.live && want.color == have.color && want.rect.left == have.rect.right
                && want.rect.top == have.rect.top && want.rect.bottom == have.rect.bottom;
        }
        if (!joins) flush();
        for (size_t i = 0; i < strips.size(); ++i) {
            if (!next[i].live) continue;
            if (strips[i].live) strips[i].rect.right = next[i].rect.right;
            else strips[i] = next[i];
        }
    };
    const auto rail = [&](size_t track, int x, int right, int at, double strength) {
        if (strength < 0.04 || right <= x) return;
        next[track * 3] = {{x, at - halo, right, at + halo + 1}, mix(RGB(0,0,0), rail_halo, strength * 0.34), true};
        next[track * 3 + 1] = {{x, at - 1, right, at + 2}, mix(RGB(0,0,0), rail_body, strength * 0.64), true};
        next[track * 3 + 2] = {{x, at, right, at + 1}, mix(RGB(0,0,0), rail_top, strength), true};
    };
    const auto edge = [&](int column, bool lower) {
        const int corner = std::clamp(std::max(reach - column, column - (span - reach)), 0, reach);
        const int lift = reach - static_cast<int>(std::sqrt(reach * reach - corner * corner));
        return lower ? frame.bottom - inset - 1 - lift : frame.top + inset + lift;
    };

    struct Landing { int column; double time; };
    std::vector<Landing> landings[2];
    std::vector<ParticleLight> lights;
    const int count = std::clamp(span / std::max(1, scale(7, dpi)), 18, 64);
    lights.reserve(static_cast<size_t>(count) * 2);
    const double journey = std::clamp(duration * 0.19, 115.0, 255.0);
    const bool settled = time > 70 + 115 + journey * 1.22 + 130;
    for (int side = 0; !settled && side < 2; ++side) {
        for (int index = 0; index < count; ++index) {
            const double position = (index + 0.16 + 0.68 * random_unit(seed)) / count;
            const int column = static_cast<int>(position * span);
            const double local = cut_time(position, time);
            const double departure = 22 + 49 * random_unit(seed);
            const double lifespan = journey * (0.70 + 0.52 * random_unit(seed));
            const double arrival = departure + lifespan;
            const double age = local - departure;
            const double shift = (random_unit(seed) - 0.5) * scale(31, dpi);
            const double bend = (random_unit(seed) - 0.5) * scale(24, dpi);
            landings[side].push_back({column, time - local + arrival});
            if (age < 0 || age > lifespan + 120) continue;
            const int goal = edge(column, side != 0);
            const auto point = [&](double t) {
                const double p = std::clamp(t, 0.0, 1.0);
                const double ease = p * p * (3 - 2 * p);
                return D2D1::Point2F(static_cast<float>(frame.left + inset + column + (1 - ease) * shift
                        + std::sin(p * 3.14159265) * bend),
                    static_cast<float>(std::lerp(double(seam), double(goal), ease)));
            };
            const double t = age / lifespan;
            const double lifetime = std::clamp((lifespan + 120 - age) / 120, 0.0, 1.0);
            const float energy = static_cast<float>(std::min(1.0, lifetime * (0.38 + 0.30 * std::clamp(age / 75, 0.0, 1.0)) *
                (1 + 0.75 * opening_flash(time, duration))));
            lights.push_back({point(t), point(t - 0.20), point(t - 0.09),
                static_cast<float>(scale(index % 7 == 0 ? 6 : 4, dpi)), energy, index % 7 == 0, StarColor::violet});
        }
    }
    for (int column = 0; column < span; column += step) {
        const double local = cut_time(column / double(span), time);
        if (local < 0) continue;
        const int x = frame.left + inset + column;
        const int right = std::min(x + step, static_cast<int>(frame.right - inset));
        for (auto& strip : next) strip.live = false;
        rail(0, x, right, seam, 0.42 + 0.58 * std::exp(-local / 160));
        for (int side = 0; side < 2; ++side) {
            double first = 1000000;
            for (const auto& landing : landings[side])
                first = std::min(first, landing.time + std::abs(column - landing.column) * 2.6);
            const double settle = settled ? 1.0 : std::clamp((time - first) / 108, 0.0, 1.0);
            rail(1 + side, x, right, edge(column, side != 0), 0.92 * settle * settle * (3 - 2 * settle));
        }
        commit();
    }
    flush();
    renderer.draw(dc, frame, lights);
}
void white_spark(HDC dc, int x, int y, int dpi, double pulse, bool large) {
    const int unit = std::max(1, scale(1, dpi));
    const int ray = std::max(2, scale((large ? 4 : 2) + static_cast<int>(pulse * 2), dpi));
    const int inner = std::max(unit, ray / 2);
    const auto halo = mix(RGB(0,0,0), RGB(129,153,255), 0.54 + pulse * 0.28);
    const auto light = mix(RGB(145,174,220), RGB(255,255,255), 0.44 + pulse * 0.56);
    fill(dc, {x - ray, y, x + ray + 1, y + unit}, halo);
    fill(dc, {x, y - ray, x + unit, y + ray + 1}, halo);
    fill(dc, {x - inner, y, x + inner + 1, y + unit}, light);
    fill(dc, {x, y - inner, x + unit, y + inner + 1}, light);
    fill(dc, {x, y, x + unit, y + unit}, RGB(255,255,255));
}
constexpr double star_speed_limit = 180.0; // logical pixels per second at 96 DPI

double flight_scale(double distance, double curl, double lifespan, int dpi) {
    const double peak_per_flight = 1.5 * distance + 3.14159265 * std::abs(curl) * std::hypot(1.0, 0.48);
    if (peak_per_flight <= 0) return 1;
    const double budget = star_speed_limit * dpi / 96.0 * lifespan / 1000;
    return std::min(1.0, budget / peak_per_flight);
}

StarColor sky_color(bool large, double hue) {
    if (large || hue < 0.23) return StarColor::teal;
    if (hue < 0.31) return StarColor::red;
    if (hue < 0.44) return StarColor::violet;
    return StarColor::white;
}
void particle_reveal(HDC dc, RECT frame, int radius, int dpi, COLORREF tint,
    double time, double duration, bool stationary, int immediate_width,
    const std::vector<StarFlight>& flights, const std::vector<double>& arrivals, StarRenderer& renderer,
    bool draw_horizontal_border, const SkinGlow& glow) {
    const int width = frame.right - frame.left;
    const int height = frame.bottom - frame.top;
    if (width < 4 || height < 4) return;
    const int inset = std::max(2, scale(2, dpi));
    const int left = frame.left + inset, right = frame.right - inset - 1;
    const int top = frame.top + inset, bottom = frame.bottom - inset - 1;
    const int r = std::max(0, std::min({radius - inset, (right - left) / 2, (bottom - top) / 2}));
    const double start = std::clamp(immediate_width / double(width - 1), 0.0, 1.0);
    const int step = std::max(1, scale(2, dpi));
    const auto edge = [&](int x) {
        const int distance = std::max({0, left + r - x, x - (right - r)});
        const int lift = r - static_cast<int>(std::sqrt(std::max(0, r * r - distance * distance)));
        return std::pair{top + lift, bottom - lift};
    };
    const COLORREF neon[4]{glow.custom ? glow.a : RGB(235,188,255), glow.custom ? glow.b : RGB(211,146,255),
        glow.custom ? mix(glow.a, glow.hot, 0.45) : RGB(248,210,255),
        glow.custom ? mix(glow.c, glow.hot, 0.40) : RGB(221,164,255)};
    const COLORREF bloom = glow.custom ? mix(glow.a, glow.deep, 0.62) : RGB(173,64,255);
    for (int x = left; draw_horizontal_border && x <= right; x += step) {
        const double position = (x - frame.left) / double(width - 1);
        const auto [up, down] = edge(x);
        const int halo = std::max(1, scale(2, dpi));
        for (int y : {up, down}) {
            const double v = (y - frame.top) / double(height - 1);
            const double amount = stationary ? 1 : reveal_at(position, v, time, duration, start, arrivals);
            if (amount <= 0.04) continue;
            const auto outer = mix(RGB(0,0,0), bloom, amount * 0.49);
            const auto core = mix(RGB(0,0,0), mix(neon[(x / step) % 4], tint, 0.16), amount);
            fill(dc, {x, y - halo, x + step, y + halo + 1}, outer);
            fill(dc, {x, y, x + std::max(1, step - 1), y + std::max(1, step / 2)}, core);
        }
    }
    for (int x : {left, right}) {
        const auto [up, down] = edge(x);
        const double position = (x - frame.left) / double(width - 1);
        for (int y = up; y <= down; y += step) {
            const double amount = stationary ? 1 : reveal_at(position, (y - frame.top) / double(height - 1),
                time, duration, start, arrivals);
            if (amount <= 0.04) continue;
            fill(dc, {x - 1, y, x + 2, y + std::max(1, step - 1)},
                mix(RGB(0,0,0), neon[(y / step) % 4], amount * 0.92));
        }
    }
    if (stationary || start >= 1 || time < 0 || time > reveal_delay + duration + 260) return;

    std::vector<ParticleLight> lights;
    lights.reserve(flights.size());
    for (const auto& star : flights) {
        if (time < star.start || time > star.arrival + 190) continue;
        const double lifespan = star.arrival - star.start;
        const double travel = std::clamp((time - star.start) / lifespan, 0.0, 1.0);
        const int anchor = std::clamp(static_cast<int>(frame.left + (start + (1 - start) * star.target_x) * (width - 1)),
            left, right);
        const auto [up, down] = edge(anchor);
        const double goal_y = std::lerp(double(up), double(down), star.target_y);
        const double origin_x = star.origin_x == -2 ? anchor + std::sin(star.phase) * scale(19, dpi)
            : frame.left + star.origin_x * width;
        const double origin_y = frame.top + star.origin_y * height;
        const double bend = std::sin(star.phase) * scale(star.large ? 13 : 7, dpi);
        const double speed_scale = flight_scale(std::hypot(origin_x - anchor, origin_y - goal_y), bend, lifespan, dpi);
        const double from_x = std::lerp(double(anchor), origin_x, speed_scale);
        const double from_y = std::lerp(goal_y, origin_y, speed_scale);
        const auto point = [&](double t) {
            t = std::clamp(t, 0.0, 1.0);
            const double ease = t * t * (3 - 2 * t);
            const double curl = std::sin(t * 3.14159265) * bend * speed_scale;
            return D2D1::Point2F(static_cast<float>(std::lerp(from_x, double(anchor), ease) + curl),
                static_cast<float>(std::lerp(from_y, goal_y, ease) - curl * 0.48));
        };
        const auto head = point(travel);
        const double twinkle = 0.5 + 0.5 * std::sin(time / 105 + star.phase);
        const double afterglow = std::clamp(1 - (time - star.arrival) / 190, 0.0, 1.0);
        const bool leading = star.large;
        const double expansion = std::clamp((time - star.arrival) / 190, 0.0, 1.0);
        const float light_radius = static_cast<float>(scale(leading ? 7 : 3, dpi) *
            (0.86 + 0.13 * twinkle + 0.42 * expansion));
        const float intensity = static_cast<float>(std::min(1.0, (leading ? 0.47 + 0.12 * twinkle : 0.18 + 0.11 * twinkle) * afterglow *
            (draw_horizontal_border ? 1 : 1 + 1.05 * opening_flash(time, duration))));
        lights.push_back({head, point(travel - 58 / lifespan), point(travel - 27 / lifespan), light_radius, intensity, leading, sky_color(leading, star.phase / 6.283185307)});
    }
    if (renderer.draw(dc, frame, lights)) return;
    for (const auto& star : lights) {
        if (star.head.x < frame.left || star.head.x >= frame.right ||
            star.head.y < frame.top || star.head.y >= frame.bottom) continue;
        white_spark(dc, static_cast<int>(star.head.x), static_cast<int>(star.head.y), dpi, star.intensity, star.leading);
    }
}
constexpr double resize_duration = 420.0;
constexpr ULONGLONG sonar_echo_ms = 220;
constexpr ULONGLONG sonar_hold_ms = 72;
constexpr int sonar_echo_delay_ms = 42;

void orbit_stars(HDC dc, RECT frame, int dpi, double time, double duration, unsigned seed, StarRenderer& renderer,
    SIZE world = {}, POINT offset = {}, float eased_right = 0) {
    if (time < 0) return;
    constexpr double turn = 6.283185307;
    const double seconds = time / 1000;
    const double visibility = std::min(1.0, 0.32 + 0.68 * time / 550);
    const double flash = opening_flash(time, duration);
    const float width = static_cast<float>(frame.right), height = static_cast<float>(frame.bottom);
    if (width < 8 || height < 8) return;
    std::vector<ParticleLight> lights;
    const double sky_width = world.cx > 0 ? world.cx : width;
    const double sky_height = world.cy > 0 ? world.cy : height;
    lights.reserve(160);
    for (int index = 0; index < 68; ++index) {
        const double phase = random_unit(seed) * turn;
        const double tilt = -0.38 + random_unit(seed) * 0.66;
        const double radius_x = sky_width * (0.13 + 0.68 * std::pow(random_unit(seed), 0.84));
        const double radius_y = sky_height * (0.24 + 0.54 * random_unit(seed));
        const double speed = scale(10, dpi) + scale(35, dpi) * random_unit(seed);
        const double angular_speed = std::clamp(speed / radius_x, 0.035, 0.42);
        const double angle = phase + seconds * angular_speed;
        const double depth = std::sin(angle);
        const auto project = [&](double theta) {
            const double z = std::sin(theta);
            const double perspective = 1 + 0.23 * z;
            const double x = radius_x * std::cos(theta);
            const double y = radius_y * z * 0.59 + x * tilt;
            return D2D1::Point2F(static_cast<float>(offset.x + sky_width * 0.20 + x * perspective),
                static_cast<float>(offset.y + sky_height * 0.39 + y * perspective));
        };
        const bool foreground_star = index % 11 == 0 && depth > 0.25;
        const double twinkle = 0.5 + 0.5 * std::sin(phase + seconds * 2);
        const float size = static_cast<float>(scale(foreground_star ? 6 : 3, dpi) * (0.86 + 0.29 * depth));
        const float intensity = static_cast<float>(std::min(1.0, visibility * (0.24 + 0.30 * ((depth + 1) / 2) + 0.13 * twinkle)
            + 0.46 * flash));
        lights.push_back({project(angle), project(angle - 0.19), project(angle - 0.09), size, intensity, foreground_star,
            sky_color(index % 11 == 0, std::fmod(phase * 0.73, 1.0))});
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
        const float drift = static_cast<float>((0.25 + std::sin(seconds * (0.95 + 0.36 * gate) + phase))
            * scale(7, dpi));
        const float float_along = static_cast<float>(std::clamp(along
            + std::sin(seconds * 0.63 + phase * 1.7) * 0.035, 0.0, 1.0));
        const float x = index % 7 == 0 ? left - drift : index % 7 == 1 ? right + drift
            : static_cast<float>(offset.x + inset + float_along * (sky_width - 2 * inset));
        if (index % 7 >= 2 && (x < left - inset * 2 || x > width + inset * 2)) continue;
        const float y = index % 7 < 2 ? std::lerp(top + inset, bottom - inset, float_along)
            : index % 2 == 0 ? top - drift : bottom + drift;
        const D2D1_POINT_2F center{x, y};
        lights.push_back({center, center, center, static_cast<float>(scale(3, dpi) + 1.9 * flutter),
            shimmer, false, StarColor::violet});
    }
    renderer.draw(dc, frame, lights);
}
void resize_stars(HDC dc, int from, int to, int height, int dpi, double time, unsigned seed) {
    if (time >= resize_duration || !height || from == to) return;
    const double progress = time / resize_duration;
    const double ease = progress * progress * (3 - 2 * progress);
    const double focus = to > from ? to : from;
    unsigned random = seed;
    const auto unit = [&] {
        random = random * 1664525u + 1013904223u;
        return static_cast<double>(random >> 8) / 16777216.0;
    };
    for (int i = 0; i < 30; ++i) {
        const double position = unit();
        const double flight = unit();
        const double phase = unit();
        if (phase < progress * 0.63) continue;
        const double spread = to > from ? 1 - ease : ease;
        const double angle = flight * 6.283;
        const double scatter = scale(22, dpi) * spread * (0.38 + 0.62 * phase);
        const int x = static_cast<int>(std::lround(focus + std::cos(angle) * scatter));
        const int y = static_cast<int>(position * (height - 8) + std::sin(angle) * scatter) + 4;
        const double flash = 0.48 + 0.52 * std::sin(time / 95 + phase * 6.283);
        white_spark(dc, x, y, dpi, std::clamp(flash, 0.0, 1.0), i % 12 == 0);
    }
}
// 熔线：分隔线上缓缓流过的一道赤金高光。它是"输入还活着"的信号——只在你敲键后的
// 一小段时间里亮，松手就暗下去，所以静止时既不抢眼也不烧 CPU。
void seam_flow(HDC dc, RECT frame, int seam, int dpi, double seconds, double strength,
    COLORREF base, const SkinGlow& glow) {
    const int left = scale(3, dpi), right = static_cast<int>(frame.right) - scale(3, dpi);
    const int span = right - left;
    if (span < 40) return;
    const int head = left + static_cast<int>((0.5 - 0.5 * std::cos(seconds * 0.9)) * span);
    const int trail = std::max(16, scale(54, dpi));
    const int band = std::max(1, scale(1, dpi));
    for (int step = 0; step < trail; ++step) {
        const int x = head - step;
        if (x < left) break;
        const double fade = 1.0 - double(step) / trail;
        const double amount = fade * fade;
        const auto hot = mix(base, glow.hot, strength * (0.30 + 0.62 * fade));
        const auto warm = mix(base, glow.a, strength * (0.26 + 0.52 * fade));
        fill(dc, {x, seam - band, x + 1, seam}, mix(warm, hot, 0.25 + amount * 0.6));
        fill(dc, {x, seam, x + 1, seam + band + 1}, mix(warm, hot, amount));
        fill(dc, {x, seam - 2 * band, x + 1, seam - band}, mix(base, hot, amount * 0.34));
        fill(dc, {x, seam + band + 1, x + 1, seam + 2 * band + 1}, mix(base, warm, amount * 0.30));
    }
    // 头部一小簇飞散的火星，像刚浇下去的铅液溅起来。
    unsigned random = 0x51ed2fu;
    for (int i = 0; i < 9; ++i) {
        const double along = random_unit(random);
        const double rise = random_unit(random) * (0.75 + 0.25 * std::sin(seconds * 2 + i));
        const double phase = random_unit(random);
        const int x = head - static_cast<int>(along * scale(15, dpi));
        const int y = seam - static_cast<int>(rise * scale(8, dpi));
        const int dot = std::max(1, scale(phase > 0.82 ? 2 : 1, dpi));
        fill(dc, {x, y, x + dot, y + dot}, mix(base, glow.hot, strength * (0.26 + 0.58 * (1 - rise))));
    }
    // 熔线走过的尾巴上，两滴铅液顺着版面滴下来（滴到一半就看不见了）。
    for (int i = 0; i < 2; ++i) {
        const double slot = std::fmod(seconds * 0.55 + i * 0.5, 1.0);
        const int dx = head - static_cast<int>(scale(30 + 40 * i, dpi));
        if (dx < left || dx > right) continue;
        const double fall = slot * slot;
        const int drop = scale(2, dpi);
        const int dy = seam + static_cast<int>(fall * scale(26, dpi));
        const COLORREF liquid = mix(base, mix(glow.c, glow.hot, 0.35), strength * (1.0 - slot) * 0.9);
        fill(dc, {dx, dy, dx + drop, dy + drop + static_cast<int>(fall * drop)}, liquid);
    }
}


// ── 落款：右下角砸下一枚朱印。整块面板的"是谁做的"，也是上屏那一刻的句号。
void seal_stamp(HDC dc, POINT corner, int dpi, double t, const SkinGlow& glow) {
    // 落款落在文末：corner 是候选行最后一个字的右下角。
    if (t <= 0 || t >= 1) return;
    const double press = std::clamp(t / 0.20, 0.0, 1.0);
    const double ease = 1 - std::pow(1 - press, 3);
    const double fade = t < 0.74 ? 1.0 : 1.0 - (t - 0.74) / 0.26;
    const int size = static_cast<int>(scale(27, dpi) * (1.30 - 0.30 * ease));
    RECT stamp{corner.x - size, corner.y - size, corner.x, corner.y};
    if (size < 8) return;
    const COLORREF ink = mix(RGB(158, 38, 30), glow.c, 0.22);
    const int thin = std::max(1, scale(1, dpi));
    const int heavy = std::max(2, scale(2, dpi));
    // 印面：整块压上去的朱色，靠边更亮，像刚按下去的印泥还在渗。
    fill(dc, stamp, mix(glow.deep, ink, 0.86 * fade));
    const COLORREF edge = mix(glow.deep, mix(ink, glow.hot, 0.55), fade);
    fill(dc, {stamp.left, stamp.top, stamp.right, stamp.top + heavy}, edge);
    fill(dc, {stamp.left, stamp.bottom - heavy, stamp.right, stamp.bottom}, edge);
    fill(dc, {stamp.left, stamp.top, stamp.left + heavy, stamp.bottom}, edge);
    fill(dc, {stamp.right - heavy, stamp.top, stamp.right, stamp.bottom}, edge);
    // 印面里刻出来的界格：两道竖、一道横，远看就是一方篆印。
    const COLORREF carve = mix(glow.deep, mix(ink, glow.hot, 0.30), 0.55 * fade);
    const int third = size / 3;
    fill(dc, {stamp.left + third, stamp.top + heavy, stamp.left + third + thin, stamp.bottom - heavy}, carve);
    fill(dc, {stamp.right - third - thin, stamp.top + heavy, stamp.right - third, stamp.bottom - heavy}, carve);
    const int row = stamp.top + size / 2;
    fill(dc, {stamp.left + heavy, row, stamp.right - heavy, row + thin}, carve);
    // 边缘一圈很淡的热晕（只在按住的那一下）。
    if (t < 0.35) {
        const int bloom = std::max(1, scale(2, dpi));
        const double heat = (0.35 - t) / 0.35;
        const COLORREF halo = mix(glow.deep, glow.hot, 0.42 * heat * fade);
        fill(dc, {stamp.left - bloom, stamp.top - bloom, stamp.right + bloom, stamp.top}, halo);
        fill(dc, {stamp.left - bloom, stamp.bottom, stamp.right + bloom, stamp.bottom + bloom}, halo);
        fill(dc, {stamp.left - bloom, stamp.top, stamp.left, stamp.bottom}, halo);
        fill(dc, {stamp.right, stamp.top, stamp.right + bloom, stamp.bottom}, halo);
    }
}

// ── 巡边：敲一下，一点亮光绕着版框跑完一整圈，像有人提着灯巡视这块版。
POINT border_point(const RECT& frame, int radius, double s) {
    const double left = frame.left, top = frame.top, right = frame.right, bottom = frame.bottom;
    const double r = std::max(0.0, double(radius));
    const double straight_x = std::max(0.0, right - left - 2 * r);
    const double straight_y = std::max(0.0, bottom - top - 2 * r);
    const double arc = 1.5707963267948966 * r;
    double walk = s;
    // 上沿 →
    if (walk <= straight_x) return POINT{static_cast<LONG>(left + r + walk), static_cast<LONG>(top)};
    walk -= straight_x;
    // 右上角弧
    if (walk <= arc) {
        const double a = -1.5707963267948966 + walk / std::max(1.0, r);
        return POINT{static_cast<LONG>(right - r + r * std::cos(a)), static_cast<LONG>(top + r + r * std::sin(a))};
    }
    walk -= arc;
    // 右沿 ↓
    if (walk <= straight_y) return POINT{static_cast<LONG>(right), static_cast<LONG>(top + r + walk)};
    walk -= straight_y;
    // 右下角弧
    if (walk <= arc) {
        const double a = walk / std::max(1.0, r);
        return POINT{static_cast<LONG>(right - r + r * std::cos(a)), static_cast<LONG>(bottom - r + r * std::sin(a))};
    }
    walk -= arc;
    // 下沿 ←
    if (walk <= straight_x) return POINT{static_cast<LONG>(right - r - walk), static_cast<LONG>(bottom)};
    walk -= straight_x;
    if (walk <= arc) {
        const double a = 1.5707963267948966 + walk / std::max(1.0, r);
        return POINT{static_cast<LONG>(left + r + r * std::cos(a)), static_cast<LONG>(bottom - r + r * std::sin(a))};
    }
    walk -= arc;
    // 左沿 ↑
    if (walk <= straight_y) return POINT{static_cast<LONG>(left), static_cast<LONG>(bottom - r - walk)};
    walk -= straight_y;
    if (walk <= arc) {
        const double a = 3.1415926535897932 + walk / std::max(1.0, r);
        return POINT{static_cast<LONG>(left + r + r * std::cos(a)), static_cast<LONG>(top + r + r * std::sin(a))};
    }
    return POINT{static_cast<LONG>(left + r), static_cast<LONG>(top)};
}

void runner(HDC dc, RECT frame, int radius, int dpi, double t, const SkinGlow& glow) {
    if (t <= 0 || t >= 1) return;
    // 亮珠走在版框内侧：黄铜框本身已经很亮，珠子压在框上会看不见。
    InflateRect(&frame, -std::max(1, scale(4, dpi)), -std::max(1, scale(4, dpi)));
    const double r = std::max(0.0, double(radius));
    const double perimeter = 2 * std::max(0.0, double(frame.right - frame.left) - 2 * r)
        + 2 * std::max(0.0, double(frame.bottom - frame.top) - 2 * r) + 2 * 3.1415926535897932 * r;
    if (perimeter < 24) return;
    const double head = std::fmod(t * perimeter, perimeter);
    const double fade = std::sin(t * 3.141592653589793);
    const double tail = std::max(24.0, double(scale(340, dpi)));  // 拖着光尾，像烙铁沿框走一圈
    const int step = std::max(1, scale(2, dpi));
    const int core = std::max(1, scale(2, dpi));
    for (double back = 0; back < tail; back += step) {
        double s_pos = head - back;
        if (s_pos < 0) s_pos += perimeter;
        const double k = 1.0 - back / tail;                  // 头 1 尾 0
        const double a = fade * k * k * k;
        if (a < 0.02) continue;
        const POINT p = border_point(frame, radius, s_pos);
        const COLORREF color = mix(glow.deep, mix(glow.a, glow.hot, k), a);
        const int size = core + (k > 0.85 ? std::max(1, scale(1, dpi)) : 0);
        fill(dc, {p.x - size / 2, p.y - size / 2, p.x - size / 2 + size, p.y - size / 2 + size}, color);
    }
    // 头部再压一颗白热核 + 两层外晕
    const POINT tip = border_point(frame, radius, head);
    for (int i = 2; i >= 0; --i) {
        const int halo = std::max(2, scale(4 + i * 3, dpi));
        fill(dc, {tip.x - halo / 2, tip.y - halo / 2, tip.x - halo / 2 + halo, tip.y - halo / 2 + halo},
            mix(glow.deep, mix(glow.a, glow.hot, 0.75), fade * (0.16 + 0.12 * (2 - i))));
    }
    const int dot = std::max(2, scale(3, dpi));
    fill(dc, {tip.x - dot / 2, tip.y - dot / 2, tip.x - dot / 2 + dot, tip.y - dot / 2 + dot},
        mix(glow.deep, glow.hot, fade));
}

constexpr ULONGLONG pour_duration_ms = 760;

void pour(HDC dc, RECT bounds, int dpi, double t, const SkinGlow& glow) {
    // 浇铸：一炉熔液从左边斜着漫过整块版面，前沿是发白的液面，后面拖着冷却中的暗橘。
    // 面板是 32 位 DIB，所以直接拼一张二维的预乘图，一次 AlphaBlend 贴上去。
    const int width = static_cast<int>(bounds.right - bounds.left);
    const int height = static_cast<int>(bounds.bottom - bounds.top);
    if (width < 16 || height < 8 || t <= 0 || t >= 1) return;
    const int band = std::max(14, scale(230, dpi));
    const double strength = std::sin(t * 3.141592653589793);
    // 已经浇到的地方就是从左边一路铺到液面；液面最亮，往左慢慢冷下去。
    const int head = static_cast<int>(bounds.left + t * (width + band));
    const int left = static_cast<int>(bounds.left);
    const int right = std::min(static_cast<int>(bounds.right), head);
    if (right - left < 2) return;
    const int span_w = right - left;
    const double decay = std::max(8.0, double(band) * 0.42);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = span_w;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    HDC source = CreateCompatibleDC(dc);
    if (!source) return;
    void* pixels{};
    if (HBITMAP sheet = CreateDIBSection(source, &info, DIB_RGB_COLORS, &pixels, nullptr, 0)) {
        const auto old = SelectObject(source, sheet);
        auto* row = static_cast<DWORD*>(pixels);
        const double edge = std::max(2.0, height * 0.06); // 上下留有液体的张角
        for (int y = 0; y < height; ++y) {
            const double fy = double(y);
            const double wall = std::min(1.0, std::min(fy, height - 1 - fy) / edge);
            const double pool = std::pow(wall, 0.55);
            // 液面不是一条直边：上下一排排地起伏，像真的在流。
            const double wob = (std::sin(fy * 0.055 + t * 7.0) * 0.6
                + std::sin(fy * 0.017 - t * 3.3) * 0.4) * scale(7, dpi) * (0.35 + 0.65 * strength);
            const double front = double(head) + wob;
            const COLORREF cool = mix(glow.c, glow.deep, 0.55);
            for (int x = 0; x < span_w; ++x) {
                const double dist = front - double(left + x);
                if (dist < 0) { row[y * span_w + x] = 0; continue; }
                const double k = std::exp(-dist / decay);          // 液面 1，后面 0
                double alpha = (0.05 + 0.42 * k) * strength * pool;
                if (dist < scale(3, dpi)) alpha += 0.22 * strength * pool;  // 液面那道白边
                alpha = std::min(0.55, std::max(0.0, alpha));
                const DWORD a = static_cast<DWORD>(255 * alpha);
                const COLORREF molten = mix(cool, glow.hot, std::pow(k, 2.2));
                row[y * span_w + x] = (a << 24) | ((GetRValue(molten) * a / 255) << 16)
                    | ((GetGValue(molten) * a / 255) << 8) | (GetBValue(molten) * a / 255);
            }
        }
        AlphaBlend(dc, left, bounds.top, span_w, height, source, 0, 0, span_w, height,
            BLENDFUNCTION{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
        // 液面顶上溅出来的火星：跟着浇铸的头一起往前跑。
        unsigned random = 0x2f9e1du;
        for (int i = 0; i < 10; ++i) {
            const double along = random_unit(random);
            const double up = random_unit(random);
            const double life = std::fmod(along + t * 2.2, 1.0);
            const int px = head - static_cast<int>(life * band * 0.85);
            const int py = bounds.top + static_cast<int>((0.15 + 0.85 * up) * height
                - std::sin(life * 3.141592653589793) * scale(9, dpi));
            if (px <= bounds.left + 1 || px >= bounds.right - 2 || py <= bounds.top + 1) continue;
            const int dot = std::max(1, scale(up > 0.8 ? 2 : 1, dpi));
            const COLORREF spark = mix(glow.c, glow.hot, 0.45 + 0.5 * up);
            fill(dc, {px - dot, py - dot, px + dot, py + dot}, mix(glow.deep, spark, 0.30 * strength));
            fill(dc, {px, py, px + dot, py + dot}, mix(glow.deep, spark, strength * (0.4 + 0.6 * up)));
        }
        SelectObject(source, old);
        DeleteObject(sheet);
    }
    DeleteDC(source);
}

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
// 乱码解码（decode 模块）：把词按 UTF-8 编码、再当 GBK 读回来——这就是真实世界里
// 「锟斤拷」「鏂囨湰」那种乱码的来历。敲键后每个候选先以它自己的乱码出现，
// 再从左到右逐字「解码」成正确的汉字。返回已解出的字数（其余用乱码补齐）。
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
struct Decoding {
    size_t revealed = 0;       // 已解码的前缀长度
    std::wstring garbage;      // 尚未解码部分的乱码
};
Decoding decoding_of(const std::wstring& word, size_t index, double elapsed_ms, unsigned seed) {
    Decoding out;
    const size_t length = word.size();
    out.revealed = length;
    if (elapsed_ms < 0 || length == 0) return out;
    const double begin = 30.0 + 22.0 * index;
    const double step = std::min(34.0, 170.0 / double(length));
    if (elapsed_ms >= begin + step * length) return out;
    out.revealed = elapsed_ms < begin ? 0 : std::min(length, static_cast<size_t>((elapsed_ms - begin) / step));
    static const wchar_t classic[] = L"锟斤拷烫屯";
    const std::wstring junk = mojibake_of(word);
    const unsigned flicker = static_cast<unsigned>(elapsed_ms / 48) * 2654435761u ^ seed ^ static_cast<unsigned>(index * 40503u);
    for (size_t i = out.revealed; i < length; ++i) {
        const unsigned roll = (flicker >> ((i * 5) % 27)) + static_cast<unsigned>(i) * 7919u;
        // 多数时候是这个词自己的乱码，偶尔闪过一下经典的锟斤拷烫烫烫。
        if (!junk.empty() && roll % 5 != 0) out.garbage.push_back(junk[(i + roll / 5) % junk.size()]);
        else out.garbage.push_back(classic[roll % 5]);
    }
    return out;
}
}

namespace {
constexpr double exit_duration_ms = 470;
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

void exit_particles(HDC dc, RECT panel, int dpi, double elapsed, unsigned seed, StarRenderer& renderer) {
    const double time = std::clamp(elapsed / exit_duration_ms, 0.0, 1.0);
    const double travel = 1 - (1 - time) * (1 - time);
    const int width = panel.right, height = panel.bottom;
    const int inset = scale(3, dpi);
    const int count = std::clamp(MulDiv(width, 96, dpi) / 4, 35, 108);
    std::vector<ParticleLight> particles;
    particles.reserve(count);
    for (int i = 0; i < count; ++i) {
        const double along = random_unit(seed);
        const double speed = 0.35 + 0.65 * random_unit(seed);
        const double tangent = random_unit(seed) - 0.5;
        const bool vertical = i % 7 == 0 || i % 7 == 1;
        const double direction = i % 2 ? 1 : -1;
        const float x = static_cast<float>(vertical ? (direction > 0 ? width - inset : inset) : along * width);
        const float y = static_cast<float>(vertical ? along * height : (direction > 0 ? height - inset : inset));
        const auto point = [&](double phase) {
            const float drift = static_cast<float>(phase * scale(39, dpi) * speed);
            return D2D1::Point2F(x + drift * static_cast<float>(vertical ? direction : tangent),
                y + drift * static_cast<float>(vertical ? tangent : direction));
        };
        const float energy = static_cast<float>((0.48 + speed * 0.43) * (1 - time) * (1 - time));
        const float radius = static_cast<float>(scale(i % 9 == 0 ? 7 : 4, dpi) * (1 - time * 0.70));
        particles.push_back({point(travel), point(std::max(0.0, travel - 0.16)),
            point(std::max(0.0, travel - 0.08)), radius, energy, i % 9 == 0, StarColor::violet});
    }
    renderer.draw(dc, panel, particles);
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
    GdiCanvas(HDC dc, const std::vector<HBITMAP>& images, const std::vector<SIZE>& sizes)
        : dc_(dc), images_(images), sizes_(sizes) {}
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
    std::vector<int> states_;
    HBITMAP pixel_{};
    HDC pixel_dc_{};
    HGDIOBJ old_pixel_{};
    DWORD* bits_{};
};

double fx_seconds(ULONGLONG ms) { return double(ms) / 1000.0; }
}  // namespace

// 效果时钟。调试 / 对照截图：OPENIME_FX_AT=秒 —— 定格在最近一次事件之后这么多秒（绘制和停帧判断都用它）。
static double fx_clock(const FxHost& host, ULONGLONG ms);

struct FxHost {
    openime::fx::Runtime runtime;
    openime::fx::Painter painter;
    std::vector<std::string> presets;   // 装了哪些内置预设（fx_uses 查）
    std::vector<HBITMAP> images;
    std::vector<SIZE> sizes;
    bool active = false;
    double last_event = 0;              // 秒；OPENIME_FX_AT 定格用
    double freeze = -1;                 // OPENIME_FX_AT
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
    if (skin_.on("press")) plain.push_back("press.ring");
    if (skin_.on("embers")) plain.push_back("embers");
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
        // 老皮肤：主题辉光作为 glow_* 常量交给预设。
        doc = Json::make_object({{"glow_deep", hex(skin_.glow.deep)}, {"glow_a", hex(skin_.glow.a)},
            {"glow_b", hex(skin_.glow.b)}, {"glow_c", hex(skin_.glow.c)}, {"glow_hot", hex(skin_.glow.hot)},
            {"presets", Json::make_array(std::move(legacy))}});
    }
    host->presets.insert(host->presets.end(), plain.begin(), plain.end());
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
    default: break;
    }
    {
        const std::lock_guard<std::mutex> guard(fx_->lock);
        fx_->runtime.set_reduced_motion(!effects_enabled_);
        const double now = fx_seconds(frame_clock());
        fx_->last_event = now;
        fx_->runtime.dispatch(event, now);
    }
    fx_kick();
}

// 有动画就开计时器 2（和其它特效共用的那条节拍）；只在等空闲效果时，用一次性定时器 8 睡到那一刻。
void CandidatePopup::fx_kick() {
    if (!fx_ || !fx_->active || !window_) return;
    double wait;
    {
        const std::lock_guard<std::mutex> guard(fx_->lock);
        wait = fx_->runtime.next_frame(fx_clock(*fx_, frame_clock()));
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
    return fx_->freeze >= 0 || fx_->runtime.next_frame(seconds) != openime::fx::frame_interval;
}

void CandidatePopup::fx_paint(HDC dc, RECT frame, int layer, ULONGLONG now) const {
    if (!fx_ || !fx_->active || !effects_enabled_) return;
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
    fx_->runtime.set_layout(layout);
    fx_->runtime.advance(fx_clock(*fx_, now));
    GdiCanvas canvas(dc, fx_->images, fx_->sizes);
    fx_->painter.paint(fx_->runtime, static_cast<openime::fx::Layer>(layer), canvas, px, frame.left, frame.top);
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
    if (GpuStars::enabled() && !gpu_stars_) {
        gpu_stars_ = std::make_unique<GpuStars>();
        if (!gpu_stars_->warm_up()) gpu_stars_.reset();
    }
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
        paint_layers(dc, canvas, layers, image_, image_size_, -1, {}, {});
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
    if (!skin_.on("sonar") || !effects_enabled_ || !window_ || index < first_index_ ||
        index - first_index_ >= candidates_.size() || !pacer().start(window_, 6, kMidFrameMs)) return;
    const RECT box = candidates_[index - first_index_].bounds;
    sonar_echo_x_ = (box.left + box.right) / 2;
    sonar_echo_start_ = frame_clock();
    sonar_closing_ = closing;
    if (closing) {
        sonar_scan_until_ = 0;
        candidates_.clear();
        SetWindowLongPtrW(window_, GWL_EXSTYLE, GetWindowLongPtrW(window_, GWL_EXSTYLE) | WS_EX_TRANSPARENT);
    }
    InvalidateRect(window_, nullptr, FALSE);
}

void CandidatePopup::hide(bool animate) {
    if (animate && sonar_closing_) return;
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
    sonar_scan_start_ = sonar_scan_until_ = sonar_echo_start_ = 0;
    sonar_code_length_ = 0;
    sonar_closing_ = false;
    flow_start_ = flow_until_ = press_start_ = press_until_ = 0;
    fx_event(static_cast<int>(openime::fx::EventKind::close));
    fx_code_length_ = 0;
    if (window_) KillTimer(window_, 8);
    if (animate && window_ && !exit_started_ && !flashing_ && effects_enabled_ && skin_.on("orbit")
        && skin_.border_reveal_ms && !candidates_.empty() && pacer().start(window_, 4, kFastFrameMs)) {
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
    flights_.clear();
    arrivals_.clear();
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
    echo.star_seed_ = fresh_seed();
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
    shadow_buffer_.clear();
    if (stage_window_) paint_stage();
    if (window_) InvalidateRect(window_, nullptr, FALSE);
}

void CandidatePopup::show(const std::string& code, const std::vector<std::wstring>& words, size_t page,
    const std::wstring& hint) {
    if (stage_idle_) stage_idle_ = false;
    if (exit_started_ || flashing_ || sonar_closing_ || (ink_ && ink_->closing())) hide();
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
        window_ = create_candidate_window(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED,
            point.x, point.y, 0, 0, host_window_);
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
        if (!(skin_.border_reveal_ms && skin_.amount("stars", skin_.sparkles)) && !scene_skin()) start_fade();
    }
    update_effects(opening, code_changed);
    if (code_changed) {
        const bool shorter = code.size() < fx_code_length_;
        const double letters = std::abs(double(code.size()) - double(fx_code_length_));
        fx_event(static_cast<int>(shorter ? openime::fx::EventKind::backspace : openime::fx::EventKind::key), letters);
    }
    fx_code_length_ = code.size();
    if (!opening && page_ != previous_page)
        fx_event(static_cast<int>(openime::fx::EventKind::page), page_ > previous_page ? 1 : -1);
    if (skin_.on("sonar") && effects_enabled_ && !code.empty() &&
        (opening || code_changed || page_ != previous_page)) {
        const auto now = frame_clock();
        const int direction = page_ != previous_page && !code_changed
            ? (page_ > previous_page ? 1 : -1) : (code.size() < sonar_code_length_ ? -1 : 1);
        if (now >= sonar_scan_until_ || direction != sonar_direction_ || page_ != previous_page)
            sonar_scan_start_ = now;
        sonar_direction_ = direction;
        sonar_code_length_ = code.size();
        if (pacer().start(window_, 6, kMidFrameMs)) sonar_scan_until_ = now + 264;
    }
    const bool particle_panel = skin_.border_reveal_ms && skin_.amount("stars", skin_.sparkles);
    const bool candidate_row_disappeared = had_candidates && candidates_.empty() && height < layout_height_;
    if (!opening && effects_enabled_ && particle_panel && skin_.on("orbit") && candidate_row_disappeared)
        start_resize_echo();
    if (!opening && effects_enabled_ && particle_panel && layout_width_ && layout_width_ != width) {
        const auto now = frame_clock();
        const double previous = resize_started_ ? std::clamp(double(now - resize_started_) / resize_duration, 0.0, 1.0) : 1.0;
        const double ease = previous * previous * (3 - 2 * previous);
        effect_right_from_ = std::lerp(effect_right_from_, double(layout_width_), ease);
        resize_from_ = layout_width_;
        resize_seed_ = fresh_seed();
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
    BOOL enabled = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
    if (allow_effects_ && skin_.fade_ms && enabled && !high_contrast()) {
        if (pacer().start(window_, 1, kFadeFrameMs)) {
            fade_start_ = frame_clock();
            SetLayeredWindowAttributes(window_, 0, 96, LWA_ALPHA);
            return;
        }
    }
    SetLayeredWindowAttributes(window_, 0, 255, LWA_ALPHA);
}
void CandidatePopup::update_effects(bool opening, bool changed) {
    if (opening) {
        BOOL enabled = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
        effects_enabled_ = allow_effects_ && enabled && !high_contrast();
        star_seed_ = fresh_seed();
        fx_event(static_cast<int>(openime::fx::EventKind::open));
        if (skin_.border_reveal_ms && effects_enabled_) {
            border_start_ = frame_clock();
            if (skin_.amount("stars", skin_.sparkles)) make_star_field();
        }
    }
    if (!effects_enabled_) return;
    const auto now = frame_clock();
    if (skin_.on("patrol") && changed) { patrol_start_ = now; patrol_until_ = now + 1200; }
    if (skin_.on("seal") && changed) { seal_start_ = now; seal_until_ = now + 640; }
    // 撕裂：开屏和每次敲键各抖一下，信号接通的那一瞬。
    if (skin_.on("decode") && (opening || changed)) { decode_start_ = now; decode_until_ = now + 420; }
    if (skin_.on("glitch") && (opening || changed)) { glitch_start_ = now; glitch_until_ = now + (opening ? 340 : 230); }
    if (skin_.on("seam") && changed && now >= flow_until_) {
        flow_start_ = now;
        flow_until_ = now + 1500;
    }
    if (skin_.on("press") && changed && now >= press_until_) {
        press_start_ = now;
        press_until_ = now + pour_duration_ms;
    }
    if ((opening && border_start_) || flow_until_ > now || press_until_ > now
        || patrol_until_ > now || seal_until_ > now || glitch_until_ > now || decode_until_ > now)
        pacer().start(window_, 2, kSlowFrameMs);
}
void CandidatePopup::make_star_field() {
    unsigned random = star_seed_;
    const double duration = skin_.border_reveal_ms;
    constexpr int columns = 17;
    const int per_column = std::max(3, skin_.amount("stars", skin_.sparkles) * 2 / columns);
    arrivals_.clear();
    flights_.clear();

    flights_.reserve(columns * per_column);
    for (int column = 0; column < columns; ++column) {
        const double lane = column / double(columns - 1);
        const double jitter = (random_unit(random) - 0.5) * duration * 0.055;
        const double nominal = 22 + duration * reveal_sweep * lane + jitter;
        for (int index = 0; index < per_column; ++index) {
            StarFlight star{};
            const int side = (index + static_cast<int>(random_unit(random) * 4)) % 4;
            const double offset = random_unit(random);
            const double distance = 0.025 + random_unit(random) * 0.12;
            star.origin_x = side == 0 ? -distance : side == 1 ? 1 + distance : offset;
            star.origin_y = side == 2 ? -distance : side == 3 ? 1 + distance : offset;
            star.target_x = std::clamp(lane + (random_unit(random) - 0.5) * 0.045, 0.0, 1.0);
            star.target_y = index % 4 == 0 ? 0 : index % 4 == 1 ? 1 : 0.08 + random_unit(random) * 0.84;
            if (index % 4 == 0 || index % 4 == 1) {
                star.origin_x = -2; // Place these flights above or below their own landing column.
                star.origin_y = index % 4 == 0 ? -distance : 1 + distance;
            }
            star.arrival = std::max(34.0, nominal + duration * (0.015 + 0.095 * random_unit(random)));
            star.start = std::max(0.0, star.arrival - 145 - duration * (0.08 + 0.18 * random_unit(random)));
            star.phase = random_unit(random) * 6.283;
            star.large = random_unit(random) < 0.10;
            flights_.push_back(star);
        }

    }
    // Growth reaches each point from the nearest arriving stars, not from a shared column clock.
    arrivals_.reserve(deposit_columns * deposit_rows);
    for (int row = 0; row < deposit_rows; ++row) {
        const double y = row / double(deposit_rows - 1);
        for (int column = 0; column < deposit_columns; ++column) {
            const double x = column / double(deposit_columns - 1);
            double first_touch = reveal_delay + 3 * duration;
            for (const auto& star : flights_) {
                const double dx = (x - star.target_x) * 4.1;
                const double dy = (y - star.target_y) * 0.94;
                const double growth = std::hypot(dx, dy) * (190 + 0.31 * duration);
                first_touch = std::min(first_touch, star.arrival + growth);
            }
            arrivals_.push_back(first_touch);
        }
    }
    // Smooth the arrival field so overlapping deposits read as one soft front.
    constexpr int weights[]{1, 4, 6, 4, 1};
    std::vector<double> filtered(arrivals_.size());
    for (int pass = 0; pass < 4; ++pass) {
        for (int y = 0; y < deposit_rows; ++y) {
            for (int x = 0; x < deposit_columns; ++x) {
                double sum = 0;
                for (int offset = -2; offset <= 2; ++offset) {
                    const int px = std::clamp(x + (pass % 2 == 0 ? offset : 0), 0, deposit_columns - 1);
                    const int py = std::clamp(y + (pass % 2 != 0 ? offset : 0), 0, deposit_rows - 1);
                    sum += arrivals_[py * deposit_columns + px] * weights[offset + 2];
                }
                filtered[y * deposit_columns + x] = sum / 16;
            }
        }
        arrivals_.swap(filtered);
    }
}
namespace {
// Soundings are stored in chart coordinates so resizing preserves the same trench.
constexpr std::array<double, 25> trench_depth{
    .26,.22,.29,.25,.37,.33,.40,.39,.58,.88,.95,.89,.77,
    .80,.74,.46,.28,.31,.24,.51,.83,.76,.38,.32,.36
};

double survey_extent(size_t letters, ULONGLONG scan_until, ULONGLONG now) {
    const double remaining = scan_until > now ? std::min(1.0, (scan_until - now) / 264.0) : 0;
    const double sampled = std::min<size_t>(letters, 24) - remaining * remaining;
    return 1.0 - .9 * std::exp(-.16 * std::max(0.0, sampled));
}
}

void CandidatePopup::paint_sonar(HDC dc, RECT bounds, ULONGLONG now) const {
    const int left = bounds.left + scale(skin_.padding, dpi_);
    const int right = bounds.right - scale(skin_.padding, dpi_);
    const int rail = bounds.bottom - scale(12, dpi_);
    const int dot = std::max(1, scale(1, dpi_));
    const int step = std::max(1, scale(12, dpi_));
    if (left >= right) return;

    const auto colors = palette(skin_);
    const COLORREF trace = RGB(68, 230, 206);
    const COLORREF warm = RGB(255, 206, 125);
    fill(dc, {left, rail, right, rail + dot}, mix(colors.surface, colors.border, .35));
    const double trail = now < sonar_scan_until_ ? std::min(1.0, (sonar_scan_until_ - now) / 112.0) : 0;
    const bool echoing = sonar_echo_start_ && now - sonar_echo_start_ < sonar_echo_ms;
    const double age = echoing ? double(now - sonar_echo_start_) : 0;
    const int origin = std::clamp(sonar_echo_x_, left, right - 1);
    const auto radius_at = [&](int delay) {
        const double t = std::clamp((age - delay) / (sonar_echo_ms - delay), 0.0, 1.0);
        return step + static_cast<int>((right - left) * .73 * (1 - (1 - t) * (1 - t)));
    };
    const int first_radius = echoing ? radius_at(0) : 0;
    const int second_radius = echoing && age >= sonar_echo_delay_ms ? radius_at(sonar_echo_delay_ms) : 0;
    const double extent = effects_enabled_ ? survey_extent(sonar_code_length_, sonar_scan_until_, now) : 1.0;
    const int frontier = right - static_cast<int>((right - left) * extent);
    const int shelf = rail - scale(19, dpi_);
    const int relief = scale(14, dpi_);
    const auto previous_pen = SelectObject(dc, GetStockObject(DC_PEN));
    const int stride = std::max(2, scale(3, dpi_));
    for (int x = left; x <= right; x += stride) {
        const double u = (x - left) / double(right - left);
        const double sample = u * (trench_depth.size() - 1);
        const size_t i = std::min(static_cast<size_t>(sample), trench_depth.size() - 2);
        const double f = sample - i;
        const double slope = trench_depth[i + 1] - trench_depth[i];
        const double depth = trench_depth[i] + slope * f * f * (3 - 2 * f);
        const int y = shelf + static_cast<int>(relief * depth);
        if (x < frontier) {
            if ((x - left) / stride % 8 == 0) SetPixelV(dc, x, y, mix(colors.surface, trace, .36));
            continue;
        }
        const double distance = std::abs(x - origin);
        const double hit = echoing ? std::max(0.0, 1 - std::abs(distance - first_radius) / (step * 3.0)) : 0;
        const double glint = hit * std::min(1.0, .28 + 3 * std::abs(slope));
        const double sweep = trail * std::max(0.0, 1 - (x - frontier) / (step * 2.0));
        const COLORREF crest = mix(trace, RGB(239,255,247), glint);
        SetDCPenColor(dc, mix(colors.surface, crest, .15 + .48 * glint));
        MoveToEx(dc, x, y, nullptr);
        LineTo(dc, x, rail - dot);
        SetDCPenColor(dc, mix(colors.surface, crest, std::min(1.0, .48 + .52 * glint + .40 * sweep)));
        MoveToEx(dc, x, y, nullptr);
        LineTo(dc, std::min(right, x + stride), y);
        if (glint > .25) {
            MoveToEx(dc, x, y - static_cast<int>(scale(5, dpi_) * glint), nullptr);
            LineTo(dc, x, y + dot);
        }
    }
    SelectObject(dc, previous_pen);
    const double phase = ((now - sonar_scan_start_) % 264) / 264.0;
    const double head = sonar_direction_ > 0 ? phase : 1.0 - phase;
    for (int x = left, index = 0; x < right; x += step, ++index) {
        const double position = (x - left) / double(right - left);
        const double behind = (head - position) * sonar_direction_;
        const double light = behind >= 0.0 && behind < .27 ? trail * (1.0 - behind / .27) : 0;
        const int from_origin = std::abs(x - origin);
        const double wake = echoing ? std::max(0.0, 1.0 - std::abs(from_origin - first_radius) / (3.0 * step)) : 0;
        const double afterglow = second_radius
            ? std::max(0.0, 1.0 - std::abs(from_origin - second_radius) / (2.0 * step)) : 0;
        const double response = std::max(wake, .55 * afterglow) * (1 - age / sonar_echo_ms);
        const COLORREF ink = mix(colors.surface, mix(trace, warm, .65 * response),
            .22 + .78 * std::max(light, response));
        const int tick = (index % 4 == 0 ? 4 : 2) + static_cast<int>(2 * response);
        fill(dc, {x, rail - dot * tick, x + dot, rail + dot}, ink);
    }
    if (trail > 0) {
        const int x = left + static_cast<int>((right - left - dot) * head);
        fill(dc, {x, rail - 5 * dot, x + dot, rail + 3 * dot}, mix(colors.surface, trace, trail));
    }
    if (!echoing) return;
    const int center = sonar_closing_ ? (bounds.top + bounds.bottom) / 2 : rail - dot;
    const int depth = sonar_closing_ ? std::max(1L, (bounds.bottom - bounds.top) / 2 - scale(5, dpi_))
                                   : scale(6, dpi_);
    const int state = SaveDC(dc);
    if (!state) return;
    IntersectClipRect(dc, left, sonar_closing_ ? bounds.top : rail - depth, right, bounds.bottom);
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    const auto outline = [&](int rx, int ry, int width, COLORREF ink) {
        if (HPEN pen = CreatePen(PS_SOLID, width, ink)) {
            const auto previous = SelectObject(dc, pen);
            Ellipse(dc, origin - rx, center - ry, origin + rx + 1, center + ry + 1);
            SelectObject(dc, previous);
            DeleteObject(pen);
        }
    };
    for (int delay : {sonar_echo_delay_ms, 0}) {
        if (age < delay) continue;
        const double progress = (age - delay) / (sonar_echo_ms - delay);
        const double travel = 1 - (1 - progress) * (1 - progress);
        const int rx = delay ? second_radius : first_radius;
        const int ry = dot + static_cast<int>((depth - dot) * travel);
        const COLORREF hue = delay ? colors.border : trace;
        const double energy = (1 - progress) * (delay ? .72 : 1.0);
        outline(rx, ry, (delay ? 3 : 5) * dot, mix(colors.surface, hue, .25 * energy));
        outline(rx, ry, dot, mix(colors.surface, mix(hue, RGB(234, 255, 249), .40), energy));
    }
    const double flash = std::max(0.0, 1 - age / 115);
    const int reach = (2 + static_cast<int>(3 * flash)) * dot;
    const COLORREF beacon = mix(colors.surface, warm, .88 * (1 - age / sonar_echo_ms));
    for (int y = -reach; y <= reach; y += dot) {
        const int half = reach - std::abs(y);
        fill(dc, {origin - half, center + y, origin + half + dot, center + y + dot}, beacon);
    }
    if (flash > 0) {
        const int distance = 7 * dot + static_cast<int>((1 - flash) * 8 * dot);
        const COLORREF flare = mix(colors.surface, warm, flash);
        fill(dc, {origin - distance - 4 * dot, center, origin - distance, center + dot}, flare);
        fill(dc, {origin + distance, center, origin + distance + 4 * dot, center + dot}, flare);
        fill(dc, {origin, center - distance, origin + dot, center - distance + 3 * dot}, flare);
        fill(dc, {origin, center + distance - 3 * dot, origin + dot, center + distance}, flare);
    }
    RestoreDC(dc, state);
}

void CandidatePopup::paint(HDC dc, RECT bounds, int pass, ULONGLONG frame_time) const {
    const auto colors = palette(skin_);
    const bool decorative = !high_contrast();
    const bool reveal = decorative && skin_.border_reveal_ms > 0;
    const auto now = frame_time ? frame_time : frame_clock();
    const RECT frame = bounds;
    const bool background = pass != 2;
    const bool foreground = pass != 1;
    const bool glow = pass == 2 && decorative;
    if (background) {
    fill(dc, bounds, reveal ? colors.surface : colors.border);
    InflateRect(&bounds, -1, -1);
    round_box(dc, bounds, scale(2 * skin_.radius, dpi_), colors.surface);
    if (decorative && (!skin_.layers.empty() || skin_.amount("stars", skin_.sparkles)
            || (fx_ && fx_->painter.has_layer(openime::fx::Layer::base)))) {
        const int state = SaveDC(dc);
        if (state) {
            const int radius = scale(2 * skin_.radius, dpi_);
            auto clip = radius ? CreateRoundRectRgn(bounds.left, bounds.top, bounds.right, bounds.bottom, radius, radius)
                : CreateRectRgn(bounds.left, bounds.top, bounds.right, bounds.bottom);
            if (clip) {
                apply_clip(dc, clip);
                DeleteObject(clip);
                const double mist_seconds = skin_.on("mist") && effects_enabled_ && border_start_
                    ? double(now - border_start_) / 1000 : -1;
                const int survey_clip = skin_.on("sonar") && effects_enabled_ ? SaveDC(dc) : 0;
                if (survey_clip) {
                    const double extent = survey_extent(sonar_code_length_, sonar_scan_until_, now);
                    const int frontier = bounds.right - static_cast<int>((bounds.right - bounds.left) * extent);
                    IntersectClipRect(dc, frontier, bounds.top, bounds.right, bounds.bottom);
                }
                paint_layers(dc, bounds, skin_.layers, image_, image_size_, mist_seconds, effect_space_, effect_offset_);
                if (survey_clip) RestoreDC(dc, survey_clip);
                double pour_t = -1;
                if (skin_.on("press") && effects_enabled_ && now < press_until_)
                    pour_t = double(now - press_start_) / pour_duration_ms;
                if (const char* freeze = std::getenv("OPENIME_POUR_FREEZE"))  // 调试：定格浇铸的某一刻
                    pour_t = std::atof(freeze);
                if (pour_t >= 0) pour(dc, bounds, dpi_, pour_t, skin_.glow);
                fx_paint(dc, frame, static_cast<int>(openime::fx::Layer::base), now);
            }
            RestoreDC(dc, state);
        }
    }
    } else InflateRect(&bounds, -1, -1);
    if (reveal && foreground) {
        const double delay = glow ? 180.0 : 0.0;
        const double phase = border_start_ ? (double(now - border_start_) - delay) / skin_.border_reveal_ms : 2.0;
        if (glow) {
            const double time = border_start_ ? double(now - border_start_) : 0;
            particle_reveal(dc, frame, scale(skin_.radius, dpi_), dpi_, colors.border,
                time, skin_.border_reveal_ms, !effects_enabled_ || !border_start_, reveal_start(), flights_, arrivals_,
                star_renderer_, !skin_.on("orbit") || !effects_enabled_, skin_.glow);
            if (skin_.on("orbit") && effects_enabled_ && border_start_) {
                const double resize = resize_started_ ? std::clamp(double(now - resize_started_) / resize_duration, 0.0, 1.0) : 1.0;
                const double eased = resize * resize * (3 - 2 * resize);
                const float right = static_cast<float>(resize < 1 ? std::lerp(effect_right_from_, double(frame.right), eased)
                    : frame.right);
                orbit_stars(dc, frame, dpi_, time, skin_.border_reveal_ms, star_seed_, star_renderer_,
                    effect_space_, effect_offset_, right);
            }
        } else {
            reveal_border(dc, frame, scale(skin_.radius, dpi_), dpi_, colors.border, phase,
                effects_enabled_ ? skin_.amount("stars", skin_.sparkles) : 0, skin_.glow);
        }
    }
    const auto old_font = SelectObject(dc, font_ ? font_ : GetStockObject(DEFAULT_GUI_FONT));
    if (skin_.on("sonar") && decorative && background) paint_sonar(dc, bounds, now);
    if (sonar_closing_) {
        SelectObject(dc, old_font);
        return;
    }
    const int old_mode = SetBkMode(dc, TRANSPARENT);
    if (foreground) draw(dc, code_.c_str(), code_bounds_, colors.muted, text_flags);
    if (background && image_ && skin_.layers.empty() && !high_contrast()) {
        if (HDC source = CreateCompatibleDC(dc)) {
            const auto old = SelectObject(source, image_);
            AlphaBlend(dc, image_bounds_.left, image_bounds_.top, image_bounds_.right - image_bounds_.left,
                image_bounds_.bottom - image_bounds_.top, source, 0, 0, image_size_.cx, image_size_.cy,
                BLENDFUNCTION{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA});
            SelectObject(source, old);
            DeleteDC(source);
        }
    }
    if (foreground && !page_label_.empty() && !arrows_) {
        const int right = bounds.right + 1 - scale(skin_.padding, dpi_);
        draw(dc, page_label_.c_str(), {right - scale(32, dpi_), code_bounds_.top, right, code_bounds_.bottom},
            colors.muted, DT_SINGLELINE | DT_RIGHT | DT_VCENTER);
    }
    const bool split = skin_.on("orbit") && effects_enabled_ && border_start_;
    if (background && !candidates_.empty() && !split) {
        const int rule_y = code_bounds_.bottom + scale(skin_.gap, dpi_);
        fill(dc, {scale(skin_.padding, dpi_), rule_y, bounds.right + 1 - scale(skin_.padding, dpi_), rule_y + 1}, colors.border);
    }
    if (glow && split) {
        const int seam = std::clamp(static_cast<int>(code_bounds_.bottom) + scale(skin_.gap, dpi_),
            1, static_cast<int>(frame.bottom - 2));
        draw_cut(dc, frame, seam, dpi_, double(now - border_start_), skin_.border_reveal_ms,
            scale(skin_.radius, dpi_), star_seed_ ^ 0xb12eaul, star_renderer_, skin_.glow);
        if (skin_.on("seam") && effects_enabled_ && flow_until_ > now) {
            const double strength = std::min({1.0, double(now - flow_start_) / 160.0,
                double(flow_until_ - now) / 250.0});
            seam_flow(dc, frame, seam, dpi_, double(now - flow_start_) / 1000.0,
                strength, colors.border, skin_.glow);
        }
        double patrol_t = -1;
        if (skin_.on("patrol") && effects_enabled_ && now < patrol_until_)
            patrol_t = double(now - patrol_start_) / 1200.0;
        if (const char* freeze = std::getenv("OPENIME_PATROL_FREEZE"))  // 调试：定格巡边
            patrol_t = std::atof(freeze);
        if (patrol_t >= 0) runner(dc, frame, scale(skin_.radius, dpi_), dpi_, patrol_t, skin_.glow);
    }
    double seal_t = -1;
    if (skin_.on("seal") && effects_enabled_ && now < seal_until_)
        seal_t = double(now - seal_start_) / 640.0;
    if (const char* freeze = std::getenv("OPENIME_SEAL_FREEZE"))  // 调试：定格落款
        seal_t = std::atof(freeze);
    if (seal_t >= 0 && !candidates_.empty()) {
        // 落款贴在文末的右下角，放不下就整体往回收，不压最后一个词。
        const RECT& last = candidates_.back().bounds;
        const int widest = scale(37, dpi_);
        int x = last.right + scale(6, dpi_);
        int y = last.bottom + scale(2, dpi_);
        const int limit_x = bounds.right - scale(5, dpi_);
        const int limit_y = bounds.bottom - scale(2, dpi_);
        const int floor_y = bounds.top + widest + scale(2, dpi_);
        if (x > limit_x) x = limit_x;
        if (y > limit_y) y = limit_y;
        if (y < floor_y) y = floor_y;
        if (x - widest > bounds.left) seal_stamp(dc, POINT{x, y}, dpi_, seal_t, skin_.glow);
    }
    if (glow || pass == 0) fx_paint(dc, frame, static_cast<int>(openime::fx::Layer::glow), now);
    const int inset = scale(6, dpi_);
    const int badge_size = scale(19, dpi_);
    for (size_t i = 0; i < candidates_.size(); ++i) {
        const auto& choice = candidates_[i];
        const RECT box = choice.bounds;
        const bool first = i == focus_;   // 「选中」跟着键盘焦点走，方向键挪到哪里亮在哪里
        const bool hovered = !first && i == hover_;
        if (background && first) round_box(dc, box, scale(12, dpi_), colors.selected);
        // 鼠标悬停：同样的圆角底，换成弱一档的悬停色；序号圆片照画，和首选区分开。
        if (background && hovered) round_box(dc, box, scale(12, dpi_), colors.hover_fill());
        const int badge_y = box.top + (box.bottom - box.top - badge_size) / 2;
        const RECT badge{box.left + inset, badge_y, box.left + inset + badge_size, badge_y + badge_size};
        if (background && !first) round_box(dc, badge, scale(8, dpi_), colors.badge);
        if (!foreground) continue;
        const wchar_t number[] = {static_cast<wchar_t>(L'1' + i), L'\0'};
        draw(dc, number, badge, first ? colors.accent : colors.badge_text, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
        const RECT text{badge.right + inset, box.top, box.right - inset, box.bottom};
        double decode_ms = -1;
        if (skin_.on("decode") && effects_enabled_ && decode_start_ && now < decode_until_)
            decode_ms = double(now - decode_start_);
        if (const char* freeze = std::getenv("OPENIME_DECODE_FREEZE"))  // 调试：定格解码（毫秒）
            decode_ms = std::atof(freeze);
        const Decoding decoding = decoding_of(choice.word, i, decode_ms, star_seed_);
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
                draw(dc, shown.c_str(), outline, halo,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
            }
        }
        if (decoding.garbage.empty()) {
            draw(dc, choice.word.c_str(), text, first ? colors.accent : hovered ? colors.hover_ink() : colors.primary,
                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        } else {
            // 已解出的前缀用正常字色，后面还在乱码的部分用主题主色，像信号还没校验过。
            const std::wstring head = choice.word.substr(0, decoding.revealed);
            SIZE extent{};
            if (!head.empty()) {
                draw(dc, head.c_str(), text, first ? colors.accent : hovered ? colors.hover_ink() : colors.primary,
                    DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
                GetTextExtentPoint32W(dc, head.c_str(), static_cast<int>(head.size()), &extent);
            }
            RECT tail = text;
            tail.left += extent.cx;
            draw(dc, decoding.garbage.c_str(), tail, skin_.glow.a,
                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        }
    }
    if (foreground) fx_paint(dc, frame, static_cast<int>(openime::fx::Layer::front), now);
    paint_arrows(dc, pass, now);
    SetBkMode(dc, old_mode);
    SelectObject(dc, old_font);
}

bool CandidatePopup::can_page(int direction) const {
    return direction < 0 ? page_ > 0 : page_ + 1 < page_count_ || more_;
}

void CandidatePopup::paint_arrows(HDC dc, int pass, ULONGLONG now) const {
    if (!arrows_ || candidates_.empty()) return;
    const auto colors = palette(skin_);
    const bool background = pass != 2;
    const bool foreground = pass != 1;
    const bool glow = (pass == 2 || (pass == 0 && skin_.on("arrow_glow"))) && !high_contrast() && effects_enabled_
        && skin_.on("arrow_glow");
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
            round_box(dc, face, radius, pressing ? mix(colors.selected, colors.arrow_fill(), press) : colors.arrow_fill());
        }
        if (glow && (hovered || pressing)) {
            // 皮肤特效（modules 里写 arrow_glow）：悬停亮一圈辉光，点击迸一圈往外散的光环。
            RECT halo = box;
            InflateRect(&halo, px, px);
            ring(dc, halo, radius + px, px, mix(skin_.glow.a, skin_.glow.hot, hovered ? 0.30 : 0.0));
            if (pressing) {
                const int grow = static_cast<int>(std::lround(scale(8, dpi_) * press));
                RECT burst = box;
                InflateRect(&burst, grow, grow);
                ring(dc, burst, radius + grow, std::max(1, scale(2, dpi_) - static_cast<int>(press * px)),
                    mix(skin_.glow.hot, skin_.glow.c, press));
            }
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
            if (HDC source = CreateCompatibleDC(dc)) {
                const auto old = SelectObject(source, direction < 0 ? arrow_image_left_ : arrow_image_);
                AlphaBlend(dc, left, top, w, h, source, 0, 0, arrow_image_size_.cx, arrow_image_size_.cy,
                    BLENDFUNCTION{AC_SRC_OVER, 0, static_cast<BYTE>(enabled ? 255 : 90), AC_SRC_ALPHA});
                SelectObject(source, old);
                DeleteDC(source);
            }
            continue;
        }
        if (!foreground) continue;
        const COLORREF ink = enabled ? colors.arrow_ink() : mix(colors.arrow_ink(), colors.surface, 0.62);
        const int cx = (box.left + box.right) / 2 + nudge, cy = (box.top + box.bottom) / 2;
        const int half = scale(5, dpi_), reach = scale(3, dpi_);
        const POINT chevron[3]{{cx - direction * reach, cy - half}, {cx + direction * reach, cy},
                               {cx - direction * reach, cy + half}};
        LOGBRUSH brush{BS_SOLID, ink, 0};
        if (HPEN pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND,
                std::max(1, scale(2, dpi_)), &brush, 0, nullptr)) {
            const auto old = SelectObject(dc, pen);
            Polyline(dc, chevron, 3);
            SelectObject(dc, old);
            DeleteObject(pen);
        }
    }
}

int CandidatePopup::reveal_start() const {
    const LONG first = candidates_.empty() ? code_bounds_.right : candidates_.front().bounds.right;
    return static_cast<int>(first) + scale(5, dpi_);
}
namespace {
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
int parallel_lanes() {
    static const int lanes = std::clamp(static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)), 1, 8);
    return lanes;
}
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
// 赛博后期：直接在合成好的预乘 BGRA 帧上做，两张图层都画完以后才跑，所以对
// 别的模块零侵入。scanlines = CRT 扫描线 + 一道缓慢滚过的刷新光带；
// glitch = 敲键那一瞬的信号撕裂：横向错位的条带 + 红蓝通道分离 + 霓虹染色。
// 预乘格式下只要每个通道都不超过 alpha 就合法：变暗是乘系数（alpha 不动），
// 加光是加到通道上再把 alpha 抬到最亮通道。
struct CyberPost {
    DWORD* pixels = nullptr;
    int stride = 0, left = 0, top = 0, width = 0, height = 0, dpi = 96;
    bool scanlines = false, roll = false;
    double glitch = -1;          // 0..1，<0 表示不在撕裂窗口里
    unsigned seed = 0;
    ULONGLONG now = 0, glitch_age = 0;
    COLORREF tint_a{}, tint_b{}, tint_hot{};
};
inline DWORD add_light(DWORD pixel, double r, double g, double b) {
    const unsigned pr = std::min(255u, static_cast<unsigned>((pixel >> 16) & 255) + static_cast<unsigned>(r));
    const unsigned pg = std::min(255u, static_cast<unsigned>((pixel >> 8) & 255) + static_cast<unsigned>(g));
    const unsigned pb = std::min(255u, static_cast<unsigned>(pixel & 255) + static_cast<unsigned>(b));
    const unsigned pa = std::max(static_cast<unsigned>(pixel >> 24), brightest(pr, pg, pb));
    return (pa << 24) | (pr << 16) | (pg << 8) | pb;
}
void cyber_post(const CyberPost& post) {
    if (!post.pixels || post.width <= 0 || post.height <= 0) return;
    const int unit = std::max(1, scale(1, post.dpi));
    // 撕裂条带：每 45ms 换一组，看起来是信号在抖，而不是一帧一个样的雪花。
    struct Band { int y0, y1, shift; int tint; };
    Band bands[6]{};
    int band_count = 0;
    int split = 0;
    double strength = 0;
    if (post.glitch >= 0 && post.glitch < 1) {
        strength = std::pow(1.0 - post.glitch, 1.4);
        unsigned random = post.seed ^ static_cast<unsigned>((post.glitch_age / 45 + 1) * 2654435761u);
        const auto next = [&] {
            random ^= random << 13; random ^= random >> 17; random ^= random << 5;
            return random;
        };
        band_count = 3 + static_cast<int>(next() % 4);
        for (int i = 0; i < band_count; ++i) {
            const int h = scale(2 + static_cast<int>(next() % 11), post.dpi);
            const int y0 = static_cast<int>(next() % static_cast<unsigned>(std::max(1, post.height)));
            const int magnitude = scale(3 + static_cast<int>(next() % 13), post.dpi);
            const int shift = static_cast<int>(std::lround(magnitude * strength)) * ((next() & 1) ? 1 : -1);
            bands[i] = {y0, std::min(post.height, y0 + h), shift, static_cast<int>(next() % 3)};
        }
        split = std::max(post.glitch < 0.55 ? 1 : 0, static_cast<int>(std::lround(scale(4, post.dpi) * strength)));
    }
    // 刷新光带：4.2 秒从上到下扫一遍，带着一条极细的亮前沿。
    const double period = 4200.0;
    const double reach = std::max(6.0, post.height * 0.22);
    const double phase = std::fmod(double(post.now), period) / period;
    const double band_center = -reach + phase * (post.height + 2 * reach);
    const double tr = GetRValue(post.tint_b), tg = GetGValue(post.tint_b), tb = GetBValue(post.tint_b);
    parallel_for(post.height, parallel_lanes(), [&](int first, int end) {
        std::vector<DWORD> row(static_cast<size_t>(post.width));
        for (int y = first; y < end; ++y) {
            DWORD* line = post.pixels + static_cast<size_t>(y + post.top) * post.stride + post.left;
            const Band* band = nullptr;
            for (int i = 0; i < band_count; ++i)
                if (y >= bands[i].y0 && y < bands[i].y1) band = &bands[i];
            if (band || split) {
                std::copy(line, line + post.width, row.begin());
                const int shift = band ? band->shift : 0;
                const int spread = band ? split * 2 : split;
                const auto at = [&](int x) {
                    return row[static_cast<size_t>(std::clamp(x, 0, post.width - 1))];
                };
                for (int x = 0; x < post.width; ++x) {
                    const DWORD red = at(x - shift + spread), green = at(x - shift), blue = at(x - shift - spread);
                    const unsigned r = (red >> 16) & 255, g = (green >> 8) & 255, b = blue & 255;
                    const unsigned a = std::max({static_cast<unsigned>(red >> 24), static_cast<unsigned>(green >> 24),
                        static_cast<unsigned>(blue >> 24), r, g, b});
                    // 原像素是透明的（圆角外）就别让错位把东西拖出去。
                    if (!(row[static_cast<size_t>(x)] >> 24)) continue;
                    line[x] = (a << 24) | (r << 16) | (g << 8) | b;
                }
                if (band) {
                    const COLORREF tint = band->tint == 0 ? post.tint_a : band->tint == 1 ? post.tint_b : post.tint_hot;
                    const double k = 0.30 * strength;
                    for (int x = 0; x < post.width; ++x) {
                        if (!(line[x] >> 24)) continue;
                        line[x] = add_light(line[x], GetRValue(tint) * k, GetGValue(tint) * k, GetBValue(tint) * k);
                    }
                }
            }
            if (post.roll) {
                const double d = std::abs(y - band_center) / reach;
                if (d < 1) {
                    double k = 0.075 * (1 - d) * (1 - d);
                    if (y - band_center > 0 && y - band_center < unit) k += 0.16;   // 亮前沿
                    for (int x = 0; x < post.width; ++x) {
                        if ((line[x] >> 24) < 8) continue;
                        line[x] = add_light(line[x], tr * k, tg * k, tb * k);
                    }
                }
            }
            if (post.scanlines && (y / unit) % 3 == 2) {
                for (int x = 0; x < post.width; ++x) {
                    const DWORD p = line[x];
                    if ((p >> 24) < 8) continue;
                    const unsigned r = ((p >> 16) & 255) * 13 / 16, g = ((p >> 8) & 255) * 13 / 16, b = (p & 255) * 13 / 16;
                    line[x] = (p & 0xFF000000u) | (r << 16) | (g << 8) | b;
                }
            }
        }
    });
}
// side 交给线程池，here 在调用线程上做，两件都做完才返回（here 里可以放只能在本线程用的东西，比如 D2D）。
void CALLBACK side_work(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) {
    (*static_cast<const std::function<void()>*>(context))();
}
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
}

CandidatePopup::FrameSurface::~FrameSurface() {
    if (original) SelectObject(dc, original);
    if (bitmap) DeleteObject(bitmap);
    if (dc) DeleteDC(dc);
}

bool CandidatePopup::FrameSurface::ensure(int w, int h) {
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
bool CandidatePopup::present(const RECT* frame) {
    RECT screen{};
    if (frame) screen = *frame;
    else GetWindowRect(window_, &screen);
    const int w = screen.right - screen.left, h = screen.bottom - screen.top;
    if (w <= 0 || h <= 0) return false;
    auto& base = base_frame_;
    auto& ink = ink_frame_;
    if (!base.ensure(w, h) || !ink.ensure(w, h)) return false;
    std::fill_n(ink.pixels, static_cast<size_t>(w) * h, DWORD{});
    const bool full = !effects_enabled_ || !border_start_;
    const bool split = skin_.on("orbit") && !full;
    const double panel_opacity = high_contrast() ? 1.0
        : (skin_.opacity >= 0 ? skin_.opacity / 100.0 : (skin_.on("orbit") ? 0.91 : 0.68));
    const auto frame_time = frame_clock();
    const double time = border_start_ ? double(frame_time - border_start_) : 0;
    const int left = margin_left_, top = margin_top_;
    const int panel_height = h - top - margin_bottom_;
    const int panel_ceiling = w - left - margin_right_;
    if (panel_height <= 0 || panel_ceiling <= 0) return false;
    RECT panel{0, 0, std::min(panel_ceiling, layout_width_ ? layout_width_ : panel_ceiling), panel_height};
    SetViewportOrgEx(base.dc, left, top, nullptr);
    SetViewportOrgEx(ink.dc, left, top, nullptr);
    if (exit_started_) {
        exit_particles(ink.dc, panel, dpi_, double(frame_time - exit_started_), star_seed_, star_renderer_);
        GdiFlush();
        for (size_t index = 0; index < static_cast<size_t>(w) * h; ++index) {
            const DWORD rgb = ink.pixels[index] & 0xFFFFFF;
            const DWORD alpha = brightest((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
            base.pixels[index] = rgb | (alpha << 24);
        }
        POINT position{screen.left, screen.top}, source{};
        SIZE size{w, h};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        return UpdateLayeredWindow(window_, nullptr, &position, &size, base.dc, &source, 0, &blend, ULW_ALPHA);
    }
    // 底板和光层画在两张独立的位图上，互不依赖：底板交给线程池，光层（星光要用 D2D）留在本线程，同时画。
    const double resize_time = resize_started_ ? double(frame_time - resize_started_) : resize_duration;
    if (GpuStars::enabled() && !gpu_stars_) gpu_stars_ = std::make_unique<GpuStars>();
    // 显卡路径：光层照常用 GDI 画，星光先记下来，画完再交给显卡一次画完、加回光层。
    // 星光是加上去的光，晚于文字、描边叠上去，肉眼看不出差别。
    const bool gpu = gpu_stars_ && gpu_stars_->begin(w, h, star_renderer_);
    star_batches_.clear();
    run_beside([&] {
        paint(base.dc, panel, 1, frame_time);
        GdiFlush();   // GDI 按线程攒批，各自线程交账
    }, [&] {
        if (gpu) star_renderer_.record(&star_batches_, gpu_stars_.get());
        paint(ink.dc, panel, 2, frame_time);
        star_renderer_.record(nullptr);
        if (resize_time < resize_duration && (!resize_echo_ || !resize_echo_->window_))
            resize_stars(ink.dc, resize_from_, panel.right, panel_height, dpi_, resize_time, resize_seed_);
        GdiFlush();
    });
    if (gpu) {
        RECT touched{};
        if (gpu_stars_->finish(star_light_, touched)) {
            const int span = touched.right - touched.left;
            parallel_for(touched.bottom - touched.top, parallel_lanes(), [&](int first, int end) {
                for (int y = touched.top + first; y < touched.top + end; ++y) {
                    const DWORD* light = star_light_.data() + static_cast<size_t>(y) * w + touched.left;
                    DWORD* out = ink.pixels + static_cast<size_t>(y) * w + touched.left;
                    for (int x = 0; x < span; ++x) {
                        if (!light[x]) continue;
                        const auto add = [&](unsigned shift) {
                            return std::min<DWORD>(255, ((out[x] >> shift) & 255) + ((light[x] >> shift) & 255)) << shift;
                        };
                        out[x] = add(16) | add(8) | add(0);
                    }
                }
            });
        } else {
            // 显卡这一帧没画成：按记下的批次走软件路径补画，画面不缺星光。
            for (const auto& batch : star_batches_) {
                POINT previous{};
                SetViewportOrgEx(ink.dc, batch.origin.x, batch.origin.y, &previous);
                star_renderer_.draw(ink.dc, batch.frame, batch.lights);
                SetViewportOrgEx(ink.dc, previous.x, previous.y, nullptr);
            }
            GdiFlush();
        }
    }
    const int panel_width = static_cast<int>(panel.right);
    const double width_span = std::max(1, panel_width - 1);
    const double start = std::clamp(reveal_start() / width_span, 0.0, 1.0);
    const int radius = std::min({scale(skin_.radius, dpi_), panel_width / 2, panel_height / 2});
    const int seam = std::clamp(static_cast<int>(code_bounds_.bottom) + scale(skin_.gap, dpi_), 1, std::max(1, panel_height - 2));
    if (left || top || margin_right_ || margin_bottom_) {
        const int shadow_radius = std::clamp(scale(3, dpi_), 2, 5);
        const int inset = radius + shadow_radius + 1;
        const RECT interior{left + inset, top + inset,
            left + panel_width - inset, top + panel_height - inset};
        scatter_particle_shadow(ink.pixels, w, h, interior, shadow_radius, shadow_buffer_);
    }
    const int halo_reach = std::max(1, scale(13, dpi_));
    const bool background_ready = full || time >= (split ? 420 : skin_.border_reveal_ms + 790);
    const int initial_width = reveal_start();
    const double early_reach = scale(15, dpi_) + std::min(1.0, time / 140.0) * scale(11, dpi_);
    // 每列不变的量先算好，再按行扫：像素在内存里是按行排的，按列扫每一步都跨一整行，缓存全废。
    column_scratch_.resize(static_cast<size_t>(w));
    for (int col = 0; col < w; ++col) {
        const int x = col - left;
        auto& column = column_scratch_[static_cast<size_t>(col)];
        column.cut_opening = split ? cut_opening(x / width_span, time, skin_.border_reveal_ms) : -1;
        column.border_ready = split ? cut_edge(column.cut_opening, 0.94) : 0;
        column.hit_top = column.hit_bottom = 0;
        if (handler_) {
            for (const auto& choice : candidates_) {
                if (x >= choice.bounds.left && x < choice.bounds.right) {
                    column.hit_top = choice.bounds.top;
                    column.hit_bottom = choice.bounds.bottom;
                    break;
                }
            }
        }
        column.resize_opacity = 1.0;
        if (resize_time < resize_duration && panel.right > resize_from_ && x >= resize_from_) {
            const double along = (x - resize_from_) / double(panel.right - resize_from_);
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
    const bool has_shadow = left || top;
    // 逐像素合成：每个像素只读两张图、只写自己，按行切给几个线程，结果和逐行做完全一样。
    parallel_for(h, parallel_lanes(), [&](int first_row, int end_row) {
    for (int row = first_row; row < end_row; ++row) {
        const int y = row - top;
        for (int col = 0; col < w; ++col) {
            const int x = col - left;
            const auto& column = column_scratch_[static_cast<size_t>(col)];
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
            if (!inside && !(fg & 0xFFFFFF) && beyond_halo && !(has_shadow && shadow_buffer_[index])) {
                base.pixels[index] = (y >= column.hit_top && y < column.hit_bottom ? 1u : 0u) << 24;
                continue;
            }
            const unsigned b = fg & 255, g = (fg >> 8) & 255, r = (fg >> 16) & 255;
            unsigned alpha = brightest(r, g, b);
            unsigned beneath = 0;
            if (inside && background_ready && resize_opacity == 1.0) {
                beneath = settled[alpha];
            } else if (inside) {
                double deposited = background_ready || split ? 1 : reveal_at(x / width_span, y / double(std::max(1, panel_height - 1)),
                    time, skin_.border_reveal_ms, start, arrivals_);
                if (split && !background_ready) {
                    const double distance = y < seam ? (seam - y) / double(seam)
                        : (y - seam) / double(std::max(1, panel_height - seam - 1));
                    deposited = cut_edge(column.cut_opening, distance);
                } else if (!background_ready && x > initial_width) {

                    const double soft_join = std::max(0.0, 1.0 - (x - initial_width) / early_reach);
                    deposited = std::max(deposited, soft_join * soft_join);
                }
                // solid 版面：铺满之后内部就是一块实心的板。这一条很关键——默认管线的
                // 不透明度等于像素亮度，深色的字在亮底上会被当成"透明"而糊掉。实心版面
                // 直接把内部 alpha 拉满、颜色照画稿原样输出，纸上才印得出真正的黑字。
                // 实心版面留作后续；当前管线仍是「亮度即透明度」的发光墨。
                beneath = static_cast<unsigned>((255 - alpha) * deposited * resize_opacity * panel_opacity);
            }
            // Layered windows pass mouse input through fully transparent pixels.
            const unsigned hit_alpha = y >= column.hit_top && y < column.hit_bottom ? 1 : 0;
            unsigned shadow = 0;
            if ((left || top) && (x < 0 || x >= panel_width || y < rounding || y >= panel_height - rounding)) {
                const unsigned coverage = shadow_buffer_[index];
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
    if (!high_contrast() && (skin_.on("scanlines") || skin_.on("glitch"))) {
        CyberPost post;
        post.pixels = base.pixels;
        post.stride = w;
        post.left = left;
        post.top = top;
        post.width = std::min(panel_width, w - left);
        post.height = std::min(panel_height, h - top);
        post.dpi = dpi_;
        post.scanlines = skin_.on("scanlines");
        post.roll = post.scanlines && effects_enabled_;
        post.now = frame_time;
        if (skin_.on("glitch") && effects_enabled_ && frame_time < glitch_until_) {
            post.glitch_age = frame_time - glitch_start_;
            post.glitch = double(post.glitch_age) / double(glitch_until_ - glitch_start_);
        }
        if (const char* freeze = std::getenv("OPENIME_GLITCH_FREEZE")) {  // 调试：定格撕裂
            post.glitch = std::atof(freeze);
            post.glitch_age = 0;
        }
        post.seed = star_seed_ ^ static_cast<unsigned>(glitch_start_);
        post.tint_a = skin_.glow.a;
        post.tint_b = skin_.glow.b;
        post.tint_hot = skin_.glow.hot;
        cyber_post(post);
    }
    POINT position{screen.left, screen.top}, origin{};
    SIZE size{w, h};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    return UpdateLayeredWindow(window_, nullptr, &position, &size, base.dc, &origin, 0, &blend, ULW_ALPHA);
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
            const auto now = frame_clock();
            const auto age = now - self->sonar_echo_start_;
            if (self->sonar_closing_) {
                if (age >= sonar_echo_ms) self->hide();
                else {
                    const auto fade = std::max(age, sonar_hold_ms) - sonar_hold_ms;
                    const auto span = sonar_echo_ms - sonar_hold_ms;
                    const auto alpha = static_cast<BYTE>(255 * (span - fade) / span);
                    SetLayeredWindowAttributes(window, 0, alpha, LWA_ALPHA);
                    InvalidateRect(window, nullptr, FALSE);
                }
                return 0;
            }
            if (now >= self->sonar_scan_until_ && (!self->sonar_echo_start_ || age >= sonar_echo_ms))
                pacer().stop(window, 6);
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        if (wparam == 4) {
            if (self->exit_started_ && frame_clock() - self->exit_started_ < exit_duration_ms)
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
                && now >= self->flow_until_ && now >= self->press_until_
                && now >= self->glitch_until_ && now >= self->decode_until_
                && !self->resize_started_ && !self->skin_.on("orbit") && self->fx_idle(now)) {
                pacer().stop(window, 2);
                self->fx_kick();   // 只剩空闲效果在等：改用定时器 8 睡到那一刻
            }
            return 0;
        }
        if (wparam == 1) {
            const auto elapsed = frame_clock() - self->fade_start_;
            const auto duration = static_cast<ULONGLONG>(self->skin_.fade_ms);
            const BYTE alpha = elapsed >= duration ? 255 : static_cast<BYTE>(96 + elapsed * 159 / duration);
            SetLayeredWindowAttributes(window, 0, alpha, LWA_ALPHA);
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































































