// SPDX-License-Identifier: GPL-3.0-or-later
#include "wine_scene.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace {
constexpr float pi = 3.14159265f;
// 时间轴（毫秒）。打字优先：字在 60 ms 内就能读，所有开场动画都不挡输入。
constexpr float open_ms = 200, fall_ms = 220, tail_ms = 520;
constexpr float items_ms = 130, cup_ms = 220, page_ms = 240, glint_ms = 650, flare_ms = 1300;
constexpr float ring_ms = 800, overflow_ms = 700, verse_hold_ms = 1300, finale_ms = 3600;
constexpr float sweep_ms = 340, sweep_tail_ms = 60, idle_stop_ms = 6000, open_flow_ms = 560, fade_in_ms = 150;

float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
float ease_out(float u) { u = clamp01(u); const float k = 1 - u; return 1 - k * k * k; }
float ease_in(float u) { u = clamp01(u); return u * u; }
float smooth(float a, float b, float x) {
    const float t = clamp01((x - a) / (b - a));
    return t * t * (3 - 2 * t);
}
D2D1_COLOR_F rgba(COLORREF c, float a = 1) {
    return {GetRValue(c) / 255.f, GetGValue(c) / 255.f, GetBValue(c) / 255.f, clamp01(a)};
}
COLORREF blend(COLORREF a, COLORREF b, float t) {
    const auto ch = [&](int x, int y) { return static_cast<BYTE>(std::lround(x + (y - x) * clamp01(t))); };
    return RGB(ch(GetRValue(a), GetRValue(b)), ch(GetGValue(a), GetGValue(b)), ch(GetBValue(a), GetBValue(b)));
}
float luma(COLORREF c) { return (0.30f * GetRValue(c) + 0.59f * GetGValue(c) + 0.11f * GetBValue(c)) / 255.f; }
unsigned mixbits(unsigned x) {
    x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16;
    return x;
}
float hash01(unsigned x) { return (mixbits(x) >> 8) / 16777216.0f; }
float rnd(unsigned& state) {
    state = state * 1664525U + 1013904223U;
    return (mixbits(state) >> 8) / 16777216.0f;
}
float age_of(ULONGLONG now, ULONGLONG start) { return start && now >= start ? float(now - start) : 1e9f; }
// 0 → 1 → 0 的包络：in 毫秒升起，hold 毫秒停住，out 毫秒落下。
float envelope(float age, float in, float hold, float out) {
    if (age < 0 || age > in + hold + out) return 0;
    if (age < in) return ease_out(age / in);
    if (age < in + hold) return 1;
    return 1 - smooth(0, 1, (age - in - hold) / out);
}

// ── 《将进酒》全文，按句读切开；每一句写完时发作的特效 ──────────────────
enum class Fx { glint, pour, surge, snow, spray, flare, coins, overflow, slosh, ring, drunk, finale };
struct Verse { const wchar_t* text; Fx fx; };
constexpr Verse poem[] = {
    {L"君不见", Fx::glint},           {L"黄河之水天上来", Fx::pour},   {L"奔流到海不复回", Fx::surge},
    {L"君不见", Fx::glint},           {L"高堂明镜悲白发", Fx::snow},   {L"朝如青丝暮成雪", Fx::snow},
    {L"人生得意须尽欢", Fx::spray},   {L"莫使金樽空对月", Fx::flare},  {L"天生我材必有用", Fx::glint},
    {L"千金散尽还复来", Fx::coins},   {L"烹羊宰牛且为乐", Fx::spray},  {L"会须一饮三百杯", Fx::overflow},
    {L"岑夫子", Fx::glint},           {L"丹丘生", Fx::glint},          {L"将进酒", Fx::pour},
    {L"杯莫停", Fx::slosh},           {L"与君歌一曲", Fx::ring},       {L"请君为我倾耳听", Fx::ring},
    {L"钟鼓馔玉不足贵", Fx::ring},    {L"但愿长醉不愿醒", Fx::drunk},  {L"古来圣贤皆寂寞", Fx::flare},
    {L"惟有饮者留其名", Fx::glint},   {L"陈王昔时宴平乐", Fx::spray},  {L"斗酒十千恣欢谑", Fx::coins},
    {L"主人何为言少钱", Fx::coins},   {L"径须沽取对君酌", Fx::pour},   {L"五花马", Fx::surge},
    {L"千金裘", Fx::coins},           {L"呼儿将出换美酒", Fx::pour},   {L"与尔同销万古愁", Fx::finale},
};
constexpr int verse_count = static_cast<int>(sizeof(poem) / sizeof(poem[0]));
int verse_length(int i) { return static_cast<int>(wcslen(poem[i].text)); }
int poem_length() {
    int total = 0;
    for (int i = 0; i < verse_count; ++i) total += verse_length(i);
    return total;
}
// 全诗第 lit 个字落在哪一句、句中第几个。
std::pair<int, int> locate(int lit) {
    for (int i = 0; i < verse_count; ++i) {
        if (lit < verse_length(i)) return {i, lit};
        lit -= verse_length(i);
    }
    return {verse_count - 1, verse_length(verse_count - 1)};
}

constexpr wchar_t progress_key[] = L"Software\\XiangLocalPinyin\\JiangJinJiu";
int load_progress() {
    DWORD value = 0, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, progress_key, L"progress", RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
        return 0;
    return static_cast<int>(value % static_cast<DWORD>(poem_length()));
}
void save_progress(int lit) {
    const DWORD value = static_cast<DWORD>(lit);
    RegSetKeyValueW(HKEY_CURRENT_USER, progress_key, L"progress", REG_DWORD, &value, sizeof(value));
}

double qpc_us() {
    static LARGE_INTEGER frequency{};
    if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return now.QuadPart * 1e6 / double(frequency.QuadPart);
}
bool profiling() {
    static const bool on = GetEnvironmentVariableW(L"OPENIME_PROFILE", nullptr, 0) > 0;
    return on;
}
}

// 候选字体：宋体的端庄配李白的狂放。排版（GDI）和绘制（DirectWrite）必须同一款。
const wchar_t* wine_font_family() {
    static const wchar_t* chosen = [] {
        const wchar_t* wanted[] = {L"Noto Serif SC", L"Source Han Serif SC", L"思源宋体", L"STZhongsong", L"KaiTi"};
        HDC dc = CreateCompatibleDC(nullptr);
        const wchar_t* found = L"KaiTi";
        for (const wchar_t* name : wanted) {
            LOGFONTW query{};
            query.lfCharSet = DEFAULT_CHARSET;
            wcscpy_s(query.lfFaceName, name);
            bool hit = false;
            EnumFontFamiliesExW(dc, &query, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) -> int {
                *reinterpret_cast<bool*>(p) = true;
                return 0;
            }, reinterpret_cast<LPARAM>(&hit), 0);
            if (hit) { found = name; break; }
        }
        if (dc) DeleteDC(dc);
        return found;
    }();
    return chosen;
}

WineScene::WineScene() : poem_lit_(load_progress()) {}

WineScene::~WineScene() {
    release_surface();
    target_.Reset();
    dwrite_.Reset();
    if (dwrite_module_) FreeLibrary(dwrite_module_);
}

void WineScene::warm_up(const InkView& view) {
    const int lit = poem_lit_;
    present(nullptr, view, GetTickCount64());
    reset();
    poem_lit_ = lit;
}

void WineScene::reset() {
    open_start_ = close_start_ = sweep_start_ = last_frame_ = last_activity_ = 0;
    items_time_ = cup_time_ = kick_time_ = page_time_ = glint_time_ = key_time_ = commit_time_ = 0;
    pour_time_ = flare_time_ = ring_time_ = overflow_time_ = 0;
    // 诗签的「刚写完一句」和整首落款跨面板保留：上屏即关闭时，要在下次弹出时还看得到。
    pour_splashed_ = false;
    flow_ = ambient_ = 0;
    energy_ = 0;
    shown_w_ = target_w_ = 0;
    cup_from_l_ = cup_from_r_ = cup_l_ = cup_r_ = 0;
    have_view_ = false;
    last_code_.clear();
    last_page_.clear();
    last_words_.clear();
    motes_.clear();
    surges_.clear();
}

bool WineScene::ensure_device() {
    if (!factory_ && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()))) return false;
    if (!target_) {
        const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        if (FAILED(factory_->CreateDCRenderTarget(&properties, target_.GetAddressOf()))) return false;
        target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        if (FAILED(target_->CreateSolidColorBrush({0, 0, 0, 1}, solid_.ReleaseAndGetAddressOf()))
            || FAILED(target_->CreateLayer(nullptr, layer_.ReleaseAndGetAddressOf()))
            || FAILED(target_->CreateLayer(nullptr, cup_layer_.ReleaseAndGetAddressOf()))
            || FAILED(target_->CreateLayer(nullptr, fade_layer_.ReleaseAndGetAddressOf()))) {
            target_.Reset();
            return false;
        }
        theme_key_ = ~0ull;
    }
    if (!round_) {
        factory_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
            D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND), nullptr, 0, round_.GetAddressOf());
    }
    if (!dwrite_) {
        if (!dwrite_module_) dwrite_module_ = LoadLibraryExW(L"dwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        using Create = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
        const auto create = dwrite_module_
            ? reinterpret_cast<Create>(reinterpret_cast<void*>(GetProcAddress(dwrite_module_, "DWriteCreateFactory")))
            : nullptr;
        if (!create || FAILED(create(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                           reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf())))) return false;
    }
    return true;
}

void WineScene::release_surface() {
    if (dc_ && original_) SelectObject(dc_, original_);
    if (bitmap_) DeleteObject(bitmap_);
    if (dc_) DeleteDC(dc_);
    dc_ = nullptr;
    bitmap_ = nullptr;
    bits_ = nullptr;
    original_ = nullptr;
    surface_w_ = surface_h_ = 0;
}

bool WineScene::ensure_surface(int width, int height) {
    // 只增不减、按 64 像素取整：每敲一键面板都会变宽一点，不能每次都重建 DIB。
    if (dc_ && width <= surface_w_ && height <= surface_h_) return true;
    const int w = (std::max(width, surface_w_) + 63) / 64 * 64;
    const int h = (std::max(height, surface_h_) + 63) / 64 * 64;
    release_surface();
    dc_ = CreateCompatibleDC(nullptr);
    if (!dc_) return false;
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
    void* bits = nullptr;
    bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bitmap_) {
        release_surface();
        return false;
    }
    bits_ = static_cast<DWORD*>(bits);
    original_ = SelectObject(dc_, bitmap_);
    surface_w_ = w;
    surface_h_ = h;
    return true;
}

void WineScene::ensure_formats(float px) {
    if (word_format_ && std::abs(px - formats_px_) < 0.01f) return;
    formats_px_ = px;
    const auto make = [&](const wchar_t* family, DWRITE_FONT_WEIGHT weight, DWRITE_FONT_STYLE style, float size,
                          ComPtr<IDWriteTextFormat>& out, DWRITE_TEXT_ALIGNMENT align) {
        out.Reset();
        if (FAILED(dwrite_->CreateTextFormat(family, nullptr, weight, style, DWRITE_FONT_STRETCH_NORMAL,
                std::max(4.0f, size), L"zh-cn", out.GetAddressOf()))) return;
        out->SetTextAlignment(align);
        out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    };
    const wchar_t* serif = wine_font_family();
    make(serif, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, px, word_format_, DWRITE_TEXT_ALIGNMENT_LEADING);
    make(L"Palatino Linotype", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_ITALIC, px * 0.80f, code_format_,
        DWRITE_TEXT_ALIGNMENT_LEADING);
    make(serif, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, px * 0.86f, code_cjk_format_,
        DWRITE_TEXT_ALIGNMENT_LEADING);
    make(L"Palatino Linotype", DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, px * 0.56f, number_format_,
        DWRITE_TEXT_ALIGNMENT_CENTER);
    make(L"Palatino Linotype", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_ITALIC, px * 0.60f, page_format_,
        DWRITE_TEXT_ALIGNMENT_TRAILING);
    make(serif, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, px * 0.62f, verse_format_,
        DWRITE_TEXT_ALIGNMENT_CENTER);
    make(L"KaiTi", DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, px * 1.55f, finale_format_,
        DWRITE_TEXT_ALIGNMENT_CENTER);
}

void WineScene::ensure_theme(const InkView& v) {
    const auto& c = v.colors;
    unsigned long long key = 1469598103934665603ull;
    for (COLORREF value : {c.surface, c.border, c.primary, c.muted, c.accent, c.selected, c.badge, c.badge_text,
             v.glow.deep, v.glow.a, v.glow.b, v.glow.c, v.glow.hot})
        key = (key ^ value) * 1099511628211ull;
    if (key == theme_key_ && glow_) return;
    theme_key_ = key;
    dark_ = luma(c.surface) < 0.45f;
    // 暮：夜色里一条金河；朝：晨光里一条青河（朝如青丝）。
    gold_ = v.glow.a;
    river_ = dark_ ? v.glow.a : v.glow.b;
    moonlight_ = v.glow.hot;
    const auto radial = [&](std::initializer_list<std::pair<float, D2D1_COLOR_F>> stops, ComPtr<ID2D1RadialGradientBrush>& out) {
        D2D1_GRADIENT_STOP g[8]{};
        UINT n = 0;
        for (const auto& [position, color] : stops) g[n++] = {position, color};
        ComPtr<ID2D1GradientStopCollection> collection;
        out.Reset();
        if (SUCCEEDED(target_->CreateGradientStopCollection(g, n, collection.GetAddressOf())))
            target_->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties({0, 0}, {0, 0}, 1, 1),
                collection.Get(), out.GetAddressOf());
    };
    const auto linear = [&](std::initializer_list<std::pair<float, D2D1_COLOR_F>> stops, ComPtr<ID2D1LinearGradientBrush>& out) {
        D2D1_GRADIENT_STOP g[8]{};
        UINT n = 0;
        for (const auto& [position, color] : stops) g[n++] = {position, color};
        ComPtr<ID2D1GradientStopCollection> collection;
        out.Reset();
        if (SUCCEEDED(target_->CreateGradientStopCollection(g, n, collection.GetAddressOf())))
            target_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({0, 0}, {0, 1}),
                collection.Get(), out.GetAddressOf());
    };
    const COLORREF hot_gold = blend(v.glow.a, v.glow.hot, 0.45f);
    radial({{0.0f, rgba(hot_gold, 0.85f)}, {0.25f, rgba(v.glow.a, 0.45f)}, {1.0f, rgba(v.glow.a, 0)}}, glow_);
    radial({{0.0f, rgba(moonlight_, dark_ ? 0.55f : 0.70f)}, {0.32f, rgba(moonlight_, dark_ ? 0.24f : 0.30f)},
               {0.62f, rgba(v.glow.a, dark_ ? 0.08f : 0.10f)}, {1.0f, rgba(v.glow.a, 0)}}, moon_);
    const COLORREF sky_top = dark_ ? blend(v.glow.deep, c.surface, 0.35f) : blend(c.surface, RGB(255, 255, 255), 0.35f);
    const COLORREF sky_low = dark_ ? blend(c.surface, v.glow.c, 0.10f) : blend(c.surface, v.glow.b, 0.10f);
    linear({{0.0f, rgba(sky_top)}, {0.55f, rgba(c.surface)}, {1.0f, rgba(sky_low)}}, night_);
    const COLORREF wine_top = blend(c.selected, v.glow.a, 0.42f);
    linear({{0.0f, rgba(wine_top, 0.96f)}, {0.35f, rgba(c.selected, 0.97f)},
               {1.0f, rgba(blend(c.selected, RGB(0, 0, 0), 0.38f), 1.0f)}}, liquid_);
    linear({{0.0f, rgba(v.glow.a, 0.0f)}, {0.35f, rgba(hot_gold, 0.85f)}, {1.0f, rgba(v.glow.a, 0.95f)}}, fall_);
    linear({{0.0f, rgba(moonlight_, 0)}, {0.5f, rgba(moonlight_, dark_ ? 0.16f : 0.30f)}, {1.0f, rgba(moonlight_, 0)}}, sheen_);
    linear({{0.0f, rgba(RGB(255, 255, 255), 0)}, {1.0f, rgba(RGB(255, 255, 255), 1)}}, wipe_);
}

ComPtr<ID2D1PathGeometry> WineScene::path(const std::vector<D2D1_POINT_2F>& points, bool closed) const {
    ComPtr<ID2D1PathGeometry> geometry;
    if (points.size() < 2 || FAILED(factory_->CreatePathGeometry(geometry.GetAddressOf()))) return nullptr;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geometry->Open(sink.GetAddressOf()))) return nullptr;
    sink->BeginFigure(points[0], closed ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLines(points.data() + 1, static_cast<UINT32>(points.size() - 1));
    sink->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return nullptr;
    return geometry;
}

void WineScene::draw_glow(D2D1_POINT_2F c, float r, COLORREF color, float alpha) {
    if (alpha <= 0.005f || r <= 0.3f) return;
    ID2D1RadialGradientBrush* brush = color == moonlight_ ? moon_.Get() : glow_.Get();
    if (!brush) return;
    brush->SetCenter(c);
    brush->SetRadiusX(r);
    brush->SetRadiusY(r);
    brush->SetOpacity(clamp01(alpha));
    target_->FillEllipse(D2D1::Ellipse(c, r, r), brush);
    brush->SetOpacity(1);
}

// ── 粒子 ────────────────────────────────────────────────────────────────
void WineScene::spray(float x, float y, float s, ULONGLONG now, int count, float power) {
    for (int i = 0; i < count; ++i) {
        const float angle = -pi * (0.12f + 0.76f * rnd(seed_));
        const float speed = (60 + 150 * rnd(seed_)) * s * power;
        motes_.push_back({Kind::spray, now, x + (rnd(seed_) - 0.5f) * 6 * s, y, std::cos(angle) * speed + 30 * s,
            std::sin(angle) * speed, 480 + 380 * rnd(seed_), (0.8f + 1.3f * rnd(seed_)) * s, 0, 0});
    }
}

void WineScene::snow(float x, float y, float s, ULONGLONG now, int count, float spread) {
    for (int i = 0; i < count; ++i) {
        motes_.push_back({Kind::snow, now + static_cast<ULONGLONG>(rnd(seed_) * 260), x + (rnd(seed_) - 0.5f) * spread,
            y + (rnd(seed_) - 0.5f) * 6 * s, (rnd(seed_) - 0.3f) * 14 * s, (30 + 30 * rnd(seed_)) * s,
            1000 + 500 * rnd(seed_), (1.4f + 1.6f * rnd(seed_)) * s, rnd(seed_) * 6.28f, (rnd(seed_) - 0.5f) * 3});
    }
}

void WineScene::coins(float x, float y, float s, ULONGLONG now, int count, bool come_back, float power) {
    for (int i = 0; i < count; ++i) {
        const float angle = -pi * (0.10f + 0.80f * rnd(seed_));
        const float speed = (90 + 170 * rnd(seed_)) * s * power;
        Mote coin{Kind::coin, now, x + (rnd(seed_) - 0.5f) * 30 * s, y + (rnd(seed_) - 0.5f) * 6 * s,
            std::cos(angle) * speed, std::sin(angle) * speed, come_back ? 1900.0f : 900 + 300 * rnd(seed_),
            (2.6f + 1.4f * rnd(seed_)) * s, rnd(seed_) * 6.28f, (8 + 10 * rnd(seed_)) * (rnd(seed_) < 0.5f ? -1 : 1)};
        if (come_back) coin.home = now + 260 + static_cast<ULONGLONG>(i * 22 + rnd(seed_) * 60);
        motes_.push_back(coin);
    }
}

void WineScene::surge(ULONGLONG now, float speed, float amp, float width, bool with_spray) {
    surges_.push_back({now, speed, amp, width, with_spray});
    if (surges_.size() > 6) surges_.erase(surges_.begin());
}

// ── 诗签 ────────────────────────────────────────────────────────────────
void WineScene::advance_poem(ULONGLONG now, const std::wstring& word, float s) {
    int chars = 0;
    for (wchar_t ch : word) chars += ch >= 0x2E80 ? 1 : 0;   // 一个汉字，一杯
    if (!chars) return;
    advance_from_ = poem_lit_;
    verse_time_ = now;
    const int total = poem_length();
    int lit = poem_lit_;
    int done = -1;
    for (int i = 0; i < chars; ++i) {
        const auto [verse, index] = locate(lit);
        ++lit;
        if (index + 1 == verse_length(verse)) done = verse;   // 这一字正好写完一句
        if (lit >= total) {
            lit = 0;
            advance_from_ = 0;
            break;
        }
    }
    poem_lit_ = lit;
    save_progress(poem_lit_);
    if (done >= 0) {
        verse_done_ = done;
        done_time_ = now;
        verse_effect(done, now, s);
    }
}

void WineScene::verse_effect(int verse, ULONGLONG now, float s) {
    switch (poem[verse].fx) {
    case Fx::glint: glint_time_ = now; break;
    case Fx::pour: pour_time_ = now; pour_splashed_ = false; break;
    case Fx::surge: surge(now, 1.25f * s, 9 * s, 46 * s, true); surge(now + 90, 1.1f * s, 6 * s, 30 * s, true); break;
    case Fx::snow: snow_time_ = now; break;
    case Fx::spray: spray_time_ = now; break;
    case Fx::flare: flare_time_ = now; break;
    case Fx::coins: rain_time_ = now; break;
    case Fx::overflow: overflow_time_ = now; kick_time_ = now; break;
    case Fx::slosh: kick_time_ = now; cup_time_ = now; break;
    case Fx::ring: ring_time_ = now; break;
    case Fx::drunk: energy_ = 1.8f; flare_time_ = now; break;
    case Fx::finale:
        finale_time_ = now;
        flare_time_ = now;
        ring_time_ = now;
        rain_time_ = now;
        break;
    }
}

void WineScene::commit(ULONGLONG now, RECT box, const std::wstring& word, bool closing) {
    // 千金散尽还复来：词碎成铜钱抛开；面板还开着就一枚枚飞回新的金樽。
    const float s = last_s_ > 0 ? last_s_ : 1.0f;
    const float cx = (box.left + box.right) / 2.0f, cy = (box.top + box.bottom) / 2.0f;
    // 关闭前的那次上屏只撒几枚、落进河里，不抢退场
    const int count = closing ? 5 : std::clamp(6 + 3 * static_cast<int>(word.size()), 9, 22);
    coins(cx, cy, s, now, count, !closing, closing ? 0.6f : 1.0f);
    if (!closing) spray(cx, cy, s, now, 6, 0.8f);
    commit_time_ = now;
    last_activity_ = now;
    advance_poem(now, word, s);
}

void WineScene::close(ULONGLONG now) {
    close_start_ = now;
    // 刚上屏就关：先让铜钱散开一点，再让河水把面板冲走。
    const float since = age_of(now, commit_time_);
    sweep_start_ = since < 120 ? commit_time_ + 120 : now;
}

bool WineScene::exit_done(ULONGLONG now) const {
    return close_start_ && now >= sweep_start_ + static_cast<ULONGLONG>(sweep_ms + sweep_tail_ms);
}

UINT WineScene::interval(ULONGLONG now) const {
    if (close_start_) return 16;
    const bool particles = std::any_of(motes_.begin(), motes_.end(), [](const Mote& m) { return m.kind != Kind::mote; });
    const bool busy = age_of(now, open_start_) < open_flow_ms + 60 || age_of(now, items_time_) < items_ms + 60
        || age_of(now, cup_time_) < 900 || age_of(now, kick_time_) < 900 || age_of(now, page_time_) < page_ms
        || age_of(now, key_time_) < 300 || age_of(now, glint_time_) < glint_ms || age_of(now, pour_time_) < 1000
        || age_of(now, flare_time_) < flare_ms || age_of(now, ring_time_) < ring_ms
        || age_of(now, overflow_time_) < overflow_ms || age_of(now, done_time_) < verse_hold_ms
        || age_of(now, finale_time_) < finale_ms || age_of(now, verse_time_) < 700
        || particles || !surges_.empty() || std::abs(shown_w_ - target_w_) > 0.5f
        || age_of(now, cup_move_) < 160;
    if (busy) return 16;
    // 静下来河也照样流，只是降到 20 fps
    return age_of(now, last_activity_) < idle_stop_ms ? 33 : 50;
}

void WineScene::observe(const InkView& v, ULONGLONG now, float s, float code_end, float code_y) {
    std::vector<std::wstring> words;
    words.reserve(v.items.size());
    for (const auto& item : v.items) words.push_back(item.word);
    const bool animate = v.animate && !close_start_;
    const float h = float(v.panel_height);
    if (!have_view_) {
        have_view_ = true;
        open_start_ = items_time_ = cup_time_ = last_activity_ = now;
        shown_w_ = float(v.panel_width);
        // 开场不再落水、不再溅沫：水本来就在流，只是一道光把它照亮（见 draw_river）。
        if (!v.items.empty()) {
            const RECT& b = v.items[std::min(v.focus, v.items.size() - 1)].box;
            cup_l_ = cup_from_l_ = float(b.left);
            cup_r_ = cup_from_r_ = float(b.right);
        }
    } else if (animate) {
        if (v.code != last_code_) {
            last_activity_ = now;
            const bool grew = v.code.size() >= last_code_.size();
            if (grew) {
                // 杯莫停：一键一浪。连着打，醉意上来，河越急、浪越高。
                key_time_ = now;
                energy_ = std::min(1.8f, energy_ + 0.16f);
                surge(now, (0.55f + 0.35f * energy_) * s, (3.0f + 2.5f * energy_) * s, (30 + 8 * energy_) * s, false);
            } else {
                // 朝如青丝暮成雪：删掉的字母化成雪，落进河里。
                const int gone = static_cast<int>(last_code_.size() - v.code.size());
                snow(last_code_end_ - 4 * s, last_code_y_, s, now, std::clamp(4 + 2 * gone, 4, 12), 16 * s);
            }
        } else if (v.page_label != last_page_ && !v.page_label.empty()) {
            const int before = last_page_.empty() ? 1 : _wtoi(last_page_.c_str());
            const int after = _wtoi(v.page_label.c_str());
            page_dir_ = after >= before ? 1 : -1;
            page_time_ = now;
            last_activity_ = now;
            surge(now, 1.0f * s * float(page_dir_), 5 * s, 40 * s, false);
        }
        if (words != last_words_) items_time_ = now;
        if (!words.empty() && (last_words_.empty() || words.front() != last_words_.front() || v.focus != last_focus_)) {
            // 金樽：换了首选（或方向键挪了焦点）就重新斟一杯，杯子滑到选中的词下面。
            cup_time_ = now;
            const RECT& b = v.items[std::min(v.focus, v.items.size() - 1)].box;
            const float u = ease_out(age_of(now, cup_move_) / 140);
            cup_from_l_ = std::lerp(cup_from_l_, cup_l_, u);
            cup_from_r_ = std::lerp(cup_from_r_, cup_r_, u);
            cup_l_ = float(b.left);
            cup_r_ = float(b.right);
            cup_move_ = now;
        }
    }
    if (!words.empty()) {
        const RECT& b = v.items[std::min(v.focus, v.items.size() - 1)].box;
        if (!animate || !have_view_) { cup_l_ = cup_from_l_ = float(b.left); cup_r_ = cup_from_r_ = float(b.right); }
        // 宽度变了但首选没变（比如翻页回来）：直接跟上
        if (std::abs(cup_r_ - float(b.right)) > 0.5f && words == last_words_) { cup_r_ = float(b.right); }
    }
    (void)h;
    last_code_ = v.code;
    last_page_ = v.page_label;
    last_focus_ = v.focus;
    last_words_ = std::move(words);
    last_code_end_ = code_end;
    last_code_y_ = code_y;
}

void WineScene::step(const InkView& v, ULONGLONG now, float dt, float s) {
    const float w = shown_w_, h = float(v.panel_height);
    const float idle = age_of(now, last_activity_);
    const float alive = v.animate ? 1 - smooth(idle_stop_ms - 1500, idle_stop_ms, idle) : 0;
    ambient_ += dt * alive;
    // 河水从不停：静下来只是回到平缓的流速；关闭时河水加急，把面板带走
    const float rush = close_start_ && now >= sweep_start_ ? 4.0f * ease_in(age_of(now, sweep_start_) / sweep_ms) : 0.0f;
    flow_ += dt * (v.animate ? 1.0f + 1.8f * energy_ + rush : 0.0f);
    energy_ *= std::exp(-dt / 1.5f);

    // 开场 / 诗句里的那道「天上来」的水：落到河面时溅起金沫，浪头往右奔。
    const float pour_age = age_of(now, pour_time_);
    if (!pour_splashed_ && pour_age >= fall_ms && pour_age < 5000 && v.animate) {
        pour_splashed_ = true;
        const float fx = std::max(26 * s, 0.10f * w);
        spray(fx, river_top_ + 2 * s, s, now, 14, 1.1f);
        surge(now, 1.05f * s, 8 * s, 40 * s, true);
    }
    // 诗句特效里需要持续一会儿的部分
    if (v.animate) {
        if (age_of(now, snow_time_) < 30) snow(w * 0.5f, -float(v.top) * 0.3f, s, now, 26, w * 0.95f);
        if (age_of(now, spray_time_) < 30)
            for (int k = 0; k < 5; ++k) spray(w * (0.15f + 0.17f * k), river_top_ + 4 * s, s, now, 7, 1.25f);
        if (age_of(now, rain_time_) < 30) {
            for (int k = 0; k < 22; ++k) {
                Mote coin{Kind::coin, now + static_cast<ULONGLONG>(k * 28), w * (0.05f + 0.9f * rnd(seed_)),
                    -float(v.top) * (0.2f + 0.6f * rnd(seed_)), (rnd(seed_) - 0.5f) * 40 * s, (40 + 80 * rnd(seed_)) * s,
                    1900, (2.6f + 1.4f * rnd(seed_)) * s, rnd(seed_) * 6.28f, (8 + 10 * rnd(seed_))};
                if (finale_time_ != rain_time_) coin.home = coin.start + 380 + static_cast<ULONGLONG>(rnd(seed_) * 200);
                else coin.life = 1400 + 500 * rnd(seed_);
                motes_.push_back(coin);
            }
            rain_time_ -= 31;   // 只下一次
        }
        if (age_of(now, overflow_time_) < 30) spray((cup_l_ + cup_r_) / 2, cup_center_.y - 10 * s, s, now, 16, 1.0f);
    }
    if (age_of(now, snow_time_) < 30) snow_time_ -= 31;
    if (age_of(now, spray_time_) < 30) spray_time_ -= 31;
    if (age_of(now, overflow_time_) < 30) overflow_time_ -= 31;

    // 浪尖带起金沫
    for (const Surge& g : surges_) {
        if (!g.spray || !v.animate) continue;
        const float age = age_of(now, g.start);
        const float x = g.speed > 0 ? -g.width + g.speed * age : w + g.width + g.speed * age;
        if (x > 0 && x < w && rnd(seed_) < dt * 22) spray(x, wave_y(x, 2, h, s, now) - 2 * s, s, now, 1, 0.7f);
    }
    std::erase_if(surges_, [&](const Surge& g) {
        const float age = age_of(now, g.start);
        return std::abs(g.speed) * age > w + 3 * g.width + 40 * s;
    });

    // 环境：河面偶尔升起一点酒气
    if (v.animate && alive > 0.3f && !close_start_ && rnd(seed_) < dt * 1.6f * alive) {
        motes_.push_back({Kind::mote, now, w * (0.05f + 0.9f * rnd(seed_)), river_top_ + (4 + 10 * rnd(seed_)) * s,
            (rnd(seed_) - 0.5f) * 6 * s, -(8 + 10 * rnd(seed_)) * s, 2200 + 1200 * rnd(seed_), (0.8f + 0.9f * rnd(seed_)) * s,
            rnd(seed_) * 6.28f, 0});
    }

    // 分步积分：铜钱回樽是一根弹簧，帧间隔一大就会甩飞，所以每步不超过 8 ms
    const int substeps = std::max(1, static_cast<int>(std::ceil(dt / 0.008f)));
    const float full_dt = dt;
    for (int sub = 0; sub < substeps; ++sub)
    for (Mote& m : motes_) {
        const float h_dt = full_dt / substeps;
        if (now < m.start || m.dead) continue;
        const float age = age_of(now, m.start);
        switch (m.kind) {
        case Kind::spray:
            m.vy += 560 * s * h_dt;
            m.vx *= std::exp(-h_dt * 1.2f);
            // 落回河面就没了
            if (m.vy > 0 && age > 120 && m.y > wave_y(m.x, 1, h, s, now)) m.dead = true;
            break;
        case Kind::snow:
            m.vx += std::sin(age * 0.004f + m.spin) * 30 * s * h_dt;
            m.vx *= std::exp(-h_dt * 0.8f);
            m.spin += m.spin_v * h_dt;
            // 雪落进河里就化了
            if (age > 200 && m.y > wave_y(m.x, 1, h, s, now) + 2 * s) m.dead = true;
            break;
        case Kind::coin:
            m.spin += m.spin_v * h_dt;
            if (m.home && now >= m.home) {
                // 还复来：临界阻尼弹簧，一枚枚收回金樽
                const float omega = 15;
                const float dx = cup_center_.x - m.x, dy = cup_center_.y - m.y;
                m.vx += (omega * omega * dx - 2 * omega * m.vx) * h_dt;
                m.vy += (omega * omega * dy - 2 * omega * m.vy) * h_dt;
                if (dx * dx + dy * dy < 81 * s * s && age_of(now, m.home) > 90) {
                    m.dead = true;
                    kick_time_ = now;
                    coin_hits_ = std::min(coin_hits_ + 1, 40);
                }
            } else {
                if (m.vy > 0 && age > 200 && m.y > wave_y(m.x, 1, h, s, now)) m.dead = true;
                m.vy += 620 * s * h_dt;
                m.vx *= std::exp(-h_dt * 0.6f);
            }
            break;
        case Kind::mote:
            m.vx += std::sin(age * 0.002f + m.spin) * 6 * s * h_dt;
            break;
        case Kind::streak:
            m.vx *= std::exp(-h_dt * 1.5f);
            break;
        }
        m.x += m.vx * h_dt;
        m.y += m.vy * h_dt;
    }
    if (age_of(now, kick_time_) > 900) coin_hits_ = 0;
    std::erase_if(motes_, [&](const Mote& m) { return m.dead || (now >= m.start && age_of(now, m.start) > m.life); });
    if (motes_.size() > 260) motes_.erase(motes_.begin(), motes_.begin() + static_cast<long long>(motes_.size() - 260));
}

// ── 画面 ────────────────────────────────────────────────────────────────
float WineScene::wave_y(float x, int band, float h, float s, ULONGLONG now) const {
    static constexpr float base[] = {0.0f, 0.36f, 0.70f};
    static constexpr float amp[] = {2.2f, 2.8f, 2.4f};
    static constexpr float length[] = {96, 66, 44};
    // 每一层的浪形整体向右平移（两个分量同一个相速度）：看起来是「流」而不是「晃」。
    // 远层慢、近层快，叠出纵深；flow_ 是「流过的秒数」，醉意越浓流得越快。
    static constexpr float speed[] = {16, 26, 38};
    const float top = river_top_ + (h - river_top_) * base[band];
    const float k = 2 * pi / (length[band] * s);
    const float along = x - static_cast<float>(flow_) * speed[band] * s;
    const float lively = 1 + 0.6f * energy_;
    float y = top - amp[band] * s * lively
        * (0.66f * std::sin(k * along + band * 1.7f) + 0.34f * std::sin(1.9f * k * along + band * 0.6f));
    for (const Surge& g : surges_) {
        const float age = age_of(now, g.start);
        if (age > 1e8f) continue;
        const float center = g.speed > 0 ? -g.width + g.speed * age : shown_w_ + g.width + g.speed * age;
        const float d = (x - center) / g.width;
        if (std::abs(d) > 3) continue;
        const float rise = ease_out(age / 90) * (0.55f + 0.45f * band / 2.0f);
        // 浪头前陡后缓：奔流的方向是右
        const float shape = d > 0 ? std::exp(-d * d * 2.2f) : std::exp(-d * d * 0.7f);
        y -= g.amp * rise * shape;
    }
    return y;
}

void WineScene::draw_shell(const InkView& v, float w, float h, float s, ULONGLONG now) {
    const auto& c = v.colors;
    const float r = 9 * s;
    // 投影
    for (int i = 3; i >= 1; --i) {
        const float grow = i * 2.6f * s;
        paint(rgba(RGB(0, 0, 0), dark_ ? 0.16f / i : 0.08f / i));
        target_->FillRoundedRectangle(D2D1::RoundedRect({-grow, -grow + 2.5f * s, w + grow, h + grow + 2.5f * s}, r + grow, r + grow),
            solid_.Get());
    }
    // 醉意越浓，外沿的金光越暖越亮
    const float warmth = clamp01(energy_ / 1.4f) + 0.6f * envelope(age_of(now, flare_time_), 120, 200, 900);
    if (warmth > 0.02f) {
        paint(rgba(blend(gold_, v.glow.c, 0.5f), (dark_ ? 0.22f : 0.30f) * warmth));
        target_->DrawRoundedRectangle(D2D1::RoundedRect({-1.5f * s, -1.5f * s, w + 1.5f * s, h + 1.5f * s}, r + 1.5f * s,
            r + 1.5f * s), solid_.Get(), 2.2f * s);
    }
    if (night_) {
        night_->SetStartPoint({0, 0});
        night_->SetEndPoint({0, h});
        target_->FillRoundedRectangle(D2D1::RoundedRect({0, 0, w, h}, r, r), night_.Get());
    } else {
        paint(rgba(c.surface));
        target_->FillRoundedRectangle(D2D1::RoundedRect({0, 0, w, h}, r, r), solid_.Get());
    }
}

void WineScene::draw_sky(const InkView& v, float w, float h, float s, ULONGLONG now) {
    const RECT& cb = v.code_bounds;
    const float t = static_cast<float>(ambient_);
    // 星（只有暮色里有）
    if (dark_) {
        unsigned state = 0x5ea7u;
        for (int i = 0; i < 26; ++i) {
            const float x = rnd(state) * w, y = rnd(state) * river_top_ * 0.9f;
            const float tw = 0.5f + 0.5f * std::sin(t * (1.3f + 2 * rnd(state)) + i);
            const float r = (0.45f + 0.7f * rnd(state)) * s;
            paint(rgba(moonlight_, (0.18f + 0.30f * tw) * (0.5f + 0.5f * rnd(state))));
            target_->FillEllipse(D2D1::Ellipse({x, y}, r, r), solid_.Get());
        }
    }
    // 月：挂在拼音行最右，候选行再宽也不会压住它的中心
    const float line = float(std::max(1L, cb.bottom - cb.top));
    moon_r_ = std::clamp(line * 0.56f, 9 * s, 18 * s);
    moon_center_ = {w - v.padding - moon_r_ - 6 * s, float(cb.top) + line * 0.48f};
    const float flare = envelope(age_of(now, flare_time_), 160, 260, flare_ms - 420)
        + 0.8f * envelope(age_of(now, finale_time_), 300, 1800, 1200);
    const float breathe = 0.5f + 0.5f * std::sin(t * 0.9f);
    draw_glow(moon_center_, moon_r_ * (3.0f + 0.25f * breathe + 0.5f * energy_ + 1.6f * flare), moonlight_,
        0.75f + 0.25f * breathe + 0.6f * flare);
    paint(rgba(blend(moonlight_, gold_, dark_ ? 0.12f : 0.25f), dark_ ? 0.96f : 0.92f));
    target_->FillEllipse(D2D1::Ellipse(moon_center_, moon_r_, moon_r_), solid_.Get());
    // 月面的淡影
    paint(rgba(blend(moonlight_, gold_, 0.55f), 0.22f));
    target_->FillEllipse(D2D1::Ellipse({moon_center_.x - moon_r_ * 0.30f, moon_center_.y - moon_r_ * 0.18f},
        moon_r_ * 0.26f, moon_r_ * 0.20f), solid_.Get());
    target_->FillEllipse(D2D1::Ellipse({moon_center_.x + moon_r_ * 0.28f, moon_center_.y + moon_r_ * 0.30f},
        moon_r_ * 0.18f, moon_r_ * 0.14f), solid_.Get());
    target_->FillEllipse(D2D1::Ellipse({moon_center_.x + moon_r_ * 0.12f, moon_center_.y - moon_r_ * 0.42f},
        moon_r_ * 0.11f, moon_r_ * 0.08f), solid_.Get());
    (void)h;
}

void WineScene::draw_river(const InkView& v, float w, float h, float s, ULONGLONG now) {
    // 河从面板左沿外流进来、从右沿流出去：没有源头也没有尽头，绵绵不绝。
    const float step = 5 * s;
    // 一段沿浪线流动的光：从 x0 到 x0+len，中间亮两头暗
    const auto flow_light = [&](int band, float x0, float len, float alpha, float width) {
        constexpr int pieces = 8;
        for (int i = 0; i < pieces; ++i) {
            const float u0 = i / float(pieces), u1 = (i + 1) / float(pieces);
            const float xa = x0 + len * u0, xb = x0 + len * u1;
            if (xb < 0 || xa > w) continue;
            const float a = alpha * std::sin(pi * (u0 + u1) / 2);
            paint(rgba(blend(river_, moonlight_, dark_ ? 0.55f : 0.2f), a));
            target_->DrawLine({xa, wave_y(xa, band, h, s, now)}, {xb, wave_y(xb, band, h, s, now)}, solid_.Get(),
                width, round_.Get());
        }
    };
    std::vector<D2D1_POINT_2F> crest;
    for (int band = 0; band < 3; ++band) {
        crest.clear();
        for (float x = -step; x <= w + step; x += step) crest.push_back({x, wave_y(x, band, h, s, now)});
        // 水体
        std::vector<D2D1_POINT_2F> body = crest;
        body.push_back({w + step, h + 6 * s});
        body.push_back({-step, h + 6 * s});
        static constexpr float fill_dark[] = {0.08f, 0.10f, 0.15f};
        static constexpr float fill_light[] = {0.10f, 0.13f, 0.18f};
        if (auto geometry = path(body, true)) {
            paint(rgba(blend(river_, v.glow.c, band * 0.18f), dark_ ? fill_dark[band] : fill_light[band]));
            target_->FillGeometry(geometry.Get(), solid_.Get());
        }
        // 浪线：一道亮线 + 两道渐淡的平行线（海水纹）
        static constexpr float line_alpha[] = {0.30f, 0.42f, 0.58f};
        for (int strand = 0; strand < 3; ++strand) {
            std::vector<D2D1_POINT_2F> line = crest;
            const float offset = strand * 3.6f * s;
            for (auto& p : line) p.y += offset;
            if (auto geometry = path(line, false)) {
                const float a = line_alpha[band] * (strand == 0 ? 1.0f : strand == 1 ? 0.45f : 0.22f);
                paint(rgba(strand == 0 ? blend(river_, moonlight_, dark_ ? 0.25f : 0.0f) : river_, a));
                target_->DrawGeometry(geometry.Get(), solid_.Get(), (strand == 0 ? 1.05f : 0.7f) * s, round_.Get());
            }
        }
        // 流光：几段亮光顺着浪线往右淌，比浪形本身再快一点，水是「走」的
        static constexpr float speed[] = {16, 26, 38};
        const float len = (38 + 14 * band) * s, lane = w + len + 60 * s;
        for (int i = 0; i < 3; ++i) {
            const float phase = hash01(band * 31 + i * 7 + 3) * lane;
            const float x = std::fmod(phase + static_cast<float>(flow_) * speed[band] * 1.7f * s, lane) - len;
            flow_light(band, x, len, (dark_ ? 0.55f : 0.45f) * (0.5f + 0.25f * band), (0.9f + 0.3f * band) * s);
        }
    }
    // 开场：一道光从左到右穿过整条河——水本来就在，只是被照亮
    if (v.animate) {
        const float age = age_of(now, open_start_);
        if (age < open_flow_ms) {
            const float u = ease_out(age / open_flow_ms);
            const float len = 0.35f * w;
            for (int band = 0; band < 3; ++band)
                flow_light(band, std::lerp(-len, w, u) - band * 12 * s, len, 0.9f * (1 - u * u), (1.6f + 0.3f * band) * s);
        }
    }
    // 浪头卷起的小涡（海水江崖里的卷浪）
    for (const Surge& g : surges_) {
        const float age = age_of(now, g.start);
        const float x = g.speed > 0 ? -g.width + g.speed * age : w + g.width + g.speed * age;
        if (!g.spray || x < -10 * s || x > w + 10 * s) continue;   // 只有诗句的大浪才卷起小涡
        const float y = wave_y(x, 2, h, s, now);
        const float r = std::min(g.amp * 0.55f, 5.5f * s) * ease_out(age / 120);
        ComPtr<ID2D1PathGeometry> curl;
        if (r > 1 && SUCCEEDED(factory_->CreatePathGeometry(curl.GetAddressOf()))) {
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(curl->Open(sink.GetAddressOf()))) {
                const float dir = g.speed > 0 ? 1.0f : -1.0f;
                sink->BeginFigure({x - dir * r * 1.6f, y + r * 0.6f}, D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddBezier(D2D1::BezierSegment({x - dir * r * 0.6f, y - r * 1.4f}, {x + dir * r * 1.4f, y - r * 1.2f},
                    {x + dir * r * 1.1f, y + r * 0.2f}));
                sink->AddBezier(D2D1::BezierSegment({x + dir * r * 0.9f, y + r * 0.9f}, {x + dir * r * 0.1f, y + r * 0.7f},
                    {x + dir * r * 0.2f, y + r * 0.05f}));
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
                if (SUCCEEDED(sink->Close())) {
                    paint(rgba(blend(river_, moonlight_, 0.4f), 0.75f));
                    target_->DrawGeometry(curl.Get(), solid_.Get(), 1.1f * s, round_.Get());
                }
            }
        }
    }
    // 月影：月亮正下方，河面上一串碎金
    {
        const float mx = moon_center_.x;
        const float t = static_cast<float>(ambient_);
        for (int i = 0; i < 4; ++i) {
            const float y = river_top_ + (h - river_top_) * (0.42f + 0.15f * i);
            if (y > h - 2 * s) break;
            const float half = moon_r_ * (0.9f - 0.08f * i) * (0.75f + 0.25f * std::sin(t * 2.3f + i * 1.9f));
            const float jitter = std::sin(t * 1.7f + i * 2.4f) * 2.2f * s;
            paint(rgba(moonlight_, (dark_ ? 0.26f : 0.34f) * (1 - 0.18f * i)));
            target_->DrawLine({mx - half + jitter, y}, {mx + half + jitter, y}, solid_.Get(), 1.3f * s, round_.Get());
        }
    }
}

void WineScene::draw_pour(const InkView& v, float w, float h, float s, ULONGLONG now, ULONGLONG start) {
    const float age = age_of(now, start);
    if (age > fall_ms + tail_ms + 260) return;
    (void)h;
    // 从窗口左上方的天外弯进来，落在河面
    const float fx = std::max(26 * s, 0.10f * w);
    const D2D1_POINT_2F p0{fx - 30 * s, -float(v.top) + 1};
    const D2D1_POINT_2F p1{fx + 6 * s, -float(v.top) * 0.15f};
    const D2D1_POINT_2F p2{fx, river_top_ + 3 * s};
    const auto at = [&](float u) {
        const float a = (1 - u) * (1 - u), b = 2 * u * (1 - u), c = u * u;
        return D2D1_POINT_2F{a * p0.x + b * p1.x + c * p2.x, a * p0.y + b * p1.y + c * p2.y};
    };
    const float head = ease_in(age / fall_ms);
    const float tail = ease_in((age - fall_ms - 20) / tail_ms);
    if (head <= tail + 0.01f) return;
    std::vector<D2D1_POINT_2F> points;
    for (int i = 0; i <= 26; ++i) points.push_back(at(std::lerp(tail, head, i / 26.0f)));
    auto geometry = path(points, false);
    if (!geometry) return;
    const float thick = (1 - 0.7f * tail) * (1 - 0.5f * smooth(0, 1, (age - fall_ms) / tail_ms));
    paint(rgba(gold_, 0.16f));
    target_->DrawGeometry(geometry.Get(), solid_.Get(), 12 * s * thick, round_.Get());
    paint(rgba(gold_, 0.55f));
    target_->DrawGeometry(geometry.Get(), solid_.Get(), 5 * s * thick, round_.Get());
    paint(rgba(blend(gold_, moonlight_, 0.6f), 0.95f));
    target_->DrawGeometry(geometry.Get(), solid_.Get(), 1.8f * s * thick, round_.Get());
    // 落点的水雾
    if (age >= fall_ms * 0.85f) {
        const float splash = 1 - smooth(0, 1, (age - fall_ms) / (tail_ms + 200));
        draw_glow(p2, 22 * s * (0.7f + 0.5f * (1 - splash)), gold_, 0.7f * splash);
    }
}

void WineScene::draw_cup(const InkView& v, const RECT& box, float s, ULONGLONG now) {
    const auto& c = v.colors;
    const float move = ease_out(age_of(now, cup_move_) / 140);
    const float l = std::lerp(cup_from_l_, cup_l_, move), r = std::lerp(cup_from_r_, cup_r_, move);
    const float top = float(box.top) + 1 * s, bottom = float(box.bottom) - 1 * s;
    const float bh = bottom - top;
    const float radius = 6 * s;
    cup_center_ = {(l + r) / 2, top + bh * 0.55f};
    const D2D1_ROUNDED_RECT shape = D2D1::RoundedRect({l, top, r, bottom}, radius, radius);
    // 杯身（酒面以上）
    paint(rgba(c.selected, dark_ ? 0.34f : 0.58f));
    target_->FillRoundedRectangle(shape, solid_.Get());

    // 酒：换首选时从杯底斟满；铜钱落回、诗句「杯莫停」时晃荡
    const float pour = v.animate ? ease_out(age_of(now, cup_time_) / cup_ms) : 1.0f;
    const float over = envelope(age_of(now, overflow_time_), 140, 260, 300);
    const float level = std::lerp(0.22f, 0.80f, pour) + 0.30f * over;
    const float since = std::min(age_of(now, cup_time_), age_of(now, kick_time_));
    const float slosh = v.animate ? (0.16f + 0.05f * coin_hits_) * std::exp(-since / 300) : 0;
    const float t = static_cast<float>(ambient_);
    const float k = 2 * pi / std::max(20 * s, (r - l) * 0.9f);
    const auto surface = [&](float x) {
        return bottom - bh * level - bh * slosh * std::sin(k * (x - l) - since * 0.018f)
            - 0.6f * s * std::sin(x * 0.11f / s + t * 2.6f);
    };
    ComPtr<ID2D1RoundedRectangleGeometry> clip;
    if (SUCCEEDED(factory_->CreateRoundedRectangleGeometry(shape, clip.GetAddressOf()))) {
        target_->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), cup_layer_.Get());
        std::vector<D2D1_POINT_2F> liquid;
        for (float x = l - 2 * s; x <= r + 2 * s; x += 3 * s) liquid.push_back({x, surface(x)});
        liquid.push_back({r + 2 * s, surface(r + 2 * s)});
        std::vector<D2D1_POINT_2F> line = liquid;
        liquid.push_back({r + 2 * s, bottom + 2 * s});
        liquid.push_back({l - 2 * s, bottom + 2 * s});
        if (auto body = path(liquid, true)) {
            liquid_->SetStartPoint({0, bottom - bh * level});
            liquid_->SetEndPoint({0, bottom});
            target_->FillGeometry(body.Get(), liquid_.Get());
        }
        if (auto edge = path(line, false)) {
            paint(rgba(blend(gold_, moonlight_, 0.35f), 0.85f));
            target_->DrawGeometry(edge.Get(), solid_.Get(), 1.1f * s, round_.Get());
        }
        // 杯中月：酒面上一小枚月亮的倒影
        const float mx = r - std::min(bh * 0.55f, (r - l) * 0.22f);
        const float my = surface(mx) + bh * 0.14f;
        draw_glow({mx, my}, bh * 0.42f, moonlight_, 0.7f);
        paint(rgba(moonlight_, 0.85f));
        target_->FillEllipse(D2D1::Ellipse({mx, my}, bh * 0.16f, bh * 0.055f), solid_.Get());
        // 气泡
        for (int i = 0; i < 3; ++i) {
            const float phase = std::fmod(t * (0.35f + 0.12f * i) + i * 0.37f, 1.0f);
            const float bx = l + (r - l) * (0.22f + 0.23f * i) + std::sin(t * 3 + i) * 1.5f * s;
            const float by = bottom - 2 * s - phase * (bh * level - 3 * s);
            paint(rgba(moonlight_, 0.35f * (1 - phase)));
            target_->DrawEllipse(D2D1::Ellipse({bx, by}, 1.1f * s, 1.1f * s), solid_.Get(), 0.6f * s);
        }
        // 斟酒 / 铜钱落回时，一道光从杯上扫过
        const float sheen = age_of(now, std::max(cup_time_, kick_time_));
        if (sheen < 420 && sheen_ && v.animate) {
            const float x = std::lerp(l - bh, r + bh, ease_out(sheen / 420));
            sheen_->SetStartPoint({x - bh * 0.7f, top});
            sheen_->SetEndPoint({x + bh * 0.7f, bottom});
            target_->FillRectangle({l, top, r, bottom}, sheen_.Get());
        }
        target_->PopLayer();
    }
    // 金樽的杯沿：外圈金线 + 上沿一道高光
    paint(rgba(gold_, 0.92f));
    target_->DrawRoundedRectangle(shape, solid_.Get(), 1.25f * s);
    paint(rgba(blend(gold_, moonlight_, 0.6f), 0.75f));
    target_->DrawLine({l + radius, top + 0.6f * s}, {r - radius, top + 0.6f * s}, solid_.Get(), 0.8f * s, round_.Get());
}

void WineScene::draw_verse(const InkView& v, float w, float s, ULONGLONG now, float code_end) {
    if (!verse_format_) return;
    const RECT& cb = v.code_bounds;
    const float hold = age_of(now, done_time_);
    const bool showing_done = verse_done_ >= 0 && hold < verse_hold_ms;
    const auto [current, index] = locate(poem_lit_);
    const int verse = showing_done ? verse_done_ : current;
    const int lit = showing_done ? verse_length(verse) : index;
    const std::wstring text = poem[verse].text;
    const float px = formats_px_ * 0.62f;
    const float cell = px * 1.12f;
    const float right = moon_center_.x - moon_r_ - 10 * s - (v.page_label.empty() || v.arrows ? 0 : 34 * s);
    const float left = right - cell * float(text.size());
    const float room = left - code_end - 12 * s;
    if (room < 0) return;   // 拼音太长：诗签让路
    const float fade = clamp01(room / (24 * s));
    const float cy = (cb.top + cb.bottom) / 2.0f;
    // 刚写完一句：整句亮一下
    const float bloom = showing_done ? envelope(hold, 120, 500, 600) : 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const float x = left + cell * float(i) + cell / 2;
        const bool on = static_cast<int>(i) < lit;
        // 这次上屏新点亮的字：先亮成白金，再落回金色
        int global = 0;
        for (int k = 0; k < verse; ++k) global += verse_length(k);
        global += static_cast<int>(i);
        const bool fresh = on && global >= advance_from_ && age_of(now, verse_time_) < 900;
        const float spark = fresh ? 1 - smooth(0, 1, age_of(now, verse_time_) / 900) : 0;
        const float shine = std::max(spark, bloom);
        if (on && shine > 0) draw_glow({x, cy}, cell * (0.9f + 0.5f * bloom), gold_, (dark_ ? 0.55f : 0.35f) * shine);
        // 暮：点亮的字是金的，刚点亮时白金；朝：纸色底上用深赭，刚点亮时偏金
        const COLORREF lit_color = dark_ ? blend(gold_, moonlight_, 0.15f + 0.6f * shine)
                                         : blend(blend(v.colors.muted, RGB(0, 0, 0), 0.25f), v.glow.c, 0.5f * shine);
        const COLORREF color = on ? lit_color : v.colors.muted;
        paint(rgba(color, fade * (on ? 0.95f : (dark_ ? 0.26f : 0.32f))));
        const wchar_t ch[2]{text[i], 0};
        const float lift = spark * 3 * s;
        target_->DrawText(ch, 1, verse_format_.Get(), {x - cell, cy - px - lift, x + cell, cy + px - lift}, solid_.Get());
    }
    // 句前一枚小菱形，和分隔线中间那枚呼应
    const float mx = left - 5 * s;
    const D2D1_POINT_2F d[] = {{mx, cy - 2.4f * s}, {mx + 2.4f * s, cy}, {mx, cy + 2.4f * s}, {mx - 2.4f * s, cy}};
    if (auto diamond = path({d[0], d[1], d[2], d[3]}, true)) {
        paint(rgba(gold_, 0.7f * fade));
        target_->FillGeometry(diamond.Get(), solid_.Get());
    }
    (void)w;
}

void WineScene::draw_finale(const InkView& v, float w, float h, float s, ULONGLONG now) {
    const float age = age_of(now, finale_time_);
    const float a = envelope(age, 380, 2200, 1000);
    if (a <= 0 || !finale_format_) return;
    const wchar_t text[] = L"与尔同销万古愁";
    const float px = formats_px_ * 1.55f;
    const float cy = river_top_ + (h - river_top_) * 0.62f;
    // 大字从左往右写出
    const float written = clamp01(age / 900);
    target_->PushAxisAlignedClip({0, 0, w * (0.08f + 0.92f * ease_out(written)), h}, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    draw_glow({w / 2, cy}, w * 0.32f, gold_, 0.35f * a);
    paint(rgba(gold_, 0.18f * a));
    for (const float dx : {-1.2f, 1.2f})
        target_->DrawText(text, 7, finale_format_.Get(), {dx * s, cy - px, w + dx * s, cy + px}, solid_.Get());
    paint(rgba(blend(gold_, moonlight_, 0.45f), 0.40f * a));
    target_->DrawText(text, 7, finale_format_.Get(), {0, cy - px, w, cy + px}, solid_.Get());
    target_->PopAxisAlignedClip();
    (void)v;
}

void WineScene::draw_content(const InkView& v, float w, float s, ULONGLONG now, IDWriteTextLayout* code_layout) {
    const auto& c = v.colors;
    const RECT& cb = v.code_bounds;
    // 拼音：最新敲下的那个字母闪一下白金
    if (code_layout) {
        paint(rgba(c.muted));
        target_->DrawTextLayout({float(cb.left), float(cb.top)}, code_layout, solid_.Get());
        const float key = age_of(now, key_time_);
        if (key < 300 && v.animate && !v.code.empty()) {
            const UINT32 last = static_cast<UINT32>(v.code.find(L' ') == std::wstring::npos ? v.code.size() - 1
                                                                                               : v.code.find(L' ') - 1);
            FLOAT x = 0, y = 0;
            DWRITE_HIT_TEST_METRICS m{};
            if (SUCCEEDED(code_layout->HitTestTextPosition(last, FALSE, &x, &y, &m))) {
                const float k = 1 - smooth(0, 1, key / 300);
                const D2D1_POINT_2F center{cb.left + m.left + m.width / 2, cb.top + m.top + m.height / 2};
                draw_glow(center, m.height * 0.7f, gold_, 0.6f * k);
                ComPtr<IDWriteTextLayout> one;
                // 只重画最后一个字母：把整行用 hot 色再画一遍，裁到那个字母的格子里
                target_->PushAxisAlignedClip({center.x - m.width / 2 - 1, float(cb.top), center.x + m.width / 2 + 1,
                    float(cb.bottom)}, D2D1_ANTIALIAS_MODE_ALIASED);
                paint(rgba(blend(gold_, moonlight_, 0.7f), k));
                target_->DrawTextLayout({float(cb.left), float(cb.top) - 2 * s * k}, code_layout, solid_.Get());
                target_->PopAxisAlignedClip();
            }
        }
    }
    draw_page_arrows(target_.Get(), solid_.Get(), v, s, gold_);
    if (!v.page_label.empty() && page_format_ && !v.arrows) {
        paint(rgba(c.muted, 0.9f));
        const float right = moon_center_.x - moon_r_ - 6 * s;
        target_->DrawText(v.page_label.c_str(), static_cast<UINT32>(v.page_label.size()), page_format_.Get(),
            {right - 40 * s, float(cb.top), right, float(cb.bottom)}, solid_.Get());
    }
    if (v.items.empty()) return;
    // 拼音与候选之间：一道细金线，中间一枚菱形
    {
        const float y = float(cb.bottom) + v.gap;
        const float x0 = float(v.padding), x1 = w - v.padding;
        const float drawn = v.animate ? ease_out(age_of(now, open_start_) / (open_ms + 160)) : 1.0f;
        const float mid = (x0 + x1) / 2, half = (x1 - x0) / 2 * drawn;
        paint(rgba(gold_, dark_ ? 0.28f : 0.38f));
        target_->DrawLine({mid - half, y}, {mid + half, y}, solid_.Get(), 0.7f * s);
        const D2D1_POINT_2F d[] = {{mid, y - 2.6f * s}, {mid + 2.6f * s, y}, {mid, y + 2.6f * s}, {mid - 2.6f * s, y}};
        if (auto diamond = path({d[0], d[1], d[2], d[3]}, true)) {
            paint(rgba(gold_, 0.75f * drawn));
            target_->FillGeometry(diamond.Get(), solid_.Get());
        }
    }
    draw_cup(v, v.items[std::min(v.focus, v.items.size() - 1)].box, s, now);
    const float items_u = v.animate ? clamp01(age_of(now, items_time_) / items_ms) : 1.0f;
    const float page_u = v.animate ? ease_out(age_of(now, page_time_) / page_ms) : 1.0f;
    const float badge = 19 * s;
    const float inset = 6 * s;
    for (size_t i = 0; i < v.items.size(); ++i) {
        const auto& item = v.items[i];
        const RECT& box = item.box;
        const bool first = i == v.focus;   // 选中（金樽里的那个词）跟着键盘焦点走
        const float cy = (box.top + box.bottom) / 2.0f;
        const float local = v.animate ? clamp01(items_u * 1.3f - float(i) * 0.06f) : 1.0f;
        const float rise = 0.0f;
        const float slide = (1 - page_u) * 14 * s * float(page_dir_);
        // 序号：小圆印里的数字
        const D2D1_POINT_2F center{box.left + inset + badge / 2 + slide, cy + rise};
        const bool hovered = !first && i == v.hover;   // first = 选中
        if (hovered) {
            // 鼠标悬停：一只浅浅的空杯，比首选那只斟满的金樽弱一档。
            const D2D1_ROUNDED_RECT cup = D2D1::RoundedRect(
                {float(box.left) + slide, float(box.top) + 1 * s, float(box.right) + slide, float(box.bottom) - 1 * s}, 6 * s, 6 * s);
            paint(rgba(c.hover_fill(), dark_ ? 0.55f : 0.75f));
            target_->FillRoundedRectangle(cup, solid_.Get());
            paint(rgba(gold_, 0.35f));
            target_->DrawRoundedRectangle(cup, solid_.Get(), 0.8f * s);
        }
        if (!first) {
            paint(rgba(c.badge, dark_ ? 0.85f : 0.9f));
            target_->FillEllipse(D2D1::Ellipse(center, badge * 0.40f, badge * 0.40f), solid_.Get());
            paint(rgba(gold_, 0.45f));
            target_->DrawEllipse(D2D1::Ellipse(center, badge * 0.40f, badge * 0.40f), solid_.Get(), 0.7f * s);
        }
        const wchar_t number[]{static_cast<wchar_t>(L'1' + i), L'\0'};
        if (number_format_) {
            paint(rgba(first ? c.accent : c.badge_text, first ? 0.85f : 1.0f));
            target_->DrawText(number, 1, number_format_.Get(),
                {center.x - badge / 2, center.y - badge / 2, center.x + badge / 2, center.y + badge / 2 - 0.5f * s}, solid_.Get());
        }
        if (!word_format_) continue;
        const float alpha = 0.55f + 0.45f * ease_out(local);
        const D2D1_RECT_F text{center.x + badge / 2 + inset - slide * 0 , float(box.top) + rise,
            float(box.right) - inset + 4 * s + slide, float(box.bottom) + rise};
        if (first) {
            // 金樽里的字：底下压一层暗影，酒色深浅都看得清
            paint(rgba(RGB(0, 0, 0), 0.35f * alpha));
            const D2D1_RECT_F shadow{text.left + 0.8f * s, text.top + 0.9f * s, text.right + 0.8f * s, text.bottom + 0.9f * s};
            target_->DrawText(item.word.c_str(), static_cast<UINT32>(item.word.size()), word_format_.Get(), shadow,
                solid_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        paint(rgba(first ? c.accent : hovered ? c.hover_ink() : c.primary, alpha));
        target_->DrawText(item.word.c_str(), static_cast<UINT32>(item.word.size()), word_format_.Get(), text,
            solid_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}

void WineScene::draw_motes(float s, ULONGLONG now) {
    for (const Mote& m : motes_) {
        if (now < m.start || m.dead) continue;
        const float age = age_of(now, m.start);
        const float u = clamp01(age / m.life);
        switch (m.kind) {
        case Kind::spray: {
            const float a = 1 - u * u;
            draw_glow({m.x, m.y}, m.size * 3.2f, gold_, 0.5f * a);
            paint(rgba(blend(gold_, moonlight_, 0.55f), a));
            target_->FillEllipse(D2D1::Ellipse({m.x, m.y}, m.size * 0.55f, m.size * 0.55f), solid_.Get());
            break;
        }
        case Kind::snow: {
            const float a = std::min(1.0f, age / 160) * (1 - smooth(0.65f, 1.0f, u));
            const COLORREF flake = dark_ ? RGB(244, 246, 255) : RGB(150, 170, 190);
            paint(rgba(flake, 0.9f * a));
            const float r = m.size;
            for (int k = 0; k < 3; ++k) {
                const float ang = m.spin + k * pi / 3;
                const float dx = std::cos(ang) * r, dy = std::sin(ang) * r;
                target_->DrawLine({m.x - dx, m.y - dy}, {m.x + dx, m.y + dy}, solid_.Get(), 0.55f * s, round_.Get());
            }
            target_->FillEllipse(D2D1::Ellipse({m.x, m.y}, 0.6f * s, 0.6f * s), solid_.Get());
            break;
        }
        case Kind::coin: {
            const float fade_in = std::min(1.0f, age / 60);
            const float a = fade_in * (m.home ? 1.0f : 1 - smooth(0.6f, 1.0f, u));
            const float face = std::abs(std::cos(m.spin));
            const float rx = m.size * (0.18f + 0.82f * face), ry = m.size;
            draw_glow({m.x, m.y}, m.size * 2.6f, gold_, 0.35f * a);
            paint(rgba(blend(gold_, RGB(120, 70, 10), 0.25f), a));
            target_->FillEllipse(D2D1::Ellipse({m.x, m.y}, rx, ry), solid_.Get());
            paint(rgba(blend(gold_, moonlight_, 0.5f), a));
            target_->DrawEllipse(D2D1::Ellipse({m.x, m.y}, rx, ry), solid_.Get(), 0.6f * s);
            if (face > 0.45f) {
                // 方孔钱：正面看得见那个方孔
                const float hole = m.size * 0.32f * face;
                paint(rgba(RGB(40, 22, 6), 0.85f * a));
                target_->FillRectangle({m.x - hole, m.y - m.size * 0.32f, m.x + hole, m.y + m.size * 0.32f}, solid_.Get());
            }
            break;
        }
        case Kind::mote: {
            const float a = std::sin(pi * u);
            draw_glow({m.x, m.y}, m.size * 3.5f, gold_, 0.32f * a);
            paint(rgba(blend(gold_, moonlight_, 0.4f), 0.6f * a));
            target_->FillEllipse(D2D1::Ellipse({m.x, m.y}, m.size * 0.5f, m.size * 0.5f), solid_.Get());
            break;
        }
        case Kind::streak: {
            const float a = 1 - u;
            paint(rgba(blend(gold_, moonlight_, 0.3f), 0.65f * a));
            target_->DrawLine({m.x - m.size, m.y}, {m.x, m.y}, solid_.Get(), 1.1f * s, round_.Get());
            break;
        }
        }
    }
}

bool WineScene::present(HWND window, const InkView& v, ULONGLONG now) {
    const double t0 = profiling() ? qpc_us() : 0;
    if (v.width <= 0 || v.height <= 0 || v.panel_width <= 0 || v.panel_height <= 0) return false;
    if (!ensure_device() || !ensure_surface(v.width, v.height)) return false;
    ensure_formats(v.font_px);
    ensure_theme(v);
    const float s = v.dpi / 96.0f;
    last_s_ = s;
    const float dt = last_frame_ ? std::min(0.1f, float(now - last_frame_) / 1000) : 0;
    last_frame_ = now;
    const float h = float(v.panel_height);

    ComPtr<IDWriteTextLayout> code_layout;
    float code_end = float(v.code_bounds.left), code_y = (v.code_bounds.top + v.code_bounds.bottom) / 2.0f;
    if (!v.code.empty()) {
        const bool cjk = std::any_of(v.code.begin(), v.code.end(), [](wchar_t ch) { return ch >= 0x2E80; });
        IDWriteTextFormat* format = cjk ? code_cjk_format_.Get() : code_format_.Get();
        if (format && SUCCEEDED(dwrite_->CreateTextLayout(v.code.c_str(), static_cast<UINT32>(v.code.size()), format,
                4000.0f, float(std::max(1L, v.code_bounds.bottom - v.code_bounds.top)), code_layout.GetAddressOf()))) {
            DWRITE_TEXT_METRICS metrics{};
            if (SUCCEEDED(code_layout->GetMetrics(&metrics))) code_end += metrics.widthIncludingTrailingWhitespace;
        }
    }
    // 河面在候选行的中线略下：字压在河上，金樽浮在水面
    if (!v.items.empty()) {
        const RECT& b = v.items.front().box;
        river_top_ = b.top + (b.bottom - b.top) * 0.52f;
    } else {
        river_top_ = h * 0.62f;
    }
    observe(v, now, s, code_end, code_y);

    target_w_ = float(v.panel_width);
    const float room = float(v.width - v.left) - 2 * s;
    if (v.animate && !v.plain) {
        if (target_w_ < shown_w_) shown_w_ = target_w_;
        else shown_w_ += (target_w_ - shown_w_) * (1 - std::exp(-dt / 0.05f));
        if (std::abs(shown_w_ - target_w_) < 0.5f) shown_w_ = target_w_;
    } else {
        shown_w_ = target_w_;
    }
    shown_w_ = std::min(shown_w_, room);
    const float w = shown_w_;
    if (!v.plain) step(v, now, dt, s);

    RECT bounds{0, 0, v.width, v.height};
    if (FAILED(target_->BindDC(dc_, &bounds))) return false;
    target_->BeginDraw();
    target_->Clear({0, 0, 0, 0});
    target_->SetTransform(D2D1::Matrix3x2F::Translation(float(v.left), float(v.top)));
    if (v.plain) {
        paint(rgba(v.colors.surface));
        target_->FillRectangle({0, 0, float(v.panel_width), h}, solid_.Get());
        paint(rgba(v.colors.border));
        target_->DrawRectangle({0.5f, 0.5f, v.panel_width - 0.5f, h - 0.5f}, solid_.Get(), 1);
        if (!v.items.empty()) {
            paint(rgba(v.colors.selected));
            const RECT& b = v.items[std::min(v.focus, v.items.size() - 1)].box;
            target_->FillRectangle({float(b.left), float(b.top), float(b.right), float(b.bottom)}, solid_.Get());
        }
        if (v.hover != v.focus && v.hover < v.items.size()) {
            paint(rgba(v.colors.hover_fill()));
            const RECT& b = v.items[v.hover].box;
            target_->FillRectangle({float(b.left), float(b.top), float(b.right), float(b.bottom)}, solid_.Get());
        }
        moon_center_ = {w + 100 * s, 0};
        moon_r_ = 0;
        // 高对比度：只画字，不画金樽
        const auto& c = v.colors;
        if (code_layout) {
            paint(rgba(c.primary));
            target_->DrawTextLayout({float(v.code_bounds.left), float(v.code_bounds.top)}, code_layout.Get(), solid_.Get());
        }
        for (size_t i = 0; i < v.items.size() && word_format_; ++i) {
            const RECT& b = v.items[i].box;
            const std::wstring label = std::to_wstring(i + 1) + L" " + v.items[i].word;
            paint(rgba(i == v.focus ? c.accent : i == v.hover ? c.hover_ink() : c.primary));
            target_->DrawText(label.c_str(), static_cast<UINT32>(label.size()), word_format_.Get(),
                {float(b.left) + 6 * s, float(b.top), float(b.right), float(b.bottom)}, solid_.Get());
        }
    } else {
        // 进场：150 ms 淡入、上浮 3 px。退场：一道柔边从左往右推过面板，被推过的地方化进河里，
        // 整块面板同时顺流向右漂一点。两者都用同一个外层图层，粒子也一起淡掉。
        float layer_alpha = 1, drift_x = 0, drift_y = 0;
        bool wiping = false;
        if (v.animate) {
            const float in = ease_out(age_of(now, open_start_) / fade_in_ms);
            layer_alpha = in;
            drift_y = (1 - in) * 3 * s;
            if (close_start_ && now >= sweep_start_) {
                const float u = clamp01(age_of(now, sweep_start_) / sweep_ms);
                const float feather = 0.45f * w;
                const float front = std::lerp(-feather, w + 2 * s, ease_in(u));
                drift_x = 16 * s * ease_in(u);
                if (wipe_) {
                    wipe_->SetStartPoint({front, 0});
                    wipe_->SetEndPoint({front + feather, 0});
                    wiping = true;
                }
            }
        }
        target_->SetTransform(D2D1::Matrix3x2F::Translation(float(v.left) + drift_x, float(v.top) + drift_y));
        const bool faded = wiping || layer_alpha < 0.999f;
        if (faded) {
            target_->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                D2D1::IdentityMatrix(), layer_alpha, wiping ? wipe_.Get() : nullptr), fade_layer_.Get());
        }
        const float open = 1.0f;
        draw_shell(v, w, h, s, now);
        ComPtr<ID2D1RoundedRectangleGeometry> panel;
        const float r = 9 * s;
        if (SUCCEEDED(factory_->CreateRoundedRectangleGeometry(D2D1::RoundedRect({0, 0, w, h}, r, r), panel.GetAddressOf()))) {
            target_->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), panel.Get()), layer_.Get());
            draw_sky(v, w, h, s, now);
            draw_river(v, w, h, s, now);
            draw_finale(v, w, h, s, now);
            // 诗句「钟鼓馔玉」：一圈钟声从中心荡开
            const float ring = age_of(now, ring_time_);
            if (ring < ring_ms) {
                const float u = ring / ring_ms;
                for (int k = 0; k < 2; ++k) {
                    const float uk = clamp01(u - k * 0.18f);
                    if (uk <= 0) continue;
                    paint(rgba(gold_, 0.55f * (1 - uk)));
                    target_->DrawEllipse(D2D1::Ellipse({w / 2, h / 2}, w * 0.6f * ease_out(uk), h * 1.1f * ease_out(uk)),
                        solid_.Get(), (2.2f * (1 - uk) + 0.4f) * s);
                }
            }
            draw_content(v, w, s, now, code_layout.Get());
            draw_verse(v, w, s, now, code_end);
            // 诗句写完：一道月光斜扫过整块面板
            const float glint = std::min(age_of(now, glint_time_), age_of(now, done_time_));
            if (glint < glint_ms && sheen_ && v.animate) {
                const float x = std::lerp(-0.3f * w, 1.3f * w, ease_out(glint / glint_ms));
                sheen_->SetStartPoint({x - 40 * s, 0});
                sheen_->SetEndPoint({x + 40 * s, h * 0.6f});
                target_->FillRectangle({0, 0, w, h}, sheen_.Get());
            }
            target_->PopLayer();
        }
        // 边框：外金线 + 内细线 + 四角回纹
        {
            const auto& c = v.colors;
            paint(rgba(c.border, 0.9f * open));
            target_->DrawRoundedRectangle(D2D1::RoundedRect({0.5f * s, 0.5f * s, w - 0.5f * s, h - 0.5f * s}, r, r),
                solid_.Get(), 1.0f * s);
            const float in = 3.5f * s;
            paint(rgba(c.border, 0.32f * open));
            target_->DrawRoundedRectangle(D2D1::RoundedRect({in, in, w - in, h - in}, r - 2 * s, r - 2 * s), solid_.Get(),
                0.6f * s);
            paint(rgba(c.border, 0.85f * open));
            const float arm = 9 * s, k = 6 * s;
            for (int corner = 0; corner < 4; ++corner) {
                const float sx = corner & 1 ? -1.0f : 1.0f, sy = corner & 2 ? -1.0f : 1.0f;
                const float x = corner & 1 ? w - k : k, y = corner & 2 ? h - k : k;
                // 回纹：一道折回的小钩
                const D2D1_POINT_2F hook[] = {{x + sx * arm, y}, {x, y}, {x, y + sy * arm * 0.9f},
                    {x + sx * arm * 0.45f, y + sy * arm * 0.9f}, {x + sx * arm * 0.45f, y + sy * arm * 0.45f}};
                if (auto g = path({hook[0], hook[1], hook[2], hook[3], hook[4]}, false))
                    target_->DrawGeometry(g.Get(), solid_.Get(), 0.9f * s, round_.Get());
            }
        }
        if (v.animate) draw_pour(v, w, h, s, now, pour_time_);
        draw_motes(s, now);
        if (faded) target_->PopLayer();
    }
    const HRESULT drawn = target_->EndDraw();
    if (FAILED(drawn) && GetEnvironmentVariableW(L"OPENIME_WINE_DEBUG", nullptr, 0)) std::printf("EndDraw %08lx\n", drawn);
    if (drawn == D2DERR_RECREATE_TARGET) {
        target_.Reset();
        glow_.Reset();
        layer_.Reset();
        cup_layer_.Reset();
        fade_layer_.Reset();
        wipe_.Reset();
        return false;
    }
    if (!window) return true;
    RECT screen{};
    GetWindowRect(window, &screen);
    POINT position{screen.left, screen.top}, source{};
    SIZE size{v.width, v.height};
    BLENDFUNCTION blend_function{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    const bool shown = UpdateLayeredWindow(window, nullptr, &position, &size, dc_, &source, 0, &blend_function, ULW_ALPHA) != FALSE;
    if (profiling()) {
        wchar_t file_path[MAX_PATH]{};
        GetTempPathW(MAX_PATH, file_path);
        wcscat_s(file_path, L"openime-wine.log");
        FILE* file = nullptr;
        if (_wfopen_s(&file, file_path, L"a") == 0 && file) {
            std::fprintf(file, "%dx%d motes %zu surges %zu frame %.0f us\n", v.width, v.height, motes_.size(),
                surges_.size(), qpc_us() - t0);
            std::fclose(file);
        }
    }
    return shown;
}
