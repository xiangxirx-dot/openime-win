# 第三方组件

本项目自身的源码按 [MIT](LICENSE) 发布。运行和构建还会用到下列第三方组件，它们各自保留原许可证。

| 组件 | 用途 | 许可证 | 来源 |
| --- | --- | --- | --- |
| librime 1.18.0 | 拼音引擎（`rime.dll`、`rime_api.h`） | BSD-3-Clause | https://github.com/rime/librime |
| rime-pinyin-simp | 简体拼音词典（约 6.5 万条词项） | 见上游仓库 | https://github.com/rime/rime-pinyin-simp |
| OpenCC 1.4.2 数据 | 简繁转换（`rime-data/opencc/*.ocd2`、`s2t.json`） | Apache-2.0 | https://github.com/BYVoid/OpenCC |
| Boost（librime 依赖） | librime 的构建依赖 | BSL-1.0 | https://www.boost.org |
| yaml-cpp / leveldb / marisa-trie | librime 的构建依赖 | MIT / BSD-3 / BSD-2 | 见 librime 仓库 |

## 为什么仓库里没有二进制

`resources/rime/runtime/`（librime 运行时、已编译词库、OpenCC 数据）和 `App/build/` 都是构建产物，体积大且属于上游发布物，因此不纳入版本库。请按 README 的「获取依赖」一节下载 librime 发布包并放置到对应目录，然后运行 `App/build.cmd`。

## 字体

候选框和设置面板仅使用系统字体（微软雅黑 / Segoe UI），不分发任何字体文件。皮肤里的位图由本项目生成，随 `skins/` 一起按 MIT 发布。
