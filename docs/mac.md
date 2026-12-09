# macOS 版 · 现状与构建

macOS 版是**同一份引擎**（`App/src/engine.cpp`）加一层新的外壳：引擎原样编译，靠
`Mac/compat/windows.h` 顶替 windows.h；候选来自本机的 librime；外壳用系统的
InputMethodKit（IMK）。词库、皮肤、排版规则都和 Windows 版共用一套源码与数据。

## 目录

```
Mac/
├─ compat/windows.h               windows.h 替身：UTF-8/wstring、环境变量、时钟、文件句柄、注册表
├─ engine/rime_backend_mac.cpp    librime C API 版后端（choices / resolve / preview / option）
├─ engine/char_lm_stub.cpp        非 Windows 的字级模型占位（没有 openime_lm.bin 就退回词频排序）
├─ tools/cli.cpp                  命令行自测：openime-cli --dump nihao
├─ Sources/main.mm                IMKServer 启动
├─ Sources/OpenIMEInputController.mm   IMK 输入法控制器（组串、选词、取消、退格、回车原文上屏）
├─ Resources/Info.plist           .inputmethod 的包信息（连接名 OpenIME_Connection）
├─ CMakeLists.txt
└─ build.sh
```

## 本地构建（macOS）

```bash
brew install librime cmake
./Mac/build.sh
```

产出两件东西：

- `mac-build/openime-cli`：引擎自测用。
- `mac-build/pkg/OpenIME.app`：输入法本体，`rime-data` 已拷进 `Contents/Resources/`。

装进系统：

```bash
cp -R mac-build/pkg/OpenIME.app ~/Library/Input\ Methods/
# 注销或重启登录，然后：系统设置 → 键盘 → 输入法 → 编辑 → + → 简体中文 → OpenIME
```

## CI 现状

- `.github/workflows/engine.yml`（**绿**）：Ubuntu 24.04 + librime，编译同一份引擎与
  `rime_backend_mac.cpp`，跑三条断言——`nihao → 你好`、`gonggongjiaotong → 公共交通`、
  `caozhangyingfeieryuetian → 草长莺飞二月天`（词库 212k 条，诗句共 5.6MB 表）。
- `.github/workflows/mac.yml`：本仓库的 macOS runner 不可用
  （`The configuration 'macos-14-arm64-us-default' is not supported`，`macos-13` 则一直排队），
  所以只保留手动触发。

## 还没验证的部分

说清楚边界，免得当成"已经能装"：

1. **`.inputmethod` 包本身没在真机上装过。**IMK 控制器、Info.plist、候选面板（IMKCandidates）
   都只是照着文档写的，没有在 macOS 上跑过一次。需要一台 Mac 才能验证。
2. **没有候选窗外观。**Windows 版那套皮肤（离析、墨韵、将进酒…）是 Direct2D 画的，macOS
   这版先用系统候选面板，皮肤暂时不生效。
3. **词频学习不落盘。**注册表那套换成了 phrases.txt，但 mac 版的"上屏学习"还没有像 Windows
   那样接到候选排序里；`char_lm` 也是空的，长句排序会比 Windows 版弱一点。
4. **安装包没有。**这里只出 .app，没做 .pkg / 公证（Apple 对输入法还要求 Developer ID 签名）。
