// SPDX-License-Identifier: GPL-3.0-or-later
// 命令行自测：CI 里用它证明引擎在 macOS 上能出正确的候选。
//   openime-cli --dump nihao
//   openime-cli --dump caozhangyingfeieryuetian --json

#include "engine.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <unistd.h>

static std::string to_utf8(const std::wstring& wide) {
    std::string out;
    for (wchar_t ch : wide) {
        const unsigned point = static_cast<unsigned>(ch);
        if (point < 0x80) {
            out.push_back(static_cast<char>(point));
        } else if (point < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (point >> 6)));
            out.push_back(static_cast<char>(0x80 | (point & 0x3F)));
        } else if (point < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (point >> 12)));
            out.push_back(static_cast<char>(0x80 | ((point >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (point & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (point >> 18)));
            out.push_back(static_cast<char>(0x80 | ((point >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((point >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (point & 0x3F)));
        }
    }
    return out;
}

int main(int argc, char** argv) {
    std::string code;
    bool dump = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--dump") == 0 && i + 1 < argc) {
            code = argv[++i];
            dump = true;
        } else if (std::strncmp(argv[i], "--", 2) != 0) {
            code = argv[i];
            dump = true;
        }
    }
    if (!dump || code.empty()) {
        std::fprintf(stderr, "usage: openime-cli --dump <pinyin>\n");
        return 2;
    }

    if (const char* data = std::getenv("OPENIME_RIME_DATA")) {
        std::fprintf(stderr, "data: %s\n", data);
    }
    std::fprintf(stderr, "split: %s\n", pinyin::pinyin_split(code).c_str());

    const std::vector<pinyin::Choice> choices = pinyin::candidates(code);
    if (choices.empty()) {
        std::fprintf(stderr, "no candidates (rime 初始化失败？看 OPENIME_RIME_DATA)\n");
        return 3;
    }
    std::fprintf(stderr, "rows: %zu\n", choices.size());
    for (size_t i = 0; i < choices.size(); ++i) {
        const std::string word = to_utf8(choices[i].word);
        const std::string hint = to_utf8(choices[i].hint);
        std::printf("%zu\t%s\t%s\t%d\n", i + 1, word.c_str(), hint.c_str(), choices[i].index);
    }
    return 0;
}
