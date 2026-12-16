// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"
#include "rime_backend.h"
#include "char_lm.h"
#include "name_table.h"
#include "shuangpin.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string_view>
#include <tuple>
#include <atomic>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <thread>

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
struct Phrase {
    std::wstring word;
    std::string code;
    double weight;
    bool combo = false;   // 用户一段一段自己拼出来的组合（zhang+qi+xue → 张祈雪）
    bool base = false;    // 来自随安装包的基础词表（用户词表里同词同码的会覆盖掉它）
};

// 基础词表的条目默认不钉第一位：它是"大家都常用"的统计，不是用户亲手选的。
// 只有权重到这一档的才和自造词一样置顶，留给"Rime 明显排错"的纠正条目用。
constexpr double kBasePinWeight = 1000.0;

// g_phrases 是"最终生效表"：基础词表（随版本发布、只读）+ 用户词表（本机可写）
// 合并后的结果。用户词表里的同名同码条目覆盖基础词表，升级不会冲掉用户改动。
std::vector<Phrase> g_phrases;      // 合并后的生效表
std::vector<Phrase> g_user;         // 用户词表
std::vector<Phrase> g_base;         // 基础词表（安装包携带）
std::filesystem::file_time_type g_phrases_stamp{};
std::filesystem::file_time_type g_base_stamp{};
bool g_phrases_loaded = false;
bool g_base_loaded = false;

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

// 基础词表跟着安装包走：放在 DLL 旁边（base-phrases.txt），只读、随版本替换。
// 用户词表始终在 %LOCALAPPDATA%\OpenIME\phrases.txt，升级不会碰它。
std::filesystem::path base_phrases_file() {
    if (const DWORD size = GetEnvironmentVariableW(L"OPENIME_BASE_PHRASES", nullptr, 0)) {
        std::wstring value(size, L'\0');
        const DWORD copied = GetEnvironmentVariableW(L"OPENIME_BASE_PHRASES", value.data(), size);
        if (copied > 0 && copied < size) {
            value.resize(copied);
            return std::filesystem::path(value);
        }
    }
    static const auto packaged = []() -> std::filesystem::path {
        static const int module_anchor = 0;
        HMODULE owner = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&module_anchor), &owner)) return {};
        std::wstring path(32768, L'\0');
        const DWORD copied = GetModuleFileNameW(owner, path.data(), static_cast<DWORD>(path.size()));
        if (copied == 0 || copied >= path.size()) return {};
        path.resize(copied);
        return std::filesystem::path(path).parent_path() / L"base-phrases.txt";
    }();
    return packaged;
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

// 反向：wchar → UTF-8，写回用户词表时用。
std::string narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(), size, nullptr, nullptr);
    return out;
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
        bool combo = false;
        if (tab != std::string::npos) {
            const std::string rest = trim_ascii(line.substr(tab + 1));
            const size_t tab2 = rest.find('\t');
            code = trim_ascii(rest.substr(0, tab2));
            if (tab2 != std::string::npos) {
                // 第 3 列权重，第 4 列可省的标记（现在只用 combo）。
                const std::string tail = trim_ascii(rest.substr(tab2 + 1));
                const size_t tab3 = tail.find('\t');
                const std::string value = trim_ascii(tail.substr(0, tab3));
                if (!value.empty()) {
                    char* stop = nullptr;
                    const double parsed = std::strtod(value.c_str(), &stop);
                    if (stop && stop != value.c_str() && parsed > 0 && parsed <= 100000) weight = parsed;
                }
                if (tab3 != std::string::npos) {
                    const std::string flag = trim_ascii(tail.substr(tab3 + 1));
                    combo = flag.find("combo") != std::string::npos;
                }
            }
        }
        std::string clean;
        for (const char c : code) {
            if (c == ' ' || c == '\'') continue;
            clean.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c));
        }
        if (clean.empty()) continue;
        const std::wstring wide_word = widen(word);
        if (!combo) {
            // 加载期也校验一遍：词表会被旧版本写脏（以前学词不看码字是否自洽），
            // 脏词留着就会在候选里抢位。单字一律交给 rime，词表只存词。
            if (wide_word.size() < 2) continue;
            const int syllables = pinyin_syllables(clean);
            if (syllables > 0 && static_cast<size_t>(syllables) != wide_word.size()) continue;
            if (syllables <= 0 && wide_word.size() > 2) continue;
        }
        out.push_back({wide_word, clean, weight, combo});
    }
}

// Returns true when the cached rows changed.
bool load_table(const std::filesystem::path& file, std::vector<Phrase>& out,
                std::filesystem::file_time_type& stamp, bool& loaded) {
    if (file.empty()) return false;
    std::error_code error;
    const auto current = std::filesystem::last_write_time(file, error);
    if (error) {
        if (error != std::errc::no_such_file_or_directory) return false;
        const bool changed = loaded || !out.empty();
        out.clear();
        loaded = false;
        return changed;
    }
    if (loaded && current == stamp) return false;
    std::ifstream input(file, std::ios::binary);
    if (!input) return false;
    const std::string body((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (input.bad()) return false;
    std::vector<Phrase> rows;
    parse_phrases(body, rows);
    out.swap(rows);
    loaded = true;
    stamp = current;
    return true;
}

// 上次看两个词表修改时间的时刻（GetTickCount64）；0 = 下一次必须看。
// 每个键都去 stat 两个文件要 60 µs，比我们自己的全部排序逻辑还贵。别的进程学到的词
// 晚 1 秒生效无所谓；本进程自己写词表、或显式 reload 时清零，下一键立刻重读。
ULONGLONG g_phrases_checked = 0;
constexpr ULONGLONG kPhraseCheckMs = 1000;

void refresh_phrases() {
    const ULONGLONG now = GetTickCount64();
    if (g_phrases_checked != 0 && now - g_phrases_checked < kPhraseCheckMs) return;
    g_phrases_checked = now ? now : 1;
    // 两个表各自按修改时间判断是否需要重读；哪一个变了都要重新合并。
    const bool user_changed = load_table(phrases_file(), g_user, g_phrases_stamp, g_phrases_loaded);
    const bool base_changed = load_table(base_phrases_file(), g_base, g_base_stamp, g_base_loaded);
    if (!user_changed && !base_changed && !g_phrases.empty()) return;

    // 合并：基础词先入，用户词后入并覆盖同名同码的条目。
    g_phrases = g_base;
    for (auto& item : g_phrases) item.base = true;
    for (const auto& item : g_user) {
        const auto same = std::find_if(g_phrases.begin(), g_phrases.end(), [&](const Phrase& p) {
            return p.code == item.code && p.word == item.word;
        });
        if (same != g_phrases.end()) {
            *same = item;
        } else {
            g_phrases.push_back(item);
        }
    }
}

// ---------------------------------------------------------------------------
// 上文搭配（词级 bigram）
//
// 输入法最容易被骂的不是「词不认识」，而是「词认识但排错位」：刚打完「我的」
// 再打 pinyin，第一个给「拼音」还是「品音」靠的是上下文。这里记的就是这个：
// 上一次上屏的词 -> 这一次上屏的词，共现次数。
//
// 一行一条，UTF-8：
//    上文 <TAB> 本词 <TAB> 次数     （整理时写全量）
//    上文 <TAB> 本词               （上屏时追加的一条 +1）
// 文件在 %LOCALAPPDATA%\OpenIME\context.tsv，可以用 OPENIME_CONTEXT 改。
// 超过上下文行数上限会按次数截断重写一次，不会无限长。
// ---------------------------------------------------------------------------
constexpr size_t context_pair_cap = 24000;

std::unordered_map<std::wstring, std::unordered_map<std::wstring, int>> g_context;
// 三元：(上一个上一个词 \x1f 上一个词) -> 这次上屏的词 -> 次数。
std::unordered_map<std::wstring, std::unordered_map<std::wstring, int>> g_trigram;
constexpr size_t trigram_cap = 20000;
std::mutex g_context_lock;
bool g_context_loaded = false;
size_t g_context_appends = 0;
thread_local std::wstring g_last_word;
thread_local std::wstring g_prev_word;

std::filesystem::path context_file() {
    if (const DWORD size = GetEnvironmentVariableW(L"OPENIME_CONTEXT", nullptr, 0)) {
        std::wstring value(size, L'\0');
        const DWORD copied = GetEnvironmentVariableW(L"OPENIME_CONTEXT", value.data(), size);
        if (copied > 0 && copied < size) {
            value.resize(copied);
            return std::filesystem::path(value);
        }
    }
    std::wstring base(MAX_PATH, L'\0');
    const DWORD copied = GetEnvironmentVariableW(L"LOCALAPPDATA", base.data(), MAX_PATH);
    if (copied == 0 || copied >= MAX_PATH) return {};
    base.resize(copied);
    return std::filesystem::path(base) / L"OpenIME" / L"context.tsv";
}

size_t context_pairs_locked() {
    size_t total = 0;
    for (const auto& outer : g_context) total += outer.second.size();
    return total;
}

void context_compact_locked() {
    const std::filesystem::path file = context_file();
    if (file.empty()) return;
    std::vector<std::tuple<int, const std::wstring*, const std::wstring*>> flat;
    for (const auto& outer : g_context)
        for (const auto& inner : outer.second) flat.emplace_back(inner.second, &outer.first, &inner.first);
    std::stable_sort(flat.begin(), flat.end(), [](const auto& a, const auto& b) { return std::get<0>(a) > std::get<0>(b); });
    std::string body = "# 上文搭配：上一次上屏的词 <TAB> 这一次的词 <TAB> 次数\n";
    std::unordered_map<std::wstring, std::unordered_map<std::wstring, int>> kept;
    size_t count = 0;
    for (const auto& row : flat) {
        if (count++ >= context_pair_cap) break;
        body += narrow(*std::get<1>(row)) + '\t' + narrow(*std::get<2>(row)) + '\t' + std::to_string(std::get<0>(row)) + '\n';
        kept[*std::get<1>(row)][*std::get<2>(row)] = std::get<0>(row);
    }
    g_context = std::move(kept);
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    if (output) output.write(body.data(), static_cast<std::streamsize>(body.size()));
}

std::wstring trigram_key(const std::wstring& a, const std::wstring& b) {
    std::wstring key = a;
    key.push_back(L'\x1f');
    key += b;
    return key;
}

void split_trigram_key(const std::wstring& key, std::wstring& a, std::wstring& b) {
    const size_t at = key.find(L'\x1f');
    if (at == std::wstring::npos) {
        a = key;
        b.clear();
        return;
    }
    a = key.substr(0, at);
    b = key.substr(at + 1);
}

std::filesystem::path trigram_file() {
    if (const DWORD size = GetEnvironmentVariableW(L"OPENIME_TRIGRAM", nullptr, 0)) {
        std::wstring value(size, L'\0');
        const DWORD copied = GetEnvironmentVariableW(L"OPENIME_TRIGRAM", value.data(), size);
        if (copied > 0 && copied < size) {
            value.resize(copied);
            return std::filesystem::path(value);
        }
    }
    const std::filesystem::path bigram = context_file();
    if (bigram.empty()) return {};
    return bigram.parent_path() / L"trigram.tsv";
}

size_t trigram_rows_locked() {
    size_t total = 0;
    for (const auto& outer : g_trigram) total += outer.second.size();
    return total;
}

void trigram_compact_locked() {
    const std::filesystem::path file = trigram_file();
    if (file.empty()) return;
    std::vector<std::pair<int, std::pair<const std::wstring*, const std::wstring*>>> flat;
    for (const auto& outer : g_trigram)
        for (const auto& inner : outer.second) flat.emplace_back(inner.second, std::make_pair(&outer.first, &inner.first));
    std::stable_sort(flat.begin(), flat.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::string body = "# 三元搭配：上上个词 <TAB> 上个词 <TAB> 这次上屏的词 <TAB> 次数\n";
    decltype(g_trigram) kept;
    size_t count = 0;
    for (const auto& row : flat) {
        if (count++ >= trigram_cap) break;
        std::wstring a, b;
        split_trigram_key(*row.second.first, a, b);
        if (a.empty() || b.empty()) continue;
        body += narrow(a) + '\t' + narrow(b) + '\t' + narrow(*row.second.second) + '\t' + std::to_string(row.first) + '\n';
        kept[*row.second.first][*row.second.second] = row.first;
    }
    g_trigram = std::move(kept);
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    if (output) output.write(body.data(), static_cast<std::streamsize>(body.size()));
}

void refresh_trigram_locked() {
    const std::filesystem::path file = trigram_file();
    if (file.empty()) return;
    std::ifstream input(file, std::ios::binary);
    if (!input) return;
    const std::string body((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    size_t start = 0;
    while (start <= body.size()) {
        const size_t end = body.find('\n', start);
        const std::string line = trim_ascii(body.substr(start, end == std::string::npos ? std::string::npos : end - start));
        start = (end == std::string::npos) ? body.size() + 1 : end + 1;
        if (line.empty() || line[0] == '#') continue;
        const size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        const size_t t2 = line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        const size_t t3 = line.find('\t', t2 + 1);
        const std::wstring prev2 = widen(trim_ascii(line.substr(0, t1)));
        const std::wstring prev1 = widen(trim_ascii(line.substr(t1 + 1, t2 - t1 - 1)));
        const std::wstring word = widen(trim_ascii(line.substr(t2 + 1, t3 == std::string::npos ? std::string::npos : t3 - t2 - 1)));
        if (prev2.empty() || prev1.empty() || word.empty()) continue;
        int add = 1;
        if (t3 != std::string::npos) {
            const std::string tail = trim_ascii(line.substr(t3 + 1));
            char* stop = nullptr;
            const long parsed = std::strtol(tail.c_str(), &stop, 10);
            if (stop && stop != tail.c_str() && parsed > 0 && parsed < 100000000) add = static_cast<int>(parsed);
        }
        g_trigram[trigram_key(prev2, prev1)][word] += add;
    }
    if (trigram_rows_locked() > trigram_cap) trigram_compact_locked();
}

void refresh_context_locked() {
    if (g_context_loaded) return;
    g_context_loaded = true;
    const std::filesystem::path file = context_file();
    if (file.empty()) return;
    std::ifstream input(file, std::ios::binary);
    if (!input) return;
    const std::string body((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    size_t start = 0;
    while (start <= body.size()) {
        const size_t end = body.find('\n', start);
        std::string line = trim_ascii(body.substr(start, end == std::string::npos ? std::string::npos : end - start));
        start = (end == std::string::npos) ? body.size() + 1 : end + 1;
        if (line.empty() || line[0] == '#') continue;
        const size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        const size_t t2 = line.find('\t', t1 + 1);
        const std::wstring prev = widen(trim_ascii(line.substr(0, t1)));
        const std::wstring word = widen(trim_ascii(line.substr(t1 + 1, t2 == std::string::npos ? std::string::npos : t2 - t1 - 1)));
        if (prev.empty() || word.empty()) continue;
        int add = 1;
        if (t2 != std::string::npos) {
            const std::string tail = trim_ascii(line.substr(t2 + 1));
            if (!tail.empty()) {
                char* stop = nullptr;
                const long parsed = std::strtol(tail.c_str(), &stop, 10);
                if (stop && stop != tail.c_str() && parsed > 0 && parsed < 100000000) add = static_cast<int>(parsed);
            }
        }
        g_context[prev][word] += add;
    }
    if (context_pairs_locked() > context_pair_cap) context_compact_locked();
    refresh_trigram_locked();
}

}  // namespace

int context_count(const std::wstring& prev, const std::wstring& word) {
    if (prev.empty() || word.empty()) return 0;
    std::lock_guard<std::mutex> lock(g_context_lock);
    refresh_context_locked();
    const auto outer = g_context.find(prev);
    if (outer == g_context.end()) return 0;
    const auto inner = outer->second.find(word);
    return inner == outer->second.end() ? 0 : inner->second;
}

void note_commit(const std::wstring& word) {
    if (word.empty()) return;
    {
        std::lock_guard<std::mutex> lock(g_context_lock);
        refresh_context_locked();
        // 二元：上一个词 —— 这个动作得单独写一次文件，覆盖大多数「A 后面跟 B」。
        if (!g_last_word.empty() && g_last_word != word) {
            g_context[g_last_word][word] += 1;
            const std::filesystem::path file = context_file();
            if (!file.empty()) {
                std::error_code error;
                std::filesystem::create_directories(file.parent_path(), error);
                std::ofstream output(file, std::ios::binary | std::ios::app);
                if (output) output << narrow(g_last_word) << '\t' << narrow(word) << '\n';
            }
            if (++g_context_appends % 500 == 0 && context_pairs_locked() > context_pair_cap)
                context_compact_locked();
        }
        // 三元：上上个词 + 上一个词 —— 只在历史够长时才有。
        if (!g_prev_word.empty() && !g_last_word.empty() && word != g_last_word) {
            const std::wstring key = trigram_key(g_prev_word, g_last_word);
            g_trigram[key][word] += 1;
            const std::filesystem::path file = trigram_file();
            if (!file.empty()) {
                std::error_code error;
                std::filesystem::create_directories(file.parent_path(), error);
                std::ofstream output(file, std::ios::binary | std::ios::app);
                if (output)
                    output << narrow(g_prev_word) << '\t' << narrow(g_last_word) << '\t' << narrow(word) << '\n';
            }
            if (trigram_rows_locked() > trigram_cap) trigram_compact_locked();
        }
        g_prev_word = g_last_word;
        g_last_word = word;
    }
}

std::wstring last_word() {
    return g_last_word;
}

// 打分走「回退」而不是平滑：见过三元就用三元（权重 8），否则用二元次数，
// 都没见过给 0。整数、纯查表，一次 0.1 ms 量级。
int context_score(const std::wstring& prev2, const std::wstring& prev1, const std::wstring& word) {
    if (prev1.empty() || word.empty()) return 0;
    std::lock_guard<std::mutex> lock(g_context_lock);
    refresh_context_locked();
    int bigram = 0;
    if (const auto outer = g_context.find(prev1); outer != g_context.end()) {
        if (const auto inner = outer->second.find(word); inner != outer->second.end()) bigram = inner->second;
    }
    if (prev2.empty()) return bigram;
    const auto outer = g_trigram.find(trigram_key(prev2, prev1));
    if (outer == g_trigram.end()) return bigram;
    const auto inner = outer->second.find(word);
    if (inner == outer->second.end()) return bigram;
    return bigram + 8 * inner->second;
}

size_t context_trigrams() {
    std::lock_guard<std::mutex> lock(g_context_lock);
    refresh_context_locked();
    return trigram_rows_locked();
}

size_t context_pairs() {
    std::lock_guard<std::mutex> lock(g_context_lock);
    refresh_context_locked();
    return context_pairs_locked();
}

namespace {

// 词频注册表键整个进程只开一次：以前每个键 RegOpenKeyEx + RegCloseKey，约 20 µs。
// 开着的句柄读到的是实时值，别的进程写进来的词频照样看得到。
// 键还不存在（还没学过任何词）时返回 nullptr，下次再试——learn 会把它建出来。
HKEY frequency_key() {
    static std::atomic<HKEY> cached{nullptr};
    if (HKEY key = cached.load(std::memory_order_acquire)) return key;
    HKEY opened = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, profile, 0, KEY_QUERY_VALUE, &opened) != ERROR_SUCCESS) return nullptr;
    HKEY expected = nullptr;
    if (!cached.compare_exchange_strong(expected, opened, std::memory_order_acq_rel)) {
        RegCloseKey(opened);   // 另一个线程先开好了，用它的
        return expected;
    }
    return opened;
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

// 键入的拼音有几个音节：数连续元音段（wu/hui 这种按一段算）。
static size_t syllable_count(const std::string& code) {
    size_t syllables = 0;
    bool in_vowel = false;
    for (const char ch : code) {
        const bool vowel = ch == 'a' || ch == 'e' || ch == 'i' || ch == 'o' || ch == 'u' || ch == 'v';
        if (vowel && !in_vowel) ++syllables;
        in_vowel = vowel;
    }
    return syllables;
}

// 一个候选「吃掉」了多少拼音。汉字一字一音节，所以拿候选字数比键入音节数就够：
// 用户定的规矩是「和拼音的契合度权重最高」，只吃前半截的候选（woshiyishi 里的
// 「我是」）必须排在整串转换之后。不去问 rime_resolve——那会改动会话里的选中
// 位置，把下一次的 commit_text_preview 带歪。
static double coverage_of(const std::wstring& word, size_t syllables) {
    if (word.empty() || syllables == 0) return 1.0;
    const double cover = double(word.size()) / double(syllables);
    return cover > 1.0 ? 1.0 : cover;
}

// ── 分段凑（最长词条优先）─────────────────────────────────────────────
// 长句子时 Rime 的整句转换未必好看，第二个候选就自己凑一个：把拼音切成音节，
// 从左往右每次挑能对上的最长词条，挑不到就落单字。词表直接读 rime-data 里的
// pinyin_simp.dict.yaml。
// 这个表现在约 14 万条（原词典 + jieba + THUOCL），塞进每个宿主进程都得算内存：
// 所以全部是连续池 + 排序下标 + 二分查找，不用 unordered_map。实测一个进程 4.4 MB；
// 词→下标那张表以前是 unordered_map，扩库后单它就 8 MB，进程总占用到过 15 MB。
// 建索引实测约 28 ms（解析 13 + 两次排序 15），扔到后台线程，没好之前就不给分段候选，绝不卡键。
// 词 → 条目下标的只读查找表。以前是 unordered_map<wstring_view, uint32_t>：
// 每条一个堆节点（约 60 字节），词库扩到 14 万条后光这一张表就 8 MB，
// 而且每个加载了输入法的进程各一份。现在是「按词排序的下标数组 + 二分」，每条 4 字节。
// 接口仿 unordered_map 用到的那几个（find / end / ->second / empty / size），调用处不用改。
class TextIndex {
public:
    struct Hit {
        uint32_t second = 0;
        bool valid = false;
        const Hit* operator->() const { return this; }
        bool operator==(const Hit& other) const { return valid == other.valid && (!valid || second == other.second); }
    };
    // 同一个词的多条读音都留着，按下标排在一起：find 仍返回下标最小的那条（和以前「先到先得」一致），
    // each 能把「会 kuai / 会 hui」这种多音字的每一条都走一遍。
    void build(const std::wstring* words, const std::vector<uint32_t>* at, const std::vector<uint16_t>* len) {
        words_ = words, at_ = at, len_ = len;
        // 先比前 4 个字（每字 16 位，拼成 64 位整数，短词补 0 正好排在前面），绝大多数
        // 比较在这一步就分出来了；前 4 字相同再比整词，整词也相同按下标——等价于以前的
        // stable_sort，但不用每次比较都去 words 池里取两段字符串。
        struct Sortable { uint64_t head; uint32_t at; };
        std::vector<Sortable> rows(at->size());
        for (uint32_t i = 0; i < rows.size(); ++i) {
            const std::wstring_view word = view(i);
            uint64_t head = 0;
            for (size_t c = 0; c < 4; ++c) head = (head << 16) | (c < word.size() ? uint16_t(word[c]) : 0u);
            rows[i] = {head, i};
        }
        std::sort(rows.begin(), rows.end(), [this](const Sortable& a, const Sortable& b) {
            if (a.head != b.head) return a.head < b.head;
            const auto va = view(a.at), vb = view(b.at);
            if (va != vb) return va < vb;
            return a.at < b.at;
        });
        sorted_.resize(rows.size());
        for (size_t i = 0; i < rows.size(); ++i) sorted_[i] = rows[i].at;
        std::vector<Sortable>().swap(rows);
        sorted_.shrink_to_fit();
    }
    Hit find(std::wstring_view word) const {
        const auto at = std::lower_bound(sorted_.begin(), sorted_.end(), word,
                                         [this](uint32_t i, std::wstring_view w) { return view(i) < w; });
        if (at == sorted_.end() || view(*at) != word) return {};
        return {*at, true};
    }
    template <typename Visit>
    void each(std::wstring_view word, Visit&& visit) const {
        auto at = std::lower_bound(sorted_.begin(), sorted_.end(), word,
                                   [this](uint32_t i, std::wstring_view w) { return view(i) < w; });
        for (; at != sorted_.end() && view(*at) == word; ++at) visit(*at);
    }
    Hit end() const { return {}; }
    bool empty() const { return sorted_.empty(); }
    size_t size() const { return sorted_.size(); }

private:
    std::wstring_view view(uint32_t i) const { return std::wstring_view(*words_).substr((*at_)[i], (*len_)[i]); }
    const std::wstring* words_ = nullptr;
    const std::vector<uint32_t>* at_ = nullptr;
    const std::vector<uint16_t>* len_ = nullptr;
    std::vector<uint32_t> sorted_;
};

struct SegIndex {
    std::string keys;      // 所有拼写，连续存放
    std::wstring words;    // 所有词，连续存放
    std::vector<uint32_t> key_at, word_at, freq;
    std::vector<uint16_t> key_len, word_len;   // 拼写 ≤ 12 字母、词 ≤ 几十字，16 位足够
    std::vector<uint32_t> order;  // 按 keys 排序后的条目下标（同拼写只留最高频）
    std::unordered_map<std::string, uint32_t> singles;  // 音节 → 最常用单字条目
    // 词 → 条目下标：用来给整句做「分词」，判断它是不是真由常用词拼出来的。
    TextIndex text_index;
    std::unordered_set<std::string> syllables;
    // 拼写超过 12 个字母的长词（诗句、长自造词）：词图只按 ≤12 字母的片段连边，
    // 所以它们进不了上面的分段索引；单独留一份精确拼写表，打全了直接提第一位。
    std::unordered_map<std::string, std::pair<std::wstring, uint32_t>> long_words;
    std::atomic<bool> ready{false};
    double build_ms = 0.0;
};

static std::filesystem::path rime_data_directory() {
    HMODULE module = nullptr;
    static const int anchor_value = 0;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&anchor_value), &module))
        return {};
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(module, path, MAX_PATH)) return {};
    return std::filesystem::path(path).parent_path() / "rime-data";
}


// 用 CreateFileW 读整个文件：后台线程里碰 std::ifstream 会跟主线程的 iostreams
// 初始化抢锁（实测卡死在这里，ready 永远不置位）。
static std::string read_whole_file(const std::filesystem::path& path) {
    const HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return {};
    std::string data;
    LARGE_INTEGER size{};
    if (GetFileSizeEx(handle, &size) && size.QuadPart > 0 && size.QuadPart < (64 << 20)) {
        data.resize(size_t(size.QuadPart));
        size_t total = 0;
        while (total < data.size()) {
            DWORD got = 0;
            if (!ReadFile(handle, data.data() + total, DWORD(data.size() - total), &got, nullptr) || got == 0) break;
            total += got;
        }
        data.resize(total);
    }
    CloseHandle(handle);
    return data;
}

static void build_seg_index(SegIndex& index) {
    LARGE_INTEGER tick0, tickf; QueryPerformanceFrequency(&tickf); QueryPerformanceCounter(&tick0);
    const std::filesystem::path dict_path = rime_data_directory() / "pinyin_simp.dict.yaml";
    std::string all = read_whole_file(dict_path);
    if (all.empty()) {
        index.ready.store(true, std::memory_order_release);
        return;
    }
    const size_t body_at = all.find("\n...\n");
    size_t pos = body_at == std::string::npos ? 0 : body_at + 5;
    // 音节去重：14 万条 × 2~4 个音节是几十万次插入，去重后只有 400 来个。音节最多
    // 6 个小写字母，每个 5 位（a..z → 1..26）拼成 32 位整数，用整数集合去重——以前
    // 每次都 substr 一份字符串去哈希，光这一步占解析的一半多。不合规的退回字符串集合。
    std::unordered_set<uint32_t> seen_packed;
    seen_packed.reserve(1024);
    std::unordered_set<std::string_view> seen_other;
    const auto note_syllable = [&](const char* text, size_t size) {
        uint32_t packed = 0;
        bool ok = size <= 6;
        for (size_t k = 0; ok && k < size; ++k) {
            if (text[k] < 'a' || text[k] > 'z') ok = false;
            else packed = (packed << 5) | uint32_t(text[k] - 'a' + 1);
        }
        if (ok) seen_packed.insert(packed);
        else seen_other.emplace(text, size);
    };
    const size_t estimate = all.size() / 24;   // 一行大约 24 字节，宁多勿少，最后统一收紧
    index.key_at.reserve(estimate), index.key_len.reserve(estimate);
    index.word_at.reserve(estimate), index.word_len.reserve(estimate), index.freq.reserve(estimate);
    index.keys.reserve(estimate * 7);
    index.words.reserve(estimate * 3);
    while (pos < all.size()) {
        size_t line_end = all.find('\n', pos);
        if (line_end == std::string::npos) line_end = all.size();
        const size_t line_start = pos;
        pos = line_end + 1;
        size_t end = line_end;
        if (end > line_start && all[end - 1] == '\r') --end;
        if (end == line_start || all[line_start] == '#') continue;
        const size_t first = all.find('\t', line_start);
        if (first == std::string::npos || first >= end) continue;
        const size_t second = all.find('\t', first + 1);
        if (second == std::string::npos || second >= end) continue;
        std::string spelled;
        size_t syllable_at = first + 1;
        for (size_t i = first + 1; i <= second; ++i) {
            if (i == second || all[i] == ' ') {
                if (i > syllable_at) {
                    note_syllable(all.data() + syllable_at, i - syllable_at);
                    spelled.append(all, syllable_at, i - syllable_at);
                }
                syllable_at = i + 1;
            }
        }
        // 单字母音节（a / e / o：啊、饿、哦）也收：整句解码的词图要用到，不收的话带「e」的句子拼不出来。
        if (spelled.empty()) continue;
        int score = 0;
        for (size_t i = second + 1; i < end; ++i) {
            if (all[i] < '0' || all[i] > '9') break;
            score = score * 10 + (all[i] - '0');
        }
        if (spelled.size() > 12) {
            // 长词不进分段索引（词图只用短片段），但要留在精确拼写表里：
            // 用户一个字不差地打全了，就该直接出这个词，而不是被句子合成拆开。
            if (score >= 5000) {
                const size_t bytes = first - line_start;
                std::wstring text(bytes, L'\0');
                const int wide = MultiByteToWideChar(CP_UTF8, 0, all.data() + line_start, int(bytes),
                                                     text.data(), int(bytes));
                if (wide > 0) {
                    text.resize(size_t(wide));
                    auto& slot = index.long_words[spelled];
                    if (slot.second < uint32_t(score)) slot = {std::move(text), uint32_t(score)};
                }
            }
            continue;
        }
        index.key_at.push_back(uint32_t(index.keys.size()));
        index.key_len.push_back(uint16_t(spelled.size()));
        index.keys += spelled;
        // 词直接转码进 words 池，不经过 substr + 临时 wstring。UTF-16 的字数不会超过
        // UTF-8 的字节数，所以先按字节数撑开、转完再截回实际长度。
        const int bytes = int(first - line_start);
        const size_t word_at = index.words.size();
        index.words.resize(word_at + size_t(bytes));
        const int wide = bytes > 0 ? MultiByteToWideChar(CP_UTF8, 0, all.data() + line_start, bytes,
                                                         index.words.data() + word_at, bytes)
                                   : 0;
        if (wide <= 0 || wide > 0xffff) {
            index.words.resize(word_at);
            index.key_at.pop_back(), index.key_len.pop_back(), index.keys.resize(index.keys.size() - spelled.size());
            continue;
        }
        index.words.resize(word_at + size_t(wide));
        index.word_at.push_back(uint32_t(word_at));
        index.word_len.push_back(uint16_t(wide));
        index.freq.push_back(uint32_t(score));
    }
    index.syllables.reserve((seen_packed.size() + seen_other.size()) * 2);
    for (uint32_t packed : seen_packed) {
        std::string syllable;
        for (; packed; packed >>= 5) syllable.insert(syllable.begin(), char('a' + (packed & 31) - 1));
        index.syllables.emplace(std::move(syllable));
    }
    for (const std::string_view syllable : seen_other) index.syllables.emplace(syllable);
    const size_t count = index.key_at.size();
    index.order.resize(count);
    for (size_t i = 0; i < count; ++i) index.order[i] = uint32_t(i);
    auto key_of = [&index](uint32_t i) { return std::string_view(index.keys).substr(index.key_at[i], index.key_len[i]); };
    // 拼写最长 12 个字母（上面已经卡过），每个字母 5 位（a..z → 1..26，0 当结尾）
    // 正好塞进一个 64 位整数，数值大小就是字典序。比较整数比逐个比字符串切片快得多：
    // 这一步以前占建索引的将近一半（29 ms）。同拼写按频次降序；频次也一样的按文件里
    // 的先后（以前是 std::sort 的不确定顺序，现在固定下来）。出现非小写字母时退回旧比较。
    auto pack = [&](uint32_t i, uint64_t& out) {
        out = 0;
        const auto key = key_of(i);
        for (size_t c = 0; c < 12; ++c) {
            uint64_t letter = 0;
            if (c < key.size()) {
                if (key[c] < 'a' || key[c] > 'z') return false;
                letter = uint64_t(key[c] - 'a' + 1);
            }
            out = (out << 5) | letter;
        }
        return true;
    };
    struct Sortable { uint64_t key; uint32_t freq; uint32_t at; };
    std::vector<Sortable> sortable(count);
    bool packed = true;
    for (uint32_t i = 0; i < count && packed; ++i) {
        sortable[i].freq = index.freq[i], sortable[i].at = i;
        packed = pack(i, sortable[i].key);
    }
    if (packed) {
        std::sort(sortable.begin(), sortable.end(), [](const Sortable& a, const Sortable& b) {
            if (a.key != b.key) return a.key < b.key;
            if (a.freq != b.freq) return a.freq > b.freq;
            return a.at < b.at;
        });
        for (size_t i = 0; i < count; ++i) index.order[i] = sortable[i].at;
    } else {
        std::sort(index.order.begin(), index.order.end(), [&](uint32_t a, uint32_t b) {
            const auto ka = key_of(a), kb = key_of(b);
            if (ka != kb) return ka < kb;
            if (index.freq[a] != index.freq[b]) return index.freq[a] > index.freq[b];
            return a < b;
        });
    }
    std::vector<Sortable>().swap(sortable);
    // 拼写相同的条目**都留着**：order 里频次高的排在前面，seg_lookup 取第一条就是最高频。
    // 但 text_index 必须查到每个词自己的拼写——「lan」里要能区分「蓝 lan」和「男 nan」，
    // 只留最高频的话（以前只留 35821 条）别的词都查不到拼写，模糊音排序就失效了。
    for (const uint32_t i : index.order) {
        if (index.word_len[i] != 1) continue;
        const std::string syllable(key_of(i));
        const auto at = index.singles.find(syllable);
        if (at == index.singles.end() || index.freq[i] > index.freq[at->second]) index.singles[syllable] = i;
    }
    // 同一个词有两种读法时（角色 jue se / jiao se）保留先到的那条，别互相覆盖。
    index.text_index.build(&index.words, &index.word_at, &index.word_len);
    // 边读边 push_back 会留下最多一倍的空余容量；建完就不再改，全部收紧。
    index.keys.shrink_to_fit();
    index.words.shrink_to_fit();
    for (auto* column : {&index.key_at, &index.word_at, &index.freq}) column->shrink_to_fit();
    index.key_len.shrink_to_fit();
    index.word_len.shrink_to_fit();
    {
        LARGE_INTEGER done; QueryPerformanceCounter(&done);
        index.build_ms = (done.QuadPart - tick0.QuadPart) * 1000.0 / double(tickf.QuadPart);
    }
    index.ready.store(true, std::memory_order_release);
}

static SegIndex& seg_index_instance() {
    static SegIndex index;
    return index;
}

// 后台先把词条索引建起来：第一个 4 音节以上的输入不该让用户等 80 ms。
// 线程里只调 build_seg_index(index)，绝不回头再进 seg_index()——那会自等待。
// 线程对象必须自己持有并在退出时 join：DLL 卸载时还有线程在跑会直接崩
// （实测 0xC0000005）。joiner 比 index 晚构造、先析构，顺序正好。
struct SegWarmJoin {
    std::thread worker;
    ~SegWarmJoin() {
        if (worker.joinable()) worker.join();
    }
};

static void warm_seg_index() {
    static std::once_flag once;
    std::call_once(once, [] {
        SegIndex& index = seg_index_instance();
        static SegWarmJoin joiner;
        joiner.worker = std::thread([&index] { build_seg_index(index); });
    });
}

// 把一句话切回词：只允许 1 字（不计分）和词典里 2–4 字的词，取对数频次最大的切法。
// 出来的几个量正好是「这句话像不像真的中文」的廉价证据：
//   多字覆盖率高 → 是由常见词拼的，不是硬凑的字
//   平均对数频次高 → 用的都是高频词
//   单字占比低     → 不是「我市中国人」这种把常用字当补丁的拼法
struct TextScore {
    double multi_ratio = 0.0;   // 被 ≥2 字词覆盖的字数 / 总字数
    double mean_logfreq = 0.0;  // 每个词的 log10(1+freq) 平均（除以 4 归一）
    double single_ratio = 0.0;  // 单字占比
};

static TextScore score_text(const SegIndex& index, const std::wstring& text) {
    TextScore out;
    const size_t n = text.size();
    if (n == 0) return out;
    constexpr double kNeg = -1e18;
    std::vector<double> best(n + 1, kNeg);
    std::vector<int> step(n + 1, 0);
    best[0] = 0.0;
    for (size_t i = 0; i < n; ++i) {
        if (best[i] == kNeg) continue;
        if (best[i] > best[i + 1]) {  // 单字兜底，不计分
            best[i + 1] = best[i];
            step[i + 1] = 1;
        }
        for (size_t len = 2; len <= 4 && i + len <= n; ++len) {
            const auto at = index.text_index.find(std::wstring_view(text.data() + i, len));
            double gain;
            if (at != index.text_index.end()) {
                gain = std::log10(1.0 + double(index.freq[at->second]));
            } else if (len == 3 && text[i] == text[i + 2]) {
                // 「试一试」「想一想」这种动词重叠：词表里未必收，但谁都认得，
                // 不给分的话「我试一试」会被判成一堆单字，整句重排直接把好候选压下去。
                gain = std::log10(1.0 + 4000.0);
            } else {
                continue;
            }
            if (best[i] + gain > best[i + len]) {
                best[i + len] = best[i] + gain;
                step[i + len] = int(len);
            }
        }
    }
    size_t cursor = n, multi = 0, singles = 0, words = 0;
    double logfreq = 0.0;
    while (cursor > 0) {
        const int len = step[cursor] > 0 ? step[cursor] : 1;
        if (len >= 2) {
            multi += size_t(len);
            const auto at = index.text_index.find(std::wstring_view(text.data() + cursor - len, size_t(len)));
            if (at != index.text_index.end()) logfreq += std::log10(1.0 + double(index.freq[at->second]));
        } else {
            ++singles;
        }
        ++words;
        cursor -= size_t(len);
    }
    out.multi_ratio = double(multi) / double(n);
    out.single_ratio = double(singles) / double(words == 0 ? 1 : words);
    out.mean_logfreq = words == 0 ? 0.0 : std::min(4.0, logfreq / double(words)) / 4.0;
    return out;
}

// 4 选 1 的整句重排：Rime 前几条整句 + 分段凑，按手写特征打分挑一条。
// 不上模型——全部是查表和整数/对数运算，一条句子 30 µs 量级。
struct RerankWeights {
    double multi_ratio = 1.00;
    double mean_logfreq = 1.00;
    double context = 0.80;
    double single_ratio = -0.60;
    double rime_rank = 0.15;
};
constexpr RerankWeights rerank_weights{};
// 在预览之后的候选里顶到第 2 位需要的分差。0.12 太松：会被措辞相近的候选反复
// 掀翻；0.25 只动真差一截的。
constexpr double rerank_margin = 0.25;

static double rerank_score(const SegIndex& index, const std::wstring& word, const std::wstring& prev2,
                           const std::wstring& prev1, int rime_rank) {
    const TextScore text = score_text(index, word);
    double context = 0.0;
    if (!prev1.empty()) {
        // 只看句子头一个词跟上一句的衔接：整句打分里这条最稳。
        const auto at = index.text_index.find(std::wstring_view(word.data(), std::min<size_t>(2, word.size())));
        const std::wstring head = at != index.text_index.end()
                                      ? word.substr(0, index.word_len[at->second])
                                      : word.substr(0, std::min<size_t>(1, word.size()));
        context = std::min(8, context_score(prev2, prev1, head)) / 8.0;
    }
    const double rank_bonus = rime_rank < 0 ? 0.5 : 1.0 / double(1 + rime_rank);
    return rerank_weights.multi_ratio * text.multi_ratio + rerank_weights.mean_logfreq * text.mean_logfreq +
           rerank_weights.context * context + rerank_weights.single_ratio * text.single_ratio +
           rerank_weights.rime_rank * rank_bonus;
}

static SegIndex& seg_index() {
    SegIndex& index = seg_index_instance();
    if (!index.ready.load(std::memory_order_acquire)) warm_seg_index();
    return index;
}

// 词条索引在后台建，第一次出候选时才开始（约 40 ms）。打字时第二、三个字母就已就位，
// 但自检和 --dump 只调一次 candidates：不等的话看到的是「索引没好」时的降级结果
// （zhenque 出「真却」而不是纠错后的「正确」），会被误当成排序问题。
bool lexicon_ready(unsigned wait_ms) {
    SegIndex& index = seg_index();
    for (unsigned waited = 0; !index.ready.load(std::memory_order_acquire) && waited < wait_ms; waited += 5) Sleep(5);
    return index.ready.load(std::memory_order_acquire);
}

// 二分找一条拼写，返回词在 words 池里的位置。
static bool seg_lookup(const SegIndex& index, const std::string& spelled, uint32_t& entry) {
    if (!index.ready || index.order.empty()) return false;
    size_t low = 0, high = index.order.size();
    while (low < high) {
        const size_t mid = (low + high) / 2;
        const uint32_t probe = index.order[mid];
        const std::string_view key(index.keys.data() + index.key_at[probe], index.key_len[probe]);
        const int order_cmp = key.compare(spelled);
        if (order_cmp == 0) {
            entry = index.order[mid];
            return true;
        }
        if (order_cmp < 0) low = mid + 1;
        else high = mid;
    }
    return false;
}

static std::vector<std::string> split_syllables(const SegIndex& index, const std::string& code) {
    const size_t n = code.size();
    std::vector<int> dp(n + 1, -1);
    std::vector<size_t> step(n + 1, 0);
    dp[n] = 0;
    for (size_t back = n; back-- > 0;) {
        for (size_t len = 1; len <= 6 && back + len <= n; ++len) {
            if (!index.syllables.count(code.substr(back, len))) continue;
            if (dp[back + len] < 0) continue;
            if (dp[back] < 0 || dp[back + len] + 1 < dp[back]) {
                dp[back] = dp[back + len] + 1;
                step[back] = len;
            }
        }
    }
    if (dp[0] < 0) return {};
    std::vector<std::string> out;
    for (size_t i = 0; i < n; i += step[i]) out.push_back(code.substr(i, step[i]));
    return out;
}

// 分段凑的搜索版：每一段都留着前 k 条，最后给出 k 句不同的拼法。
// 贪心只会给一种切法（而且它按「最长词条优先」，不问词频），长句子就那一条能看；
// 这里按 Σlog10(1+词频) 做 N-best DP，宽度可控（每层最多 k 条），20 个音节也就几百次查表。
struct SentPath {
    std::wstring text;
    double score = 0.0;
    size_t words = 0;
    uint32_t weakest = UINT32_MAX;   // 路径里最冷门的多字词的词频（没有多字词时保持最大值）
};

// 「分段凑」候选里每个多字词至少要这么常见。词库扩到 14 万条后，冷僻双字词
// （塔门 101、卧式 109、一室 156）靠「单字罚 4.5」轻易压过常用单字，
// 拼出「塔门哉嘉里」「卧式亦是」这种句子；正常句子里的词都在几千以上。
constexpr uint32_t kSegmentMinWordFreq = 500;

static std::vector<SentPath> nbest_segments(const SegIndex& index, const std::string& code, size_t k) {
    std::vector<SentPath> out;
    if (!index.ready.load(std::memory_order_acquire) || k == 0) return out;
    const auto syllables = split_syllables(index, code);
    const size_t n = syllables.size();
    if (n < 2) return out;
    // 前缀 key，避免每层反复拼字符串
    std::vector<std::string> tail(n + 1);
    tail[n].clear();
    for (size_t i = n; i-- > 0;) tail[i] = syllables[i] + tail[i + 1];

    std::vector<std::vector<SentPath>> dp(n + 1);
    dp[n].push_back({L"", 0.0, 0});
    for (size_t back = n; back-- > 0;) {
        auto& here = dp[back];
        for (size_t len = 1; len <= 6 && back + len <= n; ++len) {
            std::string spelled;
            for (size_t q = 0; q < len; ++q) spelled += syllables[back + q];
            uint32_t entry = 0;
            if (!seg_lookup(index, spelled, entry)) {
                if (len > 1) continue;
                const auto single = index.singles.find(syllables[back]);
                if (single == index.singles.end()) continue;
                entry = single->second;
            }
            const std::wstring piece(index.words.data() + index.word_at[entry], index.word_len[entry]);
            // 单字要罚：不罚的话「进天天其不错」这种把常用单字逐个铺开的切法
            // 能靠 Σlog(1+freq) 压过「今天 + 天气 + 不错」，N-best 第一名直接是错句。
            const double single_penalty = (len == 1) ? 4.5 : 0.0;
            const double gain =
                std::log10(1.0 + double(index.freq[entry])) + 0.5 * double(len - 1) - single_penalty;
            for (const auto& rest : dp[back + len]) {
                const uint32_t weakest = len > 1 ? std::min(rest.weakest, index.freq[entry]) : rest.weakest;
                here.push_back({piece + rest.text, gain + rest.score, rest.words + 1, weakest});
            }
        }
        std::stable_sort(here.begin(), here.end(), [](const SentPath& a, const SentPath& b) {
            return a.score > b.score;
        });
        // 同一个词接不同尾巴会撞出重复句，按文本去重后只留前 k 条
        std::vector<SentPath> kept;
        kept.reserve(k);
        for (auto& path : here) {
            if (std::any_of(kept.begin(), kept.end(),
                    [&path](const SentPath& other) { return other.text == path.text; }))
                continue;
            kept.push_back(std::move(path));
            if (kept.size() == k) break;
        }
        here = std::move(kept);
        if (here.empty()) return out;
    }
    return dp[0];
}

// ── 字级语言模型整句解码 ─────────────────────────────────────────────
// 词图：拼音串任意一段（≤12 个字母）只要是词典里某些词的拼写，就连一条边；每段取前
// kLmMaxSingle 个单字（按词频）和全部多字词。在图上做束搜索，分数 =
//   Σ 字级 3 元模型 log P（char_lm）+ prior × log(这个词在同拼写里的词频份额)。
// 评测（docs/windows-pinyin-comparison.tsv 312 句，真实引擎）：首选整句 212 → 239，微软 219。
// prior 2.0 / 束宽 15 / 至少 4 个音节 是按奇数行（调参集）挑的；偶数行（报分集）116 vs 微软 111。
// 束宽 15 和 40 结果一样，快一倍：312 句总共约 0.5 秒。
// 调参用环境变量（生产环境不设）：OPENIME_LM_OFF / OPENIME_LM_PRIOR / OPENIME_LM_BEAM / OPENIME_LM_MIN。
namespace {
double env_number(const char* name, double fallback) {
    const char* text = std::getenv(name);
    return text && *text ? std::atof(text) : fallback;
}
struct LmSettings {
    bool on = std::getenv("OPENIME_LM_OFF") == nullptr;
    double prior = env_number("OPENIME_LM_PRIOR", 2.0);
    size_t beam = size_t(env_number("OPENIME_LM_BEAM", 15));
    size_t min_syllables = size_t(env_number("OPENIME_LM_MIN", 4));
    size_t max_single = 40;
};
const LmSettings& lm_settings() {
    static const LmSettings instance;
    return instance;
}
}  // namespace

static std::wstring lm_decode(const SegIndex& index, const std::string& code) {
    const LmSettings& cfg = lm_settings();
    if (!index.ready.load(std::memory_order_acquire) || index.order.empty() || !lm::ready()) return {};
    const size_t n = code.size();
    if (n == 0 || n > 32) return {};
    auto key_of = [&index](uint32_t i) {
        return std::string_view(index.keys.data() + index.key_at[i], index.key_len[i]);
    };
    struct Edge {
        uint32_t end;
        uint32_t entry;
        float prior;
    };
    // 每个起点出发的边：同拼写的条目在 order 里挨着、按词频降序。
    std::vector<std::vector<Edge>> edges(n);
    std::vector<uint32_t> picked;
    for (size_t i = 0; i < n; ++i) {
        for (size_t len = 1; len <= 12 && i + len <= n; ++len) {
            const std::string_view key(code.data() + i, len);
            auto at = std::lower_bound(index.order.begin(), index.order.end(), key,
                                       [&key_of](uint32_t e, std::string_view k) { return key_of(e) < k; });
            picked.clear();
            size_t singles = 0;
            double total = 0.0;
            for (; at != index.order.end() && key_of(*at) == key; ++at) {
                if (index.word_len[*at] == 1 && singles++ >= cfg.max_single) continue;
                picked.push_back(*at);
                total += double(index.freq[*at]) + 1.0;
            }
            for (const uint32_t entry : picked)
                edges[i].push_back({uint32_t(i + len), entry, float(std::log((double(index.freq[entry]) + 1.0) / total))});
        }
    }
    struct State {
        uint32_t context;   // 最后两个字（h1 << 16 | h2）
        float score;
        int32_t from_pos, from_at;
        uint32_t entry;
    };
    std::vector<std::vector<State>> states(n + 1);
    std::vector<std::unordered_map<uint32_t, uint32_t>> where(n + 1);
    states[0].push_back({(uint32_t(lm::kBos) << 16) | lm::kBos, 0.0f, -1, -1, 0});
    const float prior = float(cfg.prior);
    for (size_t pos = 0; pos < n; ++pos) {
        auto& here = states[pos];
        if (here.empty() || edges[pos].empty()) continue;
        std::sort(here.begin(), here.end(), [](const State& a, const State& b) { return a.score > b.score; });
        if (here.size() > cfg.beam) here.resize(cfg.beam);
        for (size_t s = 0; s < here.size(); ++s) {
            const State state = here[s];
            for (const Edge& edge : edges[pos]) {
                wchar_t h1 = wchar_t(state.context >> 16), h2 = wchar_t(state.context & 0xffff);
                float score = state.score + prior * edge.prior;
                const wchar_t* word = index.words.data() + index.word_at[edge.entry];
                for (uint16_t k = 0; k < index.word_len[edge.entry]; ++k) {
                    score += lm::logp(h1, h2, word[k]);
                    h1 = h2, h2 = word[k];
                }
                const uint32_t context = (uint32_t(uint16_t(h1)) << 16) | uint16_t(h2);
                auto& there = states[edge.end];
                auto [slot, fresh] = where[edge.end].try_emplace(context, uint32_t(there.size()));
                if (fresh) {
                    there.push_back({context, score, int32_t(pos), int32_t(s), edge.entry});
                } else if (score > there[slot->second].score) {
                    there[slot->second] = {context, score, int32_t(pos), int32_t(s), edge.entry};
                }
            }
        }
    }
    if (states[n].empty()) return {};
    const State* best = nullptr;
    float best_score = 0.0f;
    for (const State& state : states[n]) {
        const float score = state.score + lm::logp(wchar_t(state.context >> 16), wchar_t(state.context & 0xffff), lm::kEos);
        if (!best || score > best_score) best = &state, best_score = score;
    }
    std::vector<uint32_t> path;
    for (const State* at = best; at && at->from_pos >= 0; at = &states[size_t(at->from_pos)][size_t(at->from_at)])
        path.push_back(at->entry);
    std::wstring sentence;
    for (auto it = path.rbegin(); it != path.rend(); ++it)
        sentence.append(index.words.data() + index.word_at[*it], index.word_len[*it]);
    return sentence;
}

// 兼容旧用法：只要一条就用 N-best 的第一条。
static std::wstring greedy_segment(const std::string& code) {
    const auto paths = nbest_segments(seg_index(), code, 1);
    return paths.empty() ? std::wstring() : paths.front().text;
}


// 英文缩写/常用词：Rime 的拼音引擎吃不下拉丁词（音节表里没有 b/c/d 这些），
// 所以这类词在我们这里直接补进候选。三条纪律：
// 1) 只有纯字母输入才走这条路；2) 3 个字母以上才抢第一位（ai/ui/go 会让「爱/为/过」受害）；
// 3) 都不带 index（index = -1），上屏就是原样写这几个字母。
namespace {
struct LatinWord {
    const char* text;
    int weight;
};
constexpr LatinWord latin_table[] = {
    {"api", 900}, {"sdk", 880}, {"cpu", 900}, {"gpu", 860}, {"ram", 700}, {"ssd", 760},
    {"hdd", 600}, {"usb", 720}, {"hdmi", 560}, {"http", 900}, {"https", 940}, {"json", 880},
    {"xml", 720}, {"yaml", 700}, {"html", 900}, {"css", 880}, {"javascript", 700}, {"js", 860},
    {"ts", 700}, {"sql", 880}, {"url", 860}, {"uri", 640}, {"uuid", 660}, {"ssh", 760},
    {"ftp", 600}, {"tcp", 700}, {"udp", 680}, {"dns", 760}, {"cdn", 740}, {"vpn", 760},
    {"tls", 640}, {"ssl", 660}, {"jwt", 640}, {"oauth", 660}, {"csrf", 560}, {"xss", 600},
    {"ide", 780}, {"cli", 760}, {"gui", 640}, {"ui", 700}, {"ux", 620}, {"db", 620},
    {"orm", 600}, {"mq", 600}, {"rpc", 660}, {"grpc", 620}, {"rest", 700}, {"graphql", 600},
    {"git", 900}, {"github", 900}, {"gitlab", 700}, {"svn", 520}, {"docker", 880},
    {"kubernetes", 620}, {"k8s", 700}, {"nginx", 760}, {"redis", 820}, {"mysql", 860},
    {"postgres", 660}, {"sqlite", 660}, {"mongo", 620}, {"linux", 900}, {"ubuntu", 760},
    {"centos", 620}, {"windows", 860}, {"macos", 760}, {"android", 780}, {"ios", 780},
    {"python", 900}, {"java", 880}, {"rust", 740}, {"golang", 620}, {"nodejs", 800},
    {"react", 800}, {"vue", 800}, {"angular", 620}, {"webpack", 660}, {"babel", 560},
    {"bug", 860}, {"debug", 820}, {"log", 820}, {"logs", 640}, {"deploy", 840}, {"build", 840},
    {"test", 860}, {"tests", 640}, {"commit", 840}, {"merge", 820}, {"rebase", 660},
    {"branch", 760}, {"push", 800}, {"pull", 800}, {"clone", 700}, {"fork", 660},
    {"issue", 760}, {"ticket", 720}, {"review", 780}, {"release", 780}, {"version", 800},
    {"config", 820}, {"cache", 800}, {"queue", 740}, {"thread", 760}, {"async", 760},
    {"await", 700}, {"callback", 700}, {"promise", 700}, {"array", 780}, {"string", 800},
    {"int", 760}, {"bool", 740}, {"null", 780}, {"undefined", 660}, {"true", 760},
    {"false", 760}, {"loop", 740}, {"index", 780}, {"token", 800}, {"cookie", 760},
    {"session", 760}, {"request", 800}, {"response", 800}, {"header", 760}, {"body", 720},
    {"timeout", 740}, {"retry", 700}, {"mock", 680}, {"stub", 600}, {"lint", 640},
    {"refactor", 700}, {"feature", 760}, {"hotfix", 660}, {"patch", 700}, {"event", 760},
    {"state", 760}, {"props", 660}, {"hook", 700}, {"redux", 620}, {"vite", 620},
    {"npm", 780}, {"pnpm", 700}, {"yarn", 700}, {"pip", 700}, {"conda", 620}, {"venv", 600},
    {"ai", 800}, {"ml", 700}, {"llm", 820}, {"gpt", 800}, {"nlp", 740}, {"ocr", 720},
    {"asr", 660}, {"tts", 660}, {"rag", 660}, {"prompt", 780}, {"token2", 0}, {"embedding", 700},
    {"fine-tune", 660}, {"dataset", 720}, {"inference", 740}, {"training", 740},
    {"model", 800}, {"tensor", 700}, {"cuda", 700}, {"torch", 700}, {"numpy", 660},
    {"ok", 700}, {"todo", 720}, {"fixme", 600}, {"wip", 620}, {"readme", 700},
    {"license", 640}, {"changelog", 600}, {"doc", 700}, {"docs", 700}, {"wiki", 680},
    {"slack", 660}, {"jira", 640}, {"confluence", 560}, {"figma", 700}, {"notion", 700},
};

// 返回命中的条目数，结果写进 out（exact 命中在前，前缀命中在后，按 weight 降序）。
size_t latin_lookup(const std::string& code, std::vector<std::pair<std::wstring, int>>& out) {
    out.clear();
    if (code.size() < 2) return 0;
    std::vector<std::pair<int, const char*>> exact, prefix;
    for (const auto& word : latin_table) {
        const std::string_view text(word.text);
        if (text == code) exact.emplace_back(word.weight, word.text);
        else if (code.size() >= 3 && text.size() > code.size() && text.substr(0, code.size()) == code)
            prefix.emplace_back(word.weight, word.text);
    }
    auto cmp = [](const auto& a, const auto& b) { return a.first > b.first; };
    std::sort(exact.begin(), exact.end(), cmp);
    std::sort(prefix.begin(), prefix.end(), cmp);
    for (const auto* bucket : {&exact, &prefix}) {
        size_t taken = 0;
        for (const auto& item : *bucket) {
            if (taken++ >= 4) break;
            out.emplace_back(std::wstring(item.second, item.second + std::strlen(item.second)),
                             bucket == &exact ? 1 : 0);
        }
    }
    return out.size();
}
}  // namespace


// 单字姓名拼装：把「姓 + 名」当场拼出来（wangzixuan → 王子轩）。
// 词典存不下这种组合（106 姓 × 123 个名用字 × 1~3 字的长度），只能按音节现拼。
// 只在 2~4 个音节、5 个字母以上时出手，短的（li/nihao）留给正常候选。
static const wchar_t* surname_of(const std::string& spelled) {
    for (const auto& item : kSurnames)
        if (spelled == item.syllable) return item.ch;
    return nullptr;
}

static std::vector<const wchar_t*> given_of(const std::string& syllable) {
    std::vector<const wchar_t*> out;
    for (const auto& item : kGivenChars) {
        if (syllable != item.syllable) continue;
        out.push_back(item.ch);
        if (out.size() == 3) break;
    }
    return out;
}

// 定义在文件后半段（拼写分档、词频查询），姓名排位要用到，先声明。
static int spelling_tier(const SegIndex& index, const std::wstring& word, const std::string& code);
static uint32_t freq_of_word(const SegIndex& index, const std::wstring& word);

static void name_candidates(const std::string& code, std::vector<Choice>& result) {
    // 4 个字母起（lina → 李娜），再短就全是常用字了。
    if (code.size() < 4 || code.size() > 15) return;
    const SegIndex& index = seg_index();
    if (!index.ready.load(std::memory_order_acquire)) return;

    // 姓从长到短试（复姓 ouyang/shangguan 优先），剩下的 1~2 个音节当名。
    // 名最多两个字：单姓 + 三字名几乎没有，以前允许三字名时，「haodehaode」拼成「郝德浩德」
    // 压在「好的好的」前面（三音节名会占第一位）。
    // 不能拿整串去 split_syllables：lina 会被切成 lin+a，姓就丢成「林」了。
    const wchar_t* surname = nullptr;
    std::vector<std::vector<const wchar_t*>> pool;
    for (size_t len = std::min<size_t>(6, code.size() - 1); len >= 1; --len) {
        const wchar_t* found = surname_of(code.substr(0, len));
        if (!found) continue;
        const auto given = split_syllables(index, code.substr(len));
        if (given.empty() || given.size() > 2) continue;
        pool.clear();
        bool ok = true;
        for (const auto& syllable : given) {
            auto chars = given_of(syllable);
            if (chars.empty()) { ok = false; break; }
            pool.push_back(std::move(chars));
        }
        if (!ok) continue;
        surname = found;
        break;
    }
    if (!surname || pool.empty()) return;

    std::vector<std::wstring> made;
    std::function<void(size_t, std::wstring)> walk = [&](size_t at, std::wstring acc) {
        if (made.size() >= 6) return;
        if (at == pool.size()) { made.push_back(std::move(acc)); return; }
        const size_t take = std::min<size_t>(2, pool[at].size());
        for (size_t k = 0; k < take; ++k) walk(at + 1, acc + pool[at][k]);
    };
    walk(0, std::wstring(surname));

    // 已经在候选里的就往前提（保留它原来的 index，上屏仍走 Rime），别放过。
    // 三字名（王+子+轩）直接给第一位；两字名（李娜）只排到第二位——「lisi」不该把
    // 「历史」挤下去，名字不该压过常用词。
    // 前面已经有「拼写完全一致、而且够常见」的词时，名字别硬挤到它前面：
    // 聊天栏（liao tian lan，12000）不该被「廖天兰」压掉，工具栏（522）同理。
    // 找到第一个「拼写完全一致的词典词」，名字插在它后面。原来只看前 3 位，
    // 结果 `dingzhizhouqi` 里「定制周期」排在第七，名字照样插到它前面去了。
    size_t strong = 0;
    for (size_t i = 0; i < result.size(); ++i) {
        if (spelling_tier(index, result[i].word, code) == 0 && freq_of_word(index, result[i].word) >= 300) {
            strong = i + 1;
            break;
        }
    }
    // 两字名（陈静/张丽）不往前插：`chenjing` 该出「沉浸」，`zhangli` 该出「站立/张力」，
    // 名字在后面待着就够了。三字名（王子轩）才占第一位——那种整串基本没有别的词。
    long front = pool.size() >= 2 ? long(strong) : long(result.size());
    for (const auto& word : made) {
        auto at = std::find_if(result.begin(), result.end(),
                               [&word](const Choice& c) { return c.word == word; });
        Choice moved{word, {}, -1};
        if (at != result.end()) {
            moved = *at;
            result.erase(at);
        }
        // front 会随插入往后走；两字名是从队尾开始插的，得夹住，别越界。
        if (front > long(result.size())) front = long(result.size());
        result.insert(result.begin() + front++, moved);
    }
    while (result.size() > 90) result.pop_back();
}

// 丢掉的 g 补回去：en/eng、an/ang、in/ing、on/ong 在实际打字里是同一串，
// 少打一个 g 比 n/l 混用常见得多。
static std::string fold_ng(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == 'n' && i + 1 < s.size() && s[i + 1] == 'g') {
            out += 'n';
            ++i;
        } else {
            out += s[i];
        }
    }
    return out;
}

// 键盘上 o 和 i 挨着（wo/wi、guo/giu），打快了会互串。只认这一种字母替换，别的不放宽。
static bool only_o_i_swapped(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    size_t diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i] == b[i]) continue;
        const bool pair = (a[i] == 'o' && b[i] == 'i') || (a[i] == 'i' && b[i] == 'o');
        if (!pair) return false;
        if (++diff > 2) return false;
    }
    return diff > 0;
}

// 这条候选的拼写和用户敲的差多远：
//   0 = 一模一样（lan ↔ 蓝）
//   1 = 只差少打/多打一个 g，或 o/i 相邻键打错（zhengque ↔ zhenque）
//   2 = 其它（模糊音换来的：lan 里的「男 nan」）
// schema 里 n<->l 已经去掉，剩下的平翘舌模糊音仍会带进别的词，靠这个档位压到后面。
static int spelling_tier(const SegIndex& index, const std::wstring& word, const std::string& code) {
    if (!index.ready.load(std::memory_order_acquire)) return 2;
    // 多音字每个读音都看：「会」先登记的是 kuai（会计），只看第一条的话打 hui 时
    // 它被当成「拼写不对」排到几十位后面。取各读音里最好的那一档。
    int tier = 2;
    index.text_index.each(std::wstring_view(word), [&](uint32_t entry) {
        if (tier == 0) return;
        const std::string_view spelled(index.keys.data() + index.key_at[entry], index.key_len[entry]);
        if (spelled == code) { tier = 0; return; }
        const std::string a(spelled), b(code);
        if (fold_ng(a) == fold_ng(b) || only_o_i_swapped(a, b)) tier = 1;
    });
    return tier;
}

// 词条索引里拼写正好等于 spelled 的前几个词（按频次降序，order 已排好）。
static void collect_spelled(const SegIndex& index, const std::string& spelled,
                            std::vector<uint32_t>& out, size_t max_take) {
    auto lo = std::lower_bound(index.order.begin(), index.order.end(), spelled, [&index](uint32_t i, const std::string& v) {
        return std::string_view(index.keys).substr(index.key_at[i], index.key_len[i]) < v;
    });
    for (; lo != index.order.end() && out.size() < max_take; ++lo) {
        const uint32_t entry = *lo;
        const std::string_view key(index.keys.data() + index.key_at[entry], index.key_len[entry]);
        if (key != spelled) break;
        out.push_back(entry);
    }
}

// 用户敲错的几种情况（少一个 g、o/i 相邻键互串）反查出「他本来想打的词」。
// 只在前面几位都不常见时才补——lan 已经有蓝/烂/栏，不该把 lang 的「狼」塞进来。
static std::vector<uint32_t> typo_lookup(const SegIndex& index, const std::string& code) {
    std::vector<std::string> variants;
    for (size_t i = 0; i + 1 < code.size(); ++i)
        if (code[i] == 'n' && code[i + 1] != 'g') {  // 少打了 g
            std::string v = code;
            v.insert(i + 1, 1, 'g');
            variants.push_back(std::move(v));
        }
    for (size_t i = 0; i + 1 < code.size(); ++i)
        if (code[i] == 'n' && code[i + 1] == 'g') {  // 多打了 g
            std::string v = code;
            v.erase(i + 1, 1);
            variants.push_back(std::move(v));
        }
    for (size_t i = 0; i < code.size(); ++i) {  // 键盘上 o 和 i 挨着
        if (code[i] != 'o' && code[i] != 'i') continue;
        std::string v = code;
        v[i] = (code[i] == 'o') ? 'i' : 'o';
        variants.push_back(std::move(v));
    }
    std::sort(variants.begin(), variants.end());
    variants.erase(std::unique(variants.begin(), variants.end()), variants.end());

    std::vector<uint32_t> hits;
    for (const auto& v : variants) {
        if (hits.size() >= 6) break;
        collect_spelled(index, v, hits, 6);
    }
    std::stable_sort(hits.begin(), hits.end(), [&index](uint32_t a, uint32_t b) {
        return index.freq[a] > index.freq[b];
    });
    if (hits.size() > 4) hits.resize(4);
    return hits;
}

// 自造词的可信度：用户一字一字点出来的（combo）无条件信；普通自造词要求
// 「词和拼音」在词典里对得上——模糊音年代学下的「输入男 / shurulan」这种
// 拼音根本不对的条目（男是 nan）不能拿来当候选，否则它会排到「输入栏」旁边。
static bool phrase_ok(const SegIndex& index, const std::string& code, const std::wstring& word, bool combo) {
    if (combo) return true;
    if (!index.ready.load(std::memory_order_acquire)) return true;  // 索引还没建好，先放行
    // 多音字的每个读音都算（会 hui / 会 kuai），对上任何一个就信。
    bool ok = false;
    index.text_index.each(std::wstring_view(word), [&](uint32_t entry) {
        if (ok) return;
        const std::string_view spelled(index.keys.data() + index.key_at[entry], index.key_len[entry]);
        if (spelled == code) { ok = true; return; }
        // 简拼也算数：用户打「w」选了「我」、打「haish」选了「还是」，这些词表条目是
        // 真学来的，不能用「拼写必须完全一致」把它们一棍子打死。
        const auto syllables = split_syllables(index, std::string(spelled));
        if (syllables.empty()) return;
        std::string spaced;
        for (const auto& syllable : syllables) {
            if (!spaced.empty()) spaced += ' ';
            spaced += syllable;
        }
        ok = abbreviated(spaced, code);
    });
    return ok;
}

static uint32_t freq_of_word(const SegIndex& index, const std::wstring& word) {
    if (!index.ready.load(std::memory_order_acquire)) return 0;
    // 多音字取最常用的那个读音的频次（会 hui 20 万，会 kuai 才 44）。
    uint32_t best = 0;
    index.text_index.each(std::wstring_view(word), [&](uint32_t entry) { best = std::max(best, index.freq[entry]); });
    return best;
}

// 用户一字一字自己选出来的组合（张 + 祈 + 雪）：给第一位。
// 只在「每个字都是他亲手点的」时才标 combo（见 tsf::commit），这里只管排位。
static void promote_combo(const std::string& code, size_t syllables, std::vector<Choice>& result) {
    const SegIndex& index = seg_index();
    const Phrase* combo = nullptr;
    for (const auto& phrase : g_phrases) {
        if (!phrase.combo || phrase.code != code) continue;
        (void)index;
        if (!combo || phrase.weight > combo->weight) combo = &phrase;
    }
    if (!combo || coverage_of(combo->word, syllables) < 0.999) return;
    auto at = std::find_if(result.begin(), result.end(),
                           [&combo](const Choice& choice) { return choice.word == combo->word; });
    Choice picked{combo->word, {}, -1};
    if (at != result.end()) {
        picked = std::move(*at);
        result.erase(at);
    }
    result.insert(result.begin(), std::move(picked));
}

// 打全了一个整词（「床前明月光」「扫地机器人」「状态栏」）：Rime 的句子合成经常把它拆成
// 几个更常见的小词（床|签名|月光），整词反而排不到第一。这里按整串拼写回查一次词典，
// 命中的高权重词直接提到首位——既然一个字不差地打全了，本来就该出它。
static void promote_dict_phrase(const std::string& code, size_t syllables, std::vector<Choice>& result) {
    const SegIndex& index = seg_index();
    if (!index.ready.load(std::memory_order_acquire) || result.size() < 2) return;
    // 先看长词表（拼写 > 12 字母，诗句基本都是这一档），再看分段索引里的短词。
    std::wstring word;
    const auto long_hit = index.long_words.find(code);
    // 长词表是按「完整拼写」建的索引，命中即等价于整串打全了，不必再拿字数去核对
    // 音节数（`syllable_count` 是按元音段数的，ying / yue 这种会少数一个）。
    if (long_hit != index.long_words.end() && long_hit->second.second >= 5000) {
        word = long_hit->second.first;
    } else {
        std::vector<uint32_t> hits;
        collect_spelled(index, code, hits, 8);
        uint32_t best = 0;
        for (const uint32_t entry : hits) {
            if (index.word_len[entry] != syllables) continue;   // 字数对不上音节数，就不是整词命中
            if (index.freq[entry] < 5000) continue;             // 低频词不抢位，免得盖掉更常见的整句
            if (!best || index.freq[entry] > index.freq[best]) best = entry;
        }
        if (!best) return;
        word.assign(index.words.data() + index.word_at[best], index.word_len[best]);
    }
    if (std::getenv("OPENIME_DEBUG_PROMOTE"))
        std::fprintf(stderr, "  [promote?] code=%s syllables=%zu word_len=%zu\n", code.c_str(), syllables,
                     word.size());
    auto at = std::find_if(result.begin(), result.end(),
                           [&word](const Choice& choice) { return choice.word == word; });
    if (at == result.begin()) return;
    Choice picked{word, {}, -1};
    if (at != result.end()) {
        picked = std::move(*at);
        result.erase(at);
    }
    result.insert(result.begin(), std::move(picked));
}

// 把英文缩写并进候选：3 字母以上的精确命中插到最前（api/cpu/json），
// 更短的和前缀匹配一律垫在后面，免得跟「爱/为/过」这些拼音抢位。
static void merge_latin(const std::string& code, std::vector<Choice>& result) {
    std::vector<std::pair<std::wstring, int>> found;
    if (!latin_lookup(code, found)) return;
    auto has = [&result](const std::wstring& word) {
        return std::any_of(result.begin(), result.end(),
                           [&word](const Choice& choice) { return choice.word == word; });
    };
    long front = 0;
    for (const auto& item : found) {
        if (has(item.first)) continue;
        if (item.second == 1 && code.size() >= 3) {
            result.insert(result.begin() + front, Choice{item.first, {}, -1});
            ++front;
        } else {
            result.push_back({item.first, {}, -1});
        }
    }
    while (result.size() > 90) result.pop_back();
}

static std::vector<Choice> build_candidates(const std::string& raw, bool personalized, bool complete, bool* truncated) {
    if (truncated) *truncated = false;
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
    const bool single = code.size() == 1 || pinyin_syllables(code) == 1;
    const auto too_long = [single](const Choice& candidate) {
        if (!single || candidate.word.size() <= 1) return false;
        return candidate.word.size() != 2 || candidate.word[0] < 0xd800 || candidate.word[0] > 0xdbff
            || candidate.word[1] < 0xdc00 || candidate.word[1] > 0xdfff;
    };
    const HKEY key = personalized ? frequency_key() : nullptr;
    // complete=false 是打字时的快速路径：Rime 只算第一页（kRimePage 条），翻页时
    // 调用方再用 candidates() 取满。前几页的排序只看到前 20 条 Rime 候选。
    bool more = false;
    auto rich = complete ? rime_choices(code) : rime_choices(code, kRimePage, &more);
    if (truncated) *truncated = more;
    std::erase_if(rich, too_long);
    refresh_phrases();
    if (!rich.empty()) {
        auto present = [&result](const std::wstring& word) {
            return std::any_of(result.begin(), result.end(),
                [&word](const Choice& choice) { return choice.word == word; });
        };
        const size_t syllables = syllable_count(code);
        // 契合度优先：整串都吃掉的候选排在只吃掉一半的前面。Rime 会把
        // 「我是」这种只覆盖前半截的候选放第一位（woshiyishi），那是错的。
        std::vector<Choice> whole, partial;
        for (auto& choice : rich) {
            if (present(choice.word)) continue;
            if (coverage_of(choice.word, syllables) >= 0.999) whole.push_back(std::move(choice));
            else partial.push_back(std::move(choice));
        }
        std::stable_sort(partial.begin(), partial.end(), [&syllables](const Choice& a, const Choice& b) {
            return coverage_of(a.word, syllables) > coverage_of(b.word, syllables);
        });
        // 1) 吃完整串的原生候选，按 Rime 自己的顺序：第一首选仍然是最正常的那个。
        //    但先按「拼写差多远」分三档铺开：完全一致 → 少一个 g / o+i 打错 → 其余。
        //    这样 lan 里模糊音换来的「男(nan)」不会挤在真正读 lan 的「蓝」前面。
        const SegIndex& spelling = seg_index();
        size_t typo_rows = 0;   // 纠错换上来的行（zhenque → 正确）：有它们时整句模型不插队
        uint32_t known = 0;     // 拼写完全对得上（或只差 g / o+i）的候选里最高的词频
        {
            std::vector<Choice> tiers[3];
            for (auto& choice : whole) tiers[spelling_tier(spelling, choice.word, code)].push_back(std::move(choice));

            // 前面几位都不常见，说明这一串本来就没词，多半是少打了一个 g 或者 o/i 打反了：
            // 这时把「本来想打的高频词」搬到最前面（zhenque → 正确、penyou → 朋友）。
            for (int t = 0; t < 2; ++t)
                for (const auto& choice : tiers[t]) known = std::max(known, freq_of_word(spelling, choice.word));
            if (known < 1000) {
                for (const uint32_t entry : typo_lookup(spelling, code)) {
                    if (spelling.freq[entry] < 300) break;
                    const std::wstring word(spelling.words.data() + spelling.word_at[entry], spelling.word_len[entry]);
                    if (std::any_of(result.begin(), result.end(), [&word](const Choice& c) { return c.word == word; })) continue;
                    if (result.size() >= 90) break;
                    result.push_back(Choice{word, {}, -1});
                    ++typo_rows;
                }
            }
            for (auto& group : tiers) {
                for (auto& choice : group) {
                    result.push_back(std::move(choice));
                    if (result.size() == 90) break;
                }
            }
        }
        // 2) 记忆里权重最高的整串词，固定插到第 3 位；已在候选里的挪过去，
        //    保留 rime 的 index，上屏仍走 rime_resolve。
        const Phrase* best = nullptr;
        for (const auto& phrase : g_phrases) {
            if (phrase.code != code) continue;
            if (!phrase_ok(spelling, code, phrase.word, phrase.combo)) continue;
            if (!best || phrase.weight > best->weight) best = &phrase;
        }
        // 分段凑出来的记忆词（字数撑不满音节）根本不摆出来：它就是用户抱怨的
        // 「woshiyishi 第一个是我是」那种东西。
        if (best && coverage_of(best->word, syllables) >= 0.999) {
            auto at = std::find_if(result.begin(), result.end(),
                [&best](const Choice& choice) { return choice.word == best->word; });
            const size_t pos = at == result.end() ? result.size() : size_t(at - result.begin());
            if (pos >= 3) {
                // 已经在 1、2 位说明它本来就是原生首选，别动。
                Choice learned{best->word, {}, -1};
                if (at != result.end()) learned = std::move(*at), result.erase(at);
                const size_t slot = std::min<size_t>(2, result.size());
                result.insert(result.begin() + static_cast<long>(slot), std::move(learned));
            }
        }
        // 长句子：第二个候选试试「分段凑」——最长词条优先地自己拼一句。
        // Rime 的整句转换是第一，这个是备胎，短输入（< 4 音节）不插队。
        // 顺手把词条索引热起来：短输入时后台建，真打长句子时已经就位。
        (void)seg_index();
        if (syllables >= 4) {
            // 第二个候选起放「自己拼出来的句子」：不是一条，是 N-best 里的前三条，
            // 让下面的重排有得挑（贪心那条常常不是最像人话的）。
            const auto paths = nbest_segments(seg_index(), code, 4);
            // 只认搜索出来的第一名。后面几名是 N-best 为了分数换掉的同音字
            // （进天天其不错 / 这个问提怎么解决），看着像句子，其实不成立。
            // 第一名要是已经跟 Rime 的预览撞了，就什么都不插——别拿第二名凑数。
            const SegIndex& index = seg_index();
            if (const char* nb = std::getenv("OPENIME_DEBUG_NBEST")) {
                std::fprintf(stderr, "  [idx] ready=%d entries=%zu syllables=%zu keys=%zu words=%zu text=%zu build=%.0fms\n",
                             int(index.ready.load()), index.freq.size(), index.syllables.size(),
                             index.keys.size(), index.words.size() * sizeof(wchar_t), index.text_index.size(),
                             index.build_ms);
                (void)nb;
                for (size_t q = 0; q < paths.size(); ++q)
                    std::fprintf(stderr, "  [nbest] %zu %s score=%.2f single=%.2f\n", q + 1,
                                 narrow(paths[q].text).c_str(), paths[q].score,
                                 score_text(index, paths[q].text).single_ratio);
            }
            if (!paths.empty() && !present(paths.front().text) &&
                paths.front().weakest >= kSegmentMinWordFreq &&
                score_text(index, paths.front().text).single_ratio <= 0.5) {
                const long slot = std::min<long>(1, static_cast<long>(result.size()));
                result.insert(result.begin() + slot, Choice{paths.front().text, {}, -1});
            }
        }
        // 2.5) 整句重排：前几条「整句」候选 + 分段凑那一条，按手写特征挑最像人话的。
        //      只在分数明显更高时顶掉第 1 位（阈值 0.12），否则维持 Rime 的原生顺序。
        if (const char* dbg_env = std::getenv("OPENIME_DEBUG_RERANK")) {
            (void)dbg_env;
            std::fprintf(stderr, "  [rerank:enter] code=%s syllables=%zu size=%zu\n", code.c_str(), syllables, result.size());
        }
        if (syllables >= 4 && result.size() >= 2) {
            const SegIndex& index = seg_index();
            if (index.ready.load(std::memory_order_acquire) && !index.text_index.empty()) {
                // 第 1 位钉住：Rime 的整句预览（index == -1）是它自己 LM 算出来的读法，
                // 我们的手写特征比不过它——实测「我试一试」被「我是意识」以 1.20 分差顶掉，
                // 那是错的方向。所以只在预览之后的候选里重排，顶多挪到第 2。
                // 第 1 位钉死：Rime 的整句预览是它自己 LM 算的读法，我们的手写特征
                // 在「zh/zi」这类同音上分不清（实测「我试一试」0.9 输给「我是意识」1.0，
                // 「我市中国人」0.34 又输给「我是中国人」1.45，两个方向都出现），
                // 所以只在预览之后重排，顶多挪到第 2 位——用户抱怨的正是第 1 位被换掉。
                const size_t fixed = (!result.empty() && result[0].index < 0) ? 1 : 0;
                const size_t span = std::min<size_t>(fixed + 4, result.size());
                if (span >= fixed + 2) {
                    double best_score = 0.0, head_score = 0.0;
                    size_t best_at = fixed;
                    for (size_t i = fixed; i < span; ++i) {
                        if (coverage_of(result[i].word, syllables) < 0.999) continue;
                        const double score =
                            rerank_score(index, result[i].word, g_prev_word, g_last_word, result[i].index);
                        if (i == fixed) head_score = score;
                        if (const char* debug_rerank = std::getenv("OPENIME_DEBUG_RERANK")) {
                            (void)debug_rerank;
                            const TextScore text = score_text(index, result[i].word);
                            std::fprintf(stderr, "  [rank] %s idx=%d score=%.3f multi=%.2f logf=%.2f single=%.2f\n",
                                         narrow(result[i].word).c_str(), result[i].index, score, text.multi_ratio,
                                         text.mean_logfreq, text.single_ratio);
                        }
                        if (score > best_score) {
                            best_score = score;
                            best_at = i;
                        }
                    }
                    if (best_at > fixed && best_score - head_score >= rerank_margin) {
                        Choice picked = std::move(result[best_at]);
                        result.erase(result.begin() + long(best_at));
                        result.insert(result.begin() + long(fixed), std::move(picked));
                    }
                }
            }
        }
        // 3) 字级语言模型的整句首选：词图束搜索（lm_decode），结果放第 1 位。
        //    评测比原来的首选好得多（212 → 239 / 312）。短输入（< 4 音节）交给 Rime 和词频，模型不插手。纠错行在场时不动——那时
        //    拼音本身就不对，模型只会把错拼音硬凑成一句。自造词、组合等后面还会再顶到它前面。
        if (typo_rows == 0 && lm_settings().on && syllables >= lm_settings().min_syllables) {
            const std::wstring sentence = lm_decode(seg_index(), code);
            if (!sentence.empty()) {
                auto at = std::find_if(result.begin(), result.end(),
                    [&sentence](const Choice& choice) { return choice.word == sentence; });
                Choice row{sentence, {}, -1};
                if (at != result.end()) row = std::move(*at), result.erase(at);
                result.insert(result.begin(), std::move(row));
            }
        }
        // 4) 第 4 位起按上文搭配重排（三元优先，退到二元）：上一次上屏的词能接上谁，谁往前。
        const std::wstring prev1 = g_last_word;
        const std::wstring prev2 = g_prev_word;
        if (!prev1.empty() && result.size() > 3) {
            std::stable_sort(result.begin() + 3, result.end(), [&prev1, &prev2](const Choice& a, const Choice& b) {
                return context_score(prev2, prev1, a.word) > context_score(prev2, prev1, b.word);
            });
        }
        // 4) 其余自造词按权重补在后面（只收吃完整串的）。
        std::vector<std::pair<double, const Phrase*>> hits;
        for (const auto& phrase : g_phrases) {
            if (phrase.code != code) continue;
            // 基础词表的普通条目不进"置顶"这一档：以前它和自造词一视同仁，
            // anjian 永远是「案件」、beijing 永远是「北京」，Rime 的排序被整表压掉。
            // 它们只通过上面第 2 步（排得太后的提到第 3 位）起作用。
            if (phrase.base && phrase.weight < kBasePinWeight) continue;
            // 编码完全对上的自造词不再拿字数去卡：用户自己写的词表里，
            // 「测试词表 / niceshi」这种词和拼音音节数本来就对不齐。
            hits.emplace_back(-phrase.weight, &phrase);
        }
        std::stable_sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        // 自造词吃满了整串就排在最前：用户亲手加的词比模型的整句猜测可靠。
        // 已经在候选里的也要搬过来、一起排：以前它被跳过，结果同一串下权重低的自造词
        // （贾怡霞 101）置顶，权重高的那条（加一下 103）反而因为 Rime 也给了它而排在后面。
        size_t slot = 0;
        for (const auto& hit : hits) {
            const auto at = std::find_if(result.begin() + static_cast<long>(slot), result.end(),
                [&hit](const Choice& choice) { return choice.word == hit.second->word; });
            if (at != result.end()) result.erase(at);
            else if (present(hit.second->word)) continue;   // 已经搬到前面了（同词多条）
            // 先算好标记再自增：以前写在同一条调用里，slot 读写的先后由编译器决定（clang 报 -Wunsequenced）。
            const int marker = -100 - static_cast<int>(slot);
            result.insert(result.begin() + static_cast<long>(slot), {hit.second->word, {}, marker});
            ++slot;
            if (result.size() == 90) break;
        }
        // 5) 只吃掉一半拼音的候选：按契合度从高到低，最后才是它们。
        for (auto& choice : partial) {
            if (present(choice.word)) continue;
            result.push_back(std::move(choice));
            if (result.size() == 90) break;
        }
        // 6) 前缀补全 / 错一个字母：排在最后，不再抢第一。
        std::vector<std::pair<double, std::wstring>> completions;
        // 错一个字母（wocao ↔ woyao）：这一串本身就有常见词（卧槽）时只能垫底，
        // 以前它和前缀补全一起插在最前，打 wocao 首位就成了「我要」。
        // 本身没词（nihap → 你好）才当打错了、照旧提到前面。
        std::vector<std::wstring> typos;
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
            const bool typo = code.size() >= 3 && one_typo(code, full);
            if (!completion && !typo) continue;
            if (!completion && known >= 1000) {
                typos.push_back(entry.word);
                continue;
            }
            completions.emplace_back(-(entry.frequency + 22.0 * std::log1p(frequency(key, entry.word))), entry.word);
        }
        std::sort(completions.begin(), completions.end());
        // 补全要比 rime 的整句猜测更靠前：打 niha 时用户要的是「你好」，
        // 不是把 ni+ha 硬拼成一句「你哈」。所以这一段插在开头而不是追加。
        std::vector<Choice> head;
        for (const auto& completion : completions) {
            // 已经在 rime 行里出现的也要提到前面来（打 nihap 时 rime 把「你好」
            // 排在「你哈珀」后面），所以是搬过来而不是丢掉。
            const auto seen = std::find_if(head.begin(), head.end(),
                [&](const Choice& choice) { return choice.word == completion.second; });
            if (seen != head.end()) continue;
            const auto existing = std::find_if(result.begin(), result.end(),
                [&](const Choice& choice) { return choice.word == completion.second; });
            if (existing != result.end()) {
                head.push_back(*existing);
                result.erase(existing);
            } else {
                head.push_back({completion.second, {}, -1});
            }
            // 每条补全给不同的负数索引：-1 留给 rime 的整句行，其余各走各的，
            // 这样"点哪一行都提交对应文字"和"索引两两不同"同时成立。
            head.back().index = -2 - static_cast<int>(head.size() - 1);
            if (head.size() >= 6) break;
        }
        if (!head.empty()) result.insert(result.begin(), head.begin(), head.end());
        for (const auto& word : typos) {
            if (present(word) || result.size() >= 90) continue;
            result.push_back({word, {}, -1});
        }
        // 7) 自造词里只覆盖前缀的放到最末尾。
        // 以前这里插在最前面，于是学词越攒越多之后，打 nihao 首位冒出来的是
        // 「你好我就饿得」这种整句——用户看到的「词库诡异」就是这么来的。
        // 前缀只是"可能还想要"，排在所有吃得下整串的候选后面才对。
        for (const auto& phrase : g_phrases) {
            if (single) break;
            if (phrase.code.size() <= code.size()) continue;
            if (!phrase.code.starts_with(code)) continue;
            // 前缀必须落在音节边界上：打 qi 不该补出 qiang（墙），
            // 打 nih 才该补出 nihao。以前这里只比字符前缀，单音节输入
            // 会被一堆不相干的词塞满，就是"打个 qi 全是别的词"的来源。
            const auto bounds = syllable_boundaries(phrase.code);
            if (std::find(bounds.begin(), bounds.end(), code.size()) == bounds.end()) continue;
            if (present(phrase.word)) continue;
            // Prefix suggestions should not enter the exact custom phrase tier.
            result.push_back({phrase.word, {}, -1});
            if (result.size() == 90) break;
        }
        merge_latin(code, result);
        name_candidates(code, result);
        promote_dict_phrase(code, syllables, result);   // 打全了的整词先占位
        promote_combo(code, syllables, result);        // 用户亲手拼的组合永远第一
        std::erase_if(result, too_long);
        // 自造词（索引 <= -100）最后再收一次到最前：promote_combo 之后谁也别想
        // 把它们挤下去——用户自己写进词表的词，优先级高于任何自动推断。
        std::stable_partition(result.begin(), result.end(),
            [](const Choice& choice) { return choice.index <= -100; });
        // 最后一律按词面去重：rime 的整句行、补全、组合推断都可能给出同一个词，
        // 留着两行同词同索引会让"点哪一行"变得没法解释。
        std::vector<Choice> deduped;
        deduped.reserve(result.size());
        for (auto& choice : result) {
            bool seen = false;
            for (const auto& kept : deduped)
                if (kept.word == choice.word) { seen = true; break; }
            if (!seen) deduped.push_back(std::move(choice));
        }
        result.swap(deduped);
        // 负数索引逐行重排：这些行都是"直接就是这个词"，各自给一个不同编号，
        // 免得两行同号（点击行与候选就不再一一对应）。
        int next_negative = -1;
        for (auto& choice : result)
            if (choice.index < 0) choice.index = next_negative--;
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
    std::sort(matches.begin(), matches.end());
    for (const auto& match : matches) {
        result.push_back({std::get<2>(match), {}, -1});
        if (result.size() == 90) break;
    }
    merge_latin(code, result);
    name_candidates(code, result);
    promote_dict_phrase(code, syllable_count(code), result);
    promote_combo(code, syllable_count(code), result);
    std::erase_if(result, too_long);
    return result;
}

std::vector<Choice> candidates(const std::string& raw, bool personalized) {
    return build_candidates(raw, personalized, true, nullptr);
}

std::vector<Choice> quick_candidates(const std::string& raw, bool& truncated, bool personalized) {
    return build_candidates(raw, personalized, false, &truncated);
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
    return g_user.size();
}

size_t base_phrases() {
    refresh_phrases();
    return g_base.size();
}

bool reload_user_phrases() {
    g_phrases_loaded = false;
    g_base_loaded = false;
    g_phrases_stamp = {};
    g_base_stamp = {};
    g_phrases.clear();
    g_phrases_checked = 0;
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

namespace {
// 选词上屏时把「这一串键 → 上屏的词」记进用户词表（%LOCALAPPDATA%\OpenIME\phrases.txt）。
// 只调 learn(word) 的话词被记住了却没有键位：下次再打同样的拼音，候选里根本拼不出它，
// 于是「记了等于没记」。这里补上 code，候选合并逻辑会把它按同码置顶。
bool record_phrase(const std::string& code, const std::wstring& word, bool combo) {
    std::string clean;
    for (const char c : code) {
        if (c == ' ' || c == '\'') continue;
        clean.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c));
    }
    if (clean.empty() || clean.size() > 64 || word.empty() || word.size() > 32) return false;
    // 只记「词」，不记整句。旧版本会把宿主里已经残掉的整句（你好我就饿得）也记进来，
    // 下次打同样的码它排在最前面——词库就是这么被用坏的。
    for (const wchar_t ch : word) {
        if (ch < 0x4E00 || ch > 0x9FFF) return false;
    }
    if (word.size() < 2 || word.size() > 6) return false;
    for (size_t unit = 1; unit * 3 <= word.size(); ++unit) {
        if (word.compare(0, unit, word, unit, unit) == 0 && word.compare(0, unit, word, unit * 2, unit) == 0)
            return false;   // 同一片段连着三遍，几乎都是累积出来的垃圾
    }
    if (!combo) {
        const int syllables = pinyin_syllables(clean);
        // 双拼的 code 是按键串，不是拼音，判不了自洽，跳过这道检查。
        if (!shuangpin_enabled()) {
            // 拼不出音节就是打错的键；不过简拼（nh）本来就没有元音，
            // 两个字的短词照样记，长词才当成噪声丢掉。
            if (syllables < 0 && word.size() > 2) return false;
            if (syllables > 0 && static_cast<size_t>(syllables) != word.size()) return false;
        }
    }
    const std::filesystem::path file = phrases_file();
    if (file.empty()) return false;
    // 每个宿主进程各有一份引擎实例，跨进程只能靠命名互斥量串行化读改写。
    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\XiangLocalPinyinPhrases");
    const DWORD wait = mutex ? WaitForSingleObject(mutex, 80) : WAIT_FAILED;
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        if (mutex) CloseHandle(mutex);
        return false;
    }
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    std::vector<Phrase> rows;
    std::vector<std::string> comments;
    {
        std::ifstream input(file, std::ios::binary);
        if (input) {
            const std::string body((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            parse_phrases(body, rows);
            // 注释行是用户自己写的说明，重写整份文件时不能吞掉。
            size_t start = 0;
            while (start <= body.size()) {
                const size_t end = body.find('\n', start);
                const std::string line = trim_ascii(body.substr(start, end == std::string::npos ? std::string::npos : end - start));
                start = (end == std::string::npos) ? body.size() + 1 : end + 1;
                if (!line.empty() && line[0] == '#') comments.push_back(line);
            }
        }
    }
    if (comments.empty()) comments.push_back("# 自造词表：一行一条，词<TAB>全拼编码<TAB>权重（权重可省略）");
    bool updated = false;
    for (auto& row : rows) {
        if (row.word == word && row.code == clean) {
            row.weight = row.weight < 9999.0 ? row.weight + 1.0 : row.weight;
            if (combo && !row.combo) row.combo = true;
            updated = true;
            break;
        }
    }
    // 用户自己拼的组合起点高一点：他拼过一次，下次就该在第一位等着。
    if (!updated) rows.push_back({word, clean, combo ? 400.0 : 101.0, combo});
    // 词表不能无限长：超上限时丢权重最低的，常打的词自然留着。
    constexpr size_t limit = 8000;
    if (rows.size() > limit) {
        std::stable_sort(rows.begin(), rows.end(), [](const Phrase& a, const Phrase& b) { return a.weight > b.weight; });
        rows.resize(limit);
    }
    std::string body;
    for (const auto& comment : comments) {
        body += comment;
        body += '\n';
    }
    for (const auto& row : rows) {
        body += narrow(row.word);
        body += '\t';
        body += row.code;
        body += '\t';
        body += std::to_string(static_cast<long long>(row.weight));
        if (row.combo) {
            body += "\tcombo";
        }
        body += '\n';
    }
    bool written = false;
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    if (output) {
        output.write(body.data(), static_cast<std::streamsize>(body.size()));
        written = static_cast<bool>(output);
    }
    if (written) g_phrases_loaded = false, g_phrases_checked = 0;   // 下一条候选立刻重读
    if (mutex) {
        ReleaseMutex(mutex);
        CloseHandle(mutex);
    }
    return written;
}
}

bool learn(const std::string& code, const std::wstring& word, bool combo) {
    const bool counted = learn(word);
    const bool recorded = record_phrase(code, word, combo);
    return counted || recorded;
}

bool learn(const std::string& code, const std::wstring& word) { return learn(code, word, false); }
}








