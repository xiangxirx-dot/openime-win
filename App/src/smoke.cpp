// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"

#include <filesystem>
#include "shuangpin.h"
#include "skin_file.h"
#include "version.h"
#include "rime_backend.h"
#include <windows.h>
#include <msctf.h>
#include <wrl/client.h>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

void first(const char* code, std::wstring_view expected, bool personalized = false) {
    const auto result = pinyin::candidates(code, personalized);
    if (result.empty() || result.front().word != expected) throw std::runtime_error(code);
}

namespace {
using Microsoft::WRL::ComPtr;
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void test_rime() {
    // 先把后台词条索引等好：纠错、拼写分档都靠它，不等的话断言测的是降级路径。
    (void)pinyin::candidates("ni", false);
    require(pinyin::lexicon_ready(5000), "lexicon index builds");
    // 少打一个 g（zhen→zheng）要纠回本来想打的高频词，而不是把错拼硬拼成句。
    // 打字快速路径（Rime 只算第一页）：首选必须和取全时一样；后面还有候选时要标出来，
    // 否则翻页键不会去补全。
    for (const char* code : {"nihao", "shijian", "woxiangqubeijing", "zhenque", "erweima", "a"}) {
        bool more = false;
        const auto quick = pinyin::quick_candidates(code, more, false);
        const auto full = pinyin::candidates(code, false);
        require(!quick.empty() && !full.empty() && quick.front().word == full.front().word,
                "quick path keeps the top choice");
    }
    {
        bool more = false;
        (void)pinyin::quick_candidates("shi", more, false);
        require(more, "quick path reports that a busy syllable has more candidates");
    }
    first("zhenque", L"正确");
    first("zhenzai", L"正在");
    first("penyou", L"朋友");
    first("nihao", L"你好");
    first("nh", L"你好");
    first("nihoa", L"你好");
    first("gonggongjiaotong", L"公共交通");
    first("minshengyinhang", L"民生银行");
    first("woxiangqubeijing", L"我想去北京");
    first("shijian", L"时间");
    // common_words.txt 补进词典的日常词：整串打下去应该直接是它，而不是同音拼句。
    first("erweima", L"二维码");
    first("pengyouquan", L"朋友圈");
    first("saoma", L"扫码");
    first("wuxianyijin", L"五险一金");
    for (const char* code : {"w", "wo", "ni", "shi", "qi", "zhang"}) {
        const auto choices = pinyin::candidates(code, false);
        require(!choices.empty(), "single syllable keeps candidates");
        for (const auto& choice : choices) {
            const auto& word = choice.word;
            require(word.size() == 1 || (word.size() == 2 && word[0] >= 0xd800 && word[0] <= 0xdbff
                && word[1] >= 0xdc00 && word[1] <= 0xdfff), "single syllable does not predict longer words");
        }
    }
    const auto original = pinyin::candidates("woquyuanlai", false);
    const auto row = std::find_if(original.begin(), original.end(),
        [](const pinyin::Choice& choice) { return choice.word == L"我去"; });
    require(row != original.end(), "woquyuanlai segment");
    const auto part_repro = pinyin::commit("woquyuanlai", *row);
    require(part_repro.text == L"我去" && part_repro.remainder == "yuanlai", "segment keeps only raw ASCII suffix");
    const auto complete_repro = pinyin::commit("woquyuanlai", original.front());
    require(complete_repro.text == L"我去原来" && complete_repro.remainder.empty(), "full commit does not repeat Chinese or pinyin");
    const auto sentences = pinyin::candidates("woxiangqubeijing", false);
    require(!sentences.empty() && sentences.front().word == L"我想去北京", "sentence candidate first");
    const auto whole = pinyin::commit("woxiangqubeijing", sentences.front());
    require(whole.text == L"我想去北京" && whole.remainder.empty(), "whole sentence commit");
    // Segment rows must hand back what is left instead of silently dropping it.
    bool continued = false;
    for (const auto& choice : sentences) {
        const auto part = pinyin::commit("woxiangqubeijing", choice);
        if (!part.remainder.empty()) {
            require(!part.text.empty(), "partial commit keeps text");
            continued = true;
            break;
        }
    }
    require(continued, "partial segment commit reports a remainder");
    std::string pending = "woxiangqubeijing";
    std::wstring committed;
    const std::pair<std::wstring_view, std::string_view> segments[] = {
        {L"我想", "qubeijing"}, {L"去", "beijing"}, {L"北京", ""}
    };
    for (const auto& [word, remainder] : segments) {
        const auto choices = pinyin::candidates(pending, false);
        const auto segment_row = std::find_if(choices.begin(), choices.end(),
            [word](const pinyin::Choice& choice) { return choice.word == word; });
        require(segment_row != choices.end(), "consecutive segment is selectable");
        const auto selection = pinyin::commit(pending, *segment_row);
        require(selection.text == word && selection.remainder == remainder,
            "consecutive selection keeps only the remaining pinyin");
        committed += selection.text;
        pending = selection.remainder;
    }
    require(committed == L"我想去北京", "consecutive selections commit the full sentence");
    require(!pinyin::candidates("nihao", false).empty(), "hints available");
}

void test_tsf() {
    HMODULE dll = LoadLibraryW(L".\\LocalPinyin.dll");
    require(dll != nullptr, "load TSF DLL");
    const auto unload = reinterpret_cast<decltype(&DllCanUnloadNow)>(
        GetProcAddress(dll, "DllCanUnloadNow"));
    const auto factory_for = reinterpret_cast<decltype(&DllGetClassObject)>(
        GetProcAddress(dll, "DllGetClassObject"));
    require(unload && factory_for && GetProcAddress(dll, "DllRegisterServer")
        && GetProcAddress(dll, "DllUnregisterServer"), "TSF exports");
    const CLSID service = {0xd82db557,0xf1de,0x4fad,{0x9e,0xb9,0xec,0x30,0x0f,0xfc,0x05,0x9a}};
    {
        ComPtr<IClassFactory> factory;
        require(factory_for(service, IID_PPV_ARGS(&factory)) == S_OK, "COM class factory");
        ComPtr<ITfTextInputProcessor> processor;
        require(factory->CreateInstance(nullptr, IID_PPV_ARGS(&processor)) == S_OK, "TSF text processor");
        ComPtr<ITfTextInputProcessorEx> extended;
        require(processor.As(&extended) == S_OK, "extended TSF activation interface");
        ComPtr<ITfKeyEventSink> sink;
        require(processor.As(&sink) == S_OK && unload() == S_FALSE, "TSF key event sink");
        BOOL eaten = TRUE;
        require(sink->OnTestKeyDown(nullptr, 'A', 0, &eaten) == S_OK && !eaten, "null context pass-through");
    }
    require(unload() == S_OK, "COM object cleanup");
    FreeLibrary(dll);
}
}

void test_skin() {
    // 「双形态」判定：两套配色差得明显才算双形态，差几个色号就是单形态。
    // 设置面板（skin_file.h）读原文、引擎（CandidateSkin::dual）读解析后的调色板，
    // 规则必须一致，这里用皮肤原文钉住行为，防止有人把阈值改松。
    const std::string same =
        R"({"light_background": "#1C222D", "dark_background": "#1C222D",)"
        R"( "light_text": "#FFFFFF", "dark_text": "#FFFFFF"})";
    require(!openime::skin_file::dual(same), "identical palettes are single form");
    require(openime::skin_file::gap(same) == 0, "identical palettes have zero gap");

    // 差 10 个色号人眼看不出来，仍然是单形态。
    const std::string slight =
        R"({"light_background": "#101010", "dark_background": "#1A1A1A",)"
        R"( "light_text": "#FFFFFF", "dark_text": "#F0F0F0"})";
    require(!openime::skin_file::dual(slight), "10 level difference stays single form");

    // 薄荷那套实测 227，钉住数字，顺便防止解析跑偏。
    const std::string apart =
        R"({"light_background": "#F8FCFA", "dark_background": "#1C222D",)"
        R"( "light_text": "#1B2838", "dark_text": "#E7EEF8"})";
    require(openime::skin_file::dual(apart), "real palettes are dual form");
    require(openime::skin_file::gap(apart) == 227, "gap matches the mint skin numbers");

    // 三字符颜色也要能解析，否则作者用 #abc 时会被误判成单形态。
    require(openime::skin_file::gap(R"({"light_background": "#fff", "dark_background": "#000"})") == 255,
        "short hex expands");

    // 只有浅色一套时按单形态处理，不抛异常。
    require(!openime::skin_file::dual(R"({"light_background": "#FFFFFF"})"), "missing dark keys stay single form");
}

int main(int argc, char** argv) {
    try {
        // The suite owns its own switch, but a previous run may have left it
        // armed; every full-pinyin assertion below assumes 双拼 is off.
        pinyin::set_shuangpin(false);
        pinyin::set_shuangpin_scheme(pinyin::Scheme::Flypy);
        // 自检必须跑在干净的用户目录上：真实打字学到的词和用户导入的词表都会
        // 改变候选顺序，断言就会随使用历史时好时坏。
        {
            wchar_t base[MAX_PATH]{};
            if (GetTempPathW(MAX_PATH, base)) {
                const std::wstring dir = std::wstring(base) + L"openime-smoke-rime";
                std::error_code ignored;
                std::filesystem::remove_all(dir, ignored);
                _wputenv_s(L"OPENIME_RIME_USER", dir.c_str());
                const std::wstring phrases = dir + L"\\phrases-smoke.txt";
                std::filesystem::remove(phrases, ignored);
                _wputenv_s(L"OPENIME_PHRASES", phrases.c_str());
            }
        }
        if (argc == 3 && std::string_view(argv[1]) == "--dump") {
            // Human readable dump used while tuning candidate order and hints.
            // 等索引建好再出结果：真实打字时它早已就位，第一次调用的降级结果会误导调参。
            (void)pinyin::candidates(argv[2], false);
            if (!pinyin::lexicon_ready(5000)) std::cout << "(warning: lexicon index not ready)\n";
            const auto result = pinyin::candidates(argv[2], false);
            LARGE_INTEGER frequency{}, start{}, stop{};
            QueryPerformanceFrequency(&frequency);
            const ULONGLONG begin = GetTickCount64();
            for (int i = 0; i < 200; ++i) (void)pinyin::candidates(argv[2], false);
            const double per_call = double(GetTickCount64() - begin) / 200.0;
            QueryPerformanceCounter(&start);
            for (int i = 0; i < 50; ++i) (void)pinyin::rime_choices(argv[2]);
            QueryPerformanceCounter(&stop);
            const double choices_us = 1e6 * double(stop.QuadPart - start.QuadPart) / double(frequency.QuadPart) / 50.0;
            const auto preview = pinyin::rime_preview(argv[2], 9);
            QueryPerformanceCounter(&start);
            for (int i = 0; i < 50; ++i) (void)pinyin::rime_preview(argv[2], 9);
            QueryPerformanceCounter(&stop);
            const double preview_us = 1e6 * double(stop.QuadPart - start.QuadPart) / double(frequency.QuadPart) / 50.0;
            // Console output stays UTF-8; wide streams need extra mode setup.
            auto utf8 = [](const std::wstring& text) {
                if (text.empty()) return std::string();
                const int length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
                std::string out(length ? length - 1 : 0, '\0');
                if (length > 1) WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, out.data(), length, nullptr, nullptr);
                return out;
            };
            for (size_t i = 0; i < result.size(); ++i) {
                std::cout << (i + 1) << ' ' << utf8(result[i].word) << "  [" << utf8(result[i].hint)
                          << "]  index=" << result[i].index << '\n';
            }
            std::cout << "get_context " << choices_us << " us | preview " << preview_us << " us | per call "
                      << per_call << " ms\n";
            for (const auto& word : preview) std::cout << "  preview: " << utf8(word) << '\n';
        } else if (argc == 3 && std::string_view(argv[1]) == "--corpus") {
            // 回归语料：每行 `code<TAB>期望的首位候选`，# 开头是注释。
            // 排序规则是一堆补丁摞出来的，这里钉住“哪些输入的首位不许动”。
            // 分段索引是后台建的，没建好时姓名拼装、长词提升都不生效，
            // 第一批用例会拿到半成品结果；先把引擎焐热再开始比对。
            (void)pinyin::candidates("warm", false);
            for (int i = 0; i < 100 && !pinyin::lexicon_ready(0); ++i) Sleep(50);
            std::ifstream file(argv[2], std::ios::binary);
            require(file.good(), "open corpus file");
            auto narrow = [](const std::wstring& text) {
                if (text.empty()) return std::string();
                const int length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
                std::string out(length ? length - 1 : 0, '\0');
                if (length > 1) WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, out.data(), length, nullptr, nullptr);
                return out;
            };
            auto widen = [](const std::string& text) {
                if (text.empty()) return std::wstring();
                const int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
                std::wstring out(length ? length - 1 : 0, L'\0');
                if (length > 1) MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, out.data(), length);
                return out;
            };
            std::string line;
            size_t total = 0, ok = 0;
            std::vector<std::string> failures;
            while (std::getline(file, line)) {
                // 文件是 CRLF；用 write_text 生成时可能留下双写回车，一次删干净。
                while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
                if (line.empty() || line[0] == '#') continue;
                const size_t tab = line.find('\t');
                if (tab == std::string::npos) continue;
                const std::string code = line.substr(0, tab);
                const std::wstring want = widen(line.substr(tab + 1));
                const auto got = pinyin::candidates(code, false);
                ++total;
                const std::wstring top = got.empty() ? std::wstring() : got.front().word;
                if (top == want) {
                    ++ok;
                } else {
                    failures.push_back(code + "  期望 " + narrow(want) + "  实际 " + narrow(top));
                }
            }
            for (const auto& item : failures) std::cout << "FAIL " << item << '\n';
            const double rate = total ? 100.0 * double(ok) / double(total) : 0.0;
            std::cout << "corpus " << ok << '/' << total << " ok (" << rate << "%)\n";
            require(rate >= 95.0, "corpus accuracy at or above 95%");
        } else if (argc == 3 && std::string_view(argv[1]) == "--trad") {
        } else if (argc == 3 && std::string_view(argv[1]) == "--trad") {
            // Exercised by hand while wiring the simplifier filter: the whole
            // point is that the switch flips the visible output.
            require(pinyin::rime_set_option("traditional", true), "set traditional option");
            auto list = pinyin::candidates(argv[2], false);
            for (size_t i = 0; i < list.size() && i < 9; ++i) {
                const int length = WideCharToMultiByte(CP_UTF8, 0, list[i].word.c_str(), -1, nullptr, 0, nullptr, nullptr);
                std::string out(length ? length - 1 : 0, '\0');
                if (length > 1)
                    WideCharToMultiByte(CP_UTF8, 0, list[i].word.c_str(), -1, out.data(), length, nullptr, nullptr);
                std::cout << (i + 1) << ' ' << out << "  index=" << list[i].index << '\n';
            }
            pinyin::rime_set_option("traditional", false);
        } else if (argc == 2 && std::string_view(argv[1]) == "--rime") {
            test_rime();
        } else if (argc == 2 && std::string_view(argv[1]) == "--tsf") {
            test_tsf();
        } else if (argc == 2 && std::string_view(argv[1]) == "--learn") {
            require(pinyin::learn(L"事件"), "write test word frequency");
        } else if (argc == 2 && std::string_view(argv[1]) == "--verify-learning") {
            first("shijian", L"事件", true);
        } else {
            test_skin();
            first("nihao", L"你好");
            first("nh", L"你好");
            first("zhongg", L"中国");
            first("niha", L"你好");
            first("nihoa", L"你好");
            first("nihap", L"你好");
            first("nihhao", L"你好");
            first("shijian", L"时间");
    const auto original = pinyin::candidates("woquyuanlai", false);
    const auto row = std::find_if(original.begin(), original.end(),
        [](const pinyin::Choice& choice) { return choice.word == L"我去"; });
    require(row != original.end(), "woquyuanlai segment");
    const auto part_repro = pinyin::commit("woquyuanlai", *row);
    require(part_repro.text == L"我去" && part_repro.remainder == "yuanlai", "segment keeps only raw ASCII suffix");
    const auto complete_repro = pinyin::commit("woquyuanlai", original.front());
    require(complete_repro.text == L"我去原来" && complete_repro.remainder.empty(), "full commit does not repeat Chinese or pinyin");
            if (!pinyin::candidates("").empty() || !pinyin::candidates("123").empty()
                || !pinyin::candidates(std::string(33, 'a')).empty())
                throw std::runtime_error("invalid input");
            // Fuzzy spelling comes from the schema algebra: zongguo has to
            // reach 中国 without the user typing the retroflex.
            const auto fuzzy = pinyin::candidates("zongguo", false);
            require(!fuzzy.empty() && fuzzy.front().word == L"\u4e2d\u56fd", "fuzzy z/zh");
            // The traditional switch has to flip the visible text, not just
            // the option value.
            require(pinyin::rime_set_option("traditional", true), "set traditional");
            const auto traditional = pinyin::candidates("zhongguo", false);
            require(!traditional.empty() && traditional.front().word == L"\u4e2d\u570b",
                "traditional output");
            pinyin::rime_set_option("traditional", false);
            const auto simplified = pinyin::candidates("zhongguo", false);
            require(!simplified.empty() && simplified.front().word == L"\u4e2d\u56fd",
                "simplified output");
            // 双拼 expansion has to be exactly right: every key pair is a
            // syllable, and a wrong table silently types the wrong words.
            require(pinyin::shuangpin("nihc") == "nihao", "shuangpin ni hao");
            require(pinyin::shuangpin("vsgo") == "zhongguo", "shuangpin zhong guo");
            require(pinyin::shuangpin("ulpb") == "shuangpin", "shuangpin shuang pin");
            require(pinyin::shuangpin("uurufa") == "shurufa", "shuangpin shu ru fa");
            require(pinyin::shuangpin("ad") == "ai", "shuangpin zero initial ai");
            require(pinyin::shuangpin("xian") == "xian", "shuangpin plain syllable");
            require(pinyin::shuangpin("xiaj") == "xi'an", "shuangpin apostrophe");
            // 自然码: 好 is h+k, 双 is sh+uang on d, 拼 is p+in on n.
            require(pinyin::shuangpin("nihk", pinyin::Scheme::Ziran) == "nihao", "ziran ni hao");
            require(pinyin::shuangpin("vsgo", pinyin::Scheme::Ziran) == "zhongguo", "ziran zhong guo");
            require(pinyin::shuangpin("udpn", pinyin::Scheme::Ziran) == "shuangpin", "ziran shuang pin");
            require(pinyin::shuangpin("yy", pinyin::Scheme::Ziran) == "ying", "ziran ing on y");
            // 微软双拼 moves ing to ";", which is the only key map difference.
            require(pinyin::shuangpin("nihk", pinyin::Scheme::Mspy) == "nihao", "mspy ni hao");
            require(pinyin::shuangpin("udpn", pinyin::Scheme::Mspy) == "shuangpin", "mspy shuang pin");
            require(pinyin::shuangpin("y;", pinyin::Scheme::Mspy) == "ying", "mspy ing on semicolon");
            require(pinyin::shuangpin("ol", pinyin::Scheme::Mspy) == "ai", "mspy virtual o");
            // End to end: the keys have to reach the same dictionary the full
            // pinyin path uses, or 双拼 is just a different way of being wrong.
            pinyin::set_shuangpin(false);
            const auto full_path = pinyin::candidates("shuangpin", false);
            pinyin::set_shuangpin(true);
            const auto keys_path = pinyin::candidates("ulpb", false);
            require(!keys_path.empty() && keys_path.front().word == L"\u53cc\u62fc",
                "shuangpin end to end");

            // 编码显示：一串拼音按音节切开、撇号分隔，这是写进文档的那行字。
            require(pinyin::pinyin_split("gonggongjiaotong") == "gong'gong'jiao'tong",
                "split gonggongjiaotong");
            require(pinyin::pinyin_split("nihao") == "ni'hao", "split nihao");
            require(pinyin::pinyin_split("shurufaceshi") == "shu'ru'fa'ce'shi", "split shurufaceshi");
            require(pinyin::pinyin_split("xian") == "xian", "split xian");
            require(pinyin::pinyin_split("") .empty(), "split empty");
            require(!full_path.empty() && full_path.front().word == keys_path.front().word,
                "shuangpin equals full pinyin");
            pinyin::set_shuangpin(false);
            // Paging only works if one keystroke yields more rows than a page
            // holds, and every row keeps a distinct global index so the row you
            // click is the row rime resolves.
            // 用户词表：写一份临时词表，确认自造词排在 rime 候选之前，
            // 并且前缀输入也能命中（"ziz" 应该给出「自造词」）。
            {
                wchar_t temp[MAX_PATH]{};
                GetTempPathW(MAX_PATH, temp);
                const std::wstring path = std::wstring(temp) + L"openime-phrases-smoke.txt";
                {
                    std::ofstream out(path, std::ios::binary);
                    out << "# \u6d4b\u8bd5\u7528\u7684\u4e34\u65f6\u8bcd\u8868\n";
                    out << "\u6d4b\u8bd5\u8bcd\u8868\tniceshi\t500\n";
                    out << "\u81ea\u9020\u8bcd\tzizao\t300\n";
                    out << "\n";
                }
                SetEnvironmentVariableW(L"OPENIME_PHRASES", path.c_str());
                pinyin::reload_user_phrases();
                require(pinyin::user_phrases() == 2, "user phrase count");
                const auto exact = pinyin::candidates("niceshi", false);
                require(!exact.empty() && exact.front().word == L"\u6d4b\u8bd5\u8bcd\u8868",
                    "user phrase wins exact code");
                const auto prefix = pinyin::candidates("ziz", false);
                require(!prefix.empty() && prefix.front().word == L"\u81ea\u9020\u8bcd",
                    "user phrase by prefix");
                DeleteFileW(path.c_str());
                // 不能清空变量：清空会回落到真实用户词表（用户自己那四百多条）。
                const std::wstring gone = std::wstring(temp) + L"openime-phrases-gone.txt";
                DeleteFileW(gone.c_str());
                SetEnvironmentVariableW(L"OPENIME_PHRASES", gone.c_str());
                pinyin::reload_user_phrases();
                require(pinyin::user_phrases() == 0, "user phrase table released");
            }
            const auto long_run = pinyin::candidates("gonggongjiaotong");
            require(long_run.size() > 9, "multi-page candidate list");
            for (size_t i = 0; i < long_run.size(); ++i)
                for (size_t j = i + 1; j < long_run.size(); ++j)
                    require(long_run[i].index != long_run[j].index, "distinct candidate indices");
        }
        std::cout << "PASS\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}




