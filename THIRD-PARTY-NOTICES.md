# 第三方组件

本项目自身的源码、皮肤与词库按 [GPL-3.0-or-later](LICENSE) 发布（皮肤 SDK 例外，见 [LICENSE-MIT](LICENSE-MIT)）。运行和构建还会用到下列第三方组件，它们各自保留原许可证。

| 组件 | 用途 | 许可证 | 来源 |
| --- | --- | --- | --- |
| librime 1.18.0 | 拼音引擎（`rime.dll`、`rime_api.h`） | BSD-3-Clause | https://github.com/rime/librime |
| rime-pinyin-simp | 简体拼音词典（约 6.5 万条词项） | Apache-2.0（`rime-data/LICENSE-pinyin-simp.txt`） | https://github.com/rime/rime-pinyin-simp |
| jieba 0.42.1 词典 | 约 4.9 万条补充词（`pinyin_simp.dict.yaml` 末尾 `# >>> jieba` 段，由 `Addons/tools/import_jieba.py` 生成） | MIT | https://github.com/fxsjy/jieba |
| THUOCL 清华开放中文词库 | 约 3.1 万条分领域词（IT/财经/成语/饮食/汽车/医学/法律/地名/动物；`pinyin_simp.dict.yaml` 末尾 `# >>> thuocl` 段，由 `Addons/tools/import_thuocl.py` 生成） | MIT | https://github.com/thunlp/THUOCL |
| DeepSeek 生成的口语语料（本项目自行生成，不分发原文） | 由语料统计出的两样东西：`pinyin_simp.dict.yaml` 末尾 `# >>> corpus` 段约 6.5 万条常用说法（`Addons/tools/lm_corpus.py phrases`），以及字级 3 元语言模型 `rime-data/openime_lm.bin`（`Addons/tools/lm_eval.py --export`） | 按 DeepSeek 用户协议，模型输出归调用方 | https://api-docs.deepseek.com |
| OpenCC 1.4.2 数据 | 简繁转换（`rime-data/opencc/*.ocd2`、`s2t.json`） | Apache-2.0 | https://github.com/BYVoid/OpenCC |
| Boost（librime 依赖） | librime 的构建依赖 | BSL-1.0 | https://www.boost.org |
| yaml-cpp / leveldb / marisa-trie | librime 的构建依赖 | MIT / BSD-3 / BSD-2 | 见 librime 仓库 |

## 为什么仓库里没有二进制

`resources/rime/runtime/`（librime 运行时、已编译词库、OpenCC 数据）和 `App/build/` 都是构建产物，体积大且属于上游发布物，因此不纳入版本库。请按 README 的「获取依赖」一节下载 librime 发布包并放置到对应目录，然后运行 `App/build.cmd`。

## 词库文件的许可构成

`resources/rime/runtime/rime-data/` 下的两份词典来源不同，分发时请注意：

| 文件 | 构成 | 许可 |
| --- | --- | --- |
| `pinyin_simp.dict.yaml` | 上游 rime-pinyin-simp 的 6.5 万条 + 本项目追加的词（jieba、THUOCL、语料统计、诗词、领域词） | 整体按 GPL-3.0-or-later 分发；其中来自上游的词条仍属 Apache-2.0，署名与条款见上表 |
| `openime_extra.dict.yaml` | 本项目自行整理的补充词集 | GPL-3.0-or-later |

诗词、成语等条目本身属公有领域，本项目的贡献仅在于选目、注音与格式。

## 字体

候选框和设置面板仅使用系统字体（微软雅黑 / Segoe UI），不分发任何字体文件。皮肤里的位图由本项目生成，随 `skins/` 一起按 MIT 发布。
