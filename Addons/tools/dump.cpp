// 诊断用：直接打印真实词表（%LOCALAPPDATA%\OpenIME\phrases.txt）下的候选顺序。
// 与 smoke.exe --dump 的区别是不改 OPENIME_PHRASES，看到的就是输入法当前用的那份。
#include "../../App/src/engine.h"

#include <windows.h>

#include <cstdio>
#include <string>

static std::string narrow(const std::wstring& text) {
    std::string out;
    for (const wchar_t ch : text) {
        if (ch < 0x80) {
            out.push_back(static_cast<char>(ch));
            continue;
        }
        char buffer[4]{};
        const int size = WideCharToMultiByte(CP_UTF8, 0, &ch, 1, buffer, 4, nullptr, nullptr);
        out.append(buffer, size > 0 ? size : 0);
    }
    return out;
}

int main(int argc, char** argv) {
    // 先等后台词条索引建好：第一次调用拿到的是降级结果（没有纠错），会误导判断。
    if (argc > 1) {
        (void)pinyin::candidates(argv[1]);
        if (!pinyin::lexicon_ready(5000)) std::printf("(warning: lexicon index not ready)\n");
    }
    for (int i = 1; i < argc; ++i) {
        const std::string code = argv[i];
        const auto rows = pinyin::candidates(code);
        std::printf("%s -> %zu\n", code.c_str(), rows.size());
        int shown = 0;
        for (const auto& row : rows) {
            std::printf("   [%3d] %s\n", row.index, narrow(row.word).c_str());
            if (++shown >= 12) break;
        }
    }
    return 0;
}
