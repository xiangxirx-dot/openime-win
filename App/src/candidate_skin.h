// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <windows.h>
#include <cmath>
#include <string>
#include <vector>

struct SkinPalette {
    COLORREF surface, border, primary, muted, accent, selected, badge, badge_text;
    // 鼠标悬停的候选：比键盘选中（selected/accent）弱一档的反馈。
    // 皮肤可以写 light_/dark_ 前缀的 hover_background、hover_text 自己定；
    // 不写（CLR_INVALID）就从底色往选中色走四成当悬停底；字色在正文色和选中字色里
    // 挑一个在悬停底上更醒目的——两者不能简单取中间：很多皮肤的选中字色是专门为
    // 深色选中底配的浅色，和正文色一混就成了跟悬停底一样的灰，字就看不见了。
    COLORREF hover = CLR_INVALID;
    COLORREF hover_text = CLR_INVALID;
    // 候选行右端的翻页小箭头：箭头本身的颜色、鼠标悬停时的底色。不写就跟正文色 / 悬停底走。
    COLORREF arrow = CLR_INVALID;
    COLORREF arrow_hover = CLR_INVALID;
    COLORREF arrow_ink() const { return arrow != CLR_INVALID ? arrow : primary; }
    COLORREF arrow_fill() const { return arrow_hover != CLR_INVALID ? arrow_hover : hover_fill(); }
    COLORREF hover_fill() const { return hover != CLR_INVALID ? hover : toward(surface, selected, 0.4); }
    COLORREF hover_ink() const {
        if (hover_text != CLR_INVALID) return hover_text;
        const double ground = luma(hover_fill());
        return std::abs(luma(accent) - ground) > std::abs(luma(primary) - ground) + 0.08 ? accent : primary;
    }
    static double luma(COLORREF c) {
        return (0.299 * GetRValue(c) + 0.587 * GetGValue(c) + 0.114 * GetBValue(c)) / 255.0;
    }
    static COLORREF toward(COLORREF a, COLORREF b, double t) {
        const auto lerp = [t](int x, int y) { return static_cast<BYTE>(x + (y - x) * t + 0.5); };
        return RGB(lerp(GetRValue(a), GetRValue(b)), lerp(GetGValue(a), GetGValue(b)), lerp(GetBValue(a), GetBValue(b)));
    }
};

enum class SkinLayerKind { rectangle, ellipse, image };
struct SkinLayer {
    SkinLayerKind kind;
    int x, y, width, height, opacity;
    COLORREF fill;
    // 可选的第八段：点击这块装饰要做什么（settings / toggle / traditional）。
    std::string action;
};

// 主题辉光：所有动画（描边、粒子、星轨、切缝、退场）都从这五个颜色取色。
// 默认值就是内置的紫青配色；老皮肤一个键都不写时 custom=false，
// 各效果沿用原来的硬编码常量，画面上一个像素都不会变。
struct SkinGlow {
    COLORREF deep{RGB(8, 4, 28)};
    COLORREF a{RGB(148, 104, 255)};
    COLORREF b{RGB(89, 193, 255)};
    COLORREF c{RGB(245, 115, 245)};
    COLORREF hot{RGB(255, 245, 199)};
    bool custom = false;
};

struct CandidateSkin {
    SkinPalette light{RGB(255,255,255), RGB(216,224,235), RGB(27,40,56), RGB(79,100,121),
        RGB(19,81,151), RGB(228,240,255), RGB(240,244,249), RGB(71,95,120)};
    SkinPalette dark{RGB(28,34,45), RGB(70,85,104), RGB(231,238,248), RGB(160,178,200),
        RGB(192,221,255), RGB(42,68,103), RGB(47,58,75), RGB(204,219,238)};
    int radius = 12;
    int padding = 12;
    int gap = 6;
    int max_width = 640;
    int fade_ms = 0;
    int border_reveal_ms = 0;
    // 面板不透明度（百分比）。-1 = 按老规矩自动（有 orbit 用 91，否则 68），
    // 这样"想自己定就写 opacity，不想管就照旧"。
    int opacity = -1;
    int sparkles = 0;
    int orbit = 0;
    int mist_motion = 0;
    int sonar = 0;
    // 墨韵：水墨手卷。开卷、落墨、运笔、朱砂落款、收卷生烟（见 ink_scene.h）。
    int ink = 0;
    // 自由画布：stage=1 时窗口铺满虚拟屏幕，图层坐标是屏幕绝对坐标，
    // 面板按 panel_x/panel_y 摆放（-1 = 跟随光标），persistent=1 时空闲也不消失。
    int stage = 0;
    int panel_x = -1;
    int panel_y = -1;
    int persistent = 0;
    // 熔线：分隔线上流过的一道赤金高光，只在打字那一下点亮。
    int solid = 0;
    int seam_flow = 0;
    // 压印：每次敲键，首候选外沿迸出一圈快速散开的余晖。
    int press = 0;
    // 余烬：敲键后从底沿升起的一层火星，六秒后自己熄掉。
    int embers = 0;
    // 落款：每次内容变化，右下角砸下一枚朱印。
    int seal = 0;
    // 巡边：一点亮光绕着版框跑完一圈。
    int patrol = 0;
    // 这套皮肤要装哪些效果模块。写了 modules: 就完全按它来（没列出的模块
    // 一律不跑），没写则按下面这些老开关推导，老皮肤一个键都不用改。
    // 可用名字：stars orbit border mist sonar ink solid seam press embers seal patrol
    //           scanlines（CRT 扫描线 + 刷新光带） glitch（敲键信号撕裂 + 色散） decode（候选乱码逐字解码）
    //           arrow_glow（翻页箭头悬停时亮一圈辉光、点击时迸一圈光环，颜色取 glow_*）
    std::vector<std::string> modules;
    SkinGlow glow;
    std::string image;
    // 翻页箭头的贴图（base64 PNG，画的是「向右」那只，向左的自动镜像）。空 = 画线条箭头。
    std::string arrow_image;
    int arrow_size = 22;   // 箭头按钮宽度（96 DPI 下的像素），高度跟候选行一样
    std::vector<SkinLayer> layers;
    // v4 皮肤（写了 effects / state / assets ……）的整份原文，交给效果运行时（App/src/fx）解析。
    // 老皮肤为空。
    std::string fx_source;
    bool on(const char* name) const;
    // 浅/深两套配色到底有没有区别。几乎一样就按单形态处理：明暗开关不改变它的外观，
    // 设置面板也不给它挂「双」角标，免得作者明明只设计了一套配色却被当成双形态。
    bool dual() const;
    // 模块开着就用它的数量参数，没开就是 0——让 `if (x)` 和 `画 n 个` 两种用法
    // 都能直接吃模块列表。
    int amount(const char* name, int legacy) const { return on(name) ? legacy : 0; }
};

// Loads %LOCALAPPDATA%\OpenIME\active.openime-skin. Bad values are clamped and
// unknown keys ignored, so a half-finished skin still renders. `report` receives
// a one-line status ("ok", "invalid", "missing", plus what was ignored).
CandidateSkin load_candidate_skin(std::string* report = nullptr);
// Where that file lives; the popup watches its timestamp so a skin edit shows up
// without restarting the app that is typing.
std::wstring candidate_skin_file();





