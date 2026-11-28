#include "engine.h"
#include "rime_backend.h"
#include "shuangpin.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <string_view>
#include <tuple>

namespace pinyin {
namespace {
struct Entry { std::string_view syllables; const wchar_t* word; int frequency; };
constexpr Entry dictionary[] = {
    {"ni",L"你",100},{"ni",L"呢",50},{"hao",L"好",100},{"ni hao",L"你好",100},
    {"nin hao",L"您好",90},{"wo",L"我",100},{"wo men",L"我们",100},{"ni men",L"你们",90},
    {"ta",L"他",100},{"ta",L"她",95},{"de",L"的",100},{"shi",L"是",100},
    {"shi",L"时",80},{"shi",L"事",70},{"zai",L"在",100},{"zai",L"再",90},
    {"xian zai",L"现在",100},{"xie xie",L"谢谢",100},{"zai jian",L"再见",100},
    {"zhong guo",L"中国",100},{"zhong wen",L"中文",100},{"zhong wu",L"中午",85},
    {"shu ru fa",L"输入法",100},{"shu ru",L"输入",95},{"zi zhi",L"自制",90},
    {"pin yin",L"拼音",100},{"jian pin",L"简拼",90},{"quan pin",L"全拼",90},
    {"bei jing",L"北京",100},{"shang hai",L"上海",100},{"tian qi",L"天气",100},
    {"jin tian",L"今天",100},{"ming tian",L"明天",100},{"gong zuo",L"工作",100},
    {"xue xi",L"学习",100},{"kai fa",L"开发",100},{"ce shi",L"测试",100},
    {"shi jie",L"世界",100},{"shi jie",L"时节",65},{"shi jian",L"时间",100},
    {"shi jian",L"事件",94},{"shi jian",L"实践",88},{"shi jian",L"试剑",30},
    {"wo xiang",L"我想",100},{"wo xu yao",L"我需要",95},{"wo ai ni",L"我爱你",100},
    {"wo xi huan ni",L"我喜欢你",100},{"wo yao",L"我要",100},{"xi huan",L"喜欢",100},
    {"zao shang hao",L"早上好",100},{"wan an",L"晚安",100},{"mei guo",L"美国",100},
    {"peng you",L"朋友",100},{"ke yi",L"可以",100},{"yi qi",L"一起",100},
    {"zhe ge",L"这个",100},{"na ge",L"那个",100},{"mei you",L"没有",100},
    {"dian nao",L"电脑",100},{"jian pan",L"键盘",100},{"wen jian",L"文件",100}
};
#ifdef PINYIN_TEST
constexpr auto profile = L"Software\\XiangLocalPinyinSmokeTest\\WordFrequency";
#else
constexpr auto profile = L"Software\\XiangLocalPinyin\\WordFrequency";

#endif

DWORD frequency(HKEY key, const wchar_t* word) {
    DWORD count = 0, bytes = sizeof(count);
    if (!key || RegGetValueW(key, nullptr, word, RRF_RT_REG_DWORD, nullptr, &count, &bytes) != ERROR_SUCCESS)
        return 0;
    return count;
}

bool one_typo(std::string_view a, std::string_view b) {
    if (a == b || a.size() + 1 < b.size() || b.size() + 1 < a.size()) return false;
    if (a.size() > b.size()) std::swap(a, b);
    size_t i = 0;
    while (i < a.size() && a[i] == b[i]) ++i;
    if (a.size() != b.size()) return a.substr(i) == b.substr(i + 1);
    if (a.substr(i + 1) == b.substr(i + 1)) return true;
    return i + 1 < a.size() && a[i] == b[i + 1] && a[i + 1] == b[i]
        && a.substr(i + 2) == b.substr(i + 2);
}

bool abbreviated(std::string_view syllables, std::string_view code) {
    // Each syllable consumes either its first letter or its complete spelling.
    const auto space = syllables.find(' ');
    const auto first = syllables.substr(0, space);
    if (code.empty() || code.front() != first.front()) return false;
    if (space == std::string_view::npos) return code.size() == 1 || code == first;
    const auto rest = syllables.substr(space + 1);
    return (code.substr(0, first.size()) == first && abbreviated(rest, code.substr(first.size())))
        || abbreviated(rest, code.substr(1));
}
}

namespace {
#ifdef PINYIN_TEST
// The test binary keeps its own switch so running the suite cannot flip the
// scheme out from under a user who is typing.
constexpr auto settings = L"Software\\XiangLocalPinyinSmokeTest\\Settings";
#else
constexpr auto settings = L"Software\\XiangLocalPinyinSettings";
#endif

bool read_bool(const wchar_t* name, bool fallback) {
    DWORD value = 0, bytes = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, settings, name, RRF_RT_REG_DWORD, nullptr, &value, &bytes)
        != ERROR_SUCCESS) return fallback;
    return value != 0;
}

bool write_bool(const wchar_t* name, bool enabled) {
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, settings, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr)
        != ERROR_SUCCESS) return false;
    const DWORD value = enabled ? 1 : 0;
    const bool written = RegSetValueExW(key, name, 0, REG_DWORD,
        reinterpret_cast<const BYTE*>(&value), sizeof(value)) == ERROR_SUCCESS;
    RegCloseKey(key);
    return written;
}

bool read_flag() { return read_bool(L"shuangpin", false); }

bool write_flag(bool enabled) { return write_bool(L"shuangpin", enabled); }

std::string read_scheme() {
    wchar_t buffer[16]{};
    DWORD bytes = sizeof(buffer) - sizeof(wchar_t);
    if (RegGetValueW(HKEY_CURRENT_USER, settings, L"scheme", RRF_RT_REG_SZ, nullptr, buffer, &bytes)
        != ERROR_SUCCESS) return {};
    // Scheme names are ASCII, so narrowing here cannot lose anything.
    std::string name;
    for (const wchar_t* p = buffer; *p; ++p) name.push_back(static_cast<char>(*p));
    return name;
}

bool write_scheme(const std::string& name) {
    HKEY key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, settings, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr)
        != ERROR_SUCCESS) return false;
    const std::wstring wide(name.begin(), name.end());
    const bool written = RegSetValueExW(key, L"scheme", 0, REG_SZ,
        reinterpret_cast<const BYTE*>(wide.c_str()),
        static_cast<DWORD>((wide.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
    RegCloseKey(key);
    return written;
}

bool g_shuangpin = read_flag();
Scheme g_scheme = scheme_from_name(read_scheme());
bool g_loaded = true;
}

Scheme shuangpin_scheme() { return g_scheme; }

// Defaults for the two switches the settings app owns. They are read when the
// input method activates, so a change shows up on the next app, not mid-word.
bool traditional_enabled() { return read_bool(L"traditional", false); }

bool set_traditional(bool enabled) { return write_bool(L"traditional", enabled); }

bool animations_enabled() { return read_bool(L"animations", true); }

bool set_animations(bool enabled) { return write_bool(L"animations", enabled); }

bool set_shuangpin_scheme(Scheme scheme) {
    g_scheme = scheme;
    write_scheme(scheme_name(scheme));
    return true;
}

bool shuangpin_enabled() {
    if (!g_loaded) { g_shuangpin = read_flag(); g_loaded = true; }
    return g_shuangpin;
}

bool set_shuangpin(bool enabled) {
    g_shuangpin = enabled;
    g_loaded = true;
    write_flag(enabled);
    return true;
}

std::string shuangpin_display(const std::string& code) {
    if (!shuangpin_enabled() || code.empty()) return {};
    return shuangpin(code, g_scheme);
}

// 双拼 keys travel as full pinyin from here on; the raw keys stay in the TSF
// layer for display, so nothing downstream has to know which scheme is armed.
std::string expand(const std::string& code) {
    return shuangpin_enabled() ? shuangpin(code, g_scheme) : code;
}

std::vector<Choice> candidates(const std::string& raw, bool personalized) {
    using Match = std::tuple<int, double, std::wstring>;
    std::vector<Match> matches;
    std::vector<Choice> result;
    const std::string code = expand(raw);
    const bool shuangpin_on = shuangpin_enabled();
    const bool legal = std::all_of(code.begin(), code.end(), [shuangpin_on](char c) {
        return (c >= 'a' && c <= 'z') || (c == ';' && shuangpin_on && g_scheme == Scheme::Mspy);
    });
    if (code.empty() || code.size() > 32 || !legal)
        return result;
    HKEY key = nullptr;
    if (personalized) RegOpenKeyExW(HKEY_CURRENT_USER, profile, 0, KEY_QUERY_VALUE, &key);
    auto rich = rime_choices(code);
    if (!rich.empty()) {
        auto boost_of = [key](const std::wstring& word) {
            return key ? std::min(3.0, 1.25 * std::log2(1.0 + frequency(key, word.c_str()))) : 0.0;
        };
        auto present = [&result](const std::wstring& word) {
            return std::any_of(result.begin(), result.end(),
                [&word](const Choice& choice) { return choice.word == word; });
        };
        // Prefix completion. A half-typed spelling is never the word the user
        // wants: "niha" should offer 你好, not rime's literal 你哈.
        std::vector<std::pair<double, std::wstring>> completions;
        const bool exact_exists = std::any_of(std::begin(dictionary), std::end(dictionary),
            [&code](const Entry& entry) {
                std::string full(entry.syllables);
                full.erase(std::remove(full.begin(), full.end(), ' '), full.end());
                return full == code;
            });
        for (const auto& entry : dictionary) {
            if (exact_exists || shuangpin_enabled()) break;
            std::string full(entry.syllables);
            full.erase(std::remove(full.begin(), full.end(), ' '), full.end());
            if (full == code || full.size() > code.size() + 1) continue;
            const bool completion = full.size() > code.size() && full.starts_with(code);
            // A single transposed or doubled letter is a typo, not a word the
            // user wants spelled out: surface the intended word ahead of rime's
            // literal reading of the wrong keys.
            const bool typo = code.size() >= 3 && one_typo(code, full);
            if (!completion && !typo) continue;
            completions.emplace_back(-(entry.frequency + 22.0 * std::log1p(frequency(key, entry.word))), entry.word);
        }
        std::sort(completions.begin(), completions.end());
        for (const auto& completion : completions) {
            if (present(completion.second)) continue;
            result.push_back({completion.second, {}, -1});
            if (result.size() == 90) break;
        }
        std::vector<std::pair<double, Choice>> ranked;
        ranked.reserve(rich.size());
        for (size_t i = 0; i < rich.size(); ++i)
            ranked.emplace_back(static_cast<double>(i) - boost_of(rich[i].word), std::move(rich[i]));
        std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
            return a.first < b.first;
        });
        for (auto& entry : ranked) {
            if (present(entry.second.word)) continue;
            result.push_back(std::move(entry.second));
            if (result.size() == 90) break;
        }
        if (key) RegCloseKey(key);
        return result;
    }
    for (const auto& entry : dictionary) {
        std::string full(entry.syllables);
        full.erase(std::remove(full.begin(), full.end(), ' '), full.end());
        int tier;
        if (full == code) tier = 0;
        else if (abbreviated(entry.syllables, code)) tier = 1;
        else if (code.size() >= 3 && full.starts_with(code)) tier = 2;
        else if (code.size() >= 3 && one_typo(code, full)) tier = 3;
        else continue;
        const double score = entry.frequency + 22.0 * std::log1p(frequency(key, entry.word));
        matches.emplace_back(tier, -score, entry.word);
    }
    if (key) RegCloseKey(key);
    std::sort(matches.begin(), matches.end());
    for (const auto& match : matches) {
        result.push_back({std::get<2>(match), {}, -1});
        if (result.size() == 90) break;
    }
    return result;
}

Resolution commit(const std::string& raw, const Choice& choice) {
    if (choice.index < 0) return {choice.word, {}};
    Resolution resolved = rime_resolve(expand(raw), choice.index);
    if (resolved.text.empty()) resolved.text = choice.word;
    return resolved;
}

bool learn(const std::wstring& word) {
    if (word.empty() || word.size() > 128) return false;
    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\XiangLocalPinyinWordFrequency");
    if (!mutex) return false;
    bool written = false;
    const DWORD wait = WaitForSingleObject(mutex, 50);
    if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) {
        HKEY key;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, profile, 0, nullptr, 0,
            KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &key, nullptr) == ERROR_SUCCESS) {
            const DWORD count = std::min<DWORD>(frequency(key, word.c_str()), 999999) + 1;
            written = RegSetValueExW(key, word.c_str(), 0, REG_DWORD,
                reinterpret_cast<const BYTE*>(&count), sizeof(count)) == ERROR_SUCCESS;
            RegCloseKey(key);
        }
        ReleaseMutex(mutex);
    }
    CloseHandle(mutex);
    return written;
}
}







