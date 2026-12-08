// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// 「将进酒」皮肤的候选框渲染：整窗 Direct2D 自绘，和墨韵共用 PopupScene 接口。
// 每个特效对应李白《将进酒》里的一句，并且都由一次输入事件触发：
//   弹出   = 黄河之水天上来：一道金色的水从天外落进面板，激起浪头一路向右奔流
//   敲键   = 杯莫停：河面起一道浪，浪尖溅出金沫；打得越快，河越急、月越亮（醉意）
//   退格   = 朝如青丝暮成雪：被删掉的字母化成雪，飘落进河里
//   首选   = 金樽对月：首选是一只盛着酒的金樽，换词时斟满、酒面晃荡，映着月亮
//   上屏   = 千金散尽还复来：词碎成一把铜钱抛散，又一枚枚飞回新的金樽
//   诗签   = 会须一饮三百杯：每上屏一个字，就替你"写"出诗里的一个字；写完一句，
//            那一句自己的特效会发作（写完「朝如青丝暮成雪」下一场雪……）；
//            整首写完，「与尔同销万古愁」——满月、钱雨、大字落款，然后从头再来
//   关闭   = 奔流到海不复回：面板被河水从左到右冲走，化作金色流光
// 静止约 6 秒后连河水都停下，不占 CPU。
#include "ink_scene.h"
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <string>
#include <vector>

// 候选用的衬线字体（排版用 GDI 量宽，绘制用 DirectWrite，两边必须是同一款）。
const wchar_t* wine_font_family();

class WineScene : public PopupScene {
public:
    WineScene();
    ~WineScene() override;
    WineScene(const WineScene&) = delete;
    WineScene& operator=(const WineScene&) = delete;

    void reset() override;
    void warm_up(const InkView& view) override;
    void commit(ULONGLONG now, RECT box, const std::wstring& word, bool closing) override;
    void close(ULONGLONG now) override;
    bool closing() const override { return close_start_ != 0; }
    bool exit_done(ULONGLONG now) const override;
    UINT interval(ULONGLONG now) const override;
    bool present(HWND window, const InkView& view, ULONGLONG now) override;
    // 离屏截图用（Addons/tools/wine_shot.cpp）：上一帧画在这张 DIB 上。
    const DWORD* pixels(int& stride_px) const { stride_px = surface_w_; return bits_; }

private:
    enum class Kind { spray, snow, coin, mote, streak };
    struct Mote {
        Kind kind;
        ULONGLONG start;
        float x, y, vx, vy, life, size, spin, spin_v;
        ULONGLONG home = 0;   // 铜钱：这一刻起往金樽飞回
        bool dead = false;
    };
    struct Surge { ULONGLONG start; float speed, amp, width; bool spray; };

    bool ensure_device();
    bool ensure_surface(int width, int height);
    void release_surface();
    void ensure_formats(float px);
    void ensure_theme(const InkView& view);
    void observe(const InkView& view, ULONGLONG now, float s, float code_end, float code_y);
    void step(const InkView& view, ULONGLONG now, float dt, float s);
    void paint(const D2D1_COLOR_F& color) { solid_->SetColor(color); }
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> path(const std::vector<D2D1_POINT_2F>& points, bool closed) const;

    float wave_y(float x, int band, float h, float s, ULONGLONG now) const;
    void draw_shell(const InkView& v, float w, float h, float s, ULONGLONG now);
    void draw_sky(const InkView& v, float w, float h, float s, ULONGLONG now);
    void draw_river(const InkView& v, float w, float h, float s, ULONGLONG now);
    void draw_pour(const InkView& v, float w, float h, float s, ULONGLONG now, ULONGLONG start);
    void draw_cup(const InkView& v, const RECT& box, float s, ULONGLONG now);
    void draw_content(const InkView& v, float w, float s, ULONGLONG now, IDWriteTextLayout* code_layout);
    void draw_verse(const InkView& v, float w, float s, ULONGLONG now, float code_end);
    void draw_finale(const InkView& v, float w, float h, float s, ULONGLONG now);
    void draw_motes(float s, ULONGLONG now);
    void draw_glow(D2D1_POINT_2F c, float r, COLORREF color, float alpha);

    void spray(float x, float y, float s, ULONGLONG now, int count, float power);
    void snow(float x, float y, float s, ULONGLONG now, int count, float spread);
    void coins(float x, float y, float s, ULONGLONG now, int count, bool come_back, float power);
    void surge(ULONGLONG now, float speed, float amp, float width, bool spray);
    void advance_poem(ULONGLONG now, const std::wstring& word, float s);
    void verse_effect(int verse, ULONGLONG now, float s);

    Microsoft::WRL::ComPtr<ID2D1Factory> factory_;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> target_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;
    HMODULE dwrite_module_{};
    Microsoft::WRL::ComPtr<IDWriteTextFormat> word_format_, code_format_, code_cjk_format_, number_format_,
        page_format_, verse_format_, finale_format_;
    float formats_px_ = 0;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> solid_;
    Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> glow_, moon_;
    Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> night_, liquid_, fall_, sheen_, wipe_;
    Microsoft::WRL::ComPtr<ID2D1Layer> layer_, cup_layer_, fade_layer_;
    Microsoft::WRL::ComPtr<ID2D1StrokeStyle> round_;
    unsigned long long theme_key_ = ~0ull;
    bool dark_ = true;
    COLORREF river_ = 0, gold_ = 0, moonlight_ = 0;

    HDC dc_{};
    HBITMAP bitmap_{};
    DWORD* bits_{};
    HGDIOBJ original_{};
    int surface_w_ = 0, surface_h_ = 0;

    // 时间轴
    ULONGLONG open_start_ = 0, close_start_ = 0, sweep_start_ = 0, last_frame_ = 0, last_activity_ = 0;
    ULONGLONG items_time_ = 0, cup_time_ = 0, kick_time_ = 0, page_time_ = 0, glint_time_ = 0;
    ULONGLONG pour_time_ = 0, flare_time_ = 0, ring_time_ = 0, overflow_time_ = 0, verse_time_ = 0, finale_time_ = 0;
    ULONGLONG key_time_ = 0, commit_time_ = 0, cup_move_ = 0, done_time_ = 0;
    ULONGLONG snow_time_ = 0, spray_time_ = 0, rain_time_ = 0;
    bool pour_splashed_ = false;
    int coin_hits_ = 0;
    float last_s_ = 1;
    int page_dir_ = 1;
    double flow_ = 0;           // 河水的相位（随醉意加速）
    double ambient_ = 0;        // 环境时钟：月晕呼吸、云影
    float energy_ = 0;          // 醉意：敲键累积、缓慢消退
    float shown_w_ = 0, target_w_ = 0;
    float cup_from_l_ = 0, cup_from_r_ = 0, cup_l_ = 0, cup_r_ = 0;
    bool have_view_ = false;
    std::wstring last_code_, last_page_;
    std::vector<std::wstring> last_words_;
    size_t last_focus_ = 0;
    float last_code_end_ = 0, last_code_y_ = 0, river_top_ = 0;
    D2D1_POINT_2F cup_center_{}, moon_center_{};
    float moon_r_ = 0;
    unsigned seed_ = 0x1e5c0d;
    std::vector<Mote> motes_;
    std::vector<Surge> surges_;

    // 诗签：已经写到全诗第几个字（跨进程记在注册表里，换个程序打字也接着写）
    int poem_lit_ = 0;
    int verse_done_ = -1;       // 刚写完的那一句
    int advance_from_ = 0;      // 这次上屏之前写到哪（新点亮的字要闪一下）
};
