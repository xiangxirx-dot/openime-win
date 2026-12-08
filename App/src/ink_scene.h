// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// 「墨韵」皮肤的候选框渲染：整幅画卷用 Direct2D 画进一张预乘 alpha 的 DIB，
// 再整块 UpdateLayeredWindow。所有特效都由输入事件触发——
//   弹出 = 开卷，敲键 = 落墨，退格 = 收墨，首选变化 = 运笔，翻页 = 拂卷，
//   上屏 = 朱砂落款，关闭 = 收卷生烟；静止约 5 秒后连雾也停下，不占 CPU。
#include "candidate_skin.h"
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <string>
#include <vector>

struct InkItem {
    std::wstring word;
    RECT box;
};

struct InkView {
    int width = 0, height = 0;             // 整个窗口（含特效边距）
    int left = 0, top = 0;                 // 面板在窗口里的左上角
    int panel_width = 0, panel_height = 0; // 面板（画卷）尺寸
    int dpi = 96;
    float font_px = 18;                    // 候选字号（像素）
    int padding = 12, gap = 6;             // 已按 DPI 换算
    SkinPalette colors{};
    SkinGlow glow{};
    bool animate = true;
    bool plain = false;                    // 高对比度：只画字和底
    std::wstring code;
    RECT code_bounds{};
    std::wstring page_label;
    std::vector<InkItem> items;
    size_t hover = SIZE_MAX;               // 鼠标悬停的候选（SIZE_MAX = 没有）；选中的那个悬停不另画
    size_t focus = 0;                      // 键盘选中的候选（方向键挪动）；「首选」的画法都跟着它
    // 翻页箭头（面板坐标）。arrows=false 时没有箭头，照旧画页码。
    bool arrows = false, can_prev = false, can_next = false;
    RECT arrow_prev{}, arrow_next{};
    int arrow_hover = 0;                   // -1 / +1：鼠标停在哪只箭头上
    int arrow_press = 0;                   // -1 / +1：刚点了哪只（按下反馈播放中）
    float arrow_press_t = 0;               // 按下反馈进度 0→1
};

// 整窗自绘场景共用的翻页箭头：细线 ‹ ›，悬停浅底，点击先深后浅、箭头往翻页方向顶一下。
// edge 是悬停时描边的颜色，各场景按自己的画风给（墨韵淡墨、将进酒金线）。
struct ID2D1RenderTarget;
struct ID2D1SolidColorBrush;
void draw_page_arrows(ID2D1RenderTarget* target, ID2D1SolidColorBrush* brush, const InkView& v, float s, COLORREF edge);

// 整窗自绘的候选框场景（墨韵、将进酒……）共用的接口：弹出、上屏、关闭都由
// CandidatePopup 转发进来，场景自己决定画什么、什么时候停下定时器。
class PopupScene {
public:
    virtual ~PopupScene() = default;
    virtual void reset() = 0;
    virtual void warm_up(const InkView& view) = 0;
    virtual void commit(ULONGLONG now, RECT box, const std::wstring& word, bool closing) = 0;
    virtual void close(ULONGLONG now) = 0;
    virtual bool closing() const = 0;
    virtual bool exit_done(ULONGLONG now) const = 0;
    virtual UINT interval(ULONGLONG now) const = 0;
    virtual bool present(HWND window, const InkView& view, ULONGLONG now) = 0;
};

class InkScene : public PopupScene {
public:
    InkScene() = default;
    ~InkScene() override;
    InkScene(const InkScene&) = delete;
    InkScene& operator=(const InkScene&) = delete;

    void reset() override;
    // 激活后空闲时调用：把第一帧的一次性初始化提前做掉。
    void warm_up(const InkView& view) override;
    void commit(ULONGLONG now, RECT box, const std::wstring& word, bool closing) override;
    void close(ULONGLONG now) override;
    bool closing() const override { return close_start_ != 0; }
    bool exit_done(ULONGLONG now) const override;
    // 下一帧要隔多久；0 表示画面已经静止，可以停掉定时器。
    UINT interval(ULONGLONG now) const override;
    bool present(HWND window, const InkView& view, ULONGLONG now) override;

private:
    struct Drop { ULONGLONG start; float x, y; unsigned seed; bool absorb; };
    struct Fleck { ULONGLONG start; float x, y, vx, vy, r, life; bool red; };
    struct Puff { ULONGLONG start; float x, y, vx, vy, r0, r1, life; };
    struct Seal {
        ULONGLONG start = 0;
        RECT box{};
        wchar_t ch = L'\0';
        bool closing = false, splashed = false;
        unsigned seed = 0;
    };

    bool ensure_device();
    bool ensure_surface(int width, int height);
    void release_surface();
    void ensure_formats(float px);
    void ensure_theme(const InkView& view);
    void observe(const InkView& view, ULONGLONG now, float s, float code_end, float code_y);
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> polygon(const D2D1_POINT_2F* points, size_t count) const;
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> polygon(const std::vector<D2D1_POINT_2F>& points) const {
        return polygon(points.data(), points.size());
    }
    void fill(const std::vector<D2D1_POINT_2F>& points, ID2D1Brush* brush) const;
    void paint(const D2D1_COLOR_F& color);

    void draw_paper(const InkView& v, float paper_w, float s, bool dark);
    void draw_scenery(const InkView& v, float paper_w, float s, bool dark);
    void draw_content(const InkView& v, float s, ULONGLONG now, IDWriteTextLayout* code_layout, bool dark);
    void draw_drops(float s, ULONGLONG now, COLORREF ink);
    void draw_seal(const InkView& v, float s, ULONGLONG now);
    void draw_rollers(const InkView& v, float paper_w, float s, float alpha);
    void draw_flecks(float s, ULONGLONG now, COLORREF ink, COLORREF red);
    void draw_puffs(ULONGLONG now);
    void draw_enso(D2D1_POINT_2F c, float r, COLORREF color, float alpha, unsigned seed);
    void spawn_flecks(float x, float y, float s, ULONGLONG now, int count, bool red, float power);

    Microsoft::WRL::ComPtr<ID2D1Factory> factory_;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> target_;
    ID2D1RenderTarget* rt_ = nullptr; // 当前作画的目标：窗口画布，或缓存背景的离屏位图
    Microsoft::WRL::ComPtr<ID2D1BitmapRenderTarget> backdrop_target_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> backdrop_;
    int backdrop_w_ = 0, backdrop_h_ = 0;
    float backdrop_s_ = 0;
    unsigned long long backdrop_key_ = 0;
    void draw_backdrop(const InkView& v, float w, float s, bool dark);
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;
    HMODULE dwrite_module_{};
    Microsoft::WRL::ComPtr<IDWriteTextFormat> word_format_, code_format_, code_cjk_format_,
        number_format_, page_format_, seal_format_;
    float formats_px_ = 0;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> solid_;
    Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> mist_, drop_, smoke_, halo_;
    Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> mountain_, roller_, edge_, stroke_;
    unsigned long long theme_key_ = ~0ull;
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> fibers_;
    float fibers_scale_ = 0;

    HDC dc_{};
    HBITMAP bitmap_{};
    HGDIOBJ original_{};
    int surface_w_ = 0, surface_h_ = 0;

    ULONGLONG open_start_ = 0, close_start_ = 0, roll_start_ = 0, last_frame_ = 0, last_activity_ = 0;
    ULONGLONG items_time_ = 0, stroke_time_ = 0, page_time_ = 0;
    int page_dir_ = 1;
    double ambient_ = 0;
    float shown_w_ = 0, target_w_ = 0, last_paper_w_ = 0;
    bool have_view_ = false;
    std::wstring last_code_, last_page_;
    std::vector<std::wstring> last_words_;
    size_t last_focus_ = 0;
    float last_code_end_ = 0, last_code_y_ = 0;
    unsigned seed_ = 0x51f15e;
    unsigned stroke_seed_ = 1;
    std::vector<Drop> drops_;
    std::vector<Fleck> flecks_;
    std::vector<Puff> puffs_;
    Seal seal_;
};
