# SPDX-License-Identifier: GPL-3.0-or-later
"""生成 App/tests/corpus.txt：`code<TAB>期望首位词`。

两部分：
1. 手工验证过的用例（排序规则、模糊音、姓名、英文、诗句、自造词）。
2. 从主词典里取高权重的 2-3 字词，用它自己的拼音当输入，期望它排第一。
"""

import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parents[2]
DICT = ROOT / "resources/rime/runtime/rime-data/pinyin_simp.dict.yaml"
OUT = ROOT / "App/tests/corpus.txt"

CURATED = [
    # 常用词：Rime 原生顺序
    ("nihao", "你好"), ("shi", "是"), ("women", "我们"), ("shijie", "世界"),
    ("yinhang", "银行"), ("zhongguo", "中国"), ("beijing", "北京"), ("shanghai", "上海"),
    # 记忆/排序规则：记忆词不许把原生首选顶掉
    ("woshi", "我是"), ("woshiyishi", "我试一试"), ("woshizhongguoren", "我是中国人"),
    # 模糊音与打字习惯：lan 不许出「男」，eng/en 与 o/i 相邻键可以认
    ("lan", "蓝"), ("nan", "男"), ("zhenque", "正确"), ("penyou", "朋友"), ("wimen", "我们"),
    ("zhengque", "正确"), ("pengyou", "朋友"),
    # 词库里补的技术/办公词
    ("damoxing", "大模型"), ("dayuyanmoxing", "大语言模型"), ("tishici", "提示词"),
    ("zhinengti", "智能体"), ("chongpaixu", "重排序"), ("changshangxiawen", "长上下文"),
    ("weitiao", "微调"), ("huanjue", "幻觉"), ("shurulan", "输入栏"), ("liaotianlan", "聊天栏"),
    ("zhuangtailan", "状态栏"), ("gongjulan", "工具栏"),
    # 姓名：三字名抢首位，两字名不许压过常用词
    ("wangzixuan", "王子轩"), ("zhangli", "站立"), ("chenjing", "沉浸"),
    ("liuyang", "留言"), ("chenmo", "沉默"),
    # 英文缩写
    ("api", "api"), ("sdk", "sdk"), ("json", "json"), ("docker", "docker"), ("nginx", "nginx"),
    # 长词整串提升
    ("kafeiji", "咖啡机"), ("chuangqianmingyueguang", "床前明月光"),
    ("caozhangyingfeieryuetian", "草长莺飞二月天"), ("haineicunzhiji", "海内存知己"),
    ("zhiyouertongtiaocuzhi", "知有儿童挑促织"),
    # 长句分段凑：Rime 整句或我们的备胎都得对
    ("jintiantianqibucuo", "今天天气不错"), ("mingtiantianqihenhao", "明天天气很好"),
    ("womenyiqiquchifan", "我们一起去吃饭"), ("woxiangqubeijingkanchangcheng", "我想去北京看长城"),
    ("zhegewentizenmejiejue", "这个问题怎么解决"),
]


def dict_rows():
    text = DICT.read_bytes().decode("utf-8")
    flat = text.replace("\r", "").split("\n")
    start = next(i for i, line in enumerate(flat) if line.strip() == "...")
    body = "\n".join(flat[start + 1:])
    rows = []
    for line in body.splitlines():
        parts = line.split("\t")
        if len(parts) < 3:
            continue
        word, pinyin, weight = parts[0], parts[1], parts[2]
        if not weight.isdigit():
            continue
        if not re.fullmatch(r"[\u4e00-\u9fff]{2,3}", word):
            continue
        syllables = pinyin.split()
        if not (2 <= len(syllables) <= 3):
            continue
        if any(not re.fullmatch(r"[a-z]+", s) for s in syllables):
            continue
        rows.append((int(weight), word, "".join(syllables)))
    rows.sort(reverse=True)
    return rows


def main():
    seen = {}
    for code, word in CURATED:
        seen[code] = word

    # 高频词：同名多音时只留第一条（词典里权重最高那条）
    added = 0
    for weight, word, code in dict_rows():
        if added >= 220:
            break
        if code in seen or len(code) > 14:
            continue
        seen[code] = word
        added += 1

    lines = ["# OpenIME 候选排序回归语料：code<TAB>期望的首位候选", "# 手写部分覆盖排序规则与特殊路径；其余取自词典高频词（用它自己的拼音当输入）。"]
    lines += [f"{code}\t{word}" for code, word in seen.items()]
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_bytes(("\r\n".join(lines) + "\r\n").encode("utf-8"))
    print("corpus:", OUT, len(seen), "cases")


main()
