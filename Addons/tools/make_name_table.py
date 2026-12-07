# SPDX-License-Identifier: GPL-3.0-or-later
"""生成 App/src/name_table.h（单字姓名拼装用的姓 + 名用字表）。

改词表就改下面两个列表，然后 `python Addons/tools/make_name_table.py` 重新生成。
拼音一律手写：pypinyin 会把「重/长/乐」这类多音字注错，姓名里错一个字就废了。
"""

from pathlib import Path

SURNAMES = [
    ("欧阳", "ouyang"), ("司马", "sima"), ("诸葛", "zhuge"), ("上官", "shangguan"),
    ("东方", "dongfang"), ("独孤", "dugu"), ("慕容", "murong"),
    ("王", "wang"), ("李", "li"), ("张", "zhang"), ("刘", "liu"), ("陈", "chen"), ("杨", "yang"),
    ("黄", "huang"), ("赵", "zhao"), ("吴", "wu"), ("周", "zhou"), ("徐", "xu"), ("孙", "sun"),
    ("马", "ma"), ("朱", "zhu"), ("胡", "hu"), ("郭", "guo"), ("何", "he"), ("高", "gao"),
    ("林", "lin"), ("罗", "luo"), ("郑", "zheng"), ("梁", "liang"), ("谢", "xie"), ("宋", "song"),
    ("唐", "tang"), ("许", "xu"), ("韩", "han"), ("冯", "feng"), ("邓", "deng"), ("曹", "cao"),
    ("彭", "peng"), ("曾", "zeng"), ("肖", "xiao"), ("田", "tian"), ("董", "dong"), ("袁", "yuan"),
    ("潘", "pan"), ("于", "yu"), ("蒋", "jiang"), ("蔡", "cai"), ("余", "yu"), ("杜", "du"),
    ("叶", "ye"), ("程", "cheng"), ("苏", "su"), ("魏", "wei"), ("吕", "lv"), ("丁", "ding"),
    ("任", "ren"), ("沈", "shen"), ("姚", "yao"), ("卢", "lu"), ("姜", "jiang"), ("崔", "cui"),
    ("钟", "zhong"), ("谭", "tan"), ("陆", "lu"), ("汪", "wang"), ("范", "fan"), ("金", "jin"),
    ("石", "shi"), ("廖", "liao"), ("贾", "jia"), ("夏", "xia"), ("韦", "wei"), ("付", "fu"),
    ("方", "fang"), ("白", "bai"), ("邹", "zou"), ("孟", "meng"), ("熊", "xiong"), ("秦", "qin"),
    ("邱", "qiu"), ("江", "jiang"), ("尹", "yin"), ("薛", "xue"), ("闫", "yan"), ("段", "duan"),
    ("雷", "lei"), ("侯", "hou"), ("龙", "long"), ("史", "shi"), ("陶", "tao"), ("黎", "li"),
    ("贺", "he"), ("顾", "gu"), ("毛", "mao"), ("郝", "hao"), ("龚", "gong"), ("邵", "shao"),
    ("钱", "qian"), ("严", "yan"), ("覃", "qin"), ("武", "wu"), ("戴", "dai"), ("莫", "mo"),
    ("孔", "kong"), ("向", "xiang"), ("汤", "tang"),]

GIVEN = [    ("子", "zi"), ("梓", "zi"), ("轩", "xuan"), ("萱", "xuan"), ("涵", "han"), ("浩", "hao"),
    ("宇", "yu"), ("雨", "yu"), ("欣", "xin"), ("怡", "yi"), ("佳", "jia"), ("嘉", "jia"),
    ("一", "yi"), ("诺", "nuo"), ("思", "si"), ("远", "yuan"), ("梦", "meng"), ("琪", "qi"),
    ("诗", "shi"), ("若", "ruo"), ("曦", "xi"), ("亦", "yi"), ("菲", "fei"), ("静", "jing"),
    ("雅", "ya"), ("婷", "ting"), ("雯", "wen"), ("俊", "jun"), ("熙", "xi"), ("明", "ming"),
    ("亮", "liang"), ("天", "tian"), ("佑", "you"), ("翔", "xiang"), ("成", "cheng"), ("星", "xing"),
    ("辰", "chen"), ("泽", "ze"), ("睿", "rui"), ("航", "hang"), ("豪", "hao"), ("博", "bo"),
    ("文", "wen"), ("智", "zhi"), ("慧", "hui"), ("敏", "min"), ("洁", "jie"), ("芳", "fang"),
    ("梅", "mei"), ("兰", "lan"), ("玉", "yu"), ("秀", "xiu"), ("英", "ying"), ("华", "hua"),
    ("国", "guo"), ("建", "jian"), ("志", "zhi"), ("强", "qiang"), ("伟", "wei"), ("军", "jun"),
    ("平", "ping"), ("东", "dong"), ("海", "hai"), ("涛", "tao"), ("峰", "feng"), ("春", "chun"),
    ("红", "hong"), ("霞", "xia"), ("丽", "li"), ("娟", "juan"), ("娜", "na"), ("萍", "ping"),
    ("玲", "ling"), ("珍", "zhen"), ("淑", "shu"), ("芬", "fen"), ("桂", "gui"), ("凤", "feng"),
    ("荣", "rong"), ("光", "guang"), ("世", "shi"), ("昌", "chang"), ("盛", "sheng"), ("安", "an"),
    ("康", "kang"), ("宁", "ning"), ("泰", "tai"), ("祥", "xiang"), ("瑞", "rui"), ("锦", "jin"),
    ("煜", "yu"), ("炜", "wei"), ("烨", "ye"), ("卓", "zhuo"), ("越", "yue"), ("谦", "qian"),
    ("诚", "cheng"), ("信", "xin"), ("义", "yi"), ("礼", "li"), ("瑶", "yao"), ("婉", "wan"),
    ("妍", "yan"), ("姗", "shan"), ("楚", "chu"), ("湘", "xiang"), ("蕾", "lei"), ("薇", "wei"),
    ("蓉", "rong"), ("蕊", "rui"), ("琳", "lin"), ("青", "qing"), ("云", "yun"), ("秋", "qiu"),
    ("冬", "dong"), ("夏", "xia"), ("林", "lin"), ("森", "sen"), ("松", "song"), ("柏", "bai"),
    ("楠", "nan"), ("桐", "tong"), ("然", "ran"), ("晓", "xiao"), ("皓", "hao"), ("民", "min"),
    ("君", "jun"), ("卿", "qing"), ("生", "sheng"), ("才", "cai"), ("学", "xue"), ("良", "liang"),
    ("德", "de"), ("仁", "ren"), ("忠", "zhong"), ("孝", "xiao"), ("廉", "lian"), ("勇", "yong"),
    ("毅", "yi"), ("恒", "heng"), ("哲", "zhe"), ("岩", "yan"), ("磊", "lei"), ("鸣", "ming"),
    ("阳", "yang"), ("晖", "hui"), ("岚", "lan"), ("溪", "xi"), ("波", "bo"), ("澜", "lan"),
    ("洋", "yang"), ("洲", "zhou"), ("城", "cheng"), ("都", "du"), ("州", "zhou"), ("桥", "qiao"),
    ("亭", "ting"), ("阁", "ge"), ("园", "yuan"), ("苑", "yuan"), ("禾", "he"), ("苗", "miao"),
    ("麦", "mai"), ("谷", "gu"), ("米", "mi"), ("果", "guo"), ("花", "hua"), ("草", "cao"),
    ("枝", "zhi"), ("根", "gen"), ("木", "mu"), ("书", "shu"), ("画", "hua"), ("琴", "qin"),
    ("棋", "qi"), ("墨", "mo"), ("砚", "yan"), ("章", "zhang"), ("印", "yin"), ("鼓", "gu"),
    ("弦", "xian"), ("歌", "ge"), ("舞", "wu"), ("剑", "jian"), ("竹", "zhu"), ("菊", "ju"),
    ("泉", "quan"), ("河", "he"), ("山", "shan"), ("川", "chuan"), ("淮", "huai"), ("潮", "chao"),
    ("港", "gang"), ("村", "cun"), ("镇", "zhen"), ("楼", "lou"), ("路", "lu"), ("街", "jie"),
    ("门", "men"), ("台", "tai"), ("圃", "pu"), ("群", "qun"), ("和", "he"), ("顺", "shun"),
    ("达", "da"), ("兴", "xing"), ("旺", "wang"), ("隆", "long"), ("丰", "feng"), ("裕", "yu"),
    ("富", "fu"), ("贵", "gui"), ("福", "fu"), ("禄", "lu"), ("寿", "shou"), ("喜", "xi"),
    ("乐", "le"), ("欢", "huan"), ("笑", "xiao"), ("悦", "yue"), ("恬", "tian"), ("舒", "shu"),
    ("暖", "nuan"), ("晴", "qing"), ("朗", "lang"), ("清", "qing"), ("净", "jing"), ("素", "su"),
    ("简", "jian"), ("淡", "dan"), ("稳", "wen"), ("弘", "hong"), ("扬", "yang"), ("拓", "tuo"),
    ("展", "zhan"), ("进", "jin"), ("取", "qu"), ("就", "jiu"), ("立", "li"), ("功", "gong"),
    ("名", "ming"), ("誉", "yu"), ("声", "sheng"), ("望", "wang"), ("彩", "cai"), ("虹", "hong"),
    ("燕", "yan"), ("莺", "ying"), ("蝶", "die"), ("雪", "xue"), ("霜", "shuang"), ("露", "lu"),
    ("风", "feng"), ("月", "yue"), ("日", "ri"), ("承", "cheng"), ("允", "yun"), ("让", "rang"),
    ("敬", "jing"), ("恭", "gong"), ("勤", "qin"), ("朴", "pu"), ("实", "shi"), ("真", "zhen"),
    ("善", "shan"), ("慈", "ci"), ("悲", "bei"), ("悯", "min"), ("怜", "lian"), ("惜", "xi"),
    ("宝", "bao"), ("珠", "zhu"), ("琼", "qiong"), ("珊", "shan"), ("玥", "yue"), ("宸", "chen"),
    ("晔", "ye"), ("晗", "han"), ("昊", "hao"), ("旻", "min"), ("炎", "yan"), ("焱", "yan"),
    ("焕", "huan"), ("燃", "ran"),]


def main() -> int:
    root = Path(__file__).resolve().parents[2]
    out = root / "App" / "src" / "name_table.h"

    def esc(text: str) -> str:
        return "".join("\\u%04x" % ord(c) if ord(c) < 0x10000 else c for c in text)

    def table(name: str, rows, weight: int) -> str:
        lines, line = ["constexpr NameChar %s[] = {" % name], "    "
        for ch, py in rows:
            piece = '{"%s", L"%s", %d}, ' % (py, esc(ch), weight)
            if len(line) + len(piece) > 110:
                lines.append(line.rstrip())
                line = "    "
            line += piece
        if line.strip():
            lines.append(line.rstrip())
        lines.append("};")
        return "\n".join(lines)

    text = (
        "// 由 Addons/tools/make_name_table.py 生成，别手改。\n"
        "// 单字姓名拼装用：姓（含复姓）+ 常用名用字，引擎按「姓 + 名」当场拼成候选。\n"
        "#pragma once\n\n"
        "struct NameChar {\n    const char* syllable;\n    const wchar_t* ch;\n    int weight;\n};\n\n"
        + table("kSurnames", SURNAMES, 800) + "\n\n"
        + table("kGivenChars", GIVEN, 600) + "\n"
    )
    out.write_text(text, encoding="utf-8", newline="")
    print(f"written {out}  surnames={len(SURNAMES)} given={len(GIVEN)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
