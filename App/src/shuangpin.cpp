// SPDX-License-Identifier: GPL-3.0-or-later
#include "shuangpin.h"
#include <cstring>
#include <string_view>

namespace pinyin {
namespace {
// One key, up to three finals. Which one a syllable takes depends on the
// initial, and the rules below are facts about the syllable inventory rather
// than a per-scheme preference, so a single resolver serves all three layouts.
struct Slot { char key; const char* first; const char* second; const char* third; };

constexpr Slot flypy[] = {
    {'q', "iu", nullptr, nullptr},   {'w', "ei", nullptr, nullptr},
    {'e', "e", nullptr, nullptr},    {'r', "uan", "er", nullptr},
    {'t', "ue", "ve", nullptr},      {'y', "un", nullptr, nullptr},
    {'u', "u", nullptr, nullptr},    {'i', "i", nullptr, nullptr},
    {'o', "uo", "o", nullptr},       {'p', "ie", nullptr, nullptr},
    {'a', "a", nullptr, nullptr},    {'s', "ong", "iong", nullptr},
    {'d', "ai", nullptr, nullptr},   {'f', "en", nullptr, nullptr},
    {'g', "eng", nullptr, nullptr},  {'h', "ang", nullptr, nullptr},
    {'j', "an", nullptr, nullptr},   {'k', "ing", "uai", nullptr},
    {'l', "iang", "uang", nullptr},  {'z', "ou", nullptr, nullptr},
    {'x', "ia", "ua", nullptr},      {'c', "ao", nullptr, nullptr},
    {'v', "ui", "v", nullptr},       {'b', "in", nullptr, nullptr},
    {'n', "iao", nullptr, nullptr},  {'m', "ian", nullptr, nullptr},
};

constexpr Slot ziran[] = {
    {'q', "iu", nullptr, nullptr},   {'w', "ua", "ia", nullptr},
    {'e', "e", nullptr, nullptr},    {'r', "uan", "er", nullptr},
    {'t', "ue", "ve", nullptr},      {'y', "ing", "uai", nullptr},
    {'u', "u", nullptr, nullptr},    {'i', "i", nullptr, nullptr},
    {'o', "uo", "o", nullptr},       {'p', "un", "vn", nullptr},
    {'a', "a", nullptr, nullptr},    {'s', "ong", "iong", nullptr},
    {'d', "uang", "iang", nullptr},  {'f', "en", nullptr, nullptr},
    {'g', "eng", nullptr, nullptr},  {'h', "ang", nullptr, nullptr},
    {'j', "an", nullptr, nullptr},   {'k', "ao", nullptr, nullptr},
    {'l', "ai", nullptr, nullptr},   {'z', "ei", nullptr, nullptr},
    {'x', "ie", nullptr, nullptr},   {'c', "iao", nullptr, nullptr},
    {'v', "ui", "v", nullptr},       {'b', "ou", nullptr, nullptr},
    {'n', "in", nullptr, nullptr},   {'m', "ian", nullptr, nullptr},
};

// 微软双拼 is 自然码 with ing moved from y to ";" and uai/ü left alone on y.
constexpr Slot mspy[] = {
    {'q', "iu", nullptr, nullptr},   {'w', "ua", "ia", nullptr},
    {'e', "e", nullptr, nullptr},    {'r', "uan", "er", nullptr},
    {'t', "ue", "ve", nullptr},      {'y', "uai", "v", nullptr},
    {'u', "u", nullptr, nullptr},    {'i', "i", nullptr, nullptr},
    {'o', "uo", "o", nullptr},       {'p', "un", "vn", nullptr},
    {'a', "a", nullptr, nullptr},    {'s', "ong", "iong", nullptr},
    {'d', "uang", "iang", nullptr},  {'f', "en", nullptr, nullptr},
    {'g', "eng", nullptr, nullptr},  {'h', "ang", nullptr, nullptr},
    {'j', "an", nullptr, nullptr},   {'k', "ao", nullptr, nullptr},
    {'l', "ai", nullptr, nullptr},   {'z', "ei", nullptr, nullptr},
    {'x', "ie", nullptr, nullptr},   {'c', "iao", nullptr, nullptr},
    {'v', "ui", nullptr, nullptr},   {'b', "ou", nullptr, nullptr},
    {'n', "in", nullptr, nullptr},   {'m', "ian", nullptr, nullptr},
    {';', "ing", nullptr, nullptr},
};

constexpr const char* kUa = "ua", *kIa = "ia", *kUang = "uang", *kIang = "iang";
constexpr const char* kOng = "ong", *kIong = "iong", *kIng = "ing", *kUai = "uai";
constexpr const char* kO = "o", *kUo = "uo", *kUi = "ui", *kV = "v";
constexpr const char* kUe = "ue", *kVe = "ve", *kUn = "un", *kUan = "uan";
constexpr const char* kEr = "er";

struct Layout { const Slot* slots; size_t count; bool virtual_o; };

constexpr Layout layouts[] = {
    {flypy, std::size(flypy), false},
    {ziran, std::size(ziran), true},
    {mspy, std::size(mspy), true},
};

const Slot* slot_of(const Layout& layout, char key) {
    for (size_t i = 0; i < layout.count; ++i)
        if (layout.slots[i].key == key) return &layout.slots[i];
    return nullptr;
}

std::string initial_of(char key) {
    if (key == 'v') return "zh";
    if (key == 'u') return "sh";
    if (key == 'i') return "ch";
    return std::string(1, key);
}

bool starts_with_vowel(const char* text) {
    return text && (text[0] == 'a' || text[0] == 'e' || text[0] == 'o');
}

bool retroflex(const std::string& initial) {
    return initial == "g" || initial == "k" || initial == "h" || initial == "zh"
        || initial == "ch" || initial == "sh" || initial == "r";
}

bool labial(const std::string& initial) {
    return initial.size() == 1 && std::string_view("bpmf").find(initial[0]) != std::string_view::npos;
}

bool nasal(const std::string& initial) { return initial == "n" || initial == "l"; }

bool slim(const std::string& initial) {
    return initial == "j" || initial == "q" || initial == "x" || initial == "y";
}

bool same(const char* a, const char* b) { return a && b && std::strcmp(a, b) == 0; }

bool either(const Slot& slot, const char* a, const char* b) {
    return (same(slot.first, a) && same(slot.second, b))
        || (same(slot.first, b) && same(slot.second, a));
}

// Which of a key's finals this syllable actually takes.
const char* pick(const Slot& slot, bool zero, const std::string& initial) {
    if (zero) {
        // A syllable with no initial has to be one that can stand alone: ruan
        // needs a consonant in front of it, er does not.
        if (starts_with_vowel(slot.second)) return slot.second;
        if (starts_with_vowel(slot.third)) return slot.third;
        return slot.first;
    }
    if (!slot.second) return slot.first;
    if (same(slot.second, kEr)) return slot.first;
    if (either(slot, kOng, kIong)) return slim(initial) ? kIong : kOng;
    if (either(slot, kIng, kUai)) return retroflex(initial) ? kUai : kIng;
    if (either(slot, kUa, kIa)) return retroflex(initial) ? kUa : kIa;
    if (either(slot, kUang, kIang)) return retroflex(initial) ? kUang : kIang;
    if (either(slot, kO, kUo)) return labial(initial) ? kO : kUo;
    if (either(slot, kUi, kV)) return nasal(initial) ? kV : kUi;
    if (either(slot, kUai, kV)) return nasal(initial) ? kV : kUai;
    if (either(slot, kUe, kVe)) return nasal(initial) ? kVe : kUe;
    if (either(slot, kUn, "vn")) return kUn;
    if (either(slot, kUan, "van")) return kUan;
    return slot.first;
}
}

Scheme scheme_from_name(const std::string& name) {
    if (name == "ziran") return Scheme::Ziran;
    if (name == "mspy") return Scheme::Mspy;
    return Scheme::Flypy;
}

const char* scheme_name(Scheme scheme) {
    switch (scheme) {
    case Scheme::Ziran: return "ziran";
    case Scheme::Mspy: return "mspy";
    default: return "flypy";
    }
}

const wchar_t* scheme_label(Scheme scheme) {
    switch (scheme) {
    case Scheme::Ziran: return L"\u81ea\u7136\u7801";
    case Scheme::Mspy: return L"\u5fae\u8f6f";
    default: return L"\u5c0f\u9e64";
    }
}

Scheme next_scheme(Scheme scheme) {
    switch (scheme) {
    case Scheme::Flypy: return Scheme::Ziran;
    case Scheme::Ziran: return Scheme::Mspy;
    default: return Scheme::Flypy;
    }
}

bool scheme_allows(Scheme scheme, char key) {
    if (key >= 'a' && key <= 'z') return true;
    return scheme == Scheme::Mspy && key == ';';
}

std::string shuangpin(const std::string& keys, Scheme scheme) {
    const Layout& layout = layouts[static_cast<size_t>(scheme)];
    std::string out;
    size_t i = 0;
    while (i < keys.size()) {
        const char first = keys[i];
        if (i + 1 >= keys.size()) {
            // Half a syllable: hand the bare initial to rime so it can still
            // prefix-match instead of guessing a final the user never typed.
            out += first;
            break;
        }
        const char second = keys[i + 1];
        const Slot* slot = slot_of(layout, second);
        if (!slot) {
            out += first;
            out += second;
            i += 2;
            continue;
        }
        const bool vowel = first == 'a' || first == 'o' || first == 'e';
        // 自然码 and 微软读法 let "o" stand in for a missing initial in front of
        // any final; 小鹤 only accepts the final that literally starts with it.
        const bool zero = vowel;
        const bool any_final = vowel && layout.virtual_o && first == 'o';
        const std::string initial = vowel ? std::string() : initial_of(first);
        const std::string final_ = pick(*slot, zero, initial);
        if (vowel && !any_final && (final_.empty() || final_.front() != first)) {
            // Not a zero-initial syllable after all; keep the key and let the
            // next pair decide, so one stray key cannot desync the whole string.
            out += first;
            ++i;
            continue;
        }
        // "xi'an" has to stay two syllables; without the delimiter rime reads
        // it as 先 and the user gets the wrong word for correct keys.
        if (vowel && !out.empty() && out.back() != '\'') out += '\'';
        out += initial;
        out += final_;
        i += 2;
    }
    return out;
}

std::string shuangpin(const std::string& keys) {
    return shuangpin(keys, Scheme::Flypy);
}
}
