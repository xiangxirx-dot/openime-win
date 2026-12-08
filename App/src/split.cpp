// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"

#include <algorithm>
#include <array>
#include <string_view>

namespace pinyin {
namespace {

// 普通话全部无声调音节。贪心最长匹配就够了：拼音不存在「短音节后面还能接
// 出更长音节」的写法，所以从左边每次吃掉最长的那个一定是唯一解。
constexpr std::string_view kSyllables[] = {
    "a", "ai", "an", "ang", "ao", "ba", "bai", "ban",
    "bang", "bao", "bei", "ben", "beng", "bi", "bian", "biao",
    "bie", "bin", "bing", "bo", "bu", "ca", "cai", "can",
    "cang", "cao", "ce", "cen", "ceng", "cha", "chai", "chan",
    "chang", "chao", "che", "chen", "cheng", "chi", "chong", "chou",
    "chu", "chua", "chuai", "chuan", "chuang", "chui", "chun", "chuo",
    "ci", "cong", "cou", "cu", "cuan", "cui", "cun", "cuo",
    "da", "dai", "dan", "dang", "dao", "de", "dei", "den",
    "deng", "di", "dia", "dian", "diao", "die", "ding", "diu",
    "dong", "dou", "du", "duan", "dui", "dun", "duo", "e",
    "ei", "en", "eng", "er", "fa", "fan", "fang", "fei",
    "fen", "feng", "fo", "fou", "fu", "ga", "gai", "gan",
    "gang", "gao", "ge", "gei", "gen", "geng", "gong", "gou",
    "gu", "gua", "guai", "guan", "guang", "gui", "gun", "guo",
    "ha", "hai", "han", "hang", "hao", "he", "hei", "hen",
    "heng", "hong", "hou", "hu", "hua", "huai", "huan", "huang",
    "hui", "hun", "huo", "ji", "jia", "jian", "jiang", "jiao",
    "jie", "jin", "jing", "jiong", "jiu", "ju", "juan", "jue",
    "jun", "ka", "kai", "kan", "kang", "kao", "ke", "kei",
    "ken", "keng", "kong", "kou", "ku", "kua", "kuai", "kuan",
    "kuang", "kui", "kun", "kuo", "la", "lai", "lan", "lang",
    "lao", "le", "lei", "leng", "li", "lia", "lian", "liang",
    "liao", "lie", "lin", "ling", "liu", "lo", "long", "lou",
    "lu", "luan", "lun", "luo", "lv", "lve", "ma", "mai",
    "man", "mang", "mao", "me", "mei", "men", "meng", "mi",
    "mian", "miao", "mie", "min", "ming", "miu", "mo", "mou",
    "mu", "na", "nai", "nan", "nang", "nao", "ne", "nei",
    "nen", "neng", "ni", "nian", "niang", "niao", "nie", "nin",
    "ning", "niu", "nong", "nou", "nu", "nuan", "nuo", "nv",
    "nve", "o", "ou", "pa", "pai", "pan", "pang", "pao",
    "pei", "pen", "peng", "pi", "pian", "piao", "pie", "pin",
    "ping", "po", "pou", "pu", "qi", "qia", "qian", "qiang",
    "qiao", "qie", "qin", "qing", "qiong", "qiu", "qu", "quan",
    "que", "qun", "ran", "rang", "rao", "re", "ren", "reng",
    "ri", "rong", "rou", "ru", "rua", "ruan", "rui", "run",
    "ruo", "sa", "sai", "san", "sang", "sao", "se", "sen",
    "seng", "sha", "shai", "shan", "shang", "shao", "she", "shei",
    "shen", "sheng", "shi", "shou", "shu", "shua", "shuai", "shuan",
    "shuang", "shui", "shun", "shuo", "si", "song", "sou", "su",
    "suan", "sui", "sun", "suo", "ta", "tai", "tan", "tang",
    "tao", "te", "teng", "ti", "tian", "tiao", "tie", "ting",
    "tong", "tou", "tu", "tua", "tuan", "tui", "tun", "tuo",
    "wa", "wai", "wan", "wang", "wei", "wen", "weng", "wo",
    "wu", "xi", "xia", "xian", "xiang", "xiao", "xie", "xin",
    "xing", "xiong", "xiu", "xu", "xuan", "xue", "xun", "ya",
    "yan", "yang", "yao", "ye", "yi", "yin", "ying", "yo",
    "yong", "you", "yu", "yuan", "yue", "yun", "za", "zai",
    "zan", "zang", "zao", "ze", "zei", "zen", "zeng", "zha",
    "zhai", "zhan", "zhang", "zhao", "zhe", "zhei", "zhen", "zheng",
    "zhi", "zhong", "zhou", "zhu", "zhua", "zhuai", "zhuan", "zhuang",
    "zhui", "zhun", "zhuo", "zi", "zong", "zou", "zu", "zuan",
    "zui", "zun", "zuo",
};

// 表是按字母排好序的（改表时保持有序），二分查一次约 9 次比较；
// 以前是逐个比 411 条，切一串 20 个字母的长拼音要比上万次。
// libstdc++ 的 std::is_sorted 不是 constexpr，这里手写一遍：两个平台都能编。
constexpr bool syllables_sorted() {
    constexpr std::size_t count = sizeof(kSyllables) / sizeof(kSyllables[0]);
    for (std::size_t i = 1; i < count; ++i) {
        const std::string_view prev(kSyllables[i - 1]);
        const std::string_view next(kSyllables[i]);
        if (!(prev < next)) return false;
    }
    return true;
}
static_assert(syllables_sorted(), "kSyllables must stay sorted");
bool is_syllable(std::string_view piece) {
    return std::binary_search(std::begin(kSyllables), std::end(kSyllables), piece);
}

}  // namespace

// 把一整串拼音拆成音节，用撇号隔开，和主流输入法的显示方式一致。
std::string pinyin_split(const std::string& code) {
    std::string out;
    out.reserve(code.size() + code.size() / 3 + 1);
    size_t at = 0;
    while (at < code.size()) {
        size_t take = 0;
        for (int length = 6; length >= 1; --length) {
            if (at + length > code.size()) continue;
            const std::string_view piece(code.data() + at, length);
            if (is_syllable(piece)) take = length;
            if (take) break;
        }
        if (!take) take = 1;  // 认不出的字母原样留着，别把输入吞掉
        if (!out.empty()) out.push_back('\'');
        out.append(code, at, take);
        at += take;
    }
    return out;
}

int pinyin_syllables(const std::string& code) {
    int count = 0;
    size_t at = 0;
    while (at < code.size()) {
        size_t take = 0;
        for (int length = 6; length >= 1; --length) {
            if (at + length > code.size()) continue;
            const std::string_view piece(code.data() + at, length);
            if (is_syllable(piece)) take = length;
            if (take) break;
        }
        if (!take) return -1;
        ++count;
        at += take;
    }
    return count;
}

// 返回 code 里"音节结束"的位置（升序，不含 0，含末尾）。切不出来就返回空。
// 用来判断前缀匹配是不是落在音节边界上：qi 不该补出 qiang（墙）。
std::vector<size_t> syllable_boundaries(const std::string& code) {
    std::vector<size_t> ends;
    size_t at = 0;
    while (at < code.size()) {
        size_t take = 0;
        for (int length = 6; length >= 1; --length) {
            if (at + static_cast<size_t>(length) > code.size()) continue;
            const std::string_view piece(code.data() + at, static_cast<size_t>(length));
            if (is_syllable(piece)) take = static_cast<size_t>(length);
            if (take) break;
        }
        if (!take) return {};      // 切不出来就别做前缀补全
        at += take;
        ends.push_back(at);
    }
    return ends;
}

}  // namespace pinyin
