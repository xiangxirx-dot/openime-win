// SPDX-License-Identifier: GPL-3.0-or-later
// macOS 版候选窗的皮肤渲染：读同一份 CandidateSkin（App/src/candidate_skin.cpp 原样编译），
// 按 Windows 版 CandidatePopup::show / paint 的排版与画法，画进一张位图。
//
// 现在是第一档「静态底子」：配色、字体、圆角、底图与分层贴图、选中 / 悬停、序号圆片、
// 分隔线、翻页箭头（线条或贴图）、粒子面板的「亮度即透明度」合成与文字描边晕。
// 还没有的：星光粒子、星轨、描边显形、各种敲键特效、墨韵 / 将进酒的整窗场景
// （这两套暂时退回普通面板画法，配色和字体是对的）。
//
// 坐标单位是「点」，等于 Windows 版在 96 DPI 下的像素；scale 是每点多少像素。
#pragma once

#include "candidate_skin.h"

#include <CoreGraphics/CoreGraphics.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace openime::mac {

struct PopupState {
    std::string code;                  // 拼音串（显示在第一行）
    std::wstring hint;                 // 追加在拼音后面的提示（双拼展开等）
    std::vector<std::wstring> words;   // 全部候选，按页切分由渲染器负责
    size_t page = 0;
    size_t focus = 0;                  // 本页内被键盘聚焦的候选
    size_t hover = SIZE_MAX;           // 本页内鼠标悬停的候选
    int arrow_hover = 0;               // -1 / +1：鼠标停在哪只翻页箭头上
    bool more = false;                 // 输入法还有更多候选（即使本页放得下也显示箭头）
    bool dark = false;                 // 系统是否深色模式（只对双形态皮肤有意义）
};

enum class RenderKind { plain, particle, scene_fallback };

struct RenderedPopup {
    CGImageRef image = nullptr;   // 调用方负责 CGImageRelease
    double width = 0;             // 点
    double height = 0;
    RenderKind kind = RenderKind::plain;
    size_t page_count = 1;
};

RenderedPopup render_popup(const CandidateSkin& skin, const PopupState& state, double scale);

const char* kind_name(RenderKind kind);

}  // namespace openime::mac
