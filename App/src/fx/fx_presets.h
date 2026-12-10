// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// 内置预设（docs/皮肤效果引擎设计.md §14、§15）：老皮肤的 modules（press、embers……）
// 在加载时换成用积木写的同等效果。每个预设都是一段 JSON 积木数组。
//
// 迁移是逐个进行的：只有 migrated() 里列出的部分已经由积木接管，宿主据此关掉对应的旧 C++ 实现；
// 其余模块照旧走 candidate_popup.cpp 里的手写代码。

#include <string>
#include <string_view>
#include <vector>

namespace openime::fx {

class Json;

// 预设名 + 参数 → 展开后的 JSON 文本（积木数组，或 {"state": ..., "effects": [...]}）。
// 预设正文里的 $名字 换成参数值：数字，或 #RRGGBB 颜色；没给的参数用预设自带的默认值。
// 不认识的预设、参数类型不对时返回空串并在 error 里说明。
std::string expand_preset(std::string_view name, const Json& args, std::string& error);
// 不带参数的原文（测试用）。
const char* preset_json(std::string_view name);
// 老皮肤的图层列表（layer_N：位置是 inner 里的万分比，不透明度 0–255）→ base 层积木。
// 先在像素上按 MulDiv 取整再除以 dpi，和旧 paint_layers 逐像素一致；drift 为真时底图换成 mist 预设（就地展开）。
struct LayerSpec {
    enum class Kind { rect, ellipse, image } kind = Kind::rect;
    int x = 0, y = 0, w = 10000, h = 10000, opacity = 255;
    unsigned char r = 0, g = 0, b = 0;
};
// extra（可选，对象）合进每个图层积木：let 并到积木的 let 后面，其余字段覆盖（声呐皮肤用 sonar.layers 加裁切）。
std::vector<Json> layer_effects(const std::vector<LayerSpec>& layers, bool drift, const std::string& asset,
    const Json* extra = nullptr);

// 已迁移的预设名（与老 modules 名字的对应见 fx_presets.cpp 顶部）。
const std::vector<std::string_view>& migrated_presets();

}  // namespace openime::fx
