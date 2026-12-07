# SPDX-License-Identifier: GPL-3.0-or-later
#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""穷举拼音，让 DeepSeek Flash 给每个拼音串列出用户最可能想打的 5 个词，校验后并进词库。

三步，每步都能单独跑、能中断后接着跑：

  plan   列出要问的拼音串，估算请求数和花费（不联网）。
  fetch  按批调用 DeepSeek，回答逐条追加到 Addons/tools/out/llm_pinyin.jsonl（已问过的自动跳过）。
  merge  校验回答（汉字、字数 = 音节数、每个字确实有这个读音），写进 pinyin_simp.dict.yaml
         末尾的 `# >>> llm` … `# <<< llm` 段：
           · 只新增词典里没有的 (词, 拼音)，多字词还必须是 jieba 词表里有的（挡掉模型硬凑的词），
             一律低权重，只补缺、不压过常用词；词典已有的词权重一律不动。
  remove 拿掉整段（兼容旧版 merge 留下的抬权重记录，会一并还原），词典回到 merge 之前。

穷举范围（--levels，默认 1,2,3）：
  1  全部单音节（split.cpp 的音节表，约 410 个）；
  2  全部两音节组合（约 17 万个，大多数是没意义的组合，模型会回空列表）；
  3/4  词典里已经出现过的三、四音节拼写（全排列是千万到百亿级，不现实）。

API key 只从环境变量 DEEPSEEK_API_KEY 读，不写进任何文件：
    $env:DEEPSEEK_API_KEY = "sk-..."
    python Addons/tools/llm_lexicon.py plan
    python Addons/tools/llm_lexicon.py fetch --limit 200      # 先小批试一下看质量
    python Addons/tools/llm_lexicon.py fetch                  # 全量（可随时 Ctrl+C，重跑会接着问）
    python Addons/tools/llm_lexicon.py merge --stats          # 只看会改多少
    python Addons/tools/llm_lexicon.py merge
    python Addons/tools/llm_lexicon.py remove
"""
from __future__ import annotations

import argparse
import concurrent.futures as futures
import json
import os
import pathlib
import random
import re
import sys
import threading
import time
import urllib.error
import urllib.request

TOOL = pathlib.Path(__file__).resolve().parent
REPO = TOOL.parents[1]
DICT = REPO / "resources" / "rime" / "runtime" / "rime-data" / "pinyin_simp.dict.yaml"
SPLIT = REPO / "App" / "src" / "split.cpp"
OUT = TOOL / "out"
# 可用 OPENIME_LLM_CACHE 指到别处（测试时别碰真正的缓存）。
CACHE = pathlib.Path(os.environ.get("OPENIME_LLM_CACHE") or OUT / "llm_pinyin.jsonl")

BEGIN = "# >>> llm (DeepSeek 生成，Addons/tools/llm_lexicon.py merge 写入) — 别手改"
END = "# <<< llm"
RAISE_TAG = "# raise\t"   # 段内注释：# raise<TAB>词<TAB>拼音<TAB>原权重<TAB>新权重

DEFAULT_MODEL = "deepseek-flash"
DEFAULT_BASE = "https://api.deepseek.com"
# 全量跑完后的抽查结论（2026-12）：
#   · 两音节的 17 万种组合大多不成词，模型照样凑满 5 个（卖瓜、床能、猫粥），jieba 词表里没有的新词几乎全是编的；
#   · 模型的名次不如词典原有词频靠谱（renshi 认识→人事、yishu 艺术→一树），按名次抬权重弊大于利。
# 所以只补缺：新多字词必须 jieba 的 35 万词表里也有，统一给低权重，不压过任何常用词；已有词一律不动。
NEW_WEIGHT = 100
SINGLE_WEIGHT = 50
CJK = re.compile(r"^[一-鿿]+$")

SYSTEM_PROMPT = """你是中文拼音输入法的词库专家。用户会给你一批不带声调的全拼拼音串（音节之间用空格分开）。
对每个拼音串，列出普通用户用拼音输入法整串打出这个拼音时，最可能想要的简体中文词或短语，最多 5 个，最常用的排在最前。
硬性要求：
1. 词的字数必须等于音节数，每个字的读音必须和对应音节一致（多音字只要有这个读音就行，声调不限）。
2. 只用简体字；不要标点、数字、字母；不要生造词、不要冷僻人名地名，除非它确实是大家常打的。
3. 两音节以上如果没有一个正常的词，就返回空列表 []，不要硬凑。单音节给最常用的单字。
4. 只输出 json，键是原样的拼音串，值是词的数组。
示例输入：
zhong guo
hui
xi an
qiu ran
示例输出：
{"zhong guo": ["中国", "种果", "中锅"], "hui": ["会", "回", "汇", "灰", "惠"], "xi an": ["西安", "喜安", "希安"], "qiu ran": []}"""


# ── 拼音 ────────────────────────────────────────────────────────────────────
def syllable_table() -> list[str]:
    text = SPLIT.read_text("utf-8")
    block = text[text.index("kSyllables[] = {"):]
    block = block[:block.index("};")]
    return re.findall(r'"([a-z]+)"', block)


def dict_lines() -> tuple[list[str], str]:
    text = DICT.open(encoding="utf-8", newline="").read()
    eol = "\r\n" if "\r\n" in text else "\n"
    return text.split(eol), eol


def dict_codes(lines: list[str], sizes: set[int]) -> set[str]:
    codes = set()
    for line in lines[lines.index("...") + 1:]:
        if line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) >= 2 and len(parts[1].split()) in sizes:
            codes.add(parts[1])
    return codes


def enumerate_codes(levels: set[int]) -> list[str]:
    syllables = syllable_table()
    allowed = set(syllables)
    codes: list[str] = []
    if 1 in levels:
        codes += syllables
    if 2 in levels:
        codes += [f"{a} {b}" for a in syllables for b in syllables]
    deep = {n for n in levels if n >= 3}
    if deep:
        lines, _ = dict_lines()
        extra = sorted(c for c in dict_codes(lines, deep) if all(s in allowed for s in c.split()))
        codes += extra
    return codes


def readings_of(char: str) -> set[str]:
    from pypinyin import Style, pinyin
    out = set()
    for item in pinyin(char, style=Style.NORMAL, heteronym=True, errors="ignore"):
        for reading in item:
            out.add(reading.lower().replace("ü", "v"))
    return out


def word_fits(word: str, code: str, cache: dict[str, set[str]]) -> bool:
    syllables = code.split()
    if not CJK.match(word) or len(word) != len(syllables):
        return False
    for char, syllable in zip(word, syllables):
        if char not in cache:
            cache[char] = readings_of(char)
        if syllable not in cache[char]:
            return False
    return True


# ── 缓存 ────────────────────────────────────────────────────────────────────
def load_cache() -> dict[str, list[str]]:
    done: dict[str, list[str]] = {}
    if CACHE.exists():
        for line in CACHE.read_text("utf-8").splitlines():
            try:
                row = json.loads(line)
                done[row["code"]] = row["words"]
            except (ValueError, KeyError):
                continue   # 中断时写了半行：忽略，下次重问
    return done


# ── DeepSeek ────────────────────────────────────────────────────────────────
class Client:
    def __init__(self, base: str, model: str, key: str, timeout: float):
        self.url = base.rstrip("/") + "/chat/completions"
        self.model, self.key, self.timeout = model, key, timeout
        self.lock = threading.Lock()
        self.usage = {"prompt_tokens": 0, "completion_tokens": 0, "prompt_cache_hit_tokens": 0, "reasoning_tokens": 0}
        # 关掉「思考」：每个拼音只要 5 个词，思考模式会先写一大段推理再答，慢几十倍还按输出计费。
        # 接口不认这个参数时自动去掉重来（只试一次）。
        self.thinking_off = True

    def ask(self, codes: list[str]) -> dict[str, list[str]]:
        payload = {
            "model": self.model,
            "messages": [
                {"role": "system", "content": SYSTEM_PROMPT},
                {"role": "user", "content": "\n".join(codes)},
            ],
            "response_format": {"type": "json_object"},
            "temperature": 0.2,
            "max_tokens": 120 + 60 * len(codes),
        }
        delay = 2.0
        for attempt in range(6):
            if self.thinking_off:
                payload["thinking"] = {"type": "disabled"}
            else:
                payload.pop("thinking", None)
            body = json.dumps(payload).encode("utf-8")
            request = urllib.request.Request(self.url, data=body, headers={
                "Content-Type": "application/json",
                "Authorization": f"Bearer {self.key}",
            })
            try:
                with urllib.request.urlopen(request, timeout=self.timeout) as response:
                    reply = json.loads(response.read().decode("utf-8"))
                content = reply["choices"][0]["message"].get("content") or ""
                usage = reply.get("usage") or {}
                details = usage.get("completion_tokens_details") or {}
                with self.lock:
                    for key in ("prompt_tokens", "completion_tokens", "prompt_cache_hit_tokens"):
                        self.usage[key] += int(usage.get(key) or 0)
                    self.usage["reasoning_tokens"] += int(details.get("reasoning_tokens") or 0)
                if not content.strip():
                    raise ValueError("空回答（JSON 模式下模型没给出合法 JSON）")
                parsed = json.loads(content)
                if not isinstance(parsed, dict):
                    raise ValueError("回答不是 JSON 对象")
                return {code: [w for w in parsed.get(code, []) if isinstance(w, str)][:5] for code in codes}
            except urllib.error.HTTPError as error:
                if error.code in (401, 402, 403):
                    detail = error.read().decode("utf-8", "replace")[:300]
                    raise SystemExit(f"DeepSeek 拒绝请求（HTTP {error.code}）：{detail}")
                if error.code not in (429, 500, 502, 503, 504):
                    detail = error.read().decode("utf-8", "replace")[:300]
                    if error.code == 400 and "thinking" in payload and "thinking" in detail:
                        # 这个模型不认 thinking 开关：去掉再问。并发的几批可能同时撞上，都直接重来。
                        with self.lock:
                            if self.thinking_off:
                                self.thinking_off = False
                                print("  接口不认 thinking 参数，去掉后重试", file=sys.stderr, flush=True)
                        continue
                    raise RuntimeError(f"HTTP {error.code}: {detail}")
            except (urllib.error.URLError, TimeoutError, ValueError, KeyError, json.JSONDecodeError):
                pass
            time.sleep(delay + random.random())
            delay = min(delay * 2, 60)
        raise RuntimeError("重试 6 次仍失败")


# ── 子命令 ──────────────────────────────────────────────────────────────────
def parse_levels(text: str) -> set[int]:
    return {int(x) for x in text.split(",") if x.strip()}


def cmd_plan(args) -> int:
    codes = enumerate_codes(parse_levels(args.levels))
    done = load_cache()
    todo = [c for c in codes if c not in done]
    by_size: dict[int, int] = {}
    for code in codes:
        by_size[len(code.split())] = by_size.get(len(code.split()), 0) + 1
    requests = (len(todo) + args.batch - 1) // args.batch
    # 粗估：系统提示约 450 token（重复部分大多走缓存命中），每个拼音串输入约 5 token、输出约 25 token。
    miss_in = len(todo) * 5 + requests * 40
    hit_in = requests * 450
    out_tokens = len(todo) * 25
    low = (miss_in * 0.15 + hit_in * 0.003 + out_tokens * 0.6) / 1e6
    print("拼音串：" + "，".join(f"{n} 音节 {c}" for n, c in sorted(by_size.items())) + f"，共 {len(codes)}")
    print(f"已问过 {len(codes) - len(todo)}，待问 {len(todo)}；每批 {args.batch} 个 → {requests} 次请求")
    print(f"估算 token：输入 ~{(miss_in + hit_in) / 1e6:.1f}M，输出 ~{out_tokens / 1e6:.1f}M；"
          f"花费约 ${low:.2f}（闲时）~ ${low * 2:.2f}（高峰），以 DeepSeek 实际计费为准")
    return 0


def cmd_fetch(args) -> int:
    key = os.environ.get("DEEPSEEK_API_KEY", "").strip()
    if not key:
        print("先设置环境变量：$env:DEEPSEEK_API_KEY = \"sk-...\"", file=sys.stderr)
        return 1
    codes = enumerate_codes(parse_levels(args.levels))
    done = load_cache()
    todo = [c for c in codes if c not in done]
    if args.limit:
        todo = todo[:args.limit]
    if not todo:
        print("没有待问的拼音串")
        return 0
    batches = [todo[i:i + args.batch] for i in range(0, len(todo), args.batch)]
    client = Client(args.base_url, args.model, key, args.timeout)
    OUT.mkdir(parents=True, exist_ok=True)
    write_lock = threading.Lock()
    finished = failed = 0
    started = last_report = time.time()
    print(f"{len(todo)} 个拼音串，{len(batches)} 批，{args.workers} 路并发，模型 {args.model}（每批答完打进度）", flush=True)
    with CACHE.open("a", encoding="utf-8") as sink, futures.ThreadPoolExecutor(args.workers) as pool:
        jobs = {pool.submit(client.ask, batch): batch for batch in batches}
        try:
            for job in futures.as_completed(jobs):
                batch = jobs[job]
                try:
                    answers = job.result()
                except RuntimeError as error:
                    failed += len(batch)
                    print(f"  一批失败（下次重跑会再问）：{error}", file=sys.stderr)
                    continue
                with write_lock:
                    for code in batch:
                        sink.write(json.dumps({"code": code, "words": answers.get(code, []), "model": args.model},
                                              ensure_ascii=False) + "\n")
                    sink.flush()
                finished += len(batch)
                now = time.time()
                if now - last_report >= 2 or finished == len(todo):
                    last_report = now
                    rate = finished / max(1e-6, now - started)
                    u = client.usage
                    print(f"  {finished}/{len(todo)}  {rate:.1f} 个/秒  已用 {now - started:.0f} 秒  token 输入 {u['prompt_tokens']}"
                          f"（缓存命中 {u['prompt_cache_hit_tokens']}）输出 {u['completion_tokens']}"
                          f"（其中思考 {u['reasoning_tokens']}）", flush=True)
        except KeyboardInterrupt:
            print("中断：已写入的结果保留，重跑 fetch 会接着问", file=sys.stderr)
            pool.shutdown(wait=False, cancel_futures=True)
            return 130
    u = client.usage
    print(f"完成 {finished}，失败 {failed}，用时 {time.time() - started:.0f} 秒；token 输入 {u['prompt_tokens']}"
          f"（缓存命中 {u['prompt_cache_hit_tokens']}），输出 {u['completion_tokens']}（其中思考 {u['reasoning_tokens']}）")
    return 0 if not failed else 2


def strip_block(lines: list[str]) -> tuple[list[str], list[tuple[str, str, int]]]:
    """去掉 llm 段，返回其余行和段里记下的「抬过的权重」（词、拼音、原权重）。"""
    out, raised, inside = [], [], False
    for line in lines:
        if line.startswith("# >>> llm"):
            inside = True
            continue
        if inside and line.startswith(END):
            inside = False
            continue
        if inside:
            if line.startswith(RAISE_TAG):
                _, word, code, old, _new = line.split("\t")
                raised.append((word, code, int(old)))
            continue
        out.append(line)
    while out and out[-1] == "":
        out.pop()
    return out, raised


def restore(lines: list[str], raised: list[tuple[str, str, int]]) -> list[str]:
    original = {(w, c): old for w, c, old in raised}
    body = lines.index("...") + 1
    for i in range(body, len(lines)):
        parts = lines[i].split("\t")
        if len(parts) >= 3 and (parts[0], parts[1]) in original:
            parts[2] = str(original.pop((parts[0], parts[1])))
            lines[i] = "\t".join(parts)
    return lines


def jieba_words() -> set[str]:
    try:
        import jieba
    except ImportError:
        raise SystemExit("merge 要用 jieba 的词表筛掉模型编的词：pip install jieba")
    path = pathlib.Path(jieba.__file__).parent / "dict.txt"
    with path.open(encoding="utf-8") as f:
        return {line.split(" ", 1)[0] for line in f}


def cmd_merge(args) -> int:
    answers = load_cache()
    if not answers:
        print("还没有回答，先跑 fetch", file=sys.stderr)
        return 1
    lines, eol = dict_lines()
    lines, raised = strip_block(lines)
    lines = restore(lines, raised)   # 每次都从「没合并过」的词典重新算，重跑结果一致

    body = lines.index("...") + 1
    where: dict[tuple[str, str], int] = {}
    for i in range(body, len(lines)):
        parts = lines[i].split("\t")
        if len(parts) >= 3 and not lines[i].startswith("#"):
            where.setdefault((parts[0], parts[1]), i)

    known = jieba_words()
    readings: dict[str, set[str]] = {}
    added: list[str] = []
    rejected = kept = unknown = 0
    for code in sorted(answers):
        for word in dict.fromkeys(answers[code]):   # 去重保序
            if not word_fits(word, code, readings):
                rejected += 1
            elif (word, code) in where:
                kept += 1
            elif len(word) > 1 and word not in known:
                unknown += 1
            else:
                added.append(f"{word}\t{code}\t{SINGLE_WEIGHT if len(word) == 1 else NEW_WEIGHT}")
                where[(word, code)] = -1

    print(f"回答里的拼音串 {len(answers)}；新增 {len(added)} 条，词典已有不动 {kept} 条，"
          f"jieba 不认识丢弃 {unknown} 条，校验不过丢弃 {rejected} 条（字数/读音对不上）")
    if args.stats:
        step = max(1, len(added) // 40)
        print("  新增样例：", " ".join(a.split("\t")[1].replace(" ", "") + "→" + a.split("\t")[0]
                                   for a in added[::step][:40]))
        return 0
    out = lines + ["", BEGIN] + added + [END, ""]
    DICT.write_text(eol.join(out), "utf-8", newline="")
    print(f"写入 {DICT}；重新编译输入法（App\\build.cmd）后生效")
    return 0


def cmd_remove(_args) -> int:
    lines, eol = dict_lines()
    lines, raised = strip_block(lines)
    lines = restore(lines, raised)
    DICT.write_text(eol.join(lines + [""]), "utf-8", newline="")
    print(f"已移除 llm 段，还原 {len(raised)} 条权重")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="command", required=True)
    for name in ("plan", "fetch"):
        p = sub.add_parser(name)
        p.add_argument("--levels", default="1,2,3", help="穷举哪几档音节数，如 1,2,3,4")
        p.add_argument("--batch", type=int, default=20, help="每次请求问多少个拼音串")
    fetch = sub.choices["fetch"]
    fetch.add_argument("--limit", type=int, default=0, help="这次最多问多少个（试跑用）")
    fetch.add_argument("--workers", type=int, default=64, help="并发请求数（DeepSeek 账号上限 2500）")
    fetch.add_argument("--model", default=os.environ.get("DEEPSEEK_MODEL", DEFAULT_MODEL))
    fetch.add_argument("--base-url", default=os.environ.get("DEEPSEEK_BASE_URL", DEFAULT_BASE))
    fetch.add_argument("--timeout", type=float, default=90)
    merge = sub.add_parser("merge")
    merge.add_argument("--stats", action="store_true")
    sub.add_parser("remove")
    args = ap.parse_args()
    return {"plan": cmd_plan, "fetch": cmd_fetch, "merge": cmd_merge, "remove": cmd_remove}[args.command](args)


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    raise SystemExit(main())
