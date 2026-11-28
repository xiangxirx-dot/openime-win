#pragma once
#include "choice.h"
#include "shuangpin.h"
#include <string>
#include <vector>

namespace pinyin {
// 一整串拼音按音节切开，用撇号分隔（gong'gong'jiao'tong）。
std::string pinyin_split(const std::string& code);

std::vector<Choice> candidates(const std::string& code, bool personalized = true);
// What a row actually commits: segment rows leave the rest of the input
// pending, and the caller feeds that remainder straight back in.
Resolution commit(const std::string& code, const Choice& choice);
bool learn(const std::wstring& word);
// 双拼 is a front end to the same rime dictionary: keys are expanded to full
// pinyin before the engine sees them, so candidates and commits stay in sync.
bool shuangpin_enabled();
Scheme shuangpin_scheme();
bool set_shuangpin_scheme(Scheme scheme);
bool set_shuangpin(bool enabled);
// "" when 双拼 is off, so the panel only shows a hint it can justify.
std::string shuangpin_display(const std::string& code);
// Defaults applied at activation: 简繁 and whether the panel animates.
bool traditional_enabled();
bool set_traditional(bool enabled);
bool animations_enabled();
bool set_animations(bool enabled);
// 用户词表（%LOCALAPPDATA%\\OpenIME\\phrases.txt）：条数与强制重读。
// 文件改动会被自动发现，这两个接口给自检和面板用。
size_t user_phrases();
bool reload_user_phrases();
}
