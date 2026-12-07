# SPDX-License-Identifier: GPL-3.0-or-later
#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""清洗 App/data/base-phrases.txt（随安装包发布的基础词表）。

基础词表是从个人学词表里拷出来的，夹带了大量「打错了也被记住」的条目：
同音错字（太不之二安乐、我死锁/woshisuo、能色调/lengsediao）、半截句子（厨房们、
存在干）、人名式的拼凑（贾怡阁、夏怡阁），以及 400 权重的 combo 残留。发给所有人
就等于把一个人的错字推给所有人。

规则很简单：词必须在 pinyin_simp 里、且词典给的拼音（去空格）和词表的编码一致，
长度 2~4 字。其余一律丢掉。权重保留原值（它们代表这台机器上的选用次数），
但封顶到 120，免得某个词因为个人习惯压过别人。

用法：
    python Addons/tools/clean_base_phrases.py --stats
    python Addons/tools/clean_base_phrases.py
"""
from __future__ import annotations

import argparse
import pathlib

TOOL = pathlib.Path(__file__).resolve().parent
REPO = TOOL.parents[1]
DICT = REPO / "resources" / "rime" / "runtime" / "rime-data" / "pinyin_simp.dict.yaml"
BASE = REPO / "App" / "data" / "base-phrases.txt"
CAP = 120

HEADER = [
    "# OpenIME 基础词表：随安装包发布，升级时整体替换。",
    "# 格式：词<TAB>全拼编码<TAB>权重；用户自己的词在 %LOCALAPPDATA%\\OpenIME\\phrases.txt",
    "# 这里的词不会被强行顶到第一位：Rime 已经排在前 3 的不动，排得更靠后的提到第 3 位。",
    "# 权重 >= 1000 的条目才会像用户自造词一样钉在第一位，只用来纠正 Rime 明显排错的情况。",
    "# 由 Addons/tools/clean_base_phrases.py 清洗：只留 pinyin_simp 里有、拼音对得上的 2~4 字词。",
]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--stats", action="store_true")
    args = ap.parse_args()

    readings: dict[str, set[str]] = {}
    lines = DICT.read_text("utf-8").splitlines()
    for line in lines[lines.index("...") + 1:]:
        parts = line.split("\t")
        if len(parts) >= 2:
            readings.setdefault(parts[0], set()).add(parts[1].replace(" ", ""))

    kept: list[tuple[str, str, int]] = []
    dropped: list[str] = []
    seen: set[tuple[str, str]] = set()
    for line in BASE.read_text("utf-8-sig").splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) < 2:
            continue
        word, code = parts[0].strip(), parts[1].strip().lower()
        try:
            weight = int(float(parts[2])) if len(parts) > 2 else 100
        except ValueError:
            weight = 100
        if (word, code) in seen:
            continue
        seen.add((word, code))
        if 2 <= len(word) <= 4 and code in readings.get(word, ()) and weight < 400:
            kept.append((word, code, min(weight, CAP)))
        else:
            dropped.append(f"{word}/{code}/{weight}")

    print(f"保留 {len(kept)} 条，丢弃 {len(dropped)} 条")
    if args.stats:
        print("丢弃：", " ".join(dropped))
        return 0
    body = "\n".join(HEADER + [f"{w}\t{c}\t{n}" for w, c, n in kept]) + "\n"
    BASE.write_text(body, "utf-8", newline="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
