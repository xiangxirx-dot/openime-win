// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// 皮肤文件里 light_/dark_ 两套配色的比较工具。
// 设置面板（settings/settings.cpp）和引擎（candidate_skin.cpp）都要判断
// 「这套皮肤到底有没有两种形态」，判定必须一致，所以算法只写这一份。
//
// 只看颜色值，不看键名存在与否：作者写了 dark_* 但和浅色一模一样，就是单形态。

#include <algorithm>
#include <cstdlib>
#include <string>

namespace openime::skin_file {

// 取 "light_background": "#RRGGBB" 里某个通道的值；找不到返回 -1。
inline int channel(const std::string& text, const std::string& key, int index) {
    const std::string pattern = "\"" + key + "\"";
    size_t at = text.find(pattern);
    if (at == std::string::npos) return -1;
    at = text.find('"', text.find(':', at) + 1);
    if (at == std::string::npos) return -1;
    const size_t end = text.find('"', at + 1);
    if (end == std::string::npos) return -1;
    std::string hex = text.substr(at + 1, end - at - 1);
    if (!hex.empty() && hex[0] == '#') hex.erase(0, 1);
    if (hex.size() == 3) hex = {hex[0], hex[0], hex[1], hex[1], hex[2], hex[2]};
    if (hex.size() != 6) return -1;
    const auto digit = [](char ch) {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
    };
    const int high = digit(hex[static_cast<size_t>(index) * 2]);
    const int low = digit(hex[static_cast<size_t>(index) * 2 + 1]);
    if (high < 0 || low < 0) return -1;
    return high * 16 + low;
}

// 两套配色之间最大的单通道差。缺键的通道跳过；一个都没比到就返回 0（按单形态）。
inline int gap(const std::string& text) {
    int diff = 0;
    for (const char* key : {"background", "border", "text", "muted_text", "selected_text",
             "selected_background", "badge_background", "badge_text"}) {
        for (int index = 0; index < 3; ++index) {
            const int light = channel(text, std::string("light_") + key, index);
            const int dark = channel(text, std::string("dark_") + key, index);
            if (light < 0 || dark < 0) continue;
            diff = std::max(diff, std::abs(light - dark));
        }
    }
    return diff;
}

// 每通道差 >= 16 才算两套；差一两个色号人眼根本看不出，算单形态。
inline bool dual(const std::string& text) {
    return gap(text) >= 16;
}

}  // namespace openime::skin_file
