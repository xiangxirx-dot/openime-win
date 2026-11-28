#pragma once
#include "choice.h"
#include <string>
#include <vector>

namespace pinyin {
// One get_context per keystroke: rime's own candidate order, plus the comment
// that rime would show next to each row.
std::vector<Choice> rime_choices(const std::string& code);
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

