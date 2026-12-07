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

class StarRenderer {
public:
    ~StarRenderer();
    void warm_up() { initialize(); }
    // 皮肤换了辉光配色就重画渐变；没换就直接返回，不会反复重建 D2D 资源。
    void set_glow(const SkinGlow& glow);
    bool draw(HDC dc, RECT frame, const std::vector<ParticleLight>& lights);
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
    Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> glow_;
    Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> violet_, teal_, red_, pink_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> line_;
    SkinGlow glow_theme_{};
    bool glow_set_{};
    D2D1_COLOR_F tint_white_{}, tint_teal_{}, tint_red_{}, tint_violet_{};
};
class CandidatePopup {
public:
    using ChoiceHandler = void (*)(void*, size_t);
    using DismissHandler = void (*)(void*);
    explicit CandidatePopup(ChoiceHandler handler = nullptr, void* owner = nullptr, DismissHandler dismiss = nullptr)
        : handler_(handler), owner_(owner), dismiss_(dismiss) {}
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
    int reveal_start() const;
    void make_star_field();
    size_t hit_test(POINT point) const;

    ChoiceHandler handler_;
    void* owner_;
    DismissHandler dismiss_;
    HWND original_foreground_{};
    CandidateSkin skin_;
    mutable StarRenderer star_renderer_;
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
    ULONGLONG stars_until_{};
    // 熔线与压印的时间窗口：只在打字后的一小段里跑计时器，静止时不占 CPU。
    ULONGLONG flow_start_{}, flow_until_{};
    ULONGLONG press_start_{}, press_until_{};
    ULONGLONG embers_until_{}, patrol_start_{}, patrol_until_{}, seal_start_{}, seal_until_{};
    // 赛博后期（glitch 模块）：信号撕裂只在敲键后两百来毫秒里跑。
    ULONGLONG glitch_start_{}, glitch_until_{};
    // 乱码解码（decode 模块）：候选先以自己的乱码出现，再逐字解出。
    ULONGLONG decode_start_{}, decode_until_{};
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
};























