// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>

namespace pinyin {
enum class Scheme { Flypy, Ziran, Mspy };

// Persisted names are stable identifiers, not labels: they are written to the
// registry and may outlive a rename of the display text.
Scheme scheme_from_name(const std::string& name);
const char* scheme_name(Scheme scheme);
const wchar_t* scheme_label(Scheme scheme);
Scheme next_scheme(Scheme scheme);
// Whether a key can even belong to a code under this scheme: 微软双拼 puts ing
// on ";", the other two do not.
bool scheme_allows(Scheme scheme, char key);

// 双拼 -> 全拼. Every scheme is two keys per syllable: the first is the initial
// (with v/u/i carrying zh/sh/ch), the second picks the final. Zero-initial
// syllables are typed as their first letter plus a final key, and 微软/自然码
// also accept a bare "o" in front of any final. A trailing single key stays as
// a bare initial so rime can still prefix-match it.
std::string shuangpin(const std::string& keys, Scheme scheme);
std::string shuangpin(const std::string& keys);
}
