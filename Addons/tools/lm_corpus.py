# SPDX-License-Identifier: GPL-3.0-or-later
#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""让 DeepSeek Flash 按场景写日常口语短句，攒一份可以商用的语料，给 lm_eval.py 训练 n-gram 语言模型。

为什么要自己生成：网上现成的大语料多数不许商用或来源说不清；DeepSeek 的输出按其用户协议归调用方。
模型擅长写自然的句子（不擅长判断词频），正好拿来统计「哪些字常挨在一起」。

  plan   列出要发的请求数，估算花费（不联网）。
  fetch  按「场景 × 文体 × 轮次」逐个请求，每次要 50 句，追加到 Addons/tools/out/lm_corpus.jsonl；
         已经问过的请求自动跳过，Ctrl+C 后重跑会接着来。

评测集（docs/windows-pinyin-comparison.tsv）不会出现在提示词里；lm_eval.py 训练前还会把
含有评测句的语料行剔掉，免得分数虚高。

    $env:DEEPSEEK_API_KEY = "sk-..."
    python Addons/tools/lm_corpus.py plan
    python Addons/tools/lm_corpus.py fetch --limit 100        # 先小批看看句子质量
    python Addons/tools/lm_corpus.py fetch                    # 全量（默认约 1 万次请求、50 万句）
    python Addons/tools/lm_corpus.py phrases --stats          # 从语料挖常用说法，只看数量
    python Addons/tools/lm_corpus.py phrases                  # 写进 pinyin_simp.dict.yaml 末尾的 corpus 段
    python Addons/tools/lm_corpus.py remove                   # 拿掉 corpus 段
"""
from __future__ import annotations

import argparse
import collections
import concurrent.futures as futures
import hashlib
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
OUT = TOOL / "out"
CACHE = pathlib.Path(os.environ.get("OPENIME_LM_CORPUS") or OUT / "lm_corpus.jsonl")
DEFAULT_MODEL = "deepseek-flash"
DEFAULT_BASE = "https://api.deepseek.com"
PER_REQUEST = 50

SCENES = [
    "同事之间约时间、催进度", "跟领导汇报工作", "开会安排和会议纪要", "程序员讨论需求和上线", "产品经理和设计对接",
    "财务报销和发票", "人事招聘和面试", "销售跟客户谈价格", "售后处理投诉", "客服回复顾客",
    "外卖点餐和催单", "快递寄件和取件", "网购砍价和退换货", "二手交易", "超市和菜市场买菜",
    "餐厅订座和点菜", "做饭和菜谱", "租房找房和交房租", "装修和家具", "物业报修",
    "看病挂号和问医生", "家人住院陪护", "买药和用药", "健身和减肥", "体检报告",
    "学生问作业", "家长群通知", "老师和家长沟通", "考研考公复习", "大学宿舍日常",
    "情侣聊天", "朋友约饭约玩", "家人视频聊家常", "给长辈拜年祝福", "安慰失恋的朋友",
    "打车和导航", "坐高铁坐飞机出差", "旅游订酒店和攻略", "自驾和停车", "地铁公交通勤",
    "银行转账和信用卡", "理财和保险咨询", "交水电燃气费", "办身份证护照等证件", "社保公积金",
    "宠物养护", "带娃和育儿", "天气和穿衣", "手机电脑出故障求助", "游戏开黑",
    "追剧看电影聊剧情", "听歌和演唱会", "体育比赛聊球", "看新闻发表看法", "短视频评论区",
    "搬家", "婚礼和请客", "找工作和辞职", "加班和请假", "工厂和仓库排班",
    "农活和种地", "开店和进货", "直播带货", "写朋友圈文案", "给商品写评价",
    "律师咨询和合同", "车辆保养和维修", "驾校学车", "邻里之间", "社区团购",
    "医院护士交接", "老人用智能手机", "搜索引擎里搜东西", "备忘录和待办事项", "节假日安排",
]
STYLES = [
    "微信私聊，口语、随意", "工作群里的消息，简短干脆", "比较正式的书面说法", "提问句",
    "带情绪的吐槽或感叹", "提醒和叮嘱", "回复别人的话", "在搜索框里输入的短语",
]

SYSTEM_PROMPT = """你帮一个中文拼音输入法收集训练语料：写出普通人在手机或电脑上用输入法真实会打出来的中文句子。
要求：
1. 全部用简体中文；数字、日期、时间、金额一律写成汉字（十九万、三点半、二十号），不要阿拉伯数字和英文字母。
2. 句子要自然、口语化、像真人发的消息，长短不一，大多在四到二十个字之间。
3. 内容要多样：别重复同一个句式，别都用同一批词，多用这个场景里会出现的具体名词和动词。
4. 不要编号，不要解释，不要表情符号。
5. 只输出 json：{"sentences": ["句子一", "句子二", ...]}"""


def hint_words(seed: int) -> list[str]:
    """每个请求给几个提示词，逼模型换着说，不然几千次请求会写出大同小异的句子。"""
    global _HINTS
    if _HINTS is None:
        try:
            import jieba
            path = pathlib.Path(jieba.__file__).parent / "dict.txt"
            rows = []
            with path.open(encoding="utf-8") as f:
                for line in f:
                    parts = line.split()
                    if len(parts) >= 3 and 2 <= len(parts[0]) <= 4 and parts[2] in ("n", "v", "vn", "a", "nz", "d"):
                        rows.append((int(parts[1]), parts[0]))
            rows.sort(reverse=True)
            _HINTS = [w for _, w in rows[:8000]]
        except ImportError:
            _HINTS = []
    if not _HINTS:
        return []
    rng = random.Random(seed)
    return rng.sample(_HINTS, 3)


_HINTS: list[str] | None = None


def all_jobs(rounds: int) -> list[str]:
    return [f"{s}|{t}|{r}" for r in range(rounds) for s in range(len(SCENES)) for t in range(len(STYLES))]


def job_prompt(job: str) -> str:
    s, t, r = (int(x) for x in job.split("|"))
    seed = int(hashlib.md5(job.encode()).hexdigest()[:8], 16)
    hints = hint_words(seed)
    text = f"场景：{SCENES[s]}\n文体：{STYLES[t]}\n写 {PER_REQUEST} 句。"
    if hints:
        text += f"\n其中几句可以自然地用上这些词（用不上就算了）：{'、'.join(hints)}"
    return text


def load_done() -> set[str]:
    done = set()
    if CACHE.exists():
        for line in CACHE.read_text("utf-8").splitlines():
            try:
                done.add(json.loads(line)["job"])
            except (ValueError, KeyError):
                continue
    return done


CJK_LINE = re.compile(r"[一-鿿]")


class Client:
    def __init__(self, base: str, model: str, key: str, timeout: float):
        self.url = base.rstrip("/") + "/chat/completions"
        self.model, self.key, self.timeout = model, key, timeout
        self.lock = threading.Lock()
        self.usage = {"prompt_tokens": 0, "completion_tokens": 0, "prompt_cache_hit_tokens": 0, "reasoning_tokens": 0}
        self.thinking_off = True

    def ask(self, job: str) -> list[str]:
        payload = {
            "model": self.model,
            "messages": [{"role": "system", "content": SYSTEM_PROMPT}, {"role": "user", "content": job_prompt(job)}],
            "response_format": {"type": "json_object"},
            "temperature": 1.2,
            "max_tokens": 2500,
        }
        delay = 2.0
        for _ in range(6):
            if self.thinking_off:
                payload["thinking"] = {"type": "disabled"}
            else:
                payload.pop("thinking", None)
            request = urllib.request.Request(self.url, data=json.dumps(payload).encode("utf-8"), headers={
                "Content-Type": "application/json", "Authorization": f"Bearer {self.key}"})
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
                    raise ValueError("空回答")
                parsed = json.loads(content)
                items = parsed.get("sentences") if isinstance(parsed, dict) else None
                if not isinstance(items, list):
                    raise ValueError("回答里没有 sentences 数组")
                return [x.strip() for x in items if isinstance(x, str) and CJK_LINE.search(x)]
            except urllib.error.HTTPError as error:
                detail = error.read().decode("utf-8", "replace")[:300]
                if error.code in (401, 402, 403):
                    raise SystemExit(f"DeepSeek 拒绝请求（HTTP {error.code}）：{detail}")
                if error.code == 400 and "thinking" in payload and "thinking" in detail:
                    with self.lock:
                        if self.thinking_off:
                            self.thinking_off = False
                            print("  接口不认 thinking 参数，去掉后重试", file=sys.stderr, flush=True)
                    continue
                if error.code not in (429, 500, 502, 503, 504):
                    raise RuntimeError(f"HTTP {error.code}: {detail}")
            except (urllib.error.URLError, TimeoutError, ValueError, KeyError, json.JSONDecodeError):
                pass
            time.sleep(delay + random.random())
            delay = min(delay * 2, 60)
        raise RuntimeError("重试 6 次仍失败")


def cmd_plan(args) -> int:
    jobs = all_jobs(args.rounds)
    todo = [j for j in jobs if j not in load_done()]
    # 粗估：每次请求输入约 300 token（系统提示大多缓存命中），输出 50 句 × 约 12 token。
    out_tokens = len(todo) * PER_REQUEST * 12
    in_miss = len(todo) * 80
    low = (in_miss * 0.15 + out_tokens * 0.6) / 1e6
    print(f"{len(SCENES)} 个场景 × {len(STYLES)} 种文体 × {args.rounds} 轮 = {len(jobs)} 次请求，待发 {len(todo)}")
    print(f"约 {len(todo) * PER_REQUEST / 1e4:.0f} 万句；输出约 {out_tokens / 1e6:.1f}M token，"
          f"花费约 ${low:.1f}（闲时）~ ${low * 2:.1f}（高峰），以实际计费为准")
    print("示例请求：\n" + job_prompt(jobs[0]))
    return 0


def cmd_fetch(args) -> int:
    key = os.environ.get("DEEPSEEK_API_KEY", "").strip()
    if not key:
        print("先设置环境变量：$env:DEEPSEEK_API_KEY = \"sk-...\"", file=sys.stderr)
        return 1
    done = load_done()
    todo = [j for j in all_jobs(args.rounds) if j not in done]
    if args.limit:
        todo = todo[:args.limit]
    if not todo:
        print("没有待发的请求")
        return 0
    client = Client(args.base_url, args.model, key, args.timeout)
    OUT.mkdir(parents=True, exist_ok=True)
    finished = failed = sentences = 0
    started = last = time.time()
    print(f"{len(todo)} 次请求，{args.workers} 路并发，模型 {args.model}", flush=True)
    with CACHE.open("a", encoding="utf-8") as sink, futures.ThreadPoolExecutor(args.workers) as pool:
        jobs = {pool.submit(client.ask, job): job for job in todo}
        try:
            for done_job in futures.as_completed(jobs):
                job = jobs[done_job]
                try:
                    lines = done_job.result()
                except RuntimeError as error:
                    failed += 1
                    print(f"  一次失败（重跑会再发）：{error}", file=sys.stderr)
                    continue
                sink.write(json.dumps({"job": job, "model": args.model, "sentences": lines}, ensure_ascii=False) + "\n")
                sink.flush()
                finished += 1
                sentences += len(lines)
                now = time.time()
                if now - last >= 2 or finished == len(todo):
                    last = now
                    u = client.usage
                    print(f"  {finished}/{len(todo)} 次  {sentences} 句  已用 {now - started:.0f} 秒  token 输入 "
                          f"{u['prompt_tokens']}（缓存命中 {u['prompt_cache_hit_tokens']}）输出 {u['completion_tokens']}"
                          f"（其中思考 {u['reasoning_tokens']}）", flush=True)
        except KeyboardInterrupt:
            print("中断：已写入的保留，重跑 fetch 会接着来", file=sys.stderr)
            pool.shutdown(wait=False, cancel_futures=True)
            return 130
    print(f"完成 {finished} 次、{sentences} 句，失败 {failed} 次，用时 {time.time() - started:.0f} 秒")
    return 0 if not failed else 2


# ── 从语料挖常用说法并进词典 ────────────────────────────────────────────────
DICT = TOOL.parent.parent / "resources" / "rime" / "runtime" / "rime-data" / "pinyin_simp.dict.yaml"
BEGIN = "# >>> corpus (DeepSeek 生成的口语语料里挖出的常用说法，Addons/tools/lm_corpus.py phrases 写入) — 别手改"
END = "# <<< corpus"
# 片段开头是助词、结尾是「的地得」的（了吧、里的、得我）不收：这类碎片进词典会把整句切歪。
START_BAD = set("的了得地着过吗呢吧啊呀嘛么里")
END_BAD = set("的地得")


def dict_lines() -> tuple[list[str], str]:
    text = DICT.open(encoding="utf-8", newline="").read()
    eol = "\r\n" if "\r\n" in text else "\n"
    lines = text.split(eol)
    while lines and lines[-1] == "":
        lines.pop()
    if BEGIN in lines:
        start = lines.index(BEGIN)
        stop = lines.index(END, start)
        lines = lines[:start] + lines[stop + 1:]
        while lines and lines[-1] == "":
            lines.pop()
    return lines, eol


def cmd_phrases(args) -> int:
    """jieba 分词后取 1~3 个连续词拼成的 2~6 字片段，出现够多次且词典里没有的，按次数给权重加进词典。

    评测（312 句，2026-12，12.8 万句语料）：首选整句 161 → 209；奇偶拆成调参/报分两半，
    阈值和系数只按调参那半挑。次数 ≥3、权重 = 次数 × 20 最好；系数越大反而越差（压过原有常用词）。"""
    import csv
    import jieba
    from pypinyin import lazy_pinyin
    import lm_eval
    import llm_lexicon
    jieba.setLogLevel(60)
    segments = lm_eval.read_corpus([CACHE])
    bench = TOOL.parent.parent / "docs" / "windows-pinyin-comparison.tsv"
    targets = [r["目标"] for r in csv.DictReader(bench.open(encoding="utf-8-sig"), delimiter="\t")] if bench.exists() else []
    segments, dropped = lm_eval.drop_leaks(segments, targets)   # 评测句不进词典，分数才可信
    counts = collections.Counter()
    for seg in segments:
        tokens = list(jieba.cut(seg, HMM=False))
        for i in range(len(tokens)):
            text = ""
            for k in range(min(3, len(tokens) - i)):
                text += tokens[i + k]
                if 2 <= len(text) <= 6:
                    counts[text] += 1
    lines, eol = dict_lines()
    body = lines.index("...") + 1
    have = {line.split("\t")[0] for line in lines[body:] if line and not line.startswith("#")}
    syllables = set(llm_lexicon.syllable_table())
    added, odd = [], 0
    for text, c in sorted(counts.items(), key=lambda kv: (-kv[1], kv[0])):
        if c < args.min_count:
            break
        if text in have or text[0] in START_BAD or text[-1] in END_BAD or not lm_eval.CJK_RUN.fullmatch(text):
            continue
        code = [s.replace("ü", "v") for s in lazy_pinyin(text)]
        if len(code) != len(text) or not all(s in syllables for s in code):
            odd += 1
            continue
        added.append(f"{text}\t{' '.join(code)}\t{int(c * args.scale)}")
    print(f"语料 {len(segments)} 段（剔掉含评测句的 {dropped} 段）；新增 {len(added)} 条说法，拼音对不上跳过 {odd} 条")
    print("  样例：", " ".join(a.split("\t")[0] for a in added[:: max(1, len(added) // 30)][:30]))
    if args.stats:
        return 0
    DICT.write_text(eol.join(lines + ["", BEGIN] + added + [END, ""]), "utf-8", newline="")
    print(f"写入 {DICT}；重新编译输入法（App\\build.cmd）后生效")
    return 0


def cmd_remove(_args) -> int:
    lines, eol = dict_lines()
    DICT.write_text(eol.join(lines + [""]), "utf-8", newline="")
    print("已移除 corpus 段")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="command", required=True)
    phrases = sub.add_parser("phrases")
    phrases.add_argument("--min-count", type=int, default=3)
    phrases.add_argument("--scale", type=float, default=20)
    phrases.add_argument("--stats", action="store_true", help="只看会加多少，不写词典")
    sub.add_parser("remove")
    for name in ("plan", "fetch"):
        p = sub.add_parser(name)
        p.add_argument("--rounds", type=int, default=16, help="每个「场景 × 文体」问几轮（默认 16 → 约 1 万次请求）")
    fetch = sub.choices["fetch"]
    fetch.add_argument("--limit", type=int, default=0, help="这次最多发多少次请求（试跑用）")
    fetch.add_argument("--workers", type=int, default=64)
    fetch.add_argument("--model", default=os.environ.get("DEEPSEEK_MODEL", DEFAULT_MODEL))
    fetch.add_argument("--base-url", default=os.environ.get("DEEPSEEK_BASE_URL", DEFAULT_BASE))
    fetch.add_argument("--timeout", type=float, default=120)
    args = ap.parse_args()
    return {"plan": cmd_plan, "fetch": cmd_fetch, "phrases": cmd_phrases, "remove": cmd_remove}[args.command](args)


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    raise SystemExit(main())
