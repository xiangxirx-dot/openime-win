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
    std::string image;
    std::vector<SkinLayer> layers;
};

CandidateSkin load_candidate_skin();





