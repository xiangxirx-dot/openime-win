// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "candidate_skin.h"
#include "choice.h"
#include "ink_scene.h"
#include "wine_scene.h"
#include <d2d1.h>
#include <wrl/client.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct StarFlight {
    double origin_x, origin_y, target_x, target_y;
    double start, arrival, phase;
    bool large;
};
enum class StarColor { white, teal, red, violet };

struct ParticleLight {
    D2D1_POINT_2F head, tail, middle;
    float radius, intensity;
    bool leading;
    StarColor color = StarColor::white;
};

class GpuStars;
// 皮肤效果运行时（App/src/fx）在候选框里的宿主状态，定义在 candidate_popup.cpp。
struct FxHost;
class StarRenderer {
public:
    // 一套星光画笔（渐变 + 线条 + 四种色调）。画笔属于创建它的渲染目标或设备，
    // 软件路径和显卡路径各建一套，配色都取自同一个皮肤主题。
    struct Brushes {
        Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> glow, violet, teal, red, pink;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> line;
        D2D1_COLOR_F tint_white{}, tint_teal{}, tint_red{}, tint_violet{};
        bool ready() const { return glow && violet && teal && red && pink && line; }
        void reset() { *this = Brushes{}; }
    };
    // 一次 draw() 调用：星光、面板范围、调用时 DC 的视口原点（星光坐标相对面板）。
    struct Batch {
        RECT frame{};
        POINT origin{};
        std::vector<ParticleLight> lights;
    };
    ~StarRenderer();
    void warm_up() { initialize(); }
    // 皮肤换了辉光配色就重画渐变；没换就直接返回，不会反复重建 D2D 资源。
    void set_glow(const SkinGlow& glow);
    bool draw(HDC dc, RECT frame, const std::vector<ParticleLight>& lights);
    // 记录模式：draw() 只把星光记进 batches、交给 gpu 去画，不在 CPU 上画；传 nullptr 恢复当场画。
    // 记下的批次留着：显卡这一帧没画成时，调用方拿它们走软件路径补画。
    void record(std::vector<Batch>* batches, GpuStars* gpu = nullptr) {
        record_ = batches;
        record_gpu_ = gpu;
    }
    // 按当前皮肤主题在 target 上建一套画笔。
    bool make_brushes(ID2D1RenderTarget* target, Brushes& out) const;
    // 配色每变一次加一，别处缓存的画笔据此判断要不要重建。
    unsigned theme_version() const { return theme_version_; }
    // 星光要覆盖的像素范围（surface 坐标，已按 width×height 裁好）；空矩形表示什么都不画。
    static RECT reach(const std::vector<ParticleLight>& lights, POINT origin, int width, int height);
    // 真正的画法：两种路径共用，结果只差光栅化的抗锯齿。调用方已设好平移（面板坐标 → 目标坐标）。
    static void render(ID2D1RenderTarget* target, const Brushes& brushes, RECT frame, POINT origin,
        const std::vector<ParticleLight>& lights);
private:
    bool initialize();
    bool size_surface(int width, int height);
    HDC surface_{};
    HBITMAP bitmap_{};
    HGDIOBJ original_bitmap_{};
    DWORD* pixels_{};
    int width_{}, height_{};
    Microsoft::WRL::ComPtr<ID2D1Factory> factory_;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> target_;
    Brushes brushes_;
    SkinGlow glow_theme_{};
    bool glow_set_{};
    unsigned theme_version_ = 0;
    std::vector<Batch>* record_ = nullptr;
    GpuStars* record_gpu_ = nullptr;
};
class CandidatePopup {
public:
    using ChoiceHandler = void (*)(void*, size_t);
    using DismissHandler = void (*)(void*);
    // 点了翻页箭头：-1 上一页，+1 下一页。翻页本身（要不要补全候选）归输入法管。
    using PageHandler = void (*)(void*, int);
    explicit CandidatePopup(ChoiceHandler handler = nullptr, void* owner = nullptr, DismissHandler dismiss = nullptr);
    ~CandidatePopup();
    CandidatePopup(const CandidatePopup&) = delete;
    CandidatePopup& operator=(const CandidatePopup&) = delete;
    void show(const std::string& code, const std::vector<std::wstring>& words, size_t page, const std::wstring& hint = {});
    void show(const std::string& code, const std::vector<pinyin::Choice>& choices, size_t page, const std::wstring& hint = {});
    void hide(bool animate = false);
    void confirm_sonar(size_t index, bool closing);
    // Reload active.openime-skin when its timestamp moved (skin authors edit the
    // file and keep typing; they should not have to restart the host app).
    void refresh_skin();
    void set_stage_action(std::function<void(const std::string&)> action) { stage_action_ = std::move(action); }
    LRESULT stage_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    void set_effects(bool enabled) { allow_effects_ = enabled; }
    void set_host_window(HWND host) { host_window_ = host; }
    void set_caret_position(POINT position, HWND view) {
        caret_position_ = position;
        view_window_ = view;
        has_caret_position_ = true;
    }
    void reset_caret_position() {
        has_caret_position_ = false;
        view_window_ = nullptr;
    }
    void warm_up_soon();
    void flash_text(const std::wstring& title, const std::wstring& detail, const char*);
    void flash_mode(bool chinese);
    size_t first_index() const { return first_index_; }
    long long skin_stamp_ = -1;
    size_t visible_count() const { return candidates_.size(); }
    size_t page() const { return page_; }
    size_t page_count() const { return page_count_; }
    void set_page_handler(PageHandler handler) { page_handler_ = handler; }
    // 候选只取了一部分（后面还能翻）：show() 之前告诉弹窗，最后一页的「下一页」箭头才不会灰掉。
    void set_more(bool more) { more_ = more; }
    // 键盘聚焦的候选（页内下标）。show() 会把它归零；方向键换页后再 set_focus 到末尾。
    size_t focus() const { return focus_; }
    void set_focus(size_t index);

private:
    struct FrameSurface {
        HDC dc{};
        HBITMAP bitmap{};
        HGDIOBJ original{};
        DWORD* pixels{};
        int width{}, height{};
        ~FrameSurface();
        bool ensure(int w, int h);
    };
    FrameSurface base_frame_, ink_frame_;
    std::vector<unsigned char> shadow_buffer_;
    struct ColumnScratch { double border_ready, resize_opacity, cut_opening; int rounding, hit_top, hit_bottom; };
    std::vector<ColumnScratch> column_scratch_;
    struct Candidate {
        std::wstring word;
        RECT bounds;
    };
    static void CALLBACK warm_timer(HWND, UINT, UINT_PTR, DWORD);
    void warm_up_now();
    void ensure_font(int dpi);
    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    void paint(HDC dc, RECT bounds, int pass = 0, ULONGLONG frame_time = 0) const;
    bool present(const RECT* frame = nullptr);
    void paint_sonar(HDC dc, RECT bounds, ULONGLONG now) const;
    // 墨韵皮肤（skin.ink）走自己的整窗 Direct2D 合成。
    void present_ink();
    // 整窗自绘场景：墨韵（ink）或将进酒（wine）。皮肤换了种类就重建。
    std::unique_ptr<PopupScene> ink_;
    bool ink_is_wine_ = false;
    bool scene_skin() const { return skin_.on("ink") || skin_.on("wine"); }
    PopupScene& scene();
    void start_fade();
    void start_resize_echo();
    void update_effects(bool opening, bool changed);
    // 效果积木（App/src/fx）：转发事件、按层绘制、让计时器在有动画时跑。
    void load_fx();
    void fx_event(int kind, double a = 0, double b = 0);
    void fx_kick();
    void fx_paint(HDC dc, RECT frame, int layer, ULONGLONG now) const;
    bool fx_uses(const char* preset) const;
    // text_fx（乱码解码）：第 index 个候选现在显示成什么。revealed 之后的部分用 garbage 补齐，颜色写进 color。
    struct Decoding {
        size_t revealed = 0;
        std::wstring garbage;
    };
    Decoding fx_text(size_t index, const std::wstring& word, COLORREF& color) const;
    bool fx_idle(ULONGLONG now) const;
    int reveal_start() const;
    void make_star_field();
    size_t hit_test(POINT point) const;
    void set_hover(size_t index);
    int arrow_at(POINT point) const;       // 点在哪只翻页箭头上：-1 / +1，0 = 不在
    bool can_page(int direction) const;
    void set_arrow_hover(int direction);
    void paint_arrows(HDC dc, int pass, ULONGLONG now) const;

    ChoiceHandler handler_;
    void* owner_;
    DismissHandler dismiss_;
    HWND original_foreground_{};
    CandidateSkin skin_;
    mutable StarRenderer star_renderer_;
    // 显卡画星光（OPENIME_GPU=1 时启用）；建不起来就是空的，照旧走软件路径。
    std::unique_ptr<GpuStars> gpu_stars_;
    std::vector<StarRenderer::Batch> star_batches_;
    std::vector<DWORD> star_light_;
    HWND window_{};
    HWND host_window_{};
    HWND view_window_{};
    POINT caret_position_{};
    bool has_caret_position_ = false;
    WNDPROC original_proc_{};
    HFONT font_{};
    HBITMAP image_{};
    SIZE image_size_{};
    RECT image_bounds_{};
    ULONGLONG fade_start_{};
    ULONGLONG border_start_{};
    // 浇铸的时间窗口：只在打字后的一小段里跑计时器，静止时不占 CPU。
    ULONGLONG press_start_{}, press_until_{};
    // 赛博后期（glitch 模块）：信号撕裂只在敲键后两百来毫秒里跑。
    ULONGLONG glitch_start_{}, glitch_until_{};
    // 乱码解码（decode 模块）：候选先以自己的乱码出现，再逐字解出。
    ULONGLONG sonar_scan_start_{}, sonar_scan_until_{}, sonar_echo_start_{};
    size_t sonar_code_length_{};
    int sonar_direction_ = 1;
    int sonar_echo_x_{};
    bool sonar_closing_{};
    bool effects_enabled_{};
    bool allow_effects_ = true;
    bool warmed_{}, flashing_{};
    UINT_PTR warm_timer_{};
    ULONGLONG exit_started_{};
    int layout_width_{}, layout_height_{};
    std::unique_ptr<CandidatePopup> resize_echo_;
    std::shared_ptr<FxHost> fx_;
    size_t fx_code_length_{};
    int effect_margin_{};
    // 面板在窗口里的位置（stage 模式下四边不等，所以分开存）。
    int margin_left_{}, margin_top_{}, margin_right_{}, margin_bottom_{};
    // stage 皮肤在没输入时保留窗口，只画皮肤图层。
    bool stage_idle_{};
    // 舞台是整块虚拟屏幕，但窗口只盖住内容外接框；图层坐标按舞台尺寸换算。
    SIZE stage_size_{};
    POINT stage_origin_{};
    // 常驻装饰是独立窗口：皮肤图层是静态画面，只在皮肤变化时重画一次。
    HWND stage_window_{};
    HBITMAP stage_bitmap_{};
    void paint_stage();
    void destroy_stage();
    // 舞台装饰的点击区域（屏幕坐标）与对应动作。
    std::vector<std::pair<RECT, std::string>> stage_actions_;
    std::vector<HWND> stage_hot_;
    std::function<void(const std::string&)> stage_action_;
    WNDPROC stage_previous_{};
    bool run_stage_action(const std::string& action);
    SIZE effect_space_{};
    POINT effect_origin_{}, effect_offset_{};
    int resize_from_{};
    double effect_right_from_{};
    ULONGLONG resize_started_{};
    unsigned star_seed_{};
    unsigned resize_seed_{};
    std::vector<StarFlight> flights_;
    std::vector<double> arrivals_;
    int dpi_{};
    RECT code_bounds_{};
    size_t first_index_{};
    size_t page_{};
    size_t page_count_{};
    std::wstring page_label_;
    std::wstring code_;
    std::vector<Candidate> candidates_;
    // 鼠标悬停的候选（页内下标，SIZE_MAX = 没有）。换词、翻页、关闭都清掉：键盘一动，以键盘为准。
    size_t hover_ = SIZE_MAX;
    bool mouse_tracked_ = false;
    size_t focus_ = 0;
    // 翻页箭头：候选多于一页（或还有没取的）时画在候选行右端。坐标和候选一样是面板坐标。
    PageHandler page_handler_ = nullptr;
    bool more_ = false;
    bool arrows_ = false;
    RECT arrow_prev_{}, arrow_next_{};
    int arrow_hover_ = 0;
    int arrow_press_ = 0;
    ULONGLONG arrow_press_at_ = 0;
    HBITMAP arrow_image_{}, arrow_image_left_{};
    SIZE arrow_image_size_{};
};























