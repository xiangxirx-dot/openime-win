#pragma once
#include <windows.h>
#include <string>
#include <vector>

struct SkinPalette {
    COLORREF surface, border, primary, muted, accent, selected, badge, badge_text;
};

enum class SkinLayerKind { rectangle, ellipse, image };
struct SkinLayer {
    SkinLayerKind kind;
    int x, y, width, height, opacity;
    COLORREF fill;
    // 可选的第八段：点击这块装饰要做什么（settings / toggle / traditional）。
    std::string action;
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
    int sparkles = 0;
    int orbit = 0;
    int mist_motion = 0;
    // 自由画布：stage=1 时窗口铺满虚拟屏幕，图层坐标是屏幕绝对坐标，
    // 面板按 panel_x/panel_y 摆放（-1 = 跟随光标），persistent=1 时空闲也不消失。
    int stage = 0;
    int panel_x = -1;
    int panel_y = -1;
    int persistent = 0;
    std::string image;
    std::vector<SkinLayer> layers;
};

// Loads %LOCALAPPDATA%\OpenIME\active.openime-skin. Bad values are clamped and
// unknown keys ignored, so a half-finished skin still renders. `report` receives
// a one-line status ("ok", "invalid", "missing", plus what was ignored).
CandidateSkin load_candidate_skin(std::string* report = nullptr);
// Where that file lives; the popup watches its timestamp so a skin edit shows up
// without restarting the app that is typing.
std::wstring candidate_skin_file();





