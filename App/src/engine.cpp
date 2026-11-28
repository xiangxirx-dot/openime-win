#include "engine.h"
#include "rime_backend.h"
#include "shuangpin.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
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

// ---------------------------------------------------------------------------
// 用户词表（扩充词库）
//
// 一行一条：# 开头为注释，字段用制表符分隔
//     词 <TAB> 编码 [<TAB> 权重]
// 编码写全拼（nihaoshijie），空格会被忽略；权重默认 100，越大越靠前。
// 文件放在 %LOCALAPPDATA%\OpenIME\phrases.txt，改完不用重启输入法，
// 每次取候选都会比对修改时间，变了就重新读。
// ---------------------------------------------------------------------------
struct Phrase { std::wstring word; std::string code; double weight; };

std::vector<Phrase> g_phrases;
std::filesystem::file_time_type g_phrases_stamp{};
bool g_phrases_loaded = false;

std::filesystem::path phrases_file() {
    if (const DWORD size = GetEnvironmentVariableW(L"OPENIME_PHRASES", nullptr, 0)) {
        std::wstring value(size, L'\0');
        const DWORD copied = GetEnvironmentVariableW(L"OPENIME_PHRASES", value.data(), size);
        if (copied > 0 && copied < size) {
            value.resize(copied);
            return std::filesystem::path(value);
        }
    }
    std::wstring base(MAX_PATH, L'\0');
    const DWORD copied = GetEnvironmentVariableW(L"LOCALAPPDATA", base.data(), MAX_PATH);
    if (copied == 0 || copied >= MAX_PATH) return {};
    base.resize(copied);
    return std::filesystem::path(base) / L"OpenIME" / L"phrases.txt";
}

// 词表是 UTF-8；std::wstring(bytes.begin(), bytes.end()) would take one wchar
// per byte and turn every 汉字 into mojibake.
std::wstring widen(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring wide(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), wide.data(), size);
    return wide;
}

std::string trim_ascii(std::string text) {
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) text.pop_back();
    size_t head = 0;
    while (head < text.size() && (text[head] == ' ' || text[head] == '\t')) ++head;
    return text.substr(head);
}

void parse_phrases(const std::string& body, std::vector<Phrase>& out) {
    size_t start = 0;
    while (start <= body.size()) {
        const size_t end = body.find('\n', start);
        std::string line = body.substr(start, end == std::string::npos ? std::string::npos : end - start);
        start = (end == std::string::npos) ? body.size() + 1 : end + 1;
        line = trim_ascii(std::move(line));
        if (line.empty() || line[0] == '#') continue;
        const size_t tab = line.find('\t');
        const std::string word = trim_ascii(line.substr(0, tab));
        if (word.empty()) continue;
        std::string code;
        double weight = 100.0;
        if (tab != std::string::npos) {
            const std::string rest = trim_ascii(line.substr(tab + 1));
            const size_t tab2 = rest.find('\t');
            code = trim_ascii(rest.substr(0, tab2));
            if (tab2 != std::string::npos) {
                const std::string tail = trim_ascii(rest.substr(tab2 + 1));
                if (!tail.empty()) {
                    char* stop = nullptr;
                    const double parsed = std::strtod(tail.c_str(), &stop);
                    if (stop && stop != tail.c_str() && parsed > 0 && parsed <= 100000) weight = parsed;
                }
            }
        }
        std::string clean;
        for (const char c : code) {
            if (c == ' ' || c == '\'') continue;
            clean.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c));
        }
        if (clean.empty()) continue;
        out.push_back({widen(word), clean, weight});
    }
}

void refresh_phrases() {
    const std::filesystem::path file = phrases_file();
    if (file.empty()) return;
    std::error_code error;
    const auto stamp = std::filesystem::last_write_time(file, error);
    if (error) {
        if (g_phrases_loaded) { g_phrases.clear(); g_phrases_loaded = false; }
        return;
    }
    if (g_phrases_loaded && stamp == g_phrases_stamp) return;
    g_phrases.clear();
    g_phrases_loaded = true;
    g_phrases_stamp = stamp;
    std::ifstream input(file, std::ios::binary);
    if (!input) return;
    const std::string body((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    parse_phrases(body, g_phrases);
}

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
    refresh_phrases();
    if (!g_phrases.empty()) {
        auto seen = [&result](const std::wstring& word) {
            return std::any_of(result.begin(), result.end(),
                [&word](const Choice& choice) { return choice.word == word; });
        };
        std::vector<std::pair<double, const Phrase*>> hits;
        for (const auto& phrase : g_phrases) {
            int tier = 2;
            if (phrase.code == code) tier = 0;
            else if (code.size() >= 2 && phrase.code.starts_with(code)) tier = 1;
            else continue;
            hits.emplace_back(tier * 1000.0 - phrase.weight, &phrase);
        }
        std::stable_sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& hit : hits) {
            if (seen(hit.second->word)) continue;
            result.push_back({hit.second->word, {}, -1});
            if (result.size() == 90) break;
        }
    }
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
    const auto expanded = expand(raw);
    Resolution resolved = rime_resolve(expanded, choice.index, expanded == raw);
    if (resolved.text.empty()) resolved.text = choice.word;
    return resolved;
}

size_t user_phrases() {
    refresh_phrases();
    return g_phrases.size();
}

bool reload_user_phrases() {
    g_phrases_loaded = false;
    g_phrases_stamp = {};
    refresh_phrases();
    return true;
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








