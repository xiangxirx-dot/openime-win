# SPDX-License-Identifier: GPL-3.0-or-later
#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""把 common_words.txt 里的常用词补进 pinyin_simp.dict.yaml。

pinyin_simp 来自老的 Android PinyinIME，缺很多现在天天打的词（二维码、外卖、核酸、
摆烂……），整串打下去只能靠句子合成硬拼，常拼成同音的别字。这里只做两件事：

  · 词典里没有的词：按字数给一档权重加进去（拼音用 pypinyin，多音字可在词表里用 =拼音 钉死）；
  · 词典里有但权重低得离谱（< FLOOR）的词：抬到 FLOOR，别的一律不动。

权重为什么不用 make_lexicon 那档 9600~12000：那是给「整句级说法」压过句子合成用的。
日常词只要「整串命中时排得上去」就够了，给太高会变成句子合成里的强节点，把别的句子带歪。
pinyin_simp 的 p50≈207、p90≈1682，这里 2 字给 2400，略高于 p90，在同音词里能站到前排。

用法：
    python Addons/tools/add_common_words.py --stats   # 只看会改多少
    python Addons/tools/add_common_words.py           # 写回 pinyin_simp.dict.yaml
"""
from __future__ import annotations

import argparse
import pathlib
import re
import sys

TOOL = pathlib.Path(__file__).resolve().parent
REPO = TOOL.parents[1]
DICT = REPO / "resources" / "rime" / "runtime" / "rime-data" / "pinyin_simp.dict.yaml"
WORDS = TOOL / "common_words.txt"

WEIGHT = {2: 2400, 3: 2000, 4: 1800}
DEFAULT_WEIGHT = 1500
FLOOR = 800          # 已有词低于这个才抬
CJK = re.compile(r"^[一-鿿]+$")


def read_words() -> list[tuple[str, str | None]]:
    out: list[tuple[str, str | None]] = []
    seen: set[str] = set()
    for line in WORDS.read_text("utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        for token in line.split():
            word, _, fixed = token.partition("=")
            # 带英文字母的（T恤、U盘）Rime 拼不出来，交给用户词表。
            if len(word) < 2 or not CJK.match(word) or word in seen:
                continue
            seen.add(word)
            out.append((word, fixed.replace("_", " ") if fixed else None))
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--stats", action="store_true")
    args = ap.parse_args()
    try:
        from pypinyin import Style, lazy_pinyin
    except ImportError:
        print("需要 pypinyin：pip install pypinyin", file=sys.stderr)
        return 1

    text = DICT.open(encoding="utf-8", newline="").read()
    crlf = "\r\n" in text
    lines = text.split("\r\n" if crlf else "\n")
    index: dict[str, int] = {}
    body_start = lines.index("...") + 1
    for i in range(body_start, len(lines)):
        head = lines[i].split("\t", 1)[0]
        if "\t" in lines[i] and head not in index:
            index[head] = i

    added: list[str] = []
    raised: list[str] = []
    for word, fixed in read_words():
        if word in index:
            parts = lines[index[word]].split("\t")
            try:
                current = int(float(parts[2])) if len(parts) > 2 else 0
            except ValueError:
                continue
            if current < FLOOR:
                lines[index[word]] = f"{parts[0]}\t{parts[1]}\t{FLOOR}"
                raised.append(f"{word}({current}→{FLOOR})")
            continue
        if fixed:
            pinyin = fixed
        else:
            syllables = [s.lower().replace("ü", "v") for s in lazy_pinyin(word, style=Style.NORMAL, errors="ignore")]
            if len(syllables) != len(word) or not all(s.isalpha() and s.isascii() for s in syllables):
                print(f"跳过（注音失败）：{word} {syllables}", file=sys.stderr)
                continue
            pinyin = " ".join(syllables)
        weight = WEIGHT.get(len(word), DEFAULT_WEIGHT)
        # 追加在文件末尾：sort: by_weight，Rime 编译时自己排序，位置无所谓。
        while lines and lines[-1] == "":
            lines.pop()
        lines.append(f"{word}\t{pinyin}\t{weight}")
        index[word] = len(lines) - 1
        added.append(f"{word}\t{pinyin}")

    print(f"新增 {len(added)} 条，抬权重 {len(raised)} 条")
    if args.stats:
        for row in added:
            print("  +", row)
        print("  ^", " ".join(raised))
        return 0
    lines.append("")
    DICT.write_text(("\r\n" if crlf else "\n").join(lines), "utf-8", newline="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
