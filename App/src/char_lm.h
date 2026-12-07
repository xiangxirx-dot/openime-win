// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>

namespace pinyin::lm {
// 字级 3 元语言模型（插值 Kneser-Ney 的回退形式），给整句候选打分。
// 模型文件 rime-data\openime_lm.bin 由 Addons/tools/lm_eval.py --export 生成，
// 只读映射进内存：同一台机器上所有加载输入法的进程共用同一份物理页。
// 文件不在或格式不对时 ready() 为 false，引擎退回原来的排序。

// 句首/句尾在模型里用 '^' / '$' 表示（训练时就是这样补的）。
constexpr wchar_t kBos = L'^';
constexpr wchar_t kEos = L'$';

bool ready();
// log P(c | h1 h2)，自然对数；h1 是更早的那个字。
float logp(wchar_t h1, wchar_t h2, wchar_t c);
size_t mapped_bytes();
}
