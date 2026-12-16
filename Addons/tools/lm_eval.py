# SPDX-License-Identifier: GPL-3.0-or-later
#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""离线实验：用 n-gram 语言模型给整句候选打分，看首选准确率能不能追上微软拼音。

不碰输入法本身。流程：
  1. 读语料（默认 Addons/tools/out/lm_corpus.jsonl，由 lm_corpus.py 生成），按标点切成短句；
     含有评测句的语料行先剔掉，免得分数虚高。
  2. 训练字级 n-gram（插值 Kneser-Ney，默认 3 元）。
  3. 对评测集每句拼音：用现有词典（pinyin_simp + openime_extra）里拼音对得上的词和字搭成词图，
     束搜索找语言模型分数最高的整句；词典权重作为一个小先验（--prior）。
  4. 和评测集里记下的微软拼音首选、OpenIME 首选比准确率。

    python Addons/tools/lm_eval.py                       # 默认参数
    python Addons/tools/lm_eval.py --order 4 --prior 0.2
    python Addons/tools/lm_eval.py --show 30             # 多列几句错例

输入法用的模型（rime-data/openime_lm.bin，引擎 App/src/char_lm.cpp 读）这样重新生成：
    python Addons/tools/lm_eval.py --order 3 --prune 0 --export resources/rime/runtime/rime-data/openime_lm.bin

评测集：docs/windows-pinyin-comparison.tsv（noisy 组是带错字的拼音，这里不做纠错，只作参考）。
"""
from __future__ import annotations

import argparse
import collections
import csv
import json
import math
import pathlib
import re
import sys
import time

TOOL = pathlib.Path(__file__).resolve().parent
REPO = TOOL.parent.parent
RIME = REPO / "resources" / "rime" / "runtime" / "rime-data"
DICTS = [RIME / "pinyin_simp.dict.yaml", RIME / "openime_extra.dict.yaml"]
BENCH = REPO / "docs" / "windows-pinyin-comparison.tsv"
CORPUS = TOOL / "out" / "lm_corpus.jsonl"
SEED = TOOL / "lm_seed.txt"   # 手写的补充语料：生成语料里缺的日常说法（是的、叠词）
CJK_RUN = re.compile(r"[一-鿿]+")
BOS, EOS = "^", "$"


# ── 语料 ────────────────────────────────────────────────────────────────────
def read_corpus(paths: list[pathlib.Path]) -> list[str]:
    out = []
    for path in paths:
        for line in path.read_text("utf-8").splitlines():
            if path.suffix == ".jsonl":
                try:
                    items = json.loads(line).get("sentences") or []
                except ValueError:
                    continue
            elif line.lstrip().startswith("#"):
                continue
            else:
                items = [line]
            for item in items:
                out.extend(CJK_RUN.findall(item))
    return out


def drop_leaks(segments: list[str], targets: list[str]) -> tuple[list[str], int]:
    """剔掉含评测句（四字以上）的语料段，以及被评测句整段包含的四字以上语料段。

    评测集里有「可以」「你好」「谢谢」「知道」这种两三个字的目标，它们就是普通词：以前按「含有就剔」，
    凡是含这些词的语料段全被剔掉，模型里连「可以」「你好」这两个字的搭配都没有（叠词拆成「可一颗一」）。
    短目标只剔和它一模一样的整段。
    """
    targets = sorted(set(targets), key=len)
    whole = set(targets)
    long_targets = [t for t in targets if len(t) >= 4]
    kept, dropped = [], 0
    for seg in segments:
        if seg in whole or any(t in seg for t in long_targets if len(t) <= len(seg)) or (
                len(seg) >= 4 and any(seg in t for t in targets if len(t) > len(seg))):
            dropped += 1
        else:
            kept.append(seg)
    return kept, dropped


# ── 插值 Kneser-Ney 字级 n-gram ─────────────────────────────────────────────
class KneserNey:
    def __init__(self, order: int, discount: float = 0.75):
        self.n, self.d = order, discount

    def train(self, segments: list[str]) -> None:
        n = self.n
        top = collections.Counter()
        for seg in segments:
            text = BOS * (n - 1) + seg + EOS
            for i in range(n - 1, len(text)):
                top[text[i - n + 1:i + 1]] += 1
        # counts[k]：k 元的计数；最高阶用真实次数，低阶用「左边接过几种不同的字」（续接计数）。
        counts: list[dict[str, int]] = [dict() for _ in range(n + 1)]
        counts[n] = dict(top)
        for k in range(n, 1, -1):
            lower = collections.Counter()
            for gram in counts[k]:
                lower[gram[1:]] += 1
            counts[k - 1] = dict(lower)
        # 每个上下文：总次数、后面接过几种字
        self.total: list[dict[str, int]] = [dict() for _ in range(n + 1)]
        self.types: list[dict[str, int]] = [dict() for _ in range(n + 1)]
        for k in range(1, n + 1):
            tot, typ = collections.defaultdict(int), collections.defaultdict(int)
            for gram, c in counts[k].items():
                tot[gram[:-1]] += c
                typ[gram[:-1]] += 1
            self.total[k], self.types[k] = dict(tot), dict(typ)
        self.counts = counts
        self.vocab = len(counts[1]) + 1
        self.cache: dict[str, float] = {}

    def prob(self, context: str, char: str) -> float:
        """P(char | context)，context 取最后 n-1 个字。"""
        p = 1.0 / self.vocab
        for k in range(1, self.n + 1):
            h = context[len(context) - (k - 1):] if k > 1 else ""
            if k > 1 and len(h) < k - 1:
                break
            tot = self.total[k].get(h)
            if not tot:
                continue
            c = self.counts[k].get(h + char, 0)
            p = max(c - self.d, 0) / tot + self.d * self.types[k][h] / tot * p
        return p

    def logp(self, context: str, char: str) -> float:
        key = context + "\t" + char
        v = self.cache.get(key)
        if v is None:
            v = math.log(self.prob(context, char))
            self.cache[key] = v
        return v

    def export(self, path: pathlib.Path, prune: int) -> dict[str, int]:
        """写成引擎读的二进制（格式见 BinaryLM）。只支持 3 元。

        存的是「回退形式」：见过的 n 元组存完整的插值概率，每个上下文存它的回退系数 γ；
        查不到的 n 元组 = γ(上下文) × 低一阶概率，和插值 Kneser-Ney 完全等价。
        prune：最高阶里出现次数 ≤ prune 的组合不存（查时走回退），模型能小一大半。"""
        import struct
        if self.n != 3:
            raise SystemExit("export 只支持 --order 3")

        def key(text: str) -> int:
            k = 0
            for ch in text:
                k = (k << 16) | ord(ch)
            return k

        def gamma(k: int, h: str) -> float:
            return self.d * self.types[k][h] / self.total[k][h]

        uni = sorted((key(g), math.log(self.prob("", g))) for g in self.counts[1])
        bi = sorted((key(g), math.log(self.prob(g[0], g[1]))) for g in self.counts[2])
        tri = sorted((key(g), math.log(self.prob(g[:2], g[2]))) for g, c in self.counts[3].items() if c > prune)
        ctx1 = sorted((key(h), math.log(gamma(2, h))) for h in self.total[2])
        ctx2 = sorted((key(h), math.log(gamma(3, h))) for h in self.total[3])
        floor = math.log(self.d * self.types[1][""] / self.total[1][""] / self.vocab)
        with path.open("wb") as f:
            f.write(b"OLM1")
            f.write(struct.pack("<6I", 3, len(tri), len(uni), len(bi), len(ctx1), len(ctx2)))
            f.write(struct.pack("<f", floor))
            # 三元表的键要 48 位，用 u64 放最前面（头 32 字节，正好 8 字节对齐）；其余键都 ≤ 2 个字，u32 就够。
            f.write(struct.pack(f"<{len(tri)}Q", *(k for k, _ in tri)))
            f.write(struct.pack(f"<{len(tri)}f", *(v for _, v in tri)))
            for table in (uni, bi, ctx1, ctx2):
                f.write(struct.pack(f"<{len(table)}I", *(k for k, _ in table)))
                f.write(struct.pack(f"<{len(table)}f", *(v for _, v in table)))
        return {"uni": len(uni), "bi": len(bi), "tri": len(tri), "ctx1": len(ctx1), "ctx2": len(ctx2),
                "bytes": path.stat().st_size}


class BinaryLM:
    """读 export 写出的文件，查法和 C++ 引擎（App/src/char_lm.cpp）一模一样，用来对拍。

    文件（小端）：'OLM1' | u32 阶数(3) | u32 ×5 条数（tri, uni, bi, ctx1, ctx2）| f32 未见字的对数概率 |
    然后按这个顺序每张表：键[条数]（升序；每字 16 位，靠前的字在高位；tri 用 u64，其余 u32）+ f32 自然对数值[条数]。
    tri：三元组 → log P(c|h1h2)；bi：二元 → log P(c|h)；uni：字 → log P(c)；
    ctx2/ctx1：两字/一字上下文 → log γ（回退系数）。"""

    def __init__(self, path: pathlib.Path):
        import struct
        data = path.read_bytes()
        if data[:4] != b"OLM1":
            raise SystemExit(f"{path} 不是 OLM1 模型")
        order, *sizes = struct.unpack_from("<6I", data, 4)
        (self.floor,) = struct.unpack_from("<f", data, 28)
        at = 32
        tables = []
        for i, size in enumerate(sizes):
            width = "Q" if i == 0 else "I"
            keys = struct.unpack_from(f"<{size}{width}", data, at); at += struct.calcsize(width) * size
            vals = struct.unpack_from(f"<{size}f", data, at); at += 4 * size
            tables.append(dict(zip(keys, vals)))
        tri, uni, bi, ctx1, ctx2 = tables
        self.tables = [uni, bi, tri, ctx1, ctx2]
        self.n = order
        self.cache: dict[str, float] = {}

    def logp(self, context: str, char: str) -> float:
        uni, bi, tri, ctx1, ctx2 = self.tables
        h1, h2, c = ord(context[-2]), ord(context[-1]), ord(char)
        v = tri.get((h1 << 32) | (h2 << 16) | c)
        if v is not None:
            return v
        g = ctx2.get((h1 << 16) | h2, 0.0)
        v = bi.get((h2 << 16) | c)
        if v is not None:
            return g + v
        return g + ctx1.get(h2, 0.0) + uni.get(c, self.floor)


# ── 词图 ────────────────────────────────────────────────────────────────────
def load_lexicon(max_single: int) -> tuple[dict[str, list[tuple[str, float]]], int]:
    raw: dict[str, dict[str, float]] = collections.defaultdict(dict)
    for path in DICTS:
        if not path.exists():
            continue
        lines = path.read_text("utf-8").splitlines()
        start = lines.index("...") + 1 if "..." in lines else 0
        for line in lines[start:]:
            if not line or line.startswith("#"):
                continue
            parts = line.split("\t")
            if len(parts) < 2 or not CJK_RUN.fullmatch(parts[0]):
                continue
            weight = float(parts[2]) if len(parts) >= 3 and parts[2].replace(".", "", 1).isdigit() else 1.0
            key = parts[1].replace(" ", "")
            if weight > raw[key].get(parts[0], -1):
                raw[key][parts[0]] = weight
    lex: dict[str, list[tuple[str, float]]] = {}
    longest = 0
    for key, words in raw.items():
        ranked = sorted(words.items(), key=lambda kv: -kv[1])
        singles = [kv for kv in ranked if len(kv[0]) == 1][:max_single]
        multi = [kv for kv in ranked if len(kv[0]) > 1]
        ranked = singles + multi
        total = sum(w for _, w in ranked) + len(ranked)
        # 先验：同一拼音下这个词占的权重份额（对数）
        lex[key] = [(w, math.log((weight + 1) / total)) for w, weight in ranked]
        longest = max(longest, len(key))
    return lex, longest


def decode(code: str, lm: KneserNey, lex, longest: int, beam: int, prior: float, top: int) -> list[str]:
    n = len(code)
    ctx = lm.n - 1
    states: list[dict[str, tuple[float, str]]] = [dict() for _ in range(n + 1)]
    states[0][BOS * ctx] = (0.0, "")
    for i in range(n):
        if not states[i]:
            continue
        frontier = sorted(states[i].values(), key=lambda x: -x[0])[:beam]
        edges = []
        for j in range(i + 1, min(n, i + longest) + 1):
            for word, lp in lex.get(code[i:j], ()):
                edges.append((j, word, prior * lp))
        for score, text in frontier:
            history = (BOS * ctx + text)
            for j, word, bonus in edges:
                s = score + bonus
                h = history
                for ch in word:
                    s += lm.logp(h[-ctx:] if ctx else "", ch)
                    h += ch
                key = h[-ctx:] if ctx else ""
                old = states[j].get(key)
                if old is None or s > old[0]:
                    states[j][key] = (s, text + word)
    finals = []
    for key, (score, text) in states[n].items():
        finals.append((score + lm.logp(key, EOS), text))
    finals.sort(key=lambda x: -x[0])
    seen, out = set(), []
    for _, text in finals:
        if text not in seen:
            seen.add(text)
            out.append(text)
        if len(out) >= top:
            break
    return out


# ── 主流程 ──────────────────────────────────────────────────────────────────
def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--corpus", nargs="*", type=pathlib.Path, default=[CORPUS, SEED])
    ap.add_argument("--order", type=int, default=3)
    ap.add_argument("--discount", type=float, default=0.75)
    ap.add_argument("--prior", type=float, default=0.3, help="词典权重先验的系数，0 = 只看语言模型")
    ap.add_argument("--beam", type=int, default=40)
    ap.add_argument("--max-single", type=int, default=40, help="每个音节最多考虑几个单字（按词典权重）")
    ap.add_argument("--limit", type=int, default=0, help="只评测前 N 句（调参用）")
    ap.add_argument("--show", type=int, default=15)
    ap.add_argument("--out", type=pathlib.Path, default=TOOL / "out" / "lm_eval.json")
    ap.add_argument("--prune", type=int, default=1, help="导出时最高阶丢掉出现次数 ≤ N 的组合")
    ap.add_argument("--export", type=pathlib.Path, help="训练完写成引擎用的二进制模型，然后用它评测")
    ap.add_argument("--model", type=pathlib.Path, help="不训练，直接读已导出的二进制模型评测")
    args = ap.parse_args()

    rows = list(csv.DictReader(BENCH.open(encoding="utf-8-sig"), delimiter="\t"))
    if args.limit:
        rows = rows[:args.limit]
    t0 = time.time()
    if args.model:
        lm = BinaryLM(args.model)
        print(f"读模型 {args.model}（{args.model.stat().st_size / 1e6:.1f} MB）", flush=True)
    else:
        missing = [p for p in args.corpus if not p.exists()]
        if missing:
            print(f"找不到语料：{missing[0]}（先跑 lm_corpus.py fetch）", file=sys.stderr)
            return 1
        segments = read_corpus(args.corpus)
        all_targets = [r["目标"] for r in csv.DictReader(BENCH.open(encoding="utf-8-sig"), delimiter="\t")]
        segments, dropped = drop_leaks(segments, all_targets)
        chars = sum(len(s) for s in segments)
        print(f"语料 {len(segments)} 段、{chars / 1e4:.0f} 万字（剔掉含评测句的 {dropped} 段）", flush=True)
        lm = KneserNey(args.order, args.discount)
        lm.train(segments)
        print(f"{args.order} 元模型训练完 {time.time() - t0:.0f} 秒；{len(lm.counts[args.order])} 个 {args.order} 元组", flush=True)
        if args.export:
            sizes = lm.export(args.export, args.prune)
            print(f"导出 {args.export}：{sizes}", flush=True)
            lm = BinaryLM(args.export)
    lex, longest = load_lexicon(args.max_single)
    print(f"词典拼音键 {len(lex)}", flush=True)

    results = []
    t1 = time.time()
    for idx, row in enumerate(rows, 1):
        cands = decode(row["拼音"], lm, lex, longest, args.beam, args.prior, 5)
        results.append(dict(group=row["分组"], target=row["目标"], code=row["拼音"], win=row["Windows转换接口首选"],
                            openime=row["OpenIME首选"], lm=cands))
        if idx % 50 == 0:
            print(f"  解码 {idx}/{len(rows)}  {(time.time() - t1) / idx:.2f} 秒/句", flush=True)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(results, ensure_ascii=False, indent=1), "utf-8")

    print(f"\n{'组':<6}{'句数':>5}{'微软':>7}{'OpenIME':>9}{'n-gram':>8}{'n-gram前五':>11}")
    for group in ("全部", "guard", "held", "noisy"):
        sub = [r for r in results if group == "全部" or r["group"] == group]
        if not sub:
            continue
        win = sum(r["win"] == r["target"] for r in sub)
        ime = sum(r["openime"] == r["target"] for r in sub)
        lm1 = sum(bool(r["lm"]) and r["lm"][0] == r["target"] for r in sub)
        lm5 = sum(r["target"] in r["lm"] for r in sub)
        print(f"{group:<6}{len(sub):>5}{win:>7}{ime:>9}{lm1:>8}{lm5:>11}")
    fixed = [r for r in results if r["lm"] and r["lm"][0] == r["target"] and r["openime"] != r["target"]]
    broke = [r for r in results if r["openime"] == r["target"] and (not r["lm"] or r["lm"][0] != r["target"])]
    print(f"\n比 OpenIME 现在：改对 {len(fixed)} 句，改坏 {len(broke)} 句")
    for title, items in (("改对的", fixed), ("改坏的", broke),
                         ("仍然错的", [r for r in results if r["group"] != "noisy" and (not r["lm"] or r["lm"][0] != r["target"])])):
        print(f"--- {title}（前 {args.show}）")
        for r in items[:args.show]:
            print(f"  {r['target']}  |  OpenIME {r['openime']}  |  n-gram {r['lm'][0] if r['lm'] else '(无)'}")
    print(f"\n明细写在 {args.out}")
    return 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    raise SystemExit(main())
