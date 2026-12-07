// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "choice.h"
#include <string>
#include <vector>

namespace pinyin {
// One get_context per keystroke: rime's own candidate order, plus the comment
// that rime would show next to each row.
std::vector<Choice> rime_choices(const std::string& code);
// Rime 菜单的一页（schema 里 page_size）。打字时只取这一页；翻页时再取满 kRimeFull 条。
constexpr size_t kRimePage = 20;
// 一次取全时的条数——和改成分页之前（page_size: 50、只取一页）完全一样。
constexpr size_t kRimeFull = 50;
// 只取前 want 条；more 告诉调用方 Rime 后面还有没取的。
std::vector<Choice> rime_choices(const std::string& code, size_t want, bool* more);
// Resolves what a row really commits. Only called when the user picks a row, so
// the extra engine pass costs nothing while typing.
Resolution rime_resolve(const std::string& code, int index, bool allow_partial);
// Whole-phrase rows for the same input: one engine pass per row, so this is the
// expensive alternative to rime_choices().
std::vector<std::wstring> rime_preview(const std::string& code, size_t limit);
bool rime_loaded();

// Rime options drive schema switches such as `traditional` (簡繁) or the
// user's own custom toggles.
bool rime_set_option(const std::string& name, bool value);
bool rime_get_option(const std::string& name);
}

