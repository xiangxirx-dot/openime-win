# SPDX-License-Identifier: GPL-3.0-or-later
#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""把 THUOCL（清华开放中文词库，MIT）的分领域词补进 pinyin_simp.dict.yaml。

THUOCL 每个领域一份 `词<TAB>文档频次(DF)`。数据不放仓库，先下载到任意目录：
    https://github.com/thunlp/THUOCL/tree/master/data   （THUOCL_*.txt）

领域取舍（DOMAINS）：
  · IT / 财经 / 成语 / 饮食 / 汽车 / 医学 / 法律 / 地名 / 动物：收，按各自门槛；
  · 历史名人：不收——人名不该跟常用词抢位（同 import_jieba 跳过 nr 的理由）；
  · 诗词：不收——绝大多数是诗句片段（「山晚云和雪」），没人这么打字。

权重：每个领域单独做「分位数对齐」——DF 的尺度跟各自语料有关，IT 的 100 和医学的 100
不是一回事。拿该领域里词典已有的词，把 DF 分位映射到现有权重的同一分位，再乘该领域的
折扣；重叠样本太少（< 200）的领域退回全局对齐。已有的词一律不动。

写在 `# >>> thuocl` … `# <<< thuocl` 段里，重跑整段替换，--remove 拿掉。

用法：
    python Addons/tools/import_thuocl.py --src <THUOCL 数据目录> --stats
    python Addons/tools/import_thuocl.py --src <THUOCL 数据目录>
    python Addons/tools/import_thuocl.py --remove
"""
from __future__ import annotations

import argparse
import bisect
import pathlib
import re
import sys

TOOL = pathlib.Path(__file__).resolve().parent
REPO = TOOL.parents[1]
DICT = REPO / "resources" / "rime" / "runtime" / "rime-data" / "pinyin_simp.dict.yaml"

BEGIN = "# >>> thuocl (MIT, https://github.com/thunlp/THUOCL) — 由 Addons/tools/import_thuocl.py 生成，别手改"
END = "# <<< thuocl"
# 领域 → (最低 DF, 最长字数, 折扣)
DOMAINS = {
    "IT": (40, 6, 0.7),
    "caijing": (10, 6, 0.7),
    "chengyu": (20, 4, 0.8),
    "food": (30, 5, 0.6),
    "car": (10, 6, 0.6),
    "medical": (20, 6, 0.6),
    "law": (50, 6, 0.6),
    "diming": (400, 5, 0.5),
    "animal": (20, 5, 0.5),
}
MAX_WEIGHT = 800  # 领域词再常用也只是领域词：别压过通用同音词
MIN_WEIGHT = 5
MIN_OVERLAP = 200
CJK = re.compile(r"^[一-鿿]+$")


def read_domain(path: pathlib.Path) -> list[tuple[str, int]]:
    text = path.read_bytes().decode("utf-8-sig", errors="replace").replace("\r\n", "\n").replace("\r", "\n")
    rows = []
    for line in text.split("\n"):
        parts = line.split()
        if len(parts) >= 2:
            try:
                rows.append((parts[0], int(parts[-1])))
            except ValueError:
                pass
    return rows


def strip_block(lines: list[str]) -> list[str]:
    out, inside = [], False
    for line in lines:
        if line.startswith("# >>> thuocl"):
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


def quantile_map(pairs: list[tuple[int, int]]):
    df = sorted(d for d, _ in pairs)
    wt = sorted(w for _, w in pairs)

    def mapped(value: int) -> int:
        q = bisect.bisect_left(df, value) / max(1, len(df) - 1)
        return wt[min(len(wt) - 1, int(q * (len(wt) - 1)))]
    return mapped


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", type=pathlib.Path)
    ap.add_argument("--stats", action="store_true")
    ap.add_argument("--remove", action="store_true")
    args = ap.parse_args()

    text = DICT.open(encoding="utf-8", newline="").read()
    eol = "\r\n" if "\r\n" in text else "\n"
    lines = strip_block(text.split(eol))
    if args.remove:
        DICT.write_text(eol.join(lines + [""]), "utf-8", newline="")
        print("已移除 thuocl 段")
        return 0
    if not args.src or not args.src.is_dir():
        print("用 --src 指向放 THUOCL_*.txt 的目录", file=sys.stderr)
        return 1

    from pypinyin import Style, lazy_pinyin

    have: dict[str, int] = {}
    for line in lines[lines.index("...") + 1:]:
        parts = line.split("\t")
        if len(parts) >= 3 and not line.startswith("#"):
            try:
                have[parts[0]] = max(have.get(parts[0], 0), int(float(parts[2])))
            except ValueError:
                pass

    data = {}
    for name in DOMAINS:
        path = args.src / f"THUOCL_{name}.txt"
        if path.exists():
            data[name] = read_domain(path)
        else:
            print(f"缺 {path.name}，跳过", file=sys.stderr)
    every = [(d, have[w]) for rows in data.values() for w, d in rows if w in have and have[w] > 0]
    global_map = quantile_map(every)

    added: list[str] = []
    report = []
    for name, rows in data.items():
        min_df, max_len, discount = DOMAINS[name]
        overlap = [(d, have[w]) for w, d in rows if w in have and have[w] > 0]
        mapped = quantile_map(overlap) if len(overlap) >= MIN_OVERLAP else global_map
        count = 0
        for word, df in rows:
            if df < min_df or not (2 <= len(word) <= max_len) or not CJK.match(word) or word in have:
                continue
            syllables = [s.lower().replace("ü", "v") for s in lazy_pinyin(word, style=Style.NORMAL, errors="ignore")]
            if len(syllables) != len(word) or not all(s.isascii() and s.isalpha() for s in syllables):
                continue
            weight = max(MIN_WEIGHT, min(MAX_WEIGHT, int(mapped(df) * discount)))
            have[word] = -1
            added.append(f"{word}\t{' '.join(syllables)}\t{weight}")
            count += 1
        report.append(f"{name}: 新增 {count}（对齐样本 {len(overlap)}）")

    print("\n".join(report))
    print(f"合计新增 {len(added)} 条")
    if args.stats:
        step = max(1, len(added) // 60)
        print("样例：", " ".join(r.split("\t")[0] + "/" + r.split("\t")[2] for r in added[::step]))
        return 0
    DICT.write_text(eol.join(lines + ["", BEGIN] + added + [END, ""]), "utf-8", newline="")
    print(f"写入 {DICT}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
