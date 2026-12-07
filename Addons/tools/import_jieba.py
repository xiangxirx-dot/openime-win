# SPDX-License-Identifier: GPL-3.0-or-later
#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""把 jieba 词典（MIT，约 35 万条带词频的词）里 pinyin_simp 没有的词补进去。

pinyin_simp 只有 6.5 万条，离搜狗那种几十万条的离线词库差得远：整串打一个稍偏的词
（下丘脑、入学率、赖以生存）只能靠句子合成去凑，常凑成别字。jieba 的 dict.txt 是
MIT 许可、带词频和词性的大词表，随 `pip install jieba` 就在本机，不用另外下载。

做法：
  · 只收 2~6 字的纯汉字词，jieba 词频 >= MIN_FREQ；
  · 跳过人名（nr/nrt/nrfg/nrf：大多是小说人物，周伯通、宋大侠）和纯数字/日期（一九九八年）；
  · 拼音用 pypinyin 整词注音，ü 写作 v；注音和字数对不上的丢掉；
  · 权重做「分位数对齐」：拿两边都有的词，把 jieba 词频的分位映射到 pinyin_simp 权重的
    同一分位，再乘 DISCOUNT。这样新词和老词在同一把尺子上，又略让着老词——
    原有的排序（包括 add_common_words 调过的）不会被一批新词挤乱。
  · 写在 pinyin_simp.dict.yaml 末尾的一段 `# >>> jieba` … `# <<< jieba` 里，
    重跑会先删掉旧段再写，可以随时调参重来；删掉这一段就完全回到原样。

用法：
    python Addons/tools/import_jieba.py --stats
    python Addons/tools/import_jieba.py [--min-freq 10]
    python Addons/tools/import_jieba.py --remove        # 拿掉整段
"""
from __future__ import annotations

import argparse
import bisect
import os
import pathlib
import re
import sys

TOOL = pathlib.Path(__file__).resolve().parent
REPO = TOOL.parents[1]
DICT = REPO / "resources" / "rime" / "runtime" / "rime-data" / "pinyin_simp.dict.yaml"

BEGIN = "# >>> jieba (MIT, https://github.com/fxsjy/jieba) — 由 Addons/tools/import_jieba.py 生成，别手改"
END = "# <<< jieba"
MIN_FREQ = 10
DISCOUNT = 0.7
MAX_WEIGHT = 1500
MIN_WEIGHT = 5
SKIP_TAGS = {"nr", "nrt", "nrfg", "nrf", "x", "eng"}
CJK = re.compile(r"^[一-鿿]+$")
NUMERIC = set("之〇零一二三四五六七八九十百千万亿两几年月日号点时分秒第")


def jieba_rows() -> list[tuple[str, int, str]]:
    try:
        import jieba  # noqa: F401  只为找到 dict.txt
    except ImportError:
        print("需要 jieba：pip install jieba", file=sys.stderr)
        raise SystemExit(1)
    path = pathlib.Path(os.path.dirname(sys.modules["jieba"].__file__)) / "dict.txt"
    rows = []
    for line in path.read_text("utf-8").splitlines():
        parts = line.split()
        if len(parts) < 2:
            continue
        try:
            rows.append((parts[0], int(parts[1]), parts[2] if len(parts) > 2 else ""))
        except ValueError:
            continue
    return rows


def split_block(lines: list[str]) -> list[str]:
    """去掉上一次写进去的 jieba 段，返回其余行。"""
    if BEGIN.split(" ", 2)[1] not in "".join(l[:12] for l in lines if l.startswith("# >>>")):
        pass
    out, inside = [], False
    for line in lines:
        if line.startswith("# >>> jieba"):
            inside = True
            continue
        if inside and line.startswith(END):
            inside = False
            continue
        if not inside:
            out.append(line)
    while out and out[-1] == "":
        out.pop()
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--stats", action="store_true")
    ap.add_argument("--remove", action="store_true")
    ap.add_argument("--min-freq", type=int, default=MIN_FREQ)
    args = ap.parse_args()

    text = DICT.open(encoding="utf-8", newline="").read()
    crlf = "\r\n" in text
    lines = split_block(text.split("\r\n" if crlf else "\n"))
    eol = "\r\n" if crlf else "\n"
    if args.remove:
        DICT.write_text(eol.join(lines + [""]), "utf-8", newline="")
        print("已移除 jieba 段")
        return 0

    from pypinyin import Style, lazy_pinyin

    have: dict[str, int] = {}
    for line in lines[lines.index("...") + 1:]:
        parts = line.split("\t")
        if len(parts) >= 3 and not line.startswith("#"):
            try:
                have[parts[0]] = max(have.get(parts[0], 0), int(float(parts[2])))
            except ValueError:
                pass

    rows = jieba_rows()
    # 分位数对齐：两边都有的多字词，各自排序后按同一分位对应。
    pairs = [(f, have[w]) for w, f, _ in rows if len(w) >= 2 and w in have and have[w] > 0]
    jf = sorted(f for f, _ in pairs)
    sw = sorted(s for _, s in pairs)

    def calibrate(freq: int) -> int:
        q = bisect.bisect_left(jf, freq) / max(1, len(jf) - 1)
        mapped = sw[min(len(sw) - 1, int(q * (len(sw) - 1)))]
        return max(MIN_WEIGHT, min(MAX_WEIGHT, int(mapped * DISCOUNT)))

    added: list[str] = []
    skipped = {"tag": 0, "numeric": 0, "pinyin": 0}
    for word, freq, tag in rows:
        if freq < args.min_freq or not (2 <= len(word) <= 6) or not CJK.match(word) or word in have:
            continue
        if tag in SKIP_TAGS:
            skipped["tag"] += 1
            continue
        if all(ch in NUMERIC for ch in word):
            skipped["numeric"] += 1
            continue
        syllables = [s.lower().replace("ü", "v") for s in lazy_pinyin(word, style=Style.NORMAL, errors="ignore")]
        if len(syllables) != len(word) or not all(s.isascii() and s.isalpha() for s in syllables):
            skipped["pinyin"] += 1
            continue
        have[word] = -1
        added.append(f"{word}\t{' '.join(syllables)}\t{calibrate(freq)}")

    print(f"对齐样本 {len(pairs)} 对；新增 {len(added)} 条；跳过 人名/符号 {skipped['tag']}、"
          f"纯数字 {skipped['numeric']}、注音失败 {skipped['pinyin']}")
    if args.stats:
        for f in (10, 20, 50, 100, 300, 1000, 5000):
            print(f"  jieba 词频 {f:>5} → 权重 {calibrate(f)}")
        step = max(1, len(added) // 40)
        print("  样例：", " ".join(r.split("\t")[0] + "/" + r.split("\t")[2] for r in added[::step]))
        return 0
    body = lines + ["", BEGIN] + added + [END, ""]
    DICT.write_text(eol.join(body), "utf-8", newline="")
    print(f"写入 {DICT}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
