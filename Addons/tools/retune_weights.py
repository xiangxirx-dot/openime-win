# SPDX-License-Identifier: GPL-3.0-or-later
#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""把人名/地名在词典里的权重调回「合理区间」。

背景：`make_lexicon.py` 给技术词用的 9600~12000 权重是为了压过 Rime 的句子合成，
但人名、地名顺手也用了同一档，结果 `zhangli` 里「张丽/张礼」把「张力」挤到第四，
`sunli` 里「孙俪/孙丽」把「顺利」挤到第四。名字是「打全拼能出」就够了，
不该跟常用词抢位次——否则每次打「张力」都要往候选里挑。

规则：
  · 人名（姓、常见名、对话里学到的名字）：2 字 240、3 字 420、4 字 600
  · 地名：2 字 700、3 字 1000、4 字 1400、5 字 1600
只降不升（比目标高的才改），拼音不动。
"""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

TOOL_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOL_DIR))

import make_lexicon as lex  # noqa: E402

BASE = lex.BASE

# 单字绝不动：白/马/方/毛 这些姓氏同时是最常见的字，权重是给「白/马/方」用的。
NAME_WEIGHT = {2: 240, 3: 420, 4: 600, 5: 800}
PLACE_WEIGHT = {2: 1500, 3: 2000, 4: 2200, 5: 2400, 6: 2600}


def weight_for(word: str, table: dict[int, int]) -> int:
    return table.get(len(word), table[max(table)])


def original_words() -> set[str]:
    """git 里提交过的那一版词典 = 原本就有的词（美国/明亮/美满 这类既是地名又常用）。
    只给「我们自己后加进去的」名字降权，原本的词一个都不碰。"""
    try:
        out = subprocess.run(["git", "show", "HEAD:resources/rime/runtime/rime-data/pinyin_simp.dict.yaml"],
                             cwd=str(TOOL_DIR.parent.parent), capture_output=True, text=True,
                             encoding="utf-8", errors="replace")
        body = out.stdout.splitlines()
    except Exception:
        return set()
    words: set[str] = set()
    try:
        start = body.index("...") + 1
    except ValueError:
        start = 0
    for line in body[start:]:
        head = line.split("\t", 1)[0].strip()
        if head and not head.startswith("#"):
            words.add(head)
    return words


def counts() -> tuple[set[str], set[str]]:
    names = set(lex.SURNAME_WORDS) | set(lex.NAME_WORDS)
    places = set(lex.PLACE_WORDS)
    return names, places


def retune(apply: bool) -> int:
    names, places = counts()
    original = original_words()
    print(f"原版词典 {len(original)} 词，其中名字/地名重叠 {len((names | places) & original)} 条（这些不动）")
    text = BASE.read_text("utf-8")
    crlf = "\r\n" in text
    lines = text.split("\r\n") if crlf else text.split("\n")
    changed = 0
    report: list[tuple[str, int, int]] = []
    for i, line in enumerate(lines):
        parts = line.split("\t")
        if len(parts) < 3:
            continue
        word = parts[0]
        if len(word) < 2:
            continue  # 单字姓氏就是常用字本身，改了会把「马/白/方」打坏
        if word not in names and word not in places:
            continue
        if word in original:
            continue  # 原本就收的词（美国/明亮/美满…）权重是真实的，别动
        try:
            current = int(float(parts[2]))
        except ValueError:
            continue
        target = weight_for(word, NAME_WEIGHT if word in names else PLACE_WEIGHT)
        if current <= target:
            continue
        report.append((word, current, target))
        if apply:
            lines[i] = f"{word}\t{parts[1]}\t{target}"
            changed += 1
    for word, current, target in report[:15]:
        print(f"  {word}\t{current} → {target}")
    print(f"{'已改' if apply else '将改'} {len(report) if not apply else changed} 条（人名 {len(names)}、地名 {len(places)}）")
    if apply and changed:
        BASE.write_text(("\r\n" if crlf else "\n").join(lines), "utf-8", newline="")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--apply", action="store_true", help="真写盘")
    args = ap.parse_args()
    return retune(args.apply)


if __name__ == "__main__":
    raise SystemExit(main())
