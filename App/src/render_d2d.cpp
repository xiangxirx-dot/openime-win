// SPDX-License-Identifier: GPL-3.0-or-later
// Direct2D + DirectWrite 画面（R4）：候选框面板和效果积木在显卡上画。
// 和 GDI 版是「同一个画法」而不是逐像素相同：抗锯齿、字形光栅化由 D2D / DirectWrite 做。
// 文字按 GDI 兼容的字宽排（DWRITE_MEASURING_MODE_GDI_CLASSIC），候选框的排版（GDI 量出来的）不会被挤乱。
#include "render_d2d.h"
#include "candidate_popup.h"
#include <d2d1_1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace openime::render {
namespace {

D2D1_COLOR_F color_of(COLORREF c, float alpha = 1.0f) {
    return D2D1::ColorF(GetRValue(c) / 255.0f, GetGValue(c) / 255.0f, GetBValue(c) / 255.0f, alpha);
}
D2D1_COLOR_F color_of(fx::Color c) { return D2D1::ColorF(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f); }
D2D1_RECT_F rect_of(const RECT& r) {
    return D2D1::RectF(static_cast<float>(r.left), static_cast<float>(r.top), static_cast<float>(r.right),
        static_cast<float>(r.bottom));
}
D2D1_RECT_F rect_of(const fx::PixelRect& r) {
    return D2D1::RectF(static_cast<float>(r.left), static_cast<float>(r.top), static_cast<float>(r.right),
        static_cast<float>(r.bottom));
}

class Painter;

// 一层画面。两层共用 Painter 里的工厂、字体、贴图缓存。
class D2dSurface final : public Surface {
public:
    D2dSurface(Painter& painter, ID2D1DeviceContext* context) : painter_(painter), context_(context) {}
    HGDIOBJ select_font(HGDIOBJ font) override {
        const HGDIOBJ old = font_;
        font_ = font;
        return old;
    }
    void fill(const RECT& rect, COLORREF color) override { fill_rect(rect_of(rect), color_of(color)); }
    void round_box(const RECT& rect, int diameter, COLORREF color) override {
        if (diameter <= 0) return fill(rect, color);
        // GDI：CreateRoundRectRgn(l, t, r + 1, b + 1, d, d)
        fill_round(D2D1::RectF(static_cast<float>(rect.left), static_cast<float>(rect.top),
                       static_cast<float>(rect.right + 1), static_cast<float>(rect.bottom + 1)),
            diameter / 2.0f, color_of(color));
    }
    void text(const wchar_t* text, RECT rect, COLORREF color, UINT flags) override;
    long text_width(const std::wstring& text) override;
    void image(HBITMAP bitmap, SIZE size, const RECT& dst, BYTE alpha) override;
    void chevron(const POINT* points, int width, COLORREF color) override {
        std::vector<D2D1_POINT_2F> line;
        for (int k = 0; k < 3; ++k) line.push_back(D2D1::Point2F(points[k].x + 0.5f, points[k].y + 0.5f));
        polyline(line, static_cast<float>(width), color_of(color));
    }
    bool push_round_clip(const RECT& rect, int diameter) override;
    void pop_clip() override;
    std::unique_ptr<fx::Canvas> canvas(const CanvasAssets& assets) override;

    // 给 D2dCanvas 用的基本操作。
    ID2D1SolidColorBrush* brush(const D2D1_COLOR_F& color);
    void fill_rect(const D2D1_RECT_F& rect, const D2D1_COLOR_F& color) { context_->FillRectangle(rect, brush(color)); }
    void fill_round(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color) {
        context_->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), brush(color));
    }
    void polyline(const std::vector<D2D1_POINT_2F>& points, float width, const D2D1_COLOR_F& color);
    void push_rect_clip(const D2D1_RECT_F& rect) {
        context_->PushAxisAlignedClip(rect, D2D1_ANTIALIAS_MODE_ALIASED);
        clips_.push_back(false);
    }
    void draw_bitmap(ID2D1Bitmap* bitmap, const D2D1_RECT_F& dst, float opacity, const D2D1_RECT_F* src = nullptr) {
        context_->DrawBitmap(bitmap, dst, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, src);
    }
    void lights(const std::vector<ParticleLight>& batch, StarRenderer& stars, RECT frame);
    ID2D1DeviceContext* context() { return context_; }
    Painter& painter() { return painter_; }
    void reset_clips() {
        while (!clips_.empty()) pop_clip();
    }

private:
    Painter& painter_;
    ID2D1DeviceContext* context_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    HGDIOBJ font_ = nullptr;
    std::vector<bool> clips_;   // true = 图层（圆角），false = 矩形裁剪
};

class Painter final : public D2dPainter {
public:
    bool create(IDXGIDevice* dxgi) {
        D2D1_FACTORY_OPTIONS options{};
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &options,
                reinterpret_cast<void**>(factory_.GetAddressOf())))
            || FAILED(factory_->CreateDevice(dxgi, device_.GetAddressOf())))
            return false;
        ComPtr<ID2D1DeviceContext>* contexts[] = {&base_context_, &ink_context_, &light_context_};
        for (auto* context : contexts)
            if (FAILED(device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, context->GetAddressOf()))) return false;
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(write_.GetAddressOf())))
            || FAILED(write_->GetGdiInterop(interop_.GetAddressOf())))
            return false;
        D2D1_STROKE_STYLE_PROPERTIES round{D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
            D2D1_LINE_JOIN_ROUND, 10.0f, D2D1_DASH_STYLE_SOLID, 0.0f};
        if (FAILED(factory_->CreateStrokeStyle(round, nullptr, 0, round_.GetAddressOf()))) return false;
        base_ = std::make_unique<D2dSurface>(*this, base_context_.Get());
        ink_ = std::make_unique<D2dSurface>(*this, ink_context_.Get());
        return true;
    }

    bool begin(ID3D11Texture2D* base, ID3D11Texture2D* ink, POINT origin) override {
        origin_ = origin;
        D3D11_TEXTURE2D_DESC desc{};
        base->GetDesc(&desc);
        width_ = static_cast<int>(desc.Width);
        height_ = static_cast<int>(desc.Height);
        if (!bind(base_context_.Get(), base, base_target_, base_source_) || !bind(ink_context_.Get(), ink, ink_target_, ink_source_))
            return false;
        for (auto* context : {base_context_.Get(), ink_context_.Get()}) {
            context->BeginDraw();
            context->SetTransform(D2D1::Matrix3x2F::Identity());
            context->Clear(D2D1::ColorF(0, 0, 0, 0));
            context->SetTransform(translation());
            context->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        }
        drawing_ = true;
        return true;
    }
    bool end() override {
        if (!drawing_) return false;
        drawing_ = false;
        base_->reset_clips();
        ink_->reset_clips();
        const HRESULT base = base_context_->EndDraw(), ink = ink_context_->EndDraw();
        return SUCCEEDED(base) && SUCCEEDED(ink);
    }
    Surface* surface(int layer) override { return layer == 0 ? base_.get() : ink_.get(); }
    void reset_cache() override { bitmaps_.clear(); }

    D2D1_MATRIX_3X2_F translation() const {
        return D2D1::Matrix3x2F::Translation(static_cast<float>(origin_.x), static_cast<float>(origin_.y));
    }
    ID2D1Factory1* factory() { return factory_.Get(); }
    ID2D1StrokeStyle* round_stroke() { return round_.Get(); }
    IDWriteFactory* write() { return write_.Get(); }

    // 字体：GDI 的 HFONT 换成同一款字的 DirectWrite 格式（字族、粗细、字号）。
    IDWriteTextFormat* format(HGDIOBJ font) {
        if (!font) font = GetStockObject(DEFAULT_GUI_FONT);
        const auto found = formats_.find(font);
        if (found != formats_.end()) return found->second.Get();
        LOGFONTW logical{};
        ComPtr<IDWriteTextFormat> result;
        ComPtr<IDWriteFont> face;
        ComPtr<IDWriteFontFamily> family;
        ComPtr<IDWriteLocalizedStrings> names;
        if (GetObjectW(font, sizeof(logical), &logical) && SUCCEEDED(interop_->CreateFontFromLOGFONT(&logical, face.GetAddressOf()))
            && SUCCEEDED(face->GetFontFamily(family.GetAddressOf())) && SUCCEEDED(family->GetFamilyNames(names.GetAddressOf()))) {
            UINT32 index = 0;
            BOOL exists = FALSE;
            if (FAILED(names->FindLocaleName(L"en-us", &index, &exists)) || !exists) index = 0;
            UINT32 length = 0;
            names->GetStringLength(index, &length);
            std::wstring name(length + 1, L'\0');
            names->GetString(index, name.data(), length + 1);
            name.resize(length);
            DWRITE_FONT_METRICS metrics{};
            face->GetMetrics(&metrics);
            // lfHeight < 0 是字号（em），> 0 是行高（上伸 + 下伸）。
            float size = static_cast<float>(std::abs(logical.lfHeight));
            if (logical.lfHeight > 0 && metrics.ascent + metrics.descent)
                size = logical.lfHeight * float(metrics.designUnitsPerEm) / float(metrics.ascent + metrics.descent);
            if (size <= 0) size = 12;
            write_->CreateTextFormat(name.c_str(), nullptr, face->GetWeight(), face->GetStyle(), face->GetStretch(), size,
                L"zh-cn", result.GetAddressOf());
        }
        if (!result) write_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 14.0f, L"zh-cn", result.GetAddressOf());
        if (!result) return nullptr;
        formats_[font] = result;
        return result.Get();
    }

    // 贴图：GDI 位图（预乘 BGRA 的 DIB）转成 D2D 位图，缓存到换皮肤。
    ID2D1Bitmap* bitmap(HBITMAP source, ID2D1DeviceContext* context) {
        DIBSECTION section{};
        if (!source || GetObjectW(source, sizeof(section), &section) != sizeof(section) || !section.dsBm.bmBits
            || section.dsBm.bmBitsPixel != 32)
            return nullptr;
        const auto key = std::make_pair(source, section.dsBm.bmBits);
        const auto found = bitmaps_.find(key);
        if (found != bitmaps_.end()) return found->second.Get();
        const int width = section.dsBm.bmWidth, height = std::abs(section.dsBm.bmHeight);
        // 按自上而下的行序取出像素（DIBSECTION 里报的行序不可靠）。
        std::vector<DWORD> rows(static_cast<size_t>(width) * height);
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB};
        HDC screen = GetDC(nullptr);
        const int copied = screen ? GetDIBits(screen, source, 0, static_cast<UINT>(height), rows.data(), &info, DIB_RGB_COLORS) : 0;
        if (screen) ReleaseDC(nullptr, screen);
        if (copied != height) return nullptr;
        ComPtr<ID2D1Bitmap> made;
        const auto properties = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(context->CreateBitmap(D2D1::SizeU(width, height), rows.data(), static_cast<UINT32>(width) * 4, properties,
                made.GetAddressOf())))
            return nullptr;
        bitmaps_[key] = made;
        return made.Get();
    }

    // 光点：先在暂存层上照常画（和 CPU 版一样先叠在黑底上），再整张「加」到目标层。
    void lights(D2dSurface& target, const std::vector<ParticleLight>& batch, StarRenderer& stars, RECT frame) {
        if (batch.empty() || width_ <= 0) return;
        if (!light_target_ || light_w_ != width_ || light_h_ != height_) {
            light_target_.Reset();
            const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            if (FAILED(light_context_->CreateBitmap(D2D1::SizeU(width_, height_), nullptr, 0, properties,
                    light_target_.GetAddressOf())))
                return;
            light_w_ = width_;
            light_h_ = height_;
        }
        if (star_version_ != stars.theme_version() || !star_brushes_.ready()) {
            star_brushes_.reset();
            if (!stars.make_brushes(light_context_.Get(), star_brushes_)) return;
            star_version_ = stars.theme_version();
        }
        light_context_->SetTarget(light_target_.Get());
        light_context_->BeginDraw();
        light_context_->Clear(D2D1::ColorF(0, 0, 0, 0));
        light_context_->SetTransform(translation());
        light_context_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        StarRenderer::render(light_context_.Get(), star_brushes_, frame, origin_, batch);
        if (FAILED(light_context_->EndDraw())) {
            star_brushes_.reset();
            return;
        }
        light_context_->SetTarget(nullptr);
        const auto offset = D2D1::Point2F(-static_cast<float>(origin_.x), -static_cast<float>(origin_.y));
        target.context()->DrawImage(light_target_.Get(), &offset, nullptr, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
            D2D1_COMPOSITE_MODE_PLUS);
    }

private:
    bool bind(ID2D1DeviceContext* context, ID3D11Texture2D* texture, ComPtr<ID2D1Bitmap1>& target,
        ComPtr<ID3D11Texture2D>& source) {
        if (target && source.Get() == texture) {
            context->SetTarget(target.Get());
            return true;
        }
        target.Reset();
        source = texture;
        ComPtr<IDXGISurface> surface;
        if (FAILED(texture->QueryInterface(IID_PPV_ARGS(surface.GetAddressOf())))) return false;
        const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        if (FAILED(context->CreateBitmapFromDxgiSurface(surface.Get(), &properties, target.GetAddressOf()))) return false;
        context->SetTarget(target.Get());
        context->SetDpi(96.0f, 96.0f);
        return true;
    }

    ComPtr<ID2D1Factory1> factory_;
    ComPtr<ID2D1Device> device_;
    ComPtr<ID2D1DeviceContext> base_context_, ink_context_, light_context_;
    ComPtr<ID2D1Bitmap1> base_target_, ink_target_, light_target_;
    ComPtr<ID3D11Texture2D> base_source_, ink_source_;
    ComPtr<IDWriteFactory> write_;
    ComPtr<IDWriteGdiInterop> interop_;
    ComPtr<ID2D1StrokeStyle> round_;
    std::unique_ptr<D2dSurface> base_, ink_;
    std::map<HGDIOBJ, ComPtr<IDWriteTextFormat>> formats_;
    std::map<std::pair<HBITMAP, void*>, ComPtr<ID2D1Bitmap>> bitmaps_;
    StarRenderer::Brushes star_brushes_;
    unsigned star_version_ = ~0u;
    POINT origin_{};
    int width_ = 0, height_ = 0, light_w_ = 0, light_h_ = 0;
    bool drawing_ = false;
};

ID2D1SolidColorBrush* D2dSurface::brush(const D2D1_COLOR_F& color) {
    if (!brush_) context_->CreateSolidColorBrush(color, brush_.GetAddressOf());
    else brush_->SetColor(color);
    return brush_.Get();
}

void D2dSurface::polyline(const std::vector<D2D1_POINT_2F>& points, float width, const D2D1_COLOR_F& color) {
    if (points.size() < 2) return;
    if (points.size() == 2) {
        context_->DrawLine(points[0], points[1], brush(color), width, painter_.round_stroke());
        return;
    }
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(painter_.factory()->CreatePathGeometry(path.GetAddressOf())) || FAILED(path->Open(sink.GetAddressOf()))) return;
    sink->BeginFigure(points[0], D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLines(points.data() + 1, static_cast<UINT32>(points.size() - 1));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return;
    context_->DrawGeometry(path.Get(), brush(color), width, painter_.round_stroke());
}

void D2dSurface::text(const wchar_t* text, RECT rect, COLORREF color, UINT flags) {
    IDWriteTextFormat* format = painter_.format(font_);
    if (!format || !text || !*text) return;
    const float width = static_cast<float>(std::max(0L, rect.right - rect.left));
    const float height = static_cast<float>(std::max(0L, rect.bottom - rect.top));
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(painter_.write()->CreateGdiCompatibleTextLayout(text, static_cast<UINT32>(wcslen(text)), format, width, height,
            1.0f, nullptr, FALSE, layout.GetAddressOf())))
        return;
    const bool single = flags & DT_SINGLELINE;
    layout->SetWordWrapping(single || !(flags & DT_WORDBREAK) ? DWRITE_WORD_WRAPPING_NO_WRAP : DWRITE_WORD_WRAPPING_WRAP);
    layout->SetTextAlignment(flags & DT_CENTER ? DWRITE_TEXT_ALIGNMENT_CENTER
        : flags & DT_RIGHT ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
    layout->SetParagraphAlignment(single && (flags & DT_VCENTER) ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER
        : single && (flags & DT_BOTTOM) ? DWRITE_PARAGRAPH_ALIGNMENT_FAR : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    if (flags & DT_END_ELLIPSIS) {
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(painter_.write()->CreateEllipsisTrimmingSign(layout.Get(), ellipsis.GetAddressOf()))) {
            const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            layout->SetTrimming(&trimming, ellipsis.Get());
        }
    }
    context_->DrawTextLayout(D2D1::Point2F(static_cast<float>(rect.left), static_cast<float>(rect.top)), layout.Get(),
        brush(color_of(color)), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

long D2dSurface::text_width(const std::wstring& text) {
    IDWriteTextFormat* format = painter_.format(font_);
    if (!format || text.empty()) return 0;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(painter_.write()->CreateGdiCompatibleTextLayout(text.c_str(), static_cast<UINT32>(text.size()), format, 100000.0f,
            1000.0f, 1.0f, nullptr, FALSE, layout.GetAddressOf())))
        return 0;
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(layout->GetMetrics(&metrics))) return 0;
    return std::lround(metrics.widthIncludingTrailingWhitespace);
}

void D2dSurface::image(HBITMAP bitmap, SIZE, const RECT& dst, BYTE alpha) {
    if (ID2D1Bitmap* made = painter_.bitmap(bitmap, context_)) draw_bitmap(made, rect_of(dst), alpha / 255.0f);
}

bool D2dSurface::push_round_clip(const RECT& rect, int diameter) {
    if (diameter <= 0) {
        push_rect_clip(rect_of(rect));
        return true;
    }
    ComPtr<ID2D1RoundedRectangleGeometry> shape;
    if (FAILED(painter_.factory()->CreateRoundedRectangleGeometry(
            D2D1::RoundedRect(rect_of(rect), diameter / 2.0f, diameter / 2.0f), shape.GetAddressOf())))
        return false;
    context_->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), shape.Get()), nullptr);
    clips_.push_back(true);
    return true;
}

void D2dSurface::pop_clip() {
    if (clips_.empty()) return;
    if (clips_.back()) context_->PopLayer();
    else context_->PopAxisAlignedClip();
    clips_.pop_back();
}

void D2dSurface::lights(const std::vector<ParticleLight>& batch, StarRenderer& stars, RECT frame) {
    painter_.lights(*this, batch, stars, frame);
}

// 效果积木的 D2D 画布。GDI 版的约定（右下边是否包含、描边向内收）照着换成浮点坐标。
class D2dCanvas final : public fx::Canvas {
public:
    D2dCanvas(D2dSurface& surface, const CanvasAssets& assets) : surface_(surface), assets_(assets) {}
    ~D2dCanvas() override {
        while (pushed_-- > 0) surface_.pop_clip();
    }
    void fill_rect(const fx::PixelRect& r, fx::Color c) override { surface_.fill_rect(rect_of(r), color_of(c)); }
    void fill_round_rect(const fx::PixelRect& r, long radius, fx::Color c) override {
        if (radius <= 0) return fill_rect(r, c);
        surface_.fill_round(D2D1::RectF(float(r.left), float(r.top), float(r.right + 1), float(r.bottom + 1)), radius / 2.0f,
            color_of(c));
    }
    void stroke_round_rect(const fx::PixelRect& r, long radius, long width, fx::Color c) override {
        if (r.right - r.left < 4 || r.bottom - r.top < 4) return;
        const float half = width / 2.0f;
        const auto box = D2D1::RectF(r.left + half, r.top + half, r.right + 1 - half, r.bottom + 1 - half);
        const float corner = std::max(0.0f, (radius - half) / 2.0f);
        surface_.context()->DrawRoundedRectangle(D2D1::RoundedRect(box, corner, corner), surface_.brush(color_of(c)),
            static_cast<float>(width));
    }
    void fill_ellipse(const fx::PixelRect& r, fx::Color c) override {
        surface_.context()->FillEllipse(ellipse(float(r.left), float(r.top), float(r.right + 1), float(r.bottom + 1)),
            surface_.brush(color_of(c)));
    }
    void stroke_ellipse(const fx::PixelRect& r, long width, fx::Color c) override {
        const float half = width / 2.0f;
        surface_.context()->DrawEllipse(ellipse(r.left + half, r.top + half, r.right + 1 - half, r.bottom + 1 - half),
            surface_.brush(color_of(c)), static_cast<float>(width));
    }
    void stroke_oval(const fx::PixelRect& r, long width, fx::Color c) override {
        // GDI Ellipse(l, t, r, b)：右下不含，笔压在线上居中。
        surface_.context()->DrawEllipse(ellipse(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f),
            surface_.brush(color_of(c)), static_cast<float>(width));
    }
    void line(long x0, long y0, long x1, long y1, long width, fx::Color c) override {
        surface_.polyline({D2D1::Point2F(x0 + 0.5f, y0 + 0.5f), D2D1::Point2F(x1 + 0.5f, y1 + 0.5f)}, static_cast<float>(width),
            color_of(c));
    }
    void polyline(const std::vector<fx::PixelPoint>& points, long width, fx::Color c) override {
        std::vector<D2D1_POINT_2F> line;
        line.reserve(points.size());
        for (const auto& p : points) line.push_back(D2D1::Point2F(p.x + 0.5f, p.y + 0.5f));
        surface_.polyline(line, static_cast<float>(width), color_of(c));
    }
    void draw_lights(const std::vector<fx::Light>& lights) override {
        if (!assets_.stars || lights.empty()) return;
        static constexpr StarColor tones[]{StarColor::white, StarColor::teal, StarColor::red, StarColor::violet};
        std::vector<ParticleLight> batch;
        batch.reserve(lights.size());
        for (const auto& l : lights)
            batch.push_back({D2D1::Point2F(l.head_x, l.head_y), D2D1::Point2F(l.tail_x, l.tail_y),
                D2D1::Point2F(l.mid_x, l.mid_y), l.radius, l.intensity, l.leading, tones[std::min<int>(l.tone, 3)]});
        surface_.lights(batch, *assets_.stars, assets_.frame);
    }
    void blend_pixels(const std::vector<std::uint32_t>& pixels, long width, long height, long x, long y) override {
        if (width <= 0 || height <= 0 || pixels.size() < static_cast<size_t>(width) * height) return;
        ComPtr<ID2D1Bitmap> sheet;
        const auto properties = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(surface_.context()->CreateBitmap(D2D1::SizeU(width, height), pixels.data(), static_cast<UINT32>(width) * 4,
                properties, sheet.GetAddressOf())))
            return;
        surface_.draw_bitmap(sheet.Get(), D2D1::RectF(float(x), float(y), float(x + width), float(y + height)), 1.0f);
    }
    void draw_image(size_t asset, const fx::PixelRect& src, const fx::PixelRect& dst, double opacity) override {
        if (!assets_.images || asset >= assets_.images->size()) return;
        ID2D1Bitmap* bitmap = surface_.painter().bitmap((*assets_.images)[asset], surface_.context());
        if (!bitmap) return;
        const auto source = rect_of(src);
        surface_.draw_bitmap(bitmap, rect_of(dst), static_cast<float>(std::clamp(opacity, 0.0, 1.0)), &source);
    }
    bool image_size(size_t asset, long& width, long& height) override {
        if (!assets_.images || asset >= assets_.images->size() || !(*assets_.images)[asset]) return false;
        width = (*assets_.sizes)[asset].cx;
        height = (*assets_.sizes)[asset].cy;
        return true;
    }
    void push_clip(const fx::PixelRect& r) override {
        surface_.push_rect_clip(rect_of(r));
        ++pushed_;
    }
    void pop_clip() override {
        if (pushed_ <= 0) return;
        surface_.pop_clip();
        --pushed_;
    }

private:
    static D2D1_ELLIPSE ellipse(float l, float t, float r, float b) {
        return D2D1::Ellipse(D2D1::Point2F((l + r) / 2, (t + b) / 2), std::max(0.0f, (r - l) / 2), std::max(0.0f, (b - t) / 2));
    }
    D2dSurface& surface_;
    CanvasAssets assets_;
    int pushed_ = 0;
};

std::unique_ptr<fx::Canvas> D2dSurface::canvas(const CanvasAssets& assets) {
    return std::make_unique<D2dCanvas>(*this, assets);
}

}  // namespace

std::unique_ptr<D2dPainter> make_d2d_painter(IDXGIDevice* device) {
    auto painter = std::make_unique<Painter>();
    if (!device || !painter->create(device)) return nullptr;
    return painter;
}

}  // namespace openime::render
