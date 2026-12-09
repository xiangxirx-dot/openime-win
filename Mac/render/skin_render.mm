// SPDX-License-Identifier: GPL-3.0-or-later
// 编译要求 -fobjc-arc（CMakeLists.txt 里按文件打开）。
// 每一段都标了对应的 Windows 源码位置（App/src/candidate_popup.cpp），改那边时照着同步。

#include "skin_render.h"

#import <AppKit/AppKit.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace openime::mac {
namespace {

// ---------- 颜色 ----------

CGFloat channel(BYTE value) { return value / 255.0; }

NSColor* ns_color(COLORREF color, CGFloat alpha = 1.0) {
    return [NSColor colorWithSRGBRed:channel(GetRValue(color)) green:channel(GetGValue(color))
                                blue:channel(GetBValue(color)) alpha:alpha];
}

// candidate_popup.cpp mix()
COLORREF mix(COLORREF from, COLORREF to, double progress) {
    const auto lerp = [progress](int a, int b) {
        return static_cast<int>(std::lround(a + (b - a) * progress));
    };
    return RGB(lerp(GetRValue(from), GetRValue(to)), lerp(GetGValue(from), GetGValue(to)),
        lerp(GetBValue(from), GetBValue(to)));
}

// candidate_popup.cpp palette()：单形态皮肤永远用浅色那套；双形态跟系统明暗。
SkinPalette palette_of(const CandidateSkin& skin, bool dark) {
    if (!skin.dual()) return skin.light;
    if (const char* forced = std::getenv("OPENIME_FORCE_THEME")) {
        if (std::string(forced) == "light") return skin.light;
        if (std::string(forced) == "dark") return skin.dark;
    }
    return dark ? skin.dark : skin.light;
}

// ---------- 文本 ----------

NSString* ns_string(const std::wstring& text) {
    return [[NSString alloc] initWithBytes:text.data() length:text.size() * sizeof(wchar_t)
                                  encoding:NSUTF32LittleEndianStringEncoding] ?: @"";
}

// candidate_popup.cpp ensure_font()：Windows 的消息字体是 9pt，96 DPI 下 12 像素；
// 将进酒换衬线宋体放大四成，墨韵换楷体放大一半。
NSFont* skin_font(const CandidateSkin& skin) {
    const CGFloat base = 12;
    if (skin.on("wine")) {
        for (NSString* name in @[ @"Songti SC", @"STSong" ])
            if (NSFont* font = [NSFont fontWithName:name size:base * 7 / 5]) return font;
    } else if (skin.on("ink")) {
        for (NSString* name in @[ @"Kaiti SC", @"STKaiti", @"Songti SC" ])
            if (NSFont* font = [NSFont fontWithName:name size:base * 3 / 2]) return font;
    }
    return [NSFont systemFontOfSize:base];
}

struct Text {
    NSFont* font;
    CGFloat line;   // 单行高度（对应 GDI 的 tmHeight）

    explicit Text(NSFont* f) : font(f) {
        NSLayoutManager* layout = [[NSLayoutManager alloc] init];
        line = std::ceil([layout defaultLineHeightForFont:f]);
    }
    NSDictionary* attributes(COLORREF color, NSLineBreakMode mode, NSTextAlignment align = NSTextAlignmentLeft) const {
        NSMutableParagraphStyle* style = [[NSMutableParagraphStyle alloc] init];
        style.lineBreakMode = mode;
        style.alignment = align;
        return @{NSFontAttributeName : font, NSForegroundColorAttributeName : ns_color(color),
                 NSParagraphStyleAttributeName : style};
    }
    CGFloat width(NSString* text) const {
        return std::ceil([text sizeWithAttributes:@{NSFontAttributeName : font}].width);
    }
    // DrawTextW(DT_CALCRECT | DT_WORDBREAK)：给定宽度折行后的实际外框
    CGSize measure(NSString* text, CGFloat limit) const {
        const NSRect box = [text boundingRectWithSize:NSMakeSize(limit, 10000)
                                              options:NSStringDrawingUsesLineFragmentOrigin
                                           attributes:@{NSFontAttributeName : font}];
        return CGSizeMake(std::ceil(box.size.width), std::max(line, std::ceil(box.size.height)));
    }
    // DT_SINGLELINE | DT_VCENTER（可选 DT_CENTER / DT_END_ELLIPSIS）
    void line_in(NSString* text, CGRect rect, COLORREF color, bool center, CGPoint offset = {}) const {
        NSDictionary* attrs = attributes(color, NSLineBreakByTruncatingTail,
            center ? NSTextAlignmentCenter : NSTextAlignmentLeft);
        const CGFloat top = rect.origin.y + (rect.size.height - line) / 2;
        [text drawWithRect:NSMakeRect(rect.origin.x + offset.x, top + offset.y, std::max<CGFloat>(1, rect.size.width), line)
                   options:NSStringDrawingUsesLineFragmentOrigin | NSStringDrawingTruncatesLastVisibleLine
                attributes:attrs];
    }
    // DT_WORDBREAK：左上对齐、按宽度折行
    void block_in(NSString* text, CGRect rect, COLORREF color) const {
        [text drawWithRect:NSRectFromCGRect(rect) options:NSStringDrawingUsesLineFragmentOrigin
                attributes:attributes(color, NSLineBreakByWordWrapping)];
    }
};

// ---------- 图片 ----------

struct Picture {
    CGImageRef image = nullptr;
    CGImageRef mirrored = nullptr;
    CGSize size{};
    Picture() = default;
    Picture(const Picture&) = delete;
    Picture& operator=(const Picture&) = delete;
    ~Picture() {
        if (image) CGImageRelease(image);
        if (mirrored) CGImageRelease(mirrored);
    }
};

// candidate_popup.cpp decode_png()：只认 PNG，解码后不超过 512x512、原文件不超过 128 KB。
void decode_png(const std::string& base64, Picture& out, bool mirror) {
    if (base64.empty()) return;
    NSData* data = [[NSData alloc] initWithBase64EncodedString:[NSString stringWithUTF8String:base64.c_str()]
                                                       options:NSDataBase64DecodingIgnoreUnknownCharacters];
    static const unsigned char signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (data.length < 8 || data.length > 131072 || std::memcmp(data.bytes, signature, 8) != 0) return;
    NSBitmapImageRep* rep = [NSBitmapImageRep imageRepWithData:data];
    if (!rep || rep.pixelsWide <= 0 || rep.pixelsHigh <= 0 || rep.pixelsWide > 512 || rep.pixelsHigh > 512) return;
    out.image = CGImageRetain(rep.CGImage);
    out.size = CGSizeMake(rep.pixelsWide, rep.pixelsHigh);
    if (!mirror || !out.image) return;
    const size_t w = static_cast<size_t>(out.size.width), h = static_cast<size_t>(out.size.height);
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef flip = CGBitmapContextCreate(nullptr, w, h, 8, w * 4, space, kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(space);
    if (!flip) return;
    CGContextTranslateCTM(flip, w, 0);
    CGContextScaleCTM(flip, -1, 1);
    CGContextDrawImage(flip, CGRectMake(0, 0, w, h), out.image);
    out.mirrored = CGBitmapContextCreateImage(flip);
    CGContextRelease(flip);
}

// 在左上为原点的坐标系里画 CGImage（CG 的图片本身是左下原点，要翻一次）。
void draw_image(CGContextRef ctx, CGImageRef image, CGRect rect, CGFloat alpha) {
    if (!image || alpha <= 0) return;
    CGContextSaveGState(ctx);
    CGContextSetAlpha(ctx, alpha);
    CGContextTranslateCTM(ctx, rect.origin.x, rect.origin.y + rect.size.height);
    CGContextScaleCTM(ctx, 1, -1);
    CGContextDrawImage(ctx, CGRectMake(0, 0, rect.size.width, rect.size.height), image);
    CGContextRestoreGState(ctx);
}

// ---------- 形状 ----------

struct Box { CGFloat left, top, right, bottom; };

CGRect rect_of(const Box& b) { return CGRectMake(b.left, b.top, b.right - b.left, b.bottom - b.top); }

void fill(CGContextRef ctx, const Box& b, COLORREF color, CGFloat alpha = 1) {
    CGContextSetFillColorWithColor(ctx, ns_color(color, alpha).CGColor);
    CGContextFillRect(ctx, rect_of(b));
}

// candidate_popup.cpp round_box()：GDI 的 CreateRoundRectRgn 第五六个参数是圆角的「直径」，
// 而且区域包含 right/bottom 那一列像素。
CGPathRef round_path(const Box& b, CGFloat diameter, bool inclusive = true) {
    const CGFloat extra = inclusive ? 1 : 0;
    const CGRect rect = CGRectMake(b.left, b.top, b.right - b.left + extra, b.bottom - b.top + extra);
    const CGFloat radius = std::max<CGFloat>(0, std::min({diameter / 2, rect.size.width / 2, rect.size.height / 2}));
    return CGPathCreateWithRoundedRect(rect, radius, radius, nullptr);
}

void round_box(CGContextRef ctx, const Box& b, CGFloat diameter, COLORREF color) {
    if (diameter <= 0) { fill(ctx, b, color); return; }
    CGPathRef path = round_path(b, diameter);
    CGContextSetFillColorWithColor(ctx, ns_color(color).CGColor);
    CGContextAddPath(ctx, path);
    CGContextFillPath(ctx);
    CGPathRelease(path);
}

// ---------- 排版：CandidatePopup::show ----------

struct Item { std::wstring word; Box box; };

struct Layout {
    Text text;
    std::wstring code;
    Box code_box{};
    std::vector<Item> items;
    size_t page = 0, page_count = 1;
    bool arrows = false;
    Box prev{}, next{};
    std::wstring page_label;
    bool image_slot = false;
    Box image_box{};
    CGFloat width = 0, height = 0;
    explicit Layout(NSFont* font) : text(font) {}
};

Layout lay_out(const CandidateSkin& skin, const PopupState& state, bool has_image) {
    Layout out(skin_font(skin));
    const CGFloat padding = skin.padding, spacing = skin.gap, inset = 6, badge_width = 19;
    const CGFloat maximum = skin.max_width;
    const CGFloat line_width = std::max<CGFloat>(1, maximum - 2 * padding);
    const CGFloat word_width = std::max<CGFloat>(1, line_width - badge_width - 3 * inset - 2);
    const CGFloat item_height = std::max(out.text.line, badge_width) + 2 * inset;

    struct Page { size_t start; std::vector<Item> items; };
    std::vector<Page> pages;
    const auto paginate = [&](CGFloat row_width) {
        pages.assign(1, Page{0, {}});
        const CGFloat widest = std::max<CGFloat>(1, std::min(word_width, row_width - badge_width - 3 * inset - 2));
        CGFloat x = padding;
        for (size_t i = 0; i < state.words.size(); ++i) {
            const CGFloat width = std::min(widest, out.text.width(ns_string(state.words[i]))) + badge_width + 3 * inset + 2;
            if (x > padding && x + width > padding + row_width) {
                pages.push_back({i, {}});
                x = padding;
            }
            pages.back().items.push_back({state.words[i], {x, 0, x + width, item_height}});
            x += width + spacing;
        }
    };
    const CGFloat arrow_width = skin.arrow_size, arrow_gap = 2;
    const CGFloat arrows_width = 2 * arrow_width + arrow_gap;
    paginate(line_width);
    out.arrows = !state.words.empty() && (pages.size() > 1 || state.more);
    if (out.arrows) paginate(std::max<CGFloat>(1, line_width - arrows_width - spacing));

    out.page_count = pages.size();
    out.page = std::min(state.page, out.page_count - 1);
    out.items = std::move(pages[out.page].items);
    if (out.page_count > 1)
        out.page_label = std::to_wstring(out.page + 1) + L"/" + std::to_wstring(out.page_count);
    const CGFloat page_width = out.page_label.empty() || out.arrows ? 0 : 38;
    out.image_slot = has_image && skin.layers.empty();
    const CGFloat image_slot = out.image_slot ? 32 : 0;

    out.code.assign(state.code.begin(), state.code.end());
    if (!state.hint.empty()) out.code += out.code.empty() ? state.hint : L"   " + state.hint;
    const CGSize code_size = out.text.measure(ns_string(out.code), std::max<CGFloat>(1, line_width - page_width - image_slot));
    out.code_box = {padding, padding, padding + code_size.width, padding + code_size.height};

    const CGFloat y = out.code_box.bottom + 2 * spacing;
    CGFloat right = out.code_box.right + page_width + image_slot;
    for (auto& item : out.items) {
        item.box.top += y;
        item.box.bottom += y;
        right = std::max(right, item.box.right);
    }
    if (out.arrows) {
        const CGFloat row_end = out.items.empty() ? padding : out.items.back().box.right;
        right = std::max(right, row_end + spacing + arrows_width);
    }
    const CGFloat bottom = out.items.empty() ? out.code_box.bottom : y + item_height;
    out.width = std::min(maximum, std::max<CGFloat>(200, right + padding));
    out.height = bottom + padding + (skin.on("sonar") ? 12 : 0);
    if (out.arrows) {
        const CGFloat edge = out.width - padding;
        out.next = {edge - arrow_width, y, edge, y + item_height};
        out.prev = {out.next.left - arrow_gap - arrow_width, y, out.next.left - arrow_gap, y + item_height};
    }
    return out;
}

// ---------- 绘制：CandidatePopup::paint / paint_arrows / paint_layers ----------

struct Painter {
    const CandidateSkin& skin;
    const PopupState& state;
    const Layout& layout;
    const SkinPalette colors;
    const Picture& image;
    const Picture& arrow;

    bool can_page(int direction) const {
        return direction < 0 ? layout.page > 0 : layout.page + 1 < layout.page_count || state.more;
    }

    // paint_layers()：图层坐标是万分比，相对面板内框。
    void layers(CGContextRef ctx, const Box& canvas) const {
        const CGFloat width = canvas.right - canvas.left, height = canvas.bottom - canvas.top;
        for (const SkinLayer& layer : skin.layers) {
            if (!layer.opacity) continue;
            const CGFloat x = canvas.left + MulDiv(layer.x, static_cast<int>(width), 10000);
            const CGFloat y = canvas.top + MulDiv(layer.y, static_cast<int>(height), 10000);
            const CGFloat w = std::max(1, MulDiv(layer.width, static_cast<int>(width), 10000));
            const CGFloat h = std::max(1, MulDiv(layer.height, static_cast<int>(height), 10000));
            const CGFloat alpha = layer.opacity / 255.0;
            if (layer.kind == SkinLayerKind::image) {
                draw_image(ctx, image.image, CGRectMake(x, y, w, h), alpha);
            } else if (layer.kind == SkinLayerKind::ellipse) {
                CGContextSetFillColorWithColor(ctx, ns_color(layer.fill, alpha).CGColor);
                CGContextFillEllipseInRect(ctx, CGRectMake(x, y, w, h));
            } else {
                fill(ctx, {x, y, x + w, y + h}, layer.fill, alpha);
            }
        }
    }

    // pass：0 = 一次画完（普通面板），1 = 底板，2 = 光层（粒子面板）
    void paint(CGContextRef ctx, Box bounds, int pass) const {
        const Box frame = bounds;
        const bool background = pass != 2;
        const bool foreground = pass != 1;
        const bool glow = pass == 2;
        const bool reveal = skin.border_reveal_ms > 0;
        const CGFloat panel_diameter = 2.0 * skin.radius;

        if (background) {
            fill(ctx, bounds, reveal ? colors.surface : colors.border);
            bounds = {bounds.left + 1, bounds.top + 1, bounds.right - 1, bounds.bottom - 1};
            round_box(ctx, bounds, panel_diameter, colors.surface);
            if (!skin.layers.empty()) {
                CGContextSaveGState(ctx);
                CGPathRef clip = round_path(bounds, panel_diameter, false);
                CGContextAddPath(ctx, clip);
                CGContextClip(ctx);
                CGPathRelease(clip);
                layers(ctx, bounds);
                CGContextRestoreGState(ctx);
            }
        } else {
            bounds = {bounds.left + 1, bounds.top + 1, bounds.right - 1, bounds.bottom - 1};
        }

        // 描边显形（particle_reveal / reveal_border）在 Windows 是逐颗星点堆出来的边；
        // 静态底子先画一条 1 点的圆角细边占位，粒子效果在第三档移植。
        if (reveal && glow) {
            CGPathRef edge = CGPathCreateWithRoundedRect(
                CGRectMake(frame.left + 0.5, frame.top + 0.5, frame.right - frame.left - 1, frame.bottom - frame.top - 1),
                skin.radius, skin.radius, nullptr);
            CGContextSetStrokeColorWithColor(ctx, ns_color(colors.border).CGColor);
            CGContextSetLineWidth(ctx, 1);
            CGContextAddPath(ctx, edge);
            CGContextStrokePath(ctx);
            CGPathRelease(edge);
        }

        const Text& text = layout.text;
        if (foreground) text.block_in(ns_string(layout.code), rect_of(layout.code_box), colors.muted);

        if (background && image.image && layout.image_slot) {
            const CGFloat side = std::min<CGFloat>(24, layout.code_box.bottom - layout.code_box.top);
            const CGFloat longest = std::max(image.size.width, image.size.height);
            const CGFloat w = std::max<CGFloat>(1, std::round(side * image.size.width / longest));
            const CGFloat h = std::max<CGFloat>(1, std::round(side * image.size.height / longest));
            const CGFloat right_edge = frame.right - skin.padding;
            const CGFloat top = layout.code_box.top + std::floor((layout.code_box.bottom - layout.code_box.top - h) / 2);
            draw_image(ctx, image.image, CGRectMake(right_edge - w, top, w, h), 1);
        }

        if (foreground && !layout.page_label.empty() && !layout.arrows) {
            const CGFloat right = bounds.right + 1 - skin.padding;
            NSDictionary* attrs = text.attributes(colors.muted, NSLineBreakByClipping, NSTextAlignmentRight);
            const CGFloat top = layout.code_box.top + (layout.code_box.bottom - layout.code_box.top - text.line) / 2;
            [ns_string(layout.page_label) drawWithRect:NSMakeRect(right - 32, top, 32, text.line)
                                               options:NSStringDrawingUsesLineFragmentOrigin attributes:attrs];
        }

        if (background && !layout.items.empty()) {
            const CGFloat rule = layout.code_box.bottom + skin.gap;
            fill(ctx, {CGFloat(skin.padding), rule, bounds.right + 1 - skin.padding, rule + 1}, colors.border);
        }

        const CGFloat inset = 6, badge_size = 19;
        for (size_t i = 0; i < layout.items.size(); ++i) {
            const Item& item = layout.items[i];
            const Box box = item.box;
            const bool first = i == state.focus;
            const bool hovered = !first && i == state.hover;
            if (background && first) round_box(ctx, box, 12, colors.selected);
            if (background && hovered) round_box(ctx, box, 12, colors.hover_fill());
            const CGFloat badge_y = box.top + std::floor((box.bottom - box.top - badge_size) / 2);
            const Box badge{box.left + inset, badge_y, box.left + inset + badge_size, badge_y + badge_size};
            if (background && !first) round_box(ctx, badge, 8, colors.badge);
            if (!foreground) continue;
            const std::wstring number(1, static_cast<wchar_t>(L'1' + i));
            text.line_in(ns_string(number), rect_of(badge), first ? colors.accent : colors.badge_text, true);
            const Box area{badge.right + inset, box.top, box.right - inset, box.bottom};
            NSString* word = ns_string(item.word);
            if (glow) {
                // 文字描边晕：亮底用比纸略深的压痕，暗底用主题辉光；老皮肤（没写 glow_*）用固定的紫。
                const double paper = (GetRValue(colors.surface) * 0.30 + GetGValue(colors.surface) * 0.59
                    + GetBValue(colors.surface) * 0.11) / 255.0;
                const COLORREF halo = !skin.glow.custom ? RGB(86, 61, 154)
                    : paper > 0.5 ? mix(colors.surface, RGB(20, 12, 4), 0.30)
                                  : mix(skin.glow.deep, skin.glow.a, 0.52);
                static const CGPoint directions[]{{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, 1}, {-1, 1}, {1, -1}};
                for (const CGPoint direction : directions) text.line_in(word, rect_of(area), halo, false, direction);
            }
            text.line_in(word, rect_of(area), first ? colors.accent : hovered ? colors.hover_ink() : colors.primary, false);
        }
        arrows(ctx, pass);
    }

    void arrows(CGContextRef ctx, int pass) const {
        if (!layout.arrows || layout.items.empty()) return;
        const bool background = pass != 2;
        const bool foreground = pass != 1;
        for (const int direction : {-1, 1}) {
            const Box box = direction < 0 ? layout.prev : layout.next;
            const bool enabled = can_page(direction);
            const bool hovered = enabled && state.arrow_hover == direction;
            if (background && hovered) round_box(ctx, box, 10, colors.arrow_fill());
            if (arrow.image && arrow.mirrored) {
                if (!background) continue;
                // 贴图按比例放进按钮中间七成的方框，翻不了的那边淡掉（Windows 用 90/255）。
                const CGFloat room = std::max<CGFloat>(1, std::floor(std::min(box.right - box.left, box.bottom - box.top) * 7 / 10));
                const CGFloat longest = std::max(arrow.size.width, arrow.size.height);
                const CGFloat w = std::max<CGFloat>(1, std::round(room * arrow.size.width / longest));
                const CGFloat h = std::max<CGFloat>(1, std::round(room * arrow.size.height / longest));
                const CGFloat left = std::floor((box.left + box.right - w) / 2);
                const CGFloat top = std::floor((box.top + box.bottom - h) / 2);
                draw_image(ctx, direction < 0 ? arrow.mirrored : arrow.image, CGRectMake(left, top, w, h),
                    enabled ? 1.0 : 90.0 / 255.0);
                continue;
            }
            if (!foreground) continue;
            const COLORREF ink = enabled ? colors.arrow_ink() : mix(colors.arrow_ink(), colors.surface, 0.62);
            const CGFloat cx = std::floor((box.left + box.right) / 2) + 0.5;
            const CGFloat cy = std::floor((box.top + box.bottom) / 2) + 0.5;
            const CGFloat half = 5, reach = 3;
            CGContextSetStrokeColorWithColor(ctx, ns_color(ink).CGColor);
            CGContextSetLineWidth(ctx, 2);
            CGContextSetLineCap(ctx, kCGLineCapRound);
            CGContextSetLineJoin(ctx, kCGLineJoinRound);
            CGContextMoveToPoint(ctx, cx - direction * reach, cy - half);
            CGContextAddLineToPoint(ctx, cx + direction * reach, cy);
            CGContextAddLineToPoint(ctx, cx - direction * reach, cy + half);
            CGContextStrokePath(ctx);
        }
    }
};

// ---------- 位图 ----------

struct Canvas {
    CGContextRef ctx = nullptr;
    size_t width = 0, height = 0;
    Canvas(double points_w, double points_h, double scale, bool opaque_black) {
        width = static_cast<size_t>(std::ceil(points_w * scale));
        height = static_cast<size_t>(std::ceil(points_h * scale));
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        ctx = CGBitmapContextCreate(nullptr, width, height, 8, width * 4, space,
            static_cast<uint32_t>(kCGImageAlphaPremultipliedLast) | static_cast<uint32_t>(kCGBitmapByteOrder32Big));
        CGColorSpaceRelease(space);
        if (!ctx) return;
        if (opaque_black) {
            CGContextSetRGBFillColor(ctx, 0, 0, 0, 1);
            CGContextFillRect(ctx, CGRectMake(0, 0, width, height));
        }
        // 左上原点、单位是点：和 Windows 的客户区坐标一致
        CGContextTranslateCTM(ctx, 0, height);
        CGContextScaleCTM(ctx, scale, -scale);
    }
    // 文字走 AppKit（NSString 绘制），要把这张位图设成当前的 NSGraphicsContext。
    template <typename F> void draw(F&& body) const {
        [NSGraphicsContext saveGraphicsState];
        NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithCGContext:ctx flipped:YES];
        body();
        [NSGraphicsContext restoreGraphicsState];
    }
    uint8_t* pixels() const { return static_cast<uint8_t*>(CGBitmapContextGetData(ctx)); }
    ~Canvas() { if (ctx) CGContextRelease(ctx); }
};

// candidate_popup.cpp present() 的合成：光层「亮度即透明度」，底板按面板不透明度垫在下面。
void composite_particle(const Canvas& base, const Canvas& ink, double radius_px, double opacity) {
    const size_t w = base.width, h = base.height;
    uint8_t* bg = base.pixels();
    const uint8_t* fg = ink.pixels();
    const int radius = static_cast<int>(std::min({radius_px, w / 2.0, h / 2.0}));
    for (size_t y = 0; y < h; ++y) {
        for (size_t x = 0; x < w; ++x) {
            // 圆角：和 present() 里 column.rounding 一样按列算上下各缩多少
            const int corner = std::max({0, radius - static_cast<int>(x), static_cast<int>(x) - (static_cast<int>(w) - 1 - radius)});
            const int rounding = corner > radius ? static_cast<int>(h)
                : radius - static_cast<int>(std::sqrt(double(radius * radius - corner * corner)));
            const bool inside = static_cast<int>(y) >= rounding && static_cast<int>(y) < static_cast<int>(h) - rounding;
            const size_t i = (y * w + x) * 4;
            const unsigned r = fg[i], g = fg[i + 1], b = fg[i + 2];
            const unsigned alpha = std::max({r, g, b});
            const unsigned beneath = inside ? static_cast<unsigned>((255 - alpha) * opacity) : 0;
            bg[i] = static_cast<uint8_t>(std::min(255u, r + bg[i] * beneath / 255));
            bg[i + 1] = static_cast<uint8_t>(std::min(255u, g + bg[i + 1] * beneath / 255));
            bg[i + 2] = static_cast<uint8_t>(std::min(255u, b + bg[i + 2] * beneath / 255));
            bg[i + 3] = static_cast<uint8_t>(std::min(255u, alpha + beneath));
        }
    }
}

void clip_outside_round(const Canvas& canvas, double radius_px) {
    // 普通面板：Windows 用 SetWindowRgn 把窗口裁成圆角，角外全透明。
    const size_t w = canvas.width, h = canvas.height;
    uint8_t* px = canvas.pixels();
    const double r = std::min({radius_px, w / 2.0, h / 2.0});
    if (r <= 0) return;
    for (size_t y = 0; y < h; ++y) {
        for (size_t x = 0; x < w; ++x) {
            const double cx = x + 0.5 < r ? r : (x + 0.5 > w - r ? w - r : x + 0.5);
            const double cy = y + 0.5 < r ? r : (y + 0.5 > h - r ? h - r : y + 0.5);
            const double dx = x + 0.5 - cx, dy = y + 0.5 - cy;
            const double distance = std::sqrt(dx * dx + dy * dy);
            if (distance <= r - 0.5) continue;
            const double keep = std::clamp(r + 0.5 - distance, 0.0, 1.0);
            const size_t i = (y * w + x) * 4;
            for (int k = 0; k < 4; ++k) px[i + k] = static_cast<uint8_t>(std::lround(px[i + k] * keep));
        }
    }
}

}  // namespace

const char* kind_name(RenderKind kind) {
    switch (kind) {
        case RenderKind::plain: return "plain";
        case RenderKind::particle: return "particle";
        case RenderKind::scene_fallback: return "scene-fallback";
    }
    return "?";
}

RenderedPopup render_popup(const CandidateSkin& skin, const PopupState& state, double scale) {
    @autoreleasepool {
        Picture image, arrow;
        decode_png(skin.image, image, false);
        decode_png(skin.arrow_image, arrow, true);
        const Layout layout = lay_out(skin, state, image.image != nullptr);
        const Painter painter{skin, state, layout, palette_of(skin, state.dark), image, arrow};

        RenderedPopup out;
        out.width = layout.width;
        out.height = layout.height;
        out.page_count = layout.page_count;
        const bool scene = skin.on("ink") || skin.on("wine");
        const bool particle = !scene && skin.border_reveal_ms && skin.amount("stars", skin.sparkles);
        out.kind = scene ? RenderKind::scene_fallback : particle ? RenderKind::particle : RenderKind::plain;
        const Box bounds{0, 0, CGFloat(layout.width), CGFloat(layout.height)};

        if (particle) {
            Canvas base(layout.width, layout.height, scale, false);
            Canvas ink(layout.width, layout.height, scale, true);
            if (!base.ctx || !ink.ctx) return out;
            base.draw([&] { painter.paint(base.ctx, bounds, 1); });
            ink.draw([&] { painter.paint(ink.ctx, bounds, 2); });
            const double opacity = skin.opacity >= 0 ? skin.opacity / 100.0 : (skin.on("orbit") ? 0.91 : 0.68);
            composite_particle(base, ink, skin.radius * scale, opacity);
            out.image = CGBitmapContextCreateImage(base.ctx);
            return out;
        }
        Canvas canvas(layout.width, layout.height, scale, false);
        if (!canvas.ctx) return out;
        canvas.draw([&] { painter.paint(canvas.ctx, bounds, 0); });
        clip_outside_round(canvas, skin.radius * scale);
        out.image = CGBitmapContextCreateImage(canvas.ctx);
        return out;
    }
}

}  // namespace openime::mac
