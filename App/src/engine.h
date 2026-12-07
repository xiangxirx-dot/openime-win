// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "choice.h"
#include "shuangpin.h"
#include <string>
#include <vector>

namespace pinyin {
// 一整串拼音按音节切开，用撇号分隔（gong'gong'jiao'tong）。
std::string pinyin_split(const std::string& code);

// 整串都是合法音节时返回音节数，出现认不出的字母返回 -1（用于判断「词」和「码」是否自洽）。
int pinyin_syllables(const std::string& code);

std::vector<Choice> candidates(const std::string& code, bool personalized = true);
// 打字时用的快速版：Rime 只算第一页候选（每键省约 35 µs）。truncated=true 表示
// 后面还有，用户翻页时应改用 candidates() 取全。
std::vector<Choice> quick_candidates(const std::string& code, bool& truncated, bool personalized = true);
// 上屏后记一次上文搭配（词级 bigram），供下一次候选排序用。
void note_commit(const std::wstring& word);
std::wstring last_word();
size_t context_pairs();
// 上文搭配次数：prev 后面接 word 的次数。
int context_count(const std::wstring& prev, const std::wstring& word);
// 上文打分：见过三元用三元（x8），否则二元次数，都没有给 0。
int context_score(const std::wstring& prev2, const std::wstring& prev1, const std::wstring& word);
size_t context_trigrams();
// What a row actually commits: segment rows leave the rest of the input
// pending, and the caller feeds that remainder straight back in.
Resolution commit(const std::string& code, const Choice& choice);
bool learn(const std::wstring& word);
// 上屏时连同键位一起记：只记词的话，下次同码的候选里拼不出它。
bool learn(const std::string& code, const std::wstring& word);
// 用户一段一段自己拼出来的组合（张+祈+雪）：记成 combo，下次直接给第一位。
bool learn(const std::string& code, const std::wstring& word, bool combo);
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
size_t base_phrases();
std::vector<size_t> syllable_boundaries(const std::string& code);
bool reload_user_phrases();
// 等后台词条索引建好（最多 wait_ms 毫秒），返回是否已就位。只给自检和诊断工具用。
bool lexicon_ready(unsigned wait_ms);
}
