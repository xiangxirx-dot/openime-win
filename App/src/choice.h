// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>

namespace pinyin {
// One candidate row: the committed text, the rime comment that explains it and
// the rime menu index needed to re-resolve the full phrase at commit time.
struct Choice {
    std::wstring word;
    std::wstring hint;
    int index = -1;
};
// What one row actually does: the text to insert and the raw input that rime
// still has pending afterwards (empty when the row consumed everything).
struct Resolution {
    std::wstring text;
    std::string remainder;
};
}
