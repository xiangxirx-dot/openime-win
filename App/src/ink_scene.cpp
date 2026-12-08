// SPDX-License-Identifier: GPL-3.0-or-later
#include "ink_scene.h"
#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <utility>
#include <cstdio>

using Microsoft::WRL::ComPtr;

namespace {
constexpr float pi = 3.14159265f;
// 时间轴（毫秒）。打字流畅优先：开卷与字的洇开都在 0.25 秒内完成。
constexpr float open_ms = 240, stroke_ms = 150, items_ms = 110, page_ms = 260;
constexpr float drop_ms = 760, absorb_ms = 380, fleck_ms = 520;
constexpr float seal_drop_ms = 110, seal_hold_ms = 380, roll_ms = 330, smoke_tail_ms = 460;

float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }
float ease_out(float u) { u = clamp01(u); const float k = 1 - u; return 1 - k * k * k; }
float ease_in(float u) { u = clamp01(u); return u * u * u; }
float smooth(float a, float b, float x) {
    const float t = clamp01((x - a) / (b - a));
    return t * t * (3 - 2 * t);
}
D2D1_COLOR_F rgba(COLORREF c, float a = 1) {
    return {GetRValue(c) / 255.f, GetGValue(c) / 255.f, GetBValue(c) / 255.f, a};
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
float noise(float x, unsigned seed) {
    const float fl = std::floor(x);
    const unsigned i = static_cast<unsigned>(static_cast<int>(fl));
    float f = x - fl;
    const float a = hash01(i * 374761393U + seed * 668265263U);
    const float b = hash01((i + 1) * 374761393U + seed * 668265263U);
    f = f * f * (3 - 2 * f);
    return a + (b - a) * f;
}
unsigned word_hash(const std::wstring& text) {
    unsigned h = 2166136261U;
    for (wchar_t c : text) h = (h ^ static_cast<unsigned>(c)) * 16777619U;
    return h;
}
float age_of(ULONGLONG now, ULONGLONG start) { return start && now >= start ? float(now - start) : 1e9f; }

// 一笔毛笔横画的轮廓：藏锋起笔（钝圆头 + 顿笔）、行笔微波、出锋收尾（渐细 + 毛边）。
std::vector<D2D1_POINT_2F> brush_outline(float x0, float x1, float cy, float h, unsigned seed, float tilt,
    float tail_from = 0.68f) {
    constexpr int n = 40;
    D2D1_POINT_2F top[n + 1], bottom[n + 1];
    const float phase = float(seed % 97) * 0.13f;
    for (int i = 0; i <= n; ++i) {
        const float u = i / float(n);
        const float x = x0 + (x1 - x0) * u;
        const float head = 0.66f + 0.34f * smooth(0.0f, 0.06f, u);
        const float press = 1 + 0.12f * std::exp(-std::pow((u - 0.06f) / 0.05f, 2.0f));
        const float tail = 1 - 0.86f * std::pow(smooth(tail_from, 1.0f, u), 1.4f);
        const float wobble = 1 + 0.14f * (noise(u * 7 + phase, seed) - 0.5f);
        const float half = h * 0.5f * head * press * tail * wobble;
        const float center = cy + h * 0.05f * std::sin(u * 2.4f + phase) - tilt * h * (u - 0.5f);
        const float rough_from = tail_from - 0.12f;
        const float rough = u > rough_from ? (noise(u * 46, seed + 3) - 0.5f) * h * 0.16f * (u - rough_from) / (1 - rough_from) : 0;
        top[i] = {x, center - half + rough};
        bottom[i] = {x, center + half * (1 - 0.12f * u) - rough * 0.7f};
    }
    std::vector<D2D1_POINT_2F> points;
    points.reserve(2 * n + 16);
    for (int i = 0; i <= n; ++i) points.push_back(top[i]);
    const float end_mid = (top[n].y + bottom[n].y) / 2;
    points.push_back({x1 + h * 0.10f, end_mid - h * 0.03f}); // 出锋的尖
    for (int i = n; i >= 0; --i) points.push_back(bottom[i]);
    const float mid = (top[0].y + bottom[0].y) / 2, ry = (bottom[0].y - top[0].y) / 2, rx = ry * 0.62f;
    for (int k = 1; k < 10; ++k) {
        const float a = pi / 2 + pi * k / 10.0f;
        points.push_back({x0 + rx * std::cos(a), mid + ry * std::sin(a)});
    }
    return points;
}
}

InkScene::~InkScene() {
    release_surface();
    target_.Reset();
    word_format_.Reset();
    code_format_.Reset();
    code_cjk_format_.Reset();
    number_format_.Reset();
    page_format_.Reset();
    seal_format_.Reset();
    dwrite_.Reset();
    if (dwrite_module_) FreeLibrary(dwrite_module_);
}

void InkScene::warm_up(const InkView& view) {
    // 离屏完整画一帧：建好 D2D / DirectWrite、载入字体、渐变画刷和背景缓存，然后清掉动画状态。
    present(nullptr, view, GetTickCount64());
    reset();
}

void InkScene::reset() {
    open_start_ = close_start_ = roll_start_ = last_frame_ = last_activity_ = 0;
    items_time_ = stroke_time_ = page_time_ = 0;
    ambient_ = 0;
    shown_w_ = target_w_ = last_paper_w_ = 0;
    have_view_ = false;
    last_code_.clear();
    last_page_.clear();
    last_words_.clear();
    drops_.clear();
    flecks_.clear();
    puffs_.clear();
    seal_ = {};
}

bool InkScene::ensure_device() {
    if (!factory_ && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()))) return false;
    if (!target_) {
        const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        if (FAILED(factory_->CreateDCRenderTarget(&properties, target_.GetAddressOf()))) return false;
        target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        if (FAILED(target_->CreateSolidColorBrush({0, 0, 0, 1}, solid_.ReleaseAndGetAddressOf()))) {
            target_.Reset();
            return false;
        }
        theme_key_ = ~0ull;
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

void InkScene::release_surface() {
    if (dc_ && original_) SelectObject(dc_, original_);
    if (bitmap_) DeleteObject(bitmap_);
    if (dc_) DeleteDC(dc_);
    dc_ = nullptr;
    bitmap_ = nullptr;
    original_ = nullptr;
    surface_w_ = surface_h_ = 0;
}

bool InkScene::ensure_surface(int width, int height) {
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
    original_ = SelectObject(dc_, bitmap_);
    surface_w_ = w;
    surface_h_ = h;
    return true;
}

void InkScene::ensure_formats(float px) {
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
    make(L"KaiTi", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, px, word_format_, DWRITE_TEXT_ALIGNMENT_LEADING);
    make(L"Georgia", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_ITALIC, px * 0.80f, code_format_,
        DWRITE_TEXT_ALIGNMENT_LEADING);
    make(L"KaiTi", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, px * 0.95f, code_cjk_format_,
        DWRITE_TEXT_ALIGNMENT_LEADING);
    make(L"Georgia", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, px * 0.60f, number_format_,
        DWRITE_TEXT_ALIGNMENT_CENTER);
    make(L"Georgia", DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_ITALIC, px * 0.66f, page_format_,
        DWRITE_TEXT_ALIGNMENT_TRAILING);
    make(L"KaiTi", DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, px * 1.02f, seal_format_,
        DWRITE_TEXT_ALIGNMENT_CENTER);
}

void InkScene::ensure_theme(const InkView& v) {
    const auto& c = v.colors;
    unsigned long long key = 1469598103934665603ull;
    for (COLORREF value : {c.surface, c.border, c.primary, c.muted, c.accent, c.selected, c.badge, c.badge_text,
             v.glow.deep, v.glow.a, v.glow.b, v.glow.c, v.glow.hot})
        key = (key ^ value) * 1099511628211ull;
    if (key == theme_key_ && mist_) return;
    theme_key_ = key;
    const bool dark = luma(c.surface) < 0.45f;
    const auto radial = [&](COLORREF color, std::initializer_list<std::pair<float, float>> stops,
                            ComPtr<ID2D1RadialGradientBrush>& out) {
        D2D1_GRADIENT_STOP g[8]{};
        UINT n = 0;
        for (const auto& [position, alpha] : stops) g[n++] = {position, rgba(color, alpha)};
        ComPtr<ID2D1GradientStopCollection> collection;
        out.Reset();
        if (SUCCEEDED(target_->CreateGradientStopCollection(g, n, collection.GetAddressOf())))
            target_->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties({0, 0}, {0, 0}, 1, 1),
                collection.Get(), out.GetAddressOf());
    };
    const auto linear = [&](std::initializer_list<std::pair<float, D2D1_COLOR_F>> stops,
                            ComPtr<ID2D1LinearGradientBrush>& out) {
        D2D1_GRADIENT_STOP g[8]{};
        UINT n = 0;
        for (const auto& [position, color] : stops) g[n++] = {position, color};
        ComPtr<ID2D1GradientStopCollection> collection;
        out.Reset();
        if (SUCCEEDED(target_->CreateGradientStopCollection(g, n, collection.GetAddressOf())))
            target_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({0, 0}, {0, 1}),
                collection.Get(), out.GetAddressOf());
    };
    // 墨色取自皮肤的正文色：亮底是浓墨，暗底自然变成银灰的「夜墨」。
    const COLORREF ink = c.primary;
    radial(c.surface, {{0.0f, 0.94f}, {0.5f, 0.62f}, {1.0f, 0.0f}}, mist_);
    radial(ink, {{0.0f, 0.50f}, {0.55f, 0.30f}, {0.84f, 0.42f}, {0.93f, 0.22f}, {1.0f, 0.0f}}, drop_);
    radial(dark ? c.muted : ink, {{0.0f, 0.55f}, {0.40f, 0.32f}, {1.0f, 0.0f}}, smoke_);
    radial(dark ? blend(v.glow.hot, RGB(255, 255, 255), 0.55f) : v.glow.c,
        {{0.0f, 0.40f}, {0.30f, 0.16f}, {1.0f, 0.0f}}, halo_);
    const COLORREF hill = blend(c.surface, c.muted, dark ? 0.85f : 1.0f);
    linear({{0.0f, rgba(hill, 1)}, {0.45f, rgba(hill, 0.55f)}, {1.0f, rgba(hill, 0)}}, mountain_);
    const COLORREF wood = v.glow.deep;
    linear({{0.0f, rgba(blend(wood, RGB(0, 0, 0), 0.45f))}, {0.38f, rgba(blend(wood, RGB(255, 236, 200), 0.32f))},
               {0.62f, rgba(wood)}, {1.0f, rgba(blend(wood, RGB(0, 0, 0), 0.55f))}}, roller_);
    linear({{0.0f, rgba(RGB(0, 0, 0), dark ? 0.34f : 0.12f)}, {1.0f, rgba(RGB(0, 0, 0), 0)}}, edge_);
    linear({{0.0f, rgba(c.selected, 1)}, {0.55f, rgba(c.selected, 0.94f)}, {1.0f, rgba(c.selected, 0.80f)}}, stroke_);
}

ComPtr<ID2D1PathGeometry> InkScene::polygon(const D2D1_POINT_2F* points, size_t count) const {
    ComPtr<ID2D1PathGeometry> geometry;
    if (count < 3 || FAILED(factory_->CreatePathGeometry(geometry.GetAddressOf()))) return nullptr;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geometry->Open(sink.GetAddressOf()))) return nullptr;
    sink->BeginFigure(points[0], D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLines(points + 1, static_cast<UINT32>(count - 1));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sink->Close())) return nullptr;
    return geometry;
}

void InkScene::fill(const std::vector<D2D1_POINT_2F>& points, ID2D1Brush* brush) const {
    if (auto geometry = polygon(points)) rt_->FillGeometry(geometry.Get(), brush);
}

void InkScene::paint(const D2D1_COLOR_F& color) { solid_->SetColor(color); }

void InkScene::spawn_flecks(float x, float y, float s, ULONGLONG now, int count, bool red, float power) {
    for (int i = 0; i < count; ++i) {
        const float angle = -pi * (0.08f + 0.84f * rnd(seed_));
        const float speed = (70 + 150 * rnd(seed_)) * s * power;
        Fleck f{now, x, y, std::cos(angle) * speed, std::sin(angle) * speed,
            (0.7f + 1.1f * rnd(seed_)) * s * (red ? 1.25f : 1.0f), fleck_ms * (0.7f + 0.5f * rnd(seed_)), red};
        flecks_.push_back(f);
    }
    if (flecks_.size() > 80) flecks_.erase(flecks_.begin(), flecks_.begin() + static_cast<long long>(flecks_.size() - 80));
}

void InkScene::commit(ULONGLONG now, RECT box, const std::wstring& word, bool closing) {
    seal_ = {};
    seal_.start = now;
    seal_.box = box;
    seal_.ch = word.empty() ? L'印' : word.front();
    seal_.closing = closing;
    seal_.seed = word_hash(word) ^ static_cast<unsigned>(now);
    last_activity_ = now;
}

void InkScene::close(ULONGLONG now) {
    close_start_ = now;
    // 刚盖完印就关：等印落稳、朱砂溅开，再收卷。
    const float since_seal = age_of(now, seal_.start);
    roll_start_ = since_seal < seal_hold_ms ? seal_.start + static_cast<ULONGLONG>(seal_hold_ms) : now;
}

bool InkScene::exit_done(ULONGLONG now) const {
    return close_start_ && now >= roll_start_ + static_cast<ULONGLONG>(roll_ms + smoke_tail_ms);
}

UINT InkScene::interval(ULONGLONG now) const {
    if (close_start_) return 16;
    const bool busy = age_of(now, open_start_) < open_ms + 120 || age_of(now, stroke_time_) < stroke_ms
        || age_of(now, items_time_) < items_ms + 120 || age_of(now, page_time_) < page_ms
        || age_of(now, seal_.start) < 1000 || !drops_.empty() || !flecks_.empty() || !puffs_.empty()
        || std::abs(shown_w_ - target_w_) > 0.5f;
    if (busy) return 16;
    return age_of(now, last_activity_) < 5200 ? 33 : 0;
}

void InkScene::observe(const InkView& v, ULONGLONG now, float s, float code_end, float code_y) {
    std::vector<std::wstring> words;
    words.reserve(v.items.size());
    for (const auto& item : v.items) words.push_back(item.word);
    const bool animate = v.animate && !close_start_;
    if (!have_view_) {
        have_view_ = true;
        open_start_ = items_time_ = stroke_time_ = last_activity_ = now;
        shown_w_ = std::min(static_cast<float>(v.panel_width), 16 * s);
        if (animate && !v.code.empty() && !v.items.empty())
            drops_.push_back({now + 90, code_end, code_y, mixbits(seed_++), false});
    } else if (animate) {
        if (v.code != last_code_) {
            last_activity_ = now;
            const bool grew = v.code.size() >= last_code_.size();
            if (grew) {
                drops_.push_back({now, code_end, code_y, mixbits(seed_ += 7), false});
                spawn_flecks(code_end, code_y, s, now, 4 + static_cast<int>(rnd(seed_) * 3), false, 1.0f);
            } else {
                drops_.push_back({now, last_code_end_, last_code_y_, mixbits(seed_ += 7), true});
            }
            if (drops_.size() > 14) drops_.erase(drops_.begin());
        } else if (v.page_label != last_page_ && !v.page_label.empty()) {
            const int before = last_page_.empty() ? 1 : _wtoi(last_page_.c_str());
            const int after = _wtoi(v.page_label.c_str());
            page_dir_ = after >= before ? 1 : -1;
            page_time_ = now;
            last_activity_ = now;
        }
        if (words != last_words_) items_time_ = now;
        // 选中的词换了（换首选，或方向键挪了焦点）：那一笔横画重新扫一遍。
        if (words.empty() != last_words_.empty() || (!words.empty() && words.front() != last_words_.front())
            || v.focus != last_focus_)
            stroke_time_ = now;
    }
    if (!words.empty()) stroke_seed_ = word_hash(words[std::min(v.focus, words.size() - 1)]);
    last_focus_ = v.focus;
    last_code_ = v.code;
    last_page_ = v.page_label;
    last_words_ = std::move(words);
    last_code_end_ = code_end;
    last_code_y_ = code_y;
}

void InkScene::draw_paper(const InkView& v, float w, float s, bool dark) {
    const float h = static_cast<float>(v.panel_height);
    if (w <= 1) return;
    // 挂在桌面上的投影：几层放大的淡黑圆角矩形，省掉一次模糊。
    for (int i = 2; i >= 1; --i) {
        const float d = i * 3.6f * s;
        paint(rgba(RGB(0, 0, 0), dark ? 0.15f : 0.075f));
        rt_->FillRoundedRectangle({{-d * 0.6f, -d * 0.3f + 2 * s, w + d * 0.6f, h + d + 2 * s}, d, d}, solid_.Get());
    }
    // 纸、纸纹、远山、裱边都在缓存位图里，按当前展开的宽度贴出来。
    if (backdrop_) {
        const float cw = std::min(w, static_cast<float>(backdrop_w_));
        const float ch = std::min(h, static_cast<float>(backdrop_h_));
        rt_->DrawBitmap(backdrop_.Get(), {0, 0, cw, ch}, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, {0, 0, cw, ch});
    }
    // 贴近卷轴处纸面弯曲的暗部。
    if (edge_) {
        const float e = 11 * s;
        edge_->SetStartPoint({0, 0});
        edge_->SetEndPoint({e, 0});
        rt_->FillRectangle({0, 0, std::min(e, w), h}, edge_.Get());
        edge_->SetStartPoint({w, 0});
        edge_->SetEndPoint({w - e, 0});
        rt_->FillRectangle({std::max(0.0f, w - e), 0, w, h}, edge_.Get());
    }
}

// 静态背景：宣纸纤维 + 三重远山，画进透明的离屏位图。只在高度、DPI、配色变化
// 或窗口变得比位图还宽时重画——每帧只剩一次贴图，打字时才跟得上手。
void InkScene::draw_backdrop(const InkView& v, float w, float s, bool dark) {
    const float h = static_cast<float>(v.panel_height);
    paint(rgba(v.colors.surface));
    rt_->FillRectangle({0, 0, w, h}, solid_.Get());
    // 纸的明暗：上亮下暗，模拟悬挂时的受光。
    paint(rgba(dark ? RGB(0, 0, 0) : RGB(120, 92, 50), dark ? 0.16f : 0.05f));
    rt_->FillRectangle({0, h * 0.55f, w, h}, solid_.Get());
    paint(rgba(RGB(255, 255, 255), dark ? 0.025f : 0.18f));
    rt_->FillRectangle({0, 0, w, h * 0.35f}, solid_.Get());
    // 宣纸纤维：固定种子、固定像素位置，画卷展开时纹理不跟着「游泳」。
    if (!fibers_ || std::abs(fibers_scale_ - s) > 0.001f) {
        fibers_.Reset();
        fibers_scale_ = s;
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(factory_->CreatePathGeometry(fibers_.GetAddressOf())) && SUCCEEDED(fibers_->Open(sink.GetAddressOf()))) {
            unsigned state = 0xf1be7u;
            for (int i = 0; i < 170; ++i) {
                const float x = rnd(state) * 1500 * s, y = rnd(state) * 280 * s;
                const float length = (5 + 16 * rnd(state)) * s, angle = (rnd(state) - 0.5f) * 2.6f;
                const D2D1_POINT_2F a{x, y}, b{x + std::cos(angle) * length, y + std::sin(angle) * length};
                const D2D1_POINT_2F m{(a.x + b.x) / 2 + (rnd(state) - 0.5f) * 4 * s, (a.y + b.y) / 2 + (rnd(state) - 0.5f) * 4 * s};
                sink->BeginFigure(a, D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddQuadraticBezier({m, b});
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
            }
            if (FAILED(sink->Close())) fibers_.Reset();
        } else {
            fibers_.Reset();
        }
    }
    if (fibers_) {
        paint(rgba(v.colors.muted, dark ? 0.10f : 0.085f));
        rt_->DrawGeometry(fibers_.Get(), solid_.Get(), 0.6f * s);
    }
    // 三重远山：远淡近浓，越往卷尾越高，卷首（拼音和首选所在）留白。
    struct Ridge { float base, amp, alpha, k1, k2; unsigned seed; };
    const Ridge ridges[]{
        {0.60f, 0.50f, dark ? 0.40f : 0.22f, 150, 61, 11},
        {0.78f, 0.40f, dark ? 0.52f : 0.30f, 108, 45, 23},
        {0.95f, 0.30f, dark ? 0.66f : 0.40f, 80, 31, 37},
    };
    // 渐变画刷要在离屏目标自己身上建：窗口目标的渐变画刷拿到这里画不出东西。
    ComPtr<ID2D1LinearGradientBrush> hills;
    {
        const COLORREF hill = dark ? blend(v.colors.surface, v.colors.muted, 0.9f) : v.colors.muted;
        const D2D1_GRADIENT_STOP stops[]{{0.0f, rgba(hill, 1)}, {0.45f, rgba(hill, 0.55f)}, {1.0f, rgba(hill, 0)}};
        ComPtr<ID2D1GradientStopCollection> collection;
        if (SUCCEEDED(rt_->CreateGradientStopCollection(stops, 3, collection.GetAddressOf())))
            rt_->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({0, 0}, {0, 1}), collection.Get(),
                hills.GetAddressOf());
    }
    std::vector<D2D1_POINT_2F> points;
    for (const auto& ridge : ridges) {
        points.clear();
        float peak = h;
        const float step = 3 * s;
        for (float x = 0;; x += step) {
            const float xx = std::min(x, w);
            const float envelope = 0.18f + 0.82f * smooth(70 * s, 420 * s, xx);
            const float p1 = 1 - std::abs(std::sin(xx / (ridge.k1 * s) + float(ridge.seed)));
            const float p2 = 1 - std::abs(std::sin(xx / (ridge.k2 * s) + float(ridge.seed) * 1.7f));
            const float grain = noise(xx / (7 * s), ridge.seed) + 0.5f * noise(xx / (3 * s), ridge.seed + 9);
            const float lift = (0.64f * std::pow(p1, 1.7f) + 0.28f * p2 * p2 + 0.06f * grain) * ridge.amp * h * envelope;
            const float y = ridge.base * h - lift;
            points.push_back({xx, y});
            peak = std::min(peak, y);
            if (xx >= w) break;
        }
        points.push_back({w, h});
        points.push_back({0, h});
        if (!hills) continue;
        hills->SetStartPoint({0, peak});
        hills->SetEndPoint({0, ridge.base * h + 0.06f * h});
        hills->SetOpacity(ridge.alpha);
        fill(points, hills.Get());
    }
    // 裱边：上下两条绫子色细带，像装裱好的手卷。
    const float band = 3.2f * s;
    paint(rgba(v.colors.border, dark ? 0.55f : 0.50f));
    rt_->FillRectangle({0, 0, w, band}, solid_.Get());
    rt_->FillRectangle({0, h - band, w, h}, solid_.Get());
    paint(rgba(v.colors.border, 0.85f));
    rt_->FillRectangle({0, band, w, band + std::max(1.0f, 0.8f * s)}, solid_.Get());
    rt_->FillRectangle({0, h - band - std::max(1.0f, 0.8f * s), w, h - band}, solid_.Get());
}

void InkScene::draw_scenery(const InkView& v, float w, float s, bool dark) {
    const float h = static_cast<float>(v.panel_height);
    const float t = static_cast<float>(ambient_);
    // 月（夜墨）或朱日（宣纸）：位置相对卷首固定，画卷越展越开才露出来。
    const D2D1_POINT_2F orb{std::max(230 * s, w - 132 * s), 15 * s + h * 0.08f};
    const float r = 9.5f * s;
    if (halo_) {
        halo_->SetCenter(orb);
        halo_->SetRadiusX(r * 3.6f);
        halo_->SetRadiusY(r * 3.6f);
        rt_->FillEllipse({orb, r * 3.6f, r * 3.6f}, halo_.Get());
    }
    paint(dark ? rgba(blend(v.glow.hot, RGB(255, 255, 255), 0.6f), 0.55f) : rgba(v.glow.c, 0.20f));
    rt_->FillEllipse({orb, r, r}, solid_.Get());
    if (dark) {
        // 月面上两块淡淡的阴影，免得像一盏灯。
        paint(rgba(v.colors.surface, 0.12f));
        rt_->FillEllipse({{orb.x - r * 0.3f, orb.y - r * 0.2f}, r * 0.32f, r * 0.26f}, solid_.Get());
        rt_->FillEllipse({{orb.x + r * 0.35f, orb.y + r * 0.3f}, r * 0.22f, r * 0.18f}, solid_.Get());
    }
    // 山腰的游雾：纸色的柔光团缓慢横移，山影时隐时现。
    if (mist_) {
        for (int i = 0; i < 4; ++i) {
            const float span = std::max(w, 300 * s) + 260 * s;
            const float speed = (5.5f + 2.5f * i) * s;
            const float x = std::fmod(i * 210 * s + t * speed, span) - 130 * s;
            const float y = h * (0.62f + 0.11f * (i % 3)) + std::sin(t * 0.4f + i) * 2 * s;
            const float rx = (95 + 25 * (i % 2)) * s, ry = (9 + 3 * (i % 3)) * s;
            mist_->SetCenter({x, y});
            mist_->SetRadiusX(rx);
            mist_->SetRadiusY(ry);
            rt_->FillEllipse({{x, y}, rx, ry}, mist_.Get());
        }
    }
    // 归雁：三只小「人」字，翅膀随环境时钟轻扇。
    paint(rgba(v.colors.muted, dark ? 0.55f : 0.50f));
    for (int i = 0; i < 3; ++i) {
        const float span = std::max(w, 300 * s) + 80 * s;
        const float x = std::fmod(orb.x - 96 * s + i * 17 * s + t * 6.5f * s, span) - 20 * s;
        const float y = orb.y + (i == 1 ? -5.0f : 3.0f + i) * s + std::sin(t * 0.8f + i * 2) * 1.2f * s;
        const float flap = std::sin(t * 5.2f + i * 1.9f) * 1.3f * s;
        const float wing = (3.2f - 0.4f * i) * s;
        ComPtr<ID2D1PathGeometry> bird;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(factory_->CreatePathGeometry(bird.GetAddressOf())) || FAILED(bird->Open(sink.GetAddressOf()))) continue;
        sink->BeginFigure({x - wing, y}, D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddQuadraticBezier({{x - wing * 0.45f, y - 1.6f * s - flap}, {x, y + 0.6f * s}});
        sink->AddQuadraticBezier({{x + wing * 0.45f, y - 1.6f * s - flap}, {x + wing, y}});
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        if (SUCCEEDED(sink->Close())) rt_->DrawGeometry(bird.Get(), solid_.Get(), 0.95f * s);
    }
}

void InkScene::draw_enso(D2D1_POINT_2F c, float r, COLORREF color, float alpha, unsigned seed) {
    // 圆相：一笔画成、起笔重收笔枯，留一个缺口。
    constexpr int n = 34;
    D2D1_POINT_2F points[2 * n + 2];
    const float start = -pi * 0.35f + (seed % 13) * 0.05f, sweep = pi * 1.78f;
    for (int i = 0; i <= n; ++i) {
        const float u = i / float(n);
        const float a = start + sweep * u;
        const float width = r * (0.08f + 0.22f * smooth(0.0f, 0.12f, u) * (1 - 0.72f * u));
        const float radius = r * (1 + 0.04f * std::sin(u * 9 + float(seed % 5)));
        points[i] = {c.x + (radius + width * 0.5f) * std::cos(a), c.y + (radius + width * 0.5f) * std::sin(a)};
        points[2 * n + 1 - i] = {c.x + (radius - width * 0.5f) * std::cos(a), c.y + (radius - width * 0.5f) * std::sin(a)};
    }
    paint(rgba(color, alpha));
    if (auto geometry = polygon(points, 2 * n + 2)) rt_->FillGeometry(geometry.Get(), solid_.Get());
}

void InkScene::draw_content(const InkView& v, float s, ULONGLONG now, IDWriteTextLayout* code_layout, bool dark) {
    const auto& c = v.colors;
    const float w = static_cast<float>(v.panel_width);
    const RECT& cb = v.code_bounds;
    const float animate = v.animate ? 1.0f : 0.0f;
    // 拼音
    if (code_layout) {
        paint(rgba(c.muted));
        rt_->DrawTextLayout({static_cast<float>(cb.left), static_cast<float>(cb.top)}, code_layout, solid_.Get());
    }
    draw_page_arrows(rt_, solid_.Get(), v, s, c.muted);
    if (!v.page_label.empty() && page_format_ && !v.arrows) {
        paint(rgba(c.muted, 0.9f));
        const float right = w - v.padding - 4 * s;
        rt_->DrawText(v.page_label.c_str(), static_cast<UINT32>(v.page_label.size()), page_format_.Get(),
            {right - 48 * s, static_cast<float>(cb.top), right, static_cast<float>(cb.bottom)}, solid_.Get());
    }
    if (v.items.empty()) return;
    // 分隔：一道淡淡的枯笔，开卷时从左往右写出来。
    {
        const float y = static_cast<float>(cb.bottom) + v.gap;
        const float x0 = static_cast<float>(v.padding), x1 = w - v.padding;
        const float written = v.animate ? ease_out(age_of(now, open_start_) / (open_ms + 140)) : 1.0f;
        if (x1 > x0 + 8 * s && written > 0.02f) {
            auto outline = brush_outline(x0, x0 + (x1 - x0) * written, y, 2.3f * s, 0x5eedu, 0.0f);
            paint(rgba(c.muted, dark ? 0.38f : 0.30f));
            fill(outline, solid_.Get());
        }
    }
    // 拂卷：翻页时一道淡墨横扫过候选行。
    const float page_u = age_of(now, page_time_) / page_ms;
    if (page_u < 1 && animate > 0) {
        const RECT& first = v.items.front().box;
        const float row_y = (first.top + first.bottom) / 2.0f, row_h = float(first.bottom - first.top);
        const float travel = ease_out(page_u);
        const float center = page_dir_ > 0 ? std::lerp(-0.2f * w, 1.25f * w, travel) : std::lerp(1.2f * w, -0.25f * w, travel);
        const float half = 0.32f * w;
        auto outline = brush_outline(center - half, center + half, row_y, row_h * 1.05f, 0xfa9eu, 0.05f);
        paint(rgba(c.selected, 0.20f * (1 - page_u)));
        fill(outline, solid_.Get());
    }
    const float items_u = v.animate ? clamp01(age_of(now, items_time_) / items_ms) : 1.0f;
    for (size_t i = 0; i < v.items.size(); ++i) {
        const auto& item = v.items[i];
        const RECT& box = item.box;
        const bool first = i == v.focus;   // 「首选」的那一笔跟着键盘焦点走
        const float bh = float(box.bottom - box.top);
        const float cy = (box.top + box.bottom) / 2.0f;
        if (first) {
            // 运笔：首选底下是一笔带飞白的横画，换词时从左往右扫出。
            // 笔身盖满整个词，出锋落在词后面的空隙里，细尾巴不压字。
            const float x0 = box.left - 1 * s, x1 = box.right + std::min(bh * 0.55f, v.gap * 0.9f + 2 * s);
            const float sweep = v.animate ? 0.22f + 0.78f * ease_out(age_of(now, stroke_time_) / stroke_ms) : 1.0f;
            const float body = clamp01((box.right - 2 * s - x0) / std::max(1.0f, x1 - x0));
            auto outline = brush_outline(x0 + 3 * s, x1, cy, bh * 0.86f, stroke_seed_, 0.05f, body);
            rt_->PushAxisAlignedClip({x0 - 6 * s, cy - bh, x0 - 6 * s + (x1 - x0 + 16 * s) * sweep, cy + bh},
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            if (stroke_) {
                stroke_->SetStartPoint({x0, cy});
                stroke_->SetEndPoint({x1, cy});
                fill(outline, stroke_.Get());
            }
            // 飞白：收笔段里几道断续的纸色细丝。
            unsigned state = stroke_seed_ | 1u;
            paint(rgba(c.surface, 0.62f));
            for (int k = 0; k < 5; ++k) {
                const float start = body - 0.04f + 0.06f * rnd(state), end = std::min(1.0f, start + 0.10f + 0.12f * rnd(state));
                const float off = (rnd(state) - 0.5f) * bh * 0.55f;
                const float xa = std::lerp(x0, x1, start), xb = std::lerp(x0, x1, end);
                const float yy = cy + off - 0.06f * bh * ((xa + xb) / 2 - (x0 + x1) / 2) / std::max(1.0f, x1 - x0);
                rt_->DrawLine({xa, yy}, {xb, yy + (rnd(state) - 0.5f) * 1.2f * s}, solid_.Get(), (0.5f + 0.9f * rnd(state)) * s);
            }
            rt_->PopAxisAlignedClip();
        } else if (i == v.hover && !v.plain) {
            // 鼠标悬停：同样一笔横画，但只蘸了淡墨、不带飞白，比首选那一笔弱一档。
            const float x0 = box.left - 1 * s, x1 = box.right + std::min(bh * 0.40f, v.gap * 0.7f + 2 * s);
            auto outline = brush_outline(x0 + 3 * s, x1, cy, bh * 0.74f, 0x40e5u + static_cast<unsigned>(i) * 131u, 0.04f);
            paint(rgba(c.hover_fill(), dark ? 0.70f : 0.80f));
            fill(outline, solid_.Get());
        }
        // 序号与圆相
        const float badge = 19 * s * (v.dpi ? 1.0f : 1.0f);
        const float inset = 6 * s;
        const D2D1_POINT_2F center{box.left + inset + badge / 2, cy};
        draw_enso(center, badge * 0.43f, first ? c.accent : c.badge, first ? 0.85f : (dark ? 0.75f : 0.62f),
            static_cast<unsigned>(i * 7 + 3));
        const wchar_t number[]{static_cast<wchar_t>(L'1' + i), L'\0'};
        if (number_format_) {
            paint(rgba(first ? c.accent : c.badge_text));
            rt_->DrawText(number, 1, number_format_.Get(),
                {center.x - badge / 2, center.y - badge / 2, center.x + badge / 2, center.y + badge / 2 - 0.5f * s}, solid_.Get());
        }
        // 词：错开 18ms 依次洇出，未干时多描一层淡墨的晕。
        if (!word_format_) continue;
        const float local = v.animate ? clamp01(items_u * 1.6f - float(i) * 0.12f) : 1.0f;
        const float alpha = 0.35f + 0.65f * ease_out(local);
        const D2D1_RECT_F text{center.x + badge / 2 + inset, float(box.top), float(box.right) - inset + 4 * s, float(box.bottom)};
        const COLORREF ink = first ? c.accent : i == v.hover ? c.hover_ink() : c.primary;   // first = 选中
        if (local < 1) {
            paint(rgba(ink, 0.22f * (1 - local)));
            for (const float dx : {-0.9f, 0.9f}) {
                const D2D1_RECT_F bleed{text.left + dx * s, text.top + 0.4f * s, text.right + dx * s, text.bottom + 0.4f * s};
                rt_->DrawText(item.word.c_str(), static_cast<UINT32>(item.word.size()), word_format_.Get(), bleed,
                    solid_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        }
        paint(rgba(ink, alpha));
        rt_->DrawText(item.word.c_str(), static_cast<UINT32>(item.word.size()), word_format_.Get(), text,
            solid_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}

void InkScene::draw_drops(float s, ULONGLONG now, COLORREF ink) {
    for (const auto& d : drops_) {
        const float age = age_of(now, d.start);
        if (age > 5000) continue; // 还没到落下的时刻
        if (d.absorb) {
            // 收墨：退格时墨被纸吸回去，一圈向内收的涟漪。
            const float u = age / absorb_ms;
            const float r = std::lerp(15 * s, 1.5f * s, ease_out(u));
            paint(rgba(ink, 0.42f * (1 - u)));
            rt_->DrawEllipse({{d.x, d.y}, r, r * 0.82f}, solid_.Get(), (0.7f + 1.2f * u) * s);
            paint(rgba(ink, 0.5f * (1 - u)));
            rt_->FillEllipse({{d.x, d.y}, 2.4f * s * (1 - u), 2.4f * s * (1 - u)}, solid_.Get());
            continue;
        }
        const float fade = 1 - smooth(300, drop_ms, age);
        // 两圈水纹
        for (int k = 0; k < 2; ++k) {
            const float a = age - k * 130.0f;
            if (a <= 0 || a > 680) continue;
            const float u = a / 680;
            const float r = 4 * s + 25 * s * ease_out(u);
            paint(rgba(ink, 0.34f * std::pow(1 - u, 1.6f)));
            rt_->DrawEllipse({{d.x, d.y}, r, r * 0.78f}, solid_.Get(), (1.3f - 0.8f * u) * s);
        }
        // 墨花：带毛刺的不规则晕，边缘比中间更浓（纸上的「水线」）。
        const float bloom = ease_out(age / 420);
        const float radius = 6.2f * s * (0.22f + 0.78f * bloom);
        constexpr int n = 30;
        D2D1_POINT_2F points[n];
        for (int i = 0; i < n; ++i) {
            const float a = 2 * pi * i / n;
            float rr = radius * (0.80f + 0.36f * noise(i * 0.55f, d.seed));
            if (mixbits(d.seed + i * 31u) % 9 == 0) rr *= 1 + 0.55f * bloom; // 渗出的细丝
            points[i] = {d.x + rr * std::cos(a), d.y + rr * std::sin(a) * 0.92f};
        }
        if (auto geometry = polygon(points, n); geometry && drop_) {
            drop_->SetCenter({d.x, d.y});
            drop_->SetRadiusX(radius * 1.45f);
            drop_->SetRadiusY(radius * 1.35f);
            drop_->SetOpacity(fade);
            rt_->FillGeometry(geometry.Get(), drop_.Get());
        }
        if (age < 140) {
            const float u = age / 140;
            paint(rgba(ink, 0.85f * (1 - u)));
            rt_->FillEllipse({{d.x, d.y}, 2.8f * s * (1 - 0.5f * u), 2.8f * s * (1 - 0.5f * u)}, solid_.Get());
        }
    }
}

void InkScene::draw_seal(const InkView& v, float s, ULONGLONG now) {
    const float age = age_of(now, seal_.start);
    if (age > 1200 && !close_start_) return;
    const RECT& box = seal_.box;
    const float bh = float(box.bottom - box.top);
    const float size = bh * 1.02f;
    const D2D1_POINT_2F center{box.right - size * 0.42f, (box.top + box.bottom) / 2.0f - size * 0.06f};
    const float u = age / seal_drop_ms;
    float scale = 1, alpha = 1;
    if (u < 1) {
        scale = std::lerp(2.4f, 1.0f, ease_in(u));
        alpha = smooth(0.0f, 0.55f, u);
    } else {
        const float after = age - seal_drop_ms;
        scale = 1 - 0.07f * std::exp(-after / 55) * std::cos(after / 26);
    }
    if (!seal_.closing) alpha *= 1 - smooth(520, 1000, age);
    if (alpha <= 0.01f) return;
    // 落印的冲击：一圈朱砂色的方形余波。
    if (age > seal_drop_ms && age < seal_drop_ms + 320) {
        const float w = (age - seal_drop_ms) / 320;
        const float grow = size * (0.55f + 0.75f * ease_out(w));
        paint(rgba(v.glow.c, 0.40f * (1 - w) * (1 - w)));
        rt_->DrawRoundedRectangle({{center.x - grow, center.y - grow, center.x + grow, center.y + grow}, 3 * s, 3 * s},
            solid_.Get(), (1.6f - 1.2f * w) * s);
    }
    D2D1_MATRIX_3X2_F base{};
    rt_->GetTransform(&base);
    rt_->SetTransform(D2D1::Matrix3x2F::Rotation(-5.0f, center) * D2D1::Matrix3x2F::Scale(scale, scale, center) * base);
    // 印面：四边带缺口与毛刺的方块。
    unsigned state = seal_.seed | 1u;
    std::vector<D2D1_POINT_2F> edge;
    const float half = size / 2;
    const D2D1_POINT_2F corners[]{{-half, -half}, {half, -half}, {half, half}, {-half, half}};
    for (int side = 0; side < 4; ++side) {
        const auto a = corners[side], b = corners[(side + 1) % 4];
        for (int k = 0; k < 7; ++k) {
            const float t = k / 7.0f;
            const float jitter = (rnd(state) - 0.5f) * 1.5f * s;
            const float nx = -(b.y - a.y) / size, ny = (b.x - a.x) / size;
            edge.push_back({center.x + std::lerp(a.x, b.x, t) + nx * jitter, center.y + std::lerp(a.y, b.y, t) + ny * jitter});
        }
    }
    paint(rgba(v.glow.c, 0.93f * alpha));
    fill(edge, solid_.Get());
    const float inner = half - 2.4f * s;
    paint(rgba(v.colors.surface, 0.80f * alpha));
    rt_->DrawRectangle({center.x - inner, center.y - inner, center.x + inner, center.y + inner}, solid_.Get(), 0.9f * s);
    if (seal_format_) {
        const wchar_t text[]{seal_.ch, L'\0'};
        paint(rgba(blend(v.colors.surface, RGB(255, 250, 240), 0.4f), 0.95f * alpha));
        rt_->DrawText(text, 1, seal_format_.Get(),
            {center.x - half, center.y - half + 0.5f * s, center.x + half, center.y + half}, solid_.Get());
    }
    // 印泥不匀：几点露白。
    paint(rgba(v.colors.surface, 0.55f * alpha));
    for (int k = 0; k < 11; ++k) {
        const float x = center.x + (rnd(state) - 0.5f) * size * 0.9f, y = center.y + (rnd(state) - 0.5f) * size * 0.9f;
        const float r = (0.35f + 0.6f * rnd(state)) * s;
        rt_->FillEllipse({{x, y}, r, r}, solid_.Get());
    }
    rt_->SetTransform(base);
}

void InkScene::draw_rollers(const InkView& v, float w, float s, float alpha) {
    if (alpha <= 0.01f || !roller_) return;
    const float h = static_cast<float>(v.panel_height);
    const float rw = 6.4f * s, ext = 4.5f * s;
    for (const float x : {0.0f, w}) {
        roller_->SetStartPoint({x - rw / 2, 0});
        roller_->SetEndPoint({x + rw / 2, 0});
        roller_->SetOpacity(alpha);
        rt_->FillRoundedRectangle({{x - rw / 2, -ext, x + rw / 2, h + ext}, 1.6f * s, 1.6f * s}, roller_.Get());
        // 轴头：泥金小帽。
        paint(rgba(v.glow.hot, 0.92f * alpha));
        const float cap = 3.2f * s;
        rt_->FillRoundedRectangle({{x - rw / 2 - 0.9f * s, -ext - cap, x + rw / 2 + 0.9f * s, -ext + 0.6f * s}, 1.4f * s, 1.4f * s}, solid_.Get());
        rt_->FillRoundedRectangle({{x - rw / 2 - 0.9f * s, h + ext - 0.6f * s, x + rw / 2 + 0.9f * s, h + ext + cap}, 1.4f * s, 1.4f * s}, solid_.Get());
        paint(rgba(RGB(255, 255, 255), 0.35f * alpha));
        rt_->FillRectangle({x - rw / 2 + 1.2f * s, -ext - cap + 0.8f * s, x - rw / 2 + 2.0f * s, -ext}, solid_.Get());
    }
}

void InkScene::draw_flecks(float s, ULONGLONG now, COLORREF ink, COLORREF red) {
    const float gravity = 820 * s;
    for (const auto& f : flecks_) {
        const float age = age_of(now, f.start);
        if (age > f.life) continue;
        const float t = age / 1000;
        const float x = f.x + f.vx * t, y = f.y + f.vy * t + 0.5f * gravity * t * t;
        const float fade = 1 - smooth(0.55f, 1.0f, age / f.life);
        paint(rgba(f.red ? red : ink, 0.80f * fade));
        // 飞行中的墨点沿速度方向略拉长。
        const float vy = f.vy + gravity * t;
        const float stretch = std::min(2.2f, 1 + std::hypot(f.vx, vy) / (420 * s));
        const float angle = std::atan2(vy, f.vx) * 180 / pi;
        D2D1_MATRIX_3X2_F base{};
        rt_->GetTransform(&base);
        rt_->SetTransform(D2D1::Matrix3x2F::Rotation(angle, {x, y}) * base);
        rt_->FillEllipse({{x, y}, f.r * stretch, f.r}, solid_.Get());
        rt_->SetTransform(base);
    }
}

void InkScene::draw_puffs(ULONGLONG now) {
    if (!smoke_) return;
    for (const auto& p : puffs_) {
        const float age = age_of(now, p.start);
        if (age > p.life) continue;
        const float u = age / p.life, t = age / 1000;
        const float r = std::lerp(p.r0, p.r1, ease_out(u));
        const D2D1_POINT_2F c{p.x + p.vx * t, p.y + p.vy * t};
        smoke_->SetCenter(c);
        smoke_->SetRadiusX(r);
        smoke_->SetRadiusY(r * 1.15f);
        smoke_->SetOpacity(std::sin(pi * std::sqrt(u)) * 0.95f);
        rt_->FillEllipse({c, r, r * 1.15f}, smoke_.Get());
    }
}

namespace {
// OPENIME_INK_PROFILE=1：每帧各段耗时写进 %TEMP%\openime-ink.log，调性能用。
double qpc_us() {
    static LARGE_INTEGER freq{};
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return double(t.QuadPart) * 1e6 / double(freq.QuadPart);
}
bool profiling() {
    static const int on = GetEnvironmentVariableW(L"OPENIME_INK_PROFILE", nullptr, 0) > 0 ? 1 : 0;
    return on != 0;
}
}

bool InkScene::present(HWND window, const InkView& v, ULONGLONG now) {
    const double t0 = profiling() ? qpc_us() : 0;
    double t_cache = 0, t_draw = 0, t_end = 0;
    bool rebuilt = false;
    if (v.width <= 0 || v.height <= 0 || v.panel_width <= 0 || v.panel_height <= 0) return false;
    if (!ensure_device() || !ensure_surface(v.width, v.height)) return false;
    ensure_formats(v.font_px);
    ensure_theme(v);
    const float s = v.dpi / 96.0f;
    const bool dark = luma(v.colors.surface) < 0.45f;
    const float dt = last_frame_ ? std::min(0.1f, float(now - last_frame_) / 1000) : 0;
    last_frame_ = now;

    // 拼音排版：要先量出末尾位置，落墨才知道滴在哪。
    ComPtr<IDWriteTextLayout> code_layout;
    float code_end = float(v.code_bounds.left), code_y = (v.code_bounds.top + v.code_bounds.bottom) / 2.0f;
    if (!v.code.empty()) {
        const bool cjk = std::any_of(v.code.begin(), v.code.end(), [](wchar_t ch) { return ch >= 0x2E80; });
        IDWriteTextFormat* format = cjk ? code_cjk_format_.Get() : code_format_.Get();
        if (format && SUCCEEDED(dwrite_->CreateTextLayout(v.code.c_str(), static_cast<UINT32>(v.code.size()), format,
                4000.0f, float(std::max(1L, v.code_bounds.bottom - v.code_bounds.top)), code_layout.GetAddressOf()))) {
            DWRITE_TEXT_METRICS metrics{};
            if (SUCCEEDED(code_layout->GetMetrics(&metrics))) code_end += metrics.widthIncludingTrailingWhitespace + 12 * s;
        }
    }
    observe(v, now, s, code_end, code_y);

    // 环境时钟：最后一次输入后 3.5 秒开始减速，5 秒停稳——雾不会「啪」地定住。
    const float idle = age_of(now, last_activity_);
    if (v.animate && !v.plain) ambient_ += dt * (1 - smooth(3500, 5000, idle));

    // 画卷宽度：开卷时从卷首展开，之后随内容平滑伸缩。
    target_w_ = float(v.panel_width);
    const float room = float(v.width - v.left) - 4 * s;
    if (v.animate && !v.plain) {
        const float open = age_of(now, open_start_) / open_ms;
        if (open < 1) shown_w_ = std::lerp(std::min(target_w_, 16 * s), target_w_, ease_out(open));
        else if (target_w_ < shown_w_) shown_w_ = target_w_; // 窗口已经先缩了，收窄直接到位，免得卷轴被裁掉
        else shown_w_ += (target_w_ - shown_w_) * (1 - std::exp(-dt / 0.055f));
        if (std::abs(shown_w_ - target_w_) < 0.5f) shown_w_ = target_w_;
    } else {
        shown_w_ = target_w_;
    }
    shown_w_ = std::min(shown_w_, room);
    float paper_w = shown_w_;
    float roller_alpha = 1;
    if (close_start_) {
        const float roll = age_of(now, roll_start_) / roll_ms;
        if (roll < 5000) {
            const float before = paper_w;
            paper_w = std::max(0.0f, paper_w * (1 - ease_in(std::min(1.0f, roll))));
            roller_alpha = 1 - smooth(1.0f, 1.0f + smoke_tail_ms / roll_ms * 0.7f, roll);
            // 收卷带起的墨烟：从移动的轴边升起。
            if (roll < 1.05f && v.animate) {
                const int count = 2 + static_cast<int>(dt * 140);
                for (int i = 0; i < count && puffs_.size() < 90; ++i) {
                    const float y = rnd(seed_) * v.panel_height;
                    puffs_.push_back({now, paper_w + (rnd(seed_) - 0.5f) * 6 * s, y, -(14 + 30 * rnd(seed_)) * s,
                        -(22 + 46 * rnd(seed_)) * s, 4 * s, (14 + 14 * rnd(seed_)) * s, 620 + 300 * rnd(seed_)});
                }
            }
            (void)before;
        }
    }
    last_paper_w_ = paper_w;

    // 落款瞬间的震动
    float shake_x = 0, shake_y = 0;
    const float seal_age = age_of(now, seal_.start);
    if (v.animate && seal_age >= seal_drop_ms && seal_age < seal_drop_ms + 140) {
        const float k = 1 - (seal_age - seal_drop_ms) / 140;
        shake_x = 2.2f * s * k * std::sin(seal_age * 0.9f);
        shake_y = 1.5f * s * k * std::cos(seal_age * 1.3f);
    }
    if (v.animate && seal_.start && !seal_.splashed && seal_age >= seal_drop_ms) {
        seal_.splashed = true;
        const RECT& box = seal_.box;
        const float size = float(box.bottom - box.top);
        spawn_flecks(box.right - size * 0.42f, (box.top + box.bottom) / 2.0f, s, now, 12, true, 1.15f);
    }

    RECT bounds{0, 0, v.width, v.height};
    if (FAILED(target_->BindDC(dc_, &bounds))) return false;
    rt_ = target_.Get();
    const int need_w = std::max(1, v.width - v.left);
    if (!v.plain && (!backdrop_ || backdrop_key_ != theme_key_ || backdrop_h_ != v.panel_height
            || std::abs(backdrop_s_ - s) > 0.001f || need_w > backdrop_w_)) {
        const int cache_w = (std::max(need_w, backdrop_key_ == theme_key_ ? backdrop_w_ : 0) + 127) / 128 * 128;
        backdrop_.Reset();
        backdrop_target_.Reset();
        if (SUCCEEDED(target_->CreateCompatibleRenderTarget(D2D1::SizeF(float(cache_w), float(v.panel_height)),
                backdrop_target_.GetAddressOf()))) {
            rt_ = backdrop_target_.Get();
            rt_->BeginDraw();
            rt_->Clear({0, 0, 0, 0});
            draw_backdrop(v, float(cache_w), s, dark);
            if (SUCCEEDED(rt_->EndDraw())) backdrop_target_->GetBitmap(backdrop_.GetAddressOf());
            backdrop_w_ = cache_w;
            backdrop_h_ = v.panel_height;
            backdrop_s_ = s;
            backdrop_key_ = theme_key_;
        }
        rt_ = target_.Get();
        rebuilt = true;
    }
    if (profiling()) t_cache = qpc_us();
    target_->BeginDraw();
    target_->Clear({0, 0, 0, 0});
    const auto origin = D2D1::Matrix3x2F::Translation(float(v.left) + shake_x, float(v.top) + shake_y);
    target_->SetTransform(origin);
    const float h = float(v.panel_height);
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
        draw_content(v, s, now, code_layout.Get(), dark);
    } else {
        draw_paper(v, paper_w, s, dark);
        if (paper_w > 1) {
            target_->PushAxisAlignedClip({0, 0, paper_w, h}, D2D1_ANTIALIAS_MODE_ALIASED);
            draw_scenery(v, std::max(paper_w, target_w_), s, dark);
            draw_drops(s, now, v.colors.primary);
            draw_content(v, s, now, code_layout.Get(), dark);
            if (seal_.start) draw_seal(v, s, now);
            target_->PopAxisAlignedClip();
        }
        draw_rollers(v, paper_w, s, roller_alpha);
        draw_flecks(s, now, v.colors.primary, v.glow.c);
        draw_puffs(now);
    }
    if (profiling()) t_draw = qpc_us();
    const HRESULT drawn = target_->EndDraw();
    if (profiling()) t_end = qpc_us();
    if (drawn == D2DERR_RECREATE_TARGET) {
        target_.Reset();
        mist_.Reset();
        fibers_.Reset();
        backdrop_.Reset();
        backdrop_target_.Reset();
        return false;
    }

    // 过期的粒子清掉，免得定时器永远停不下来。
    std::erase_if(drops_, [&](const Drop& d) { return now >= d.start && age_of(now, d.start) > (d.absorb ? absorb_ms : drop_ms); });
    std::erase_if(flecks_, [&](const Fleck& f) { return age_of(now, f.start) > f.life; });
    std::erase_if(puffs_, [&](const Puff& p) { return age_of(now, p.start) > p.life; });

    if (!window) return true;   // 预热：只画不上屏
    RECT screen{};
    GetWindowRect(window, &screen);
    POINT position{screen.left, screen.top}, source{};
    SIZE size{v.width, v.height};
    BLENDFUNCTION blend_function{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    const bool shown = UpdateLayeredWindow(window, nullptr, &position, &size, dc_, &source, 0, &blend_function, ULW_ALPHA) != FALSE;
    if (profiling()) {
        wchar_t path[MAX_PATH]{};
        GetTempPathW(MAX_PATH, path);
        wcscat_s(path, L"openime-ink.log");
        FILE* file = nullptr;
        if (_wfopen_s(&file, path, L"a") == 0 && file) {
            const double t1 = qpc_us();
            std::fprintf(file, "%dx%d prep %.0f cache %.0f%s draw %.0f end %.0f blt %.0f total %.0f us\n", v.width, v.height,
                t_cache - t0, 0.0, rebuilt ? "(rebuilt)" : "", t_draw - t_cache, t_end - t_draw, t1 - t_end, t1 - t0);
            std::fclose(file);
        }
    }
    return shown;
}

void draw_page_arrows(ID2D1RenderTarget* target, ID2D1SolidColorBrush* brush, const InkView& v, float s, COLORREF edge) {
    if (!v.arrows || !target || !brush) return;
    const auto& c = v.colors;
    for (const int direction : {-1, 1}) {
        const RECT& b = direction < 0 ? v.arrow_prev : v.arrow_next;
        const bool enabled = direction < 0 ? v.can_prev : v.can_next;
        const bool hovered = enabled && v.arrow_hover == direction;
        const bool pressing = v.arrow_press == direction;
        D2D1_RECT_F face{float(b.left), float(b.top) + 1 * s, float(b.right), float(b.bottom) - 1 * s};
        if (pressing) face = {face.left + s, face.top + s, face.right - s, face.bottom - s};
        if (hovered || pressing) {
            const COLORREF fill = pressing ? blend(c.selected, c.arrow_fill(), v.arrow_press_t) : c.arrow_fill();
            const auto shape = D2D1::RoundedRect(face, 6 * s, 6 * s);
            brush->SetColor(rgba(fill, 0.85f));
            target->FillRoundedRectangle(shape, brush);
            brush->SetColor(rgba(edge, 0.45f));
            target->DrawRoundedRectangle(shape, brush, 0.8f * s);
        }
        const COLORREF ink = enabled ? c.arrow_ink() : blend(c.arrow_ink(), c.surface, 0.62f);
        brush->SetColor(rgba(ink, enabled ? 0.95f : 0.8f));
        const float cx = (face.left + face.right) / 2 + (pressing ? float(direction) * s : 0.0f);
        const float cy = (face.top + face.bottom) / 2;
        const float half = 5 * s, reach = 3 * s, d = float(direction);
        target->DrawLine({cx - d * reach, cy - half}, {cx + d * reach, cy}, brush, 1.8f * s);
        target->DrawLine({cx + d * reach, cy}, {cx - d * reach, cy + half}, brush, 1.8f * s);
    }
}
