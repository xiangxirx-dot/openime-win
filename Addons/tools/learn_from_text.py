# SPDX-License-Identifier: GPL-3.0-or-later
#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""从一段文字（对话、聊天记录、文章）里抽词，补进拼音词库。

思路：不做分词模型，只做「n-gram + 过滤器」，然后把候选列出来人工过一遍。

  1. 按非汉字切开，只留 CJK 串；
  2. 枚举 2~6 字的子串，统计出现次数；
  3. 已经在 `pinyin_simp.dict.yaml` 里的丢掉；
  4. 丢掉首尾是虚词/代词的碎片（"的了是我你..."、"的边界"、"别写成"）；
  5. 长的优先：若某个更长的子串出现次数不少于它，短的就是碎片，丢掉；
  6. 剩下的按 次数 × 长度 排序，列出来（默认前 300 条）。

用法：

    python learn_from_text.py data/dialogue_01.txt            # 只列候选
    python learn_from_text.py data/dialogue_01.txt --out cand.txt
    python learn_from_text.py --only cand.txt --merge --apply # 合进主词典

`--only` 里的文件一行一个词，可以用 `#` 注释；这就是「人工过一遍」之后的清单。
"""

from __future__ import annotations

import argparse
import collections
import sys
from pathlib import Path

TOOL_DIR = Path(__file__).resolve().parent
REPO_DIR = TOOL_DIR.parent.parent
BASE = REPO_DIR / "resources" / "rime" / "runtime" / "rime-data" / "pinyin_simp.dict.yaml"
EXTRA = REPO_DIR / "resources" / "rime" / "runtime" / "rime-data" / "openime_extra.dict.yaml"

# 出现在词首/词尾就说明这是切碎的句子，不是词
EDGE_JUNK = set(
    "的了着过是在有和与就也都很不没别把被让给对从向以为之而且所以但如果这那你我他她它们"
    "上下中里外前后时个就才还又再更最太挺好多少几个么吧呢啊呀嘛哦就行会说要想去来到做"
    "一二三四五六七八九十几每各某啥谁哪怎样"
)

# 这些组合即使能切出来也不收
BLOCK = {
    "什么", "这个", "那个", "一下", "一遍", "一点", "一边", "一起", "一句", "一份", "一张", "一条",
    "谢谢", "看看", "想过", "写成", "写完", "改完", "补了", "发了", "觉得", "知道", "明白",
}

CJK_MIN, CJK_MAX = 0x4E00, 0x9FFF


def load_base() -> tuple[set[str], dict[str, str]]:
    words: set[str] = set()
    pinyin: dict[str, str] = {}
    if not BASE.exists():
        return words, pinyin
    body = BASE.read_text("utf-8", errors="replace").splitlines()
    try:
        start = body.index("...") + 1
    except ValueError:
        start = 0
    for line in body[start:]:
        parts = line.split("\t")
        if len(parts) >= 2 and parts[0].strip() and not parts[0].startswith("#"):
            words.add(parts[0])
            pinyin.setdefault(parts[0], parts[1])
    return words, pinyin


def cjk_runs(text: str) -> list[str]:
    runs: list[str] = []
    cur: list[str] = []
    for ch in text:
        if CJK_MIN <= ord(ch) <= CJK_MAX:
            cur.append(ch)
        else:
            if len(cur) >= 2:
                runs.append("".join(cur))
            cur = []
    if len(cur) >= 2:
        runs.append("".join(cur))
    return runs


def candidates(text: str, base: set[str], min_len: int = 2, max_len: int = 6) -> list[tuple[str, int]]:
    counts: collections.Counter[str] = collections.Counter()
    for run in cjk_runs(text):
        n = len(run)
        for i in range(n):
            for length in range(min_len, max_len + 1):
                if i + length > n:
                    break
                piece = run[i : i + length]
                if piece in base or piece in BLOCK:
                    continue
                if piece[0] in EDGE_JUNK or piece[-1] in EDGE_JUNK:
                    continue
                counts[piece] += 1

    # 长的优先：如果某个更长的候选出现次数不少于自己，说明自己是从长词里切出来的碎片
    survivors: list[tuple[str, int]] = []
    items = sorted(counts.items(), key=lambda kv: (-len(kv[0]), -kv[1]))
    kept: dict[str, int] = {}
    for word, count in items:
        fragment = False
        for longer, longer_count in kept.items():
            if longer_count >= count and word in longer:
                fragment = True
                break
        if not fragment:
            kept[word] = count
    survivors = [(w, c) for w, c in kept.items()]
    survivors.sort(key=lambda kv: (-(kv[1] * len(kv[0])), -len(kv[0]), kv[0]))
    return survivors


def pinyin_of(word: str, base_pinyin: dict[str, str]) -> str:
    if word in base_pinyin:
        return base_pinyin[word]
    try:
        from pypinyin import Style, lazy_pinyin
    except ImportError:
        return ""
    syllables = [s.lower().replace("ü", "v") for s in lazy_pinyin(word, style=Style.NORMAL)]
    return " ".join(syllables)


def weight_of(word: str) -> int:
    # 新词要跟 make_lexicon.py 一个量级（9600~12000）：整串拼音打下来时对手是 Rime 的
    # 句子合成，权重只有 3000 的词会被「开飞机」「联合罗因」这种合成结果压住（实测）。
    # 已经在词典里的词不走这个值，merge 里仍按 3000 封顶。
    return {2: 9600, 3: 12000, 4: 12000, 5: 11000, 6: 10000}.get(len(word), 9000)


def merge(rows: list[tuple[str, str, int]], apply: bool, force: bool = False) -> tuple[int, int]:
    if not apply:
        return 0, 0
    text = BASE.read_text("utf-8")
    crlf = "\r\n" in text
    lines = text.split("\r\n") if crlf else text.split("\n")
    index = {}
    for i, line in enumerate(lines):
        head = line.split("\t", 1)[0]
        if "\t" in line and head and head not in index:
            index[head] = i
    added = replaced = 0
    for word, pinyin, weight in rows:
        if word in index:
            parts = lines[index[word]].split("\t")
            try:
                current = int(float(parts[2])) if len(parts) > 2 else 0
            except ValueError:
                current = 0
            # force：这次学到的词本来就该按算出来的权重写（先用低权重试过一轮再抬，
            # 不能因为「它已经在词典里」就被 3000 封顶卡住）。
            target = weight if force else max(current, min(weight, 3000))
            row = f"{word}\t{parts[1]}\t{target}"
            if lines[index[word]] != row:
                lines[index[word]] = row
                replaced += 1
        else:
            lines.append(f"{word}\t{pinyin}\t{weight}")
            index[word] = len(lines) - 1
            added += 1
    BASE.write_text(("\r\n" if crlf else "\n").join(lines), "utf-8", newline="")
    return added, replaced


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("text", nargs="?", help="对话/文章文件（UTF-8）")
    ap.add_argument("--out", help="把候选写到这个文件，一行一个词")
    ap.add_argument("--limit", type=int, default=300)
    ap.add_argument("--only", help="只处理这个清单文件（人工过完的）")
    ap.add_argument("--merge", action="store_true", help="并进 pinyin_simp.dict.yaml")
    ap.add_argument("--apply", action="store_true", help="真写盘（否则只打印计划）")
    ap.add_argument("--force", action="store_true", help="已有的词也按算出来的权重改写")
    args = ap.parse_args()

    base, base_pinyin = load_base()

    if args.only:
        words = []
        for line in Path(args.only).read_text("utf-8").splitlines():
            word = line.split("#", 1)[0].strip()
            if word and len(word) >= 2:
                words.append(word)
        rows = [(w, pinyin_of(w, base_pinyin), weight_of(w)) for w in words]
        rows = [r for r in rows if r[1]]
        for word, pinyin, weight in rows:
            state = "已有" if word in base else "新增"
            print(f"{state}\t{word}\t{pinyin}\t{weight}")
        print(f"共 {len(rows)} 条，其中新增 {sum(1 for r in rows if r[0] not in base)}")
        if args.merge:
            added, replaced = merge(rows, args.apply, args.force)
            print(("已写入" if args.apply else "计划写入") + f"：新增 {added}、改写 {replaced}")
        return 0

    if not args.text:
        ap.error("要么给一个文本文件，要么用 --only 给清单")
    text = Path(args.text).read_text("utf-8", errors="replace")
    print(f"正文 {len(text)} 字，汉字串 {len(cjk_runs(text))} 段", file=sys.stderr)
    found = candidates(text, base)[: args.limit]
    for word, count in found:
        print(f"{count}\t{word}\t{pinyin_of(word, base_pinyin)}")
    if args.out:
        Path(args.out).write_text("\n".join(w for w, _ in found) + "\n", "utf-8")
        print(f"写到 {args.out}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
