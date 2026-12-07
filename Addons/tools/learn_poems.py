# SPDX-License-Identifier: GPL-3.0-or-later
"""把常用古诗词句子并进主词典。

为什么不直接交给 `learn_from_text.py`：那一套用 pypinyin 自动注音，而古诗词里
多音字特别多（「一行白鹭」是 hang、「花重锦官城」是 zhong、「轻舟已过万重山」是 chong、
「千里江陵一日还」是 huan），读错一个音就整句出不来。所以这里的拼音全部手写，
脚本只负责校验「字数 == 音节数」再合并。

用法：
    python Addons/tools/learn_poems.py --list          # 看词表和算出来的权重
    python Addons/tools/learn_poems.py                 # dry-run，只报新增/改写
    python Addons/tools/learn_poems.py --apply         # 真写进 pinyin_simp.dict.yaml
    python Addons/tools/learn_poems.py --apply --force # 已有的词也按算出来的权重写
"""

import argparse
import pathlib
import re
import sys

import pypinyin
from poems_data import TEXTBOOK

ROOT = pathlib.Path(__file__).resolve().parents[2]
DICT = ROOT / "resources" / "rime" / "runtime" / "rime-data" / "pinyin_simp.dict.yaml"

# 句子 → 拼音（空格分隔，ü 写 v）。都是课本里出现过、日常也会手打的名句。
POEMS = [
    # 静夜思 / 春晓
    ("床前明月光", "chuang qian ming yue guang"),
    ("疑是地上霜", "yi shi di shang shuang"),
    ("举头望明月", "ju tou wang ming yue"),
    ("低头思故乡", "di tou si gu xiang"),
    ("春眠不觉晓", "chun mian bu jue xiao"),
    ("处处闻啼鸟", "chu chu wen ti niao"),
    ("夜来风雨声", "ye lai feng yu sheng"),
    ("花落知多少", "hua luo zhi duo shao"),
    # 登鹳雀楼 / 相思 / 送杜少府之任蜀州
    ("白日依山尽", "bai ri yi shan jin"),
    ("黄河入海流", "huang he ru hai liu"),
    ("欲穷千里目", "yu qiong qian li mu"),
    ("更上一层楼", "geng shang yi ceng lou"),
    ("红豆生南国", "hong dou sheng nan guo"),
    ("春来发几枝", "chun lai fa ji zhi"),
    ("愿君多采撷", "yuan jun duo cai xie"),
    ("此物最相思", "ci wu zui xiang si"),
    ("海内存知己", "hai nei cun zhi ji"),
    ("天涯若比邻", "tian ya ruo bi lin"),
    ("无为在歧路", "wu wei zai qi lu"),
    ("儿女共沾巾", "er nv gong zhan jin"),
    # 春望 / 鹿柴 / 竹里馆 / 寻隐者不遇 / 江雪
    ("国破山河在", "guo po shan he zai"),
    ("城春草木深", "cheng chun cao mu shen"),
    ("感时花溅泪", "gan shi hua jian lei"),
    ("恨别鸟惊心", "hen bie niao jing xin"),
    ("烽火连三月", "feng huo lian san yue"),
    ("家书抵万金", "jia shu di wan jin"),
    ("白头搔更短", "bai tou sao geng duan"),
    ("浑欲不胜簪", "hun yu bu sheng zan"),
    ("空山不见人", "kong shan bu jian ren"),
    ("但闻人语响", "dan wen ren yu xiang"),
    ("返景入深林", "fan jing ru shen lin"),
    ("复照青苔上", "fu zhao qing tai shang"),
    ("独坐幽篁里", "du zuo you huang li"),
    ("弹琴复长啸", "tan qin fu chang xiao"),
    ("深林人不知", "shen lin ren bu zhi"),
    ("明月来相照", "ming yue lai xiang zhao"),
    ("松下问童子", "song xia wen tong zi"),
    ("言师采药去", "yan shi cai yao qu"),
    ("只在此山中", "zhi zai ci shan zhong"),
    ("云深不知处", "yun shen bu zhi chu"),
    ("千山鸟飞绝", "qian shan niao fei jue"),
    ("万径人踪灭", "wan jing ren zong mie"),
    ("孤舟蓑笠翁", "gu zhou suo li weng"),
    ("独钓寒江雪", "du diao han jiang xue"),
    # 悯农 / 草 / 望庐山瀑布 / 独坐敬亭山
    ("锄禾日当午", "chu he ri dang wu"),
    ("汗滴禾下土", "han di he xia tu"),
    ("谁知盘中餐", "shui zhi pan zhong can"),
    ("粒粒皆辛苦", "li li jie xin ku"),
    ("离离原上草", "li li yuan shang cao"),
    ("一岁一枯荣", "yi sui yi ku rong"),
    ("野火烧不尽", "ye huo shao bu jin"),
    ("春风吹又生", "chun feng chui you sheng"),
    ("远芳侵古道", "yuan fang qin gu dao"),
    ("晴翠接荒城", "qing cui jie huang cheng"),
    ("又送王孙去", "you song wang sun qu"),
    ("萋萋满别情", "qi qi man bie qing"),
    ("日照香炉生紫烟", "ri zhao xiang lu sheng zi yan"),
    ("遥看瀑布挂前川", "yao kan pu bu gua qian chuan"),
    ("飞流直下三千尺", "fei liu zhi xia san qian chi"),
    ("疑是银河落九天", "yi shi yin he luo jiu tian"),
    ("众鸟高飞尽", "zhong niao gao fei jin"),
    ("孤云独去闲", "gu yun du qu xian"),
    ("相看两不厌", "xiang kan liang bu yan"),
    ("只有敬亭山", "zhi you jing ting shan"),
    # 黄鹤楼送孟浩然 / 早发白帝城 / 枫桥夜泊
    ("故人西辞黄鹤楼", "gu ren xi ci huang he lou"),
    ("烟花三月下扬州", "yan hua san yue xia yang zhou"),
    ("孤帆远影碧空尽", "gu fan yuan ying bi kong jin"),
    ("唯见长江天际流", "wei jian chang jiang tian ji liu"),
    ("朝辞白帝彩云间", "zhao ci bai di cai yun jian"),
    ("千里江陵一日还", "qian li jiang ling yi ri huan"),
    ("两岸猿声啼不住", "liang an yuan sheng ti bu zhu"),
    ("轻舟已过万重山", "qing zhou yi guo wan chong shan"),
    ("月落乌啼霜满天", "yue luo wu ti shuang man tian"),
    ("江枫渔火对愁眠", "jiang feng yu huo dui chou mian"),
    ("姑苏城外寒山寺", "gu su cheng wai han shan si"),
    ("夜半钟声到客船", "ye ban zhong sheng dao ke chuan"),
    # 春夜喜雨 / 绝句 / 惠崇春江晚景 / 滕王阁序
    ("好雨知时节", "hao yu zhi shi jie"),
    ("当春乃发生", "dang chun nai fa sheng"),
    ("随风潜入夜", "sui feng qian ru ye"),
    ("润物细无声", "run wu xi wu sheng"),
    ("野径云俱黑", "ye jing yun ju hei"),
    ("江船火独明", "jiang chuan huo du ming"),
    ("晓看红湿处", "xiao kan hong shi chu"),
    ("花重锦官城", "hua zhong jin guan cheng"),
    ("两个黄鹂鸣翠柳", "liang ge huang li ming cui liu"),
    ("一行白鹭上青天", "yi hang bai lu shang qing tian"),
    ("窗含西岭千秋雪", "chuang han xi ling qian qiu xue"),
    ("门泊东吴万里船", "men bo dong wu wan li chuan"),
    ("竹外桃花三两枝", "zhu wai tao hua san liang zhi"),
    ("春江水暖鸭先知", "chun jiang shui nuan ya xian zhi"),
    ("落霞与孤鹜齐飞", "luo xia yu gu wu qi fei"),
    ("秋水共长天一色", "qiu shui gong chang tian yi se"),
    # 望岳 / 青玉案 / 水调歌头 / 念奴娇
    ("会当凌绝顶", "hui dang ling jue ding"),
    ("一览众山小", "yi lan zhong shan xiao"),
    ("东风夜放花千树", "dong feng ye fang hua qian shu"),
    ("蓦然回首", "mo ran hui shou"),
    ("灯火阑珊处", "deng huo lan shan chu"),
    ("但愿人长久", "dan yuan ren chang jiu"),
    ("千里共婵娟", "qian li gong chan juan"),
    ("明月几时有", "ming yue ji shi you"),
    ("把酒问青天", "ba jiu wen qing tian"),
    ("不知天上宫阙", "bu zhi tian shang gong que"),
    ("今夕是何年", "jin xi shi he nian"),
    ("大江东去", "da jiang dong qu"),
    # 纳兰 / 陆游 / 柳永 / 元稹 / 李商隐
    ("人生若只如初见", "ren sheng ruo zhi ru chu jian"),
    ("何事秋风悲画扇", "he shi qiu feng bei hua shan"),
    ("山重水复疑无路", "shan chong shui fu yi wu lu"),
    ("柳暗花明又一村", "liu an hua ming you yi cun"),
    ("衣带渐宽终不悔", "yi dai jian kuan zhong bu hui"),
    ("为伊消得人憔悴", "wei yi xiao de ren qiao cui"),
    ("曾经沧海难为水", "ceng jing cang hai nan wei shui"),
    ("除却巫山不是云", "chu que wu shan bu shi yun"),
    ("春蚕到死丝方尽", "chun can dao si si fang jin"),
    ("蜡炬成灰泪始干", "la ju cheng hui lei shi gan"),
    ("相见时难别亦难", "xiang jian shi nan bie yi nan"),
    ("东风无力百花残", "dong feng wu li bai hua can"),
    ("身无彩凤双飞翼", "shen wu cai feng shuang fei yi"),
    ("心有灵犀一点通", "xin you ling xi yi dian tong"),
    # 早春 / 石灰吟 / 竹石 / 饮酒 / 登科后 / 秋词 / 酬乐天扬州
    ("天街小雨润如酥", "tian jie xiao yu run ru su"),
    ("草色遥看近却无", "cao se yao kan jin que wu"),
    ("最是一年春好处", "zui shi yi nian chun hao chu"),
    ("绝胜烟柳满皇都", "jue sheng yan liu man huang du"),
    ("千锤万凿出深山", "qian chui wan zao chu shen shan"),
    ("烈火焚烧若等闲", "lie huo fen shao ruo deng xian"),
    ("粉骨碎身浑不怕", "fen gu sui shen hun bu pa"),
    ("要留清白在人间", "yao liu qing bai zai ren jian"),
    ("咬定青山不放松", "yao ding qing shan bu fang song"),
    ("立根原在破岩中", "li gen yuan zai po yan zhong"),
    ("千磨万击还坚劲", "qian mo wan ji hai jian jin"),
    ("任尔东西南北风", "ren er dong xi nan bei feng"),
    ("采菊东篱下", "cai ju dong li xia"),
    ("悠然见南山", "you ran jian nan shan"),
    ("山气日夕佳", "shan qi ri xi jia"),
    ("飞鸟相与还", "fei niao xiang yu huan"),
    ("此中有真意", "ci zhong you zhen yi"),
    ("欲辨已忘言", "yu bian yi wang yan"),
    ("结庐在人境", "jie lu zai ren jing"),
    ("而无车马喧", "er wu che ma xuan"),
    ("问君何能尔", "wen jun he neng er"),
    ("心远地自偏", "xin yuan di zi pian"),
    ("春风得意马蹄疾", "chun feng de yi ma ti ji"),
    ("一日看尽长安花", "yi ri kan jin chang an hua"),
    ("自古逢秋悲寂寥", "zi gu feng qiu bei ji liao"),
    ("我言秋日胜春朝", "wo yan qiu ri sheng chun zhao"),
    ("晴空一鹤排云上", "qing kong yi he pai yun shang"),
    ("便引诗情到碧霄", "bian yin shi qing dao bi xiao"),
    ("沉舟侧畔千帆过", "chen zhou ce pan qian fan guo"),
    ("病树前头万木春", "bing shu qian tou wan mu chun"),
    # 行路难 / 将进酒 / 宣州谢朓楼 / 九月九日忆山东兄弟 / 清明 / 元日
    ("长风破浪会有时", "chang feng po lang hui you shi"),
    ("直挂云帆济沧海", "zhi gua yun fan ji cang hai"),
    ("天生我材必有用", "tian sheng wo cai bi you yong"),
    ("千金散尽还复来", "qian jin san jin huan fu lai"),
    ("俱怀逸兴壮思飞", "ju huai yi xing zhuang si fei"),
    ("欲上青天揽明月", "yu shang qing tian lan ming yue"),
    ("抽刀断水水更流", "chou dao duan shui shui geng liu"),
    ("举杯消愁愁更愁", "ju bei xiao chou chou geng chou"),
    ("人生得意须尽欢", "ren sheng de yi xu jin huan"),
    ("莫使金樽空对月", "mo shi jin zun kong dui yue"),
    ("独在异乡为异客", "du zai yi xiang wei yi ke"),
    ("每逢佳节倍思亲", "mei feng jia jie bei si qin"),
    ("遥知兄弟登高处", "yao zhi xiong di deng gao chu"),
    ("遍插茱萸少一人", "bian cha zhu yu shao yi ren"),
    ("清明时节雨纷纷", "qing ming shi jie yu fen fen"),
    ("路上行人欲断魂", "lu shang xing ren yu duan hun"),
    ("借问酒家何处有", "jie wen jiu jia he chu you"),
    ("牧童遥指杏花村", "mu tong yao zhi xing hua cun"),
    ("爆竹声中一岁除", "bao zhu sheng zhong yi sui chu"),
    ("春风送暖入屠苏", "chun feng song nuan ru tu su"),
    ("千门万户曈曈日", "qian men wan hu tong tong ri"),
    ("总把新桃换旧符", "zong ba xin tao huan jiu fu"),
    # 山居秋暝 / 汉江临泛 / 使至塞上 / 送元二 / 凉州词 / 出塞 / 从军行 / 芙蓉楼送辛渐
    ("空山新雨后", "kong shan xin yu hou"),
    ("天气晚来秋", "tian qi wan lai qiu"),
    ("明月松间照", "ming yue song jian zhao"),
    ("清泉石上流", "qing quan shi shang liu"),
    ("竹喧归浣女", "zhu xuan gui huan nv"),
    ("莲动下渔舟", "lian dong xia yu zhou"),
    ("江流天地外", "jiang liu tian di wai"),
    ("山色有无中", "shan se you wu zhong"),
    ("大漠孤烟直", "da mo gu yan zhi"),
    ("长河落日圆", "chang he luo ri yuan"),
    ("渭城朝雨浥轻尘", "wei cheng zhao yu yi qing chen"),
    ("客舍青青柳色新", "ke she qing qing liu se xin"),
    ("劝君更尽一杯酒", "quan jun geng jin yi bei jiu"),
    ("西出阳关无故人", "xi chu yang guan wu gu ren"),
    ("黄河远上白云间", "huang he yuan shang bai yun jian"),
    ("一片孤城万仞山", "yi pian gu cheng wan ren shan"),
    ("羌笛何须怨杨柳", "qiang di he xu yuan yang liu"),
    ("春风不度玉门关", "chun feng bu du yu men guan"),
    ("秦时明月汉时关", "qin shi ming yue han shi guan"),
    ("万里长征人未还", "wan li chang zheng ren wei huan"),
    ("但使龙城飞将在", "dan shi long cheng fei jiang zai"),
    ("不教胡马度阴山", "bu jiao hu ma du yin shan"),
    ("葡萄美酒夜光杯", "pu tao mei jiu ye guang bei"),
    ("欲饮琵琶马上催", "yu yin pi pa ma shang cui"),
    ("醉卧沙场君莫笑", "zui wo sha chang jun mo xiao"),
    ("古来征战几人回", "gu lai zheng zhan ji ren hui"),
    ("寒雨连江夜入吴", "han yu lian jiang ye ru wu"),
    ("平明送客楚山孤", "ping ming song ke chu shan gu"),
    ("洛阳亲友如相问", "luo yang qin you ru xiang wen"),
    ("一片冰心在玉壶", "yi pian bing xin zai yu hu"),
]

SYLLABLE = re.compile(r"^[a-z]{1,6}$")


def weight_of(text: str) -> int:
    """句子越长越要压过 Rime 的句子合成，否则永远排第二。"""
    n = len(text)
    if n <= 2:
        return 3200
    if n == 3:
        return 5000
    if n == 4:
        return 8000
    if n <= 8:
        return 11000
    return 12000


def textbook_rows() -> list[tuple[str, str, int]]:
    """把 poems_data.py 里按篇目写的教材古诗摊平成词条：篇名 + 每一句。"""
    rows: list[tuple[str, str, int]] = []
    for _grade, title, _author, lines in TEXTBOOK:
        for text, pinyin in [(title, None), *lines]:
            if pinyin is None:
                # 篇名没写拼音就用 pypinyin 注：篇名里的字基本都是常规读音。
                pinyin = " ".join(pypinyin.lazy_pinyin(text, style=pypinyin.Style.NORMAL)).replace("ü", "v")
            rows.append((text, pinyin, weight_of(text)))
    return rows


def check() -> list[tuple[str, str, int]]:
    rows: list[tuple[str, str, int]] = []
    seen: set[str] = set()
    for text, pinyin in POEMS:
        if text in seen:
            raise SystemExit(f"重复的词条：{text}")
        seen.add(text)
        syllables = pinyin.split()
        if len(syllables) != len(text):
            raise SystemExit(f"字数与音节数不一致：{text} -> {pinyin}")
        for syllable in syllables:
            if not SYLLABLE.match(syllable):
                raise SystemExit(f"不合法的音节：{text} -> {syllable}")
        rows.append((text, " ".join(syllables), weight_of(text)))
    for row in textbook_rows():
        text, pinyin = row[0], row[1]
        syllables = pinyin.split()
        if len(syllables) != len(text):
            raise SystemExit(f"字数与音节数不一致：{text} -> {pinyin}")
        for syllable in syllables:
            if not SYLLABLE.match(syllable):
                raise SystemExit(f"不合法的音节：{text} -> {syllable}")
        if text in seen:
            continue
        seen.add(text)
        rows.append(row)
    return rows


def merge(rows, apply: bool, force: bool):
    # 必须按字节读：Path.read_text 会把 CRLF 折成 LF，下面「还原换行」的判断就失效了。
    text = DICT.read_bytes().decode("utf-8")
    crlf = "\r\n" in text
    lines = text.replace("\r\n", "\n").split("\n")

    index: dict[str, int] = {}
    for i, line in enumerate(lines):
        if "\t" in line and not line.startswith("#"):
            word = line.split("\t")[0]
            index.setdefault(word, i)

    added = replaced = 0
    for text_word, pinyin, weight in rows:
        at = index.get(text_word)
        if at is None:
            lines.append(f"{text_word}\t{pinyin}\t{weight}")
            index[text_word] = len(lines) - 1
            added += 1
            continue
        cells = lines[at].split("\t")
        current = int(cells[2]) if len(cells) > 2 and cells[2].isdigit() else 0
        target = weight if force else max(current, min(weight, 3000))
        if target <= current:
            continue
        cells[2] = str(target)
        lines[at] = "\t".join(cells)
        replaced += 1

    if apply and (added or replaced):
        text = "\n".join(lines)
        if crlf:
            text = text.replace("\n", "\r\n")
        backup = DICT.with_name(DICT.stem + ".bak-poems.yaml")
        backup.write_bytes(DICT.read_bytes())
        DICT.write_text(text, "utf-8", newline="")
    return added, replaced, crlf


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--list", action="store_true", help="列出词表与权重")
    parser.add_argument("--apply", action="store_true", help="真正写入词典")
    parser.add_argument("--force", action="store_true", help="已有的词也按算出来的权重写")
    args = parser.parse_args()

    rows = check()
    if args.list:
        for word, pinyin, weight in rows:
            print(f"{word}\t{pinyin}\t{weight}")
        print(f"共 {len(rows)} 条")
        return 0

    added, replaced, crlf = merge(rows, args.apply, args.force)
    mode = "写入" if args.apply else "dry-run"
    print(f"{mode}：新增 {added}、改写 {replaced}（CRLF={crlf}）")
    if args.apply:
        print(f"词典行数：{len(DICT.read_bytes().decode('utf-8').splitlines())}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
