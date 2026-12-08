// SPDX-License-Identifier: GPL-3.0-or-later
// 非 Windows 平台的字级三元模型占位：引擎查 char_lm 时一律「没有模型」，
// 排序退回纯词频+覆盖率+记忆那条路。要接入，把 App/src/char_lm.cpp 的
// 文件映射换成 mmap/ifstream 后替换本文件即可。

#include "char_lm.h"

namespace pinyin::lm {

bool ready() { return false; }

float logp(wchar_t, wchar_t, wchar_t) { return 0.0f; }

size_t mapped_bytes() { return 0; }

}  // namespace pinyin::lm
