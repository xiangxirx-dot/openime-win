# OpenIME 拼音

[![build](https://github.com/xiangxirx-dot/openime-win/actions/workflows/build.yml/badge.svg)](https://github.com/xiangxirx-dot/openime-win/actions/workflows/build.yml)

Windows x64 离线简体拼音输入法。候选由 librime 生成，应用通过 TSF（Text Services Framework）接收输入。

**Windows x64 安装版**：双击 `OpenIME-Setup-x64.exe`，允许 Windows 的管理员权限提示。安装完成后按 **Win + 空格** 选择「OpenIME 拼音」。开始菜单里的「OpenIME 设置」可以切换皮肤和导入词表。在「设置 → 应用 → 已安装的应用」中卸载，个人词表和自行添加的皮肤会保留。

旧版手动安装包见 [v0.1.0](https://github.com/xiangxirx-dot/openime-win/releases/tag/v0.1.0)。从源码制作安装版，先运行 `App/build.cmd`，再用 Inno Setup 6 编译 `installer/OpenIME.iss`，成品在 `App/build/installer/`。

- 全拼 / 简拼 / 纠错 / 整句，模糊音、简繁切换、三套双拼（小鹤 / 自然码 / 微软）
- 自带 Direct2D 候选框：星云粒子、逐格描边揭示、出场粒子解体，可换皮肤
- 独立设置面板，全部选项落注册表；离线运行，不收集输入内容

![候选框](docs/candidate-popup.png)
![设置面板](docs/settings-panel.png)

## 快速开始

1. 按「获取依赖」把 librime 运行时放进 `resources/rime/runtime/`
2. 运行 `App/build.cmd`（需要 VS C++ x64 工具 + Windows SDK）
3. `Win` + `Space` 选「OpenIME 拼音」；`settings/OpenIMESettings.exe` 打开设置

## 目录结构

| 目录 | 内容 |
| --- | --- |
| `App/` | 输入法本体：`src`（源码）、`build.cmd`（一键构建）、`build`（产物：`LocalPinyin.dll`、`rime.dll`、`rime-data`、`smoke.exe`） |
| `settings/` | 独立设置面板 `OpenIMESettings.exe` 及其源码 |
| `docs/` | 截图 |
| `resources/` | `rime/include`（头文件，随仓库）、`rime/runtime`（librime 运行时与词库，需下载，见下） |
| `skins/` | `*.openime-skin` 皮肤文件 + 同名 `.png` 预览图，设置面板直接读取。当前 10 套：OpenIME、墨韵、暮色星云（星云粒子 + 出场动画，主推）、潮汐测绘、简约女巫、薄荷、通电、铸字局、离析（赛博朋克：候选以自己的真实乱码出现再逐字解码、乱码霓虹招牌、信号撕裂 + CRT 扫描线，见 `docs/离析-设计说明.md`）、将进酒（整窗自绘：金河、明月、首选是一只金樽；弹出黄河天上来、上屏千金散尽还复来、关闭奔流到海，每上屏一个字替你写出诗里一个字，写完一句触发那一句的特效，见 `docs/将进酒-设计说明.md`） |
| `Addons/` | `tools/`（离线预览、性能基准、截图脚本）、`skin-sdk/`（Python 皮肤打包工具）、`skins-archive/`（本地留档，不入库） |

运行时要求 `LocalPinyin.dll`、`rime.dll`、`rime-data` 三者相邻，所以这三样都在 `App/build` 里；注册表指向 `App/build/large-candidates/LocalPinyin.dll`。

## 构建和验证

运行 `App/build.cmd`（会顺带构建 `settings/OpenIMESettings.exe`）。需要 Visual Studio Build Tools 的 C++ x64 工具和 Windows SDK。构建后，`App/build` 包含 `LocalPinyin.dll`、`rime.dll`、`rime-data` 和测试程序。构建脚本检查 DLL 加载，以及全拼、简拼、纠错、词组和整句候选。运行时保持 DLL 和数据目录相邻。

### 构建完会自动部署到哪里

`build.cmd` 最后一步跑 `App/deploy.ps1`，它**只认一个真相来源**：注册表里 `HKCU\Software\Classes\CLSID\{D82DB557-…}\InprocServer32` 的默认值。以前靠人记路径，往 `App/build`、`App/build/large-candidates` 各放一份，Windows 加载的永远是第三份没更新的，改完代码看不到效果——现在不会了。

- 目标目录里有 `reload\current.txt`（launcher 结构）：调用 `publish-reload.ps1`，把 `App/build` 打成 `reload\<guid>\` 新版本包，再原子替换指针。**不要直接把 `LocalPinyin.dll` 覆盖到 launcher 上**，那样热重载链就断了。
- 没有 reload 结构：直接把 `LocalPinyin.dll`、`rime.dll`、`rime-data` 复制过去。

部署完，已经跑着的宿主进程（资源管理器、浏览器、编辑器）手里还是旧 DLL，要重开才会换。只想刷新资源管理器就 `taskkill /f /im explorer.exe & start explorer.exe`。

## 使用

从 Windows 输入法选择器手动选择「OpenIME 拼音」。试输 `gonggongjiaotong`、`minshengyinhang` 或 `woxiangqubeijing`。

| 按键 | 作用 |
| --- | --- |
| 空格 / 数字键 | 提交聚焦项（默认首项） / 提交对应项（小键盘数字同样有效） |
| `←` `→` | 在候选间移动聚焦，走到本页两头会自动翻页 |
| `-` `=` 或 `PageUp` `PageDown` | 上一页 / 下一页候选；候选框右侧的 ‹ › 小箭头也能点 |
| 单按 Shift / `Ctrl` + `Space` | 中英切换，弹出短提示；切到英文时已输入的字母留在文档里（撇号去掉） |
| `Ctrl` + `.` | 简繁切换，候选立刻改写为繁體，并弹出「繁體」提示 |
| `Ctrl` + `Shift` + `D` | 全拼 / 双拼 切换，提示里带当前方案名（小鹤 / 自然码 / 微软） |
| `Ctrl` + `Shift` + `S` | 在 小鹤 → 自然码 → 微软 之间轮换（顺手打开双拼），保留输入中的编码 |
| 逗号句号等标点 | 上屏全角标点；正在组字时先提交当前候选再出标点 |
| 回车 | 提交原始拼音；用方向键挪过聚焦后改为提交聚焦的候选 |
| 退格 / Esc | 修改 / 取消 |

### 组字写入文档

打拼音时字母直接写进你正在编辑的地方，按音节用撇号隔开——`gong'gong'jiao'tong`，和主流输入法一样。实现上是一次 TSF 组合（`StartComposition`）加逐键 `SetText`，提交时候选词原地替换掉这串字母，光标自然落在词后面，所以撤销、选区、光标位置都是应用自己的行为。

切到英文（Shift 或 `Ctrl`+`Space`）时不会把已打的字母丢掉，而是把撇号去掉、原样留在文档里；Esc 才会整串撤销。

词频学习保存在当前 Windows 用户的 `HKCU\Software\XiangLocalPinyin\WordFrequency`，用于在候选中小幅提升已选词。librime 方案自身的共享用户词库关闭，以支持多个 Windows 应用同时使用同一套部署。缺少运行库或编译词库时，输入法退回小型内置词表。

## 获取依赖

仓库不含二进制，首次构建前需要准备 librime 运行时（约 8 MB）：

1. 下载 [librime 1.18.0](https://github.com/rime/librime/releases/tag/1.18.0) 的 Windows MSVC x64 发布包。
2. 解压，把头文件放进 `resources/rime/include/`，把 `rime.dll` 等运行时放进 `resources/rime/runtime/`。
3. 词典与方案：[Rime 简化字拼音词典](https://github.com/rime/rime-pinyin-simp/tree/0c6861ef7420ee780270ca6d993d18d4101049d0)（约 6.5 万条词项）；本项目的 `local_pinyin.schema.yaml`、`pinyin_simp.dict.yaml`、`opencc/` 在 `resources/rime/runtime/rime-data/` 下，随仓库提供。

**改了词典一定要重编产物**：`resources/rime/runtime/rime-data/build/` 里的`pinyin_simp.table.bin` 等文件是部署产物，安装包会把它预置进去。改了 `*.dict.yaml` 之后不同步重编，装出来的包会用旧词库（表现是新加的词打不出来）。做法：删掉该目录再跑一次`App\build.cmd`，或执行 `python Addons\tools\make_build_bins.py`。

首次运行会自动部署（源方案编译成 `rime-data/build/`），不需要手工编译词库，也不需要联网。第三方许可证见 [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md)。

## 候选框渲染

候选框是一个不激活的 layered window：每帧在两张复用 DIB 上合成，再整块提交。改动渲染时请注意这三条缓存，它们是能流畅打字的前提：

- `Surface` 只按尺寸重建，不要每帧新建 DIB；
- 面板外圈柔光（`update_shadow`）只在尺寸、DPI、圆角变化时重算；
- 边框动画结束后烘焙进 `border_cache_`，之后每帧只 `BitBlt` 一次。

Direct2D 的设备在切到输入法时于空闲消息上预热（`CandidatePopup::warm_up_soon`），不占用首次按键的时间。设置环境变量 `OPENIME_PROFILE=1` 后，每次重绘会把 `base / ink / compose / blt` 四段耗时写进 `openime-profile.log`。

`tools\preview.exe` 是不依赖 TSF 宿主的候选框基准工具，可以直接渲染一帧、抓屏并报告单帧 CPU 时间；`preview.exe --flash` 用于预览中英切换提示。

## 方案能力

- **模糊音**：`local_pinyin.schema.yaml` 的 `speller/algebra` 里带了 zh/ch/sh ↔ z/c/s、n ↔ l 的 `derive` 规则，`zongguo` 能出「中国」。这些规则在**编译期**展开成词典拼写，所以是常开的，没有运行时开关。
  > 鼻音模糊（an/ang、en/eng、in/ing）**故意没有加**。rime 的 `derive` 是在词典拼写上叠加的，n/ng 和 s/sh 一旦同时存在就会互相串味：算（suan）会一路变成 shuang，比「双」权重更高的它就把双拼的 `ul` 抢走了。加规则前先用 `smoke --dump` 看看有没有这类连锁。
- **补充词条**：`pinyin_simp.dict.yaml` 末尾补了一批打字/输入法相关的词（双拼、全拼、简拼、候选、输入码、声母、韵母……），原始词典里它们的权重低于单字噪声（输入法只有 2665），不补会一直排在单字后面。
- **简繁**：`switches` 里有 `traditional`，`filters` 用 `simplifier@traditional`，配置在 `rime-data/opencc/s2t.json`（OpenCC 数据，Apache-2.0）。运行中由 `rime_set_option("traditional", …)` 控制，TSF 层绑在 `Ctrl` + `.` 上。
- 方案改动现在会**自动部署**：`rime_backend.cpp` 在 `initialize()` 之后调用 `start_maintenance` 并等待，rime 会把 `resources/rime/runtime/rime-data` 重新编译进 `App/build/`，所以改源方案即生效。代价是首次启动会多花一两秒重编译词库。

## 双拼

三套方案实现在 `src/shuangpin.cpp`，共用一套解析逻辑，只有键位表不同：

| 方案 | 特点 |
|---|---|
| 小鹤 `flypy`（默认） | `v`/`u`/`i` 兼 zh/sh/ch；ing 与 uai 同在 `k`，ia/ua 在 `x` |
| 自然码 `ziran` | ing/uai 在 `y`，ia/ua 在 `w`，ai 在 `l`，ao 在 `k` |
| 微软 `mspy` | 自然码的变体：ing 挪到 `;`，uai/ü 独占 `y` |

每两个键是一个音节，第一键是声母（`v`/`u`/`i` 兼 zh/sh/ch），第二键选韵母；零声母音节按「首字母 + 韵母键」打（爱 = `ad`，安 = `aj`），零声母接在别的音节后面时会自动插 `'` 分隔（`xiaj` → `xi'an`），否则 rime 会读成「先」。

展开在 `engine.cpp` 的入口做一次，后面走的还是同一本 rime 词典，所以候选质量和全拼完全一致；候选框编码行会把展开结果用强调色跟在后面，比如 `vsgo  zhongguo`，方便判断键位有没有打错。只打了半个音节时（比如单个 `z`）就原样交给 rime 做前缀匹配。

零声母规则按方案分：小鹤要求首字母与韵母拼得上（爱 `ad`、安 `aj`）；自然码和微软额外支持用 `o` 当虚声母（爱 `ol`、应 `o;`），单字母韵母也可以连按两次（`aa` = 啊）。微软的 `;` 只在微软方案下被输入法接管，其他方案里它照常交给应用。

要再加搜狗/紫光之类，只要在 `layouts` 里加一张 `Slot` 表；`pick()` 的歧义判断是按韵母拼写而不是按键写的，所以新表通常不用碰逻辑。

## 分页和方案

候选页大小写在 librime 的编译产物里：`resources\rime\runtime\rime-data\build\local_pinyin.schema.yaml` 的 `menu: page_size`（当前 50）。`build.cmd` 会用 `resources\rime\runtime` 覆盖 `App\build\rime-data`，所以**必须改 `resources` 一侧**；如果该方案被重新编译，这个值会退回默认的 9，翻页随之失效——手感变回「只有一页」时先查这里。

`smoke.exe --dump <拼音>` 可以直接打印候选表、位置索引和取词耗时，调方案比截图快。

## 设置面板

`settings\OpenIMESettings.exe` 是独立设置程序，不需要装输入法也能跑（它只读写注册表，不加载 rime）。`build.cmd` 最后一步会顺带编译它。

| 控件 | 写入位置 |
|---|---|
| 全拼 / 双拼 | `HKCU\Software\XiangLocalPinyinSettings` 的 `shuangpin` |
| 小鹤 / 自然码 / 微软 | 同上的 `scheme`（`flypy` / `ziran` / `mspy`） |
| 动效开关 | 同上的 `animations` |
| 繁体输出 | 同上的 `traditional` |
| 皮肤 | 选中的文件复制成 `%LOCALAPPDATA%\OpenIME\active.openime-skin`，并记下 `skin` |
| 清空词频 | 删除 `HKCU\Software\XiangLocalPinyin\WordFrequency` |
| 打开皮肤目录 / 导入自造词 | 打开 `%LOCALAPPDATA%\OpenIME\skins\`；把选中的词表追加进 `%LOCALAPPDATA%\OpenIME\phrases.txt` |

改动不需要重启系统，但**正在运行的应用不会热加载**：关掉再打开那个应用（或重新激活它）才会用新设置。

面板按 880×678 DIP 绘制、不可缩放；启动时按显示器工作区整体缩放（200% 屏上约 1.96×），保证四张卡和页脚都在屏幕内。截图和排版回归用离屏模式：

```
settings\OpenIMESettings.exe --shot settings\panel.bmp
settings\OpenIMESettings.exe --shot settings\panel.bmp --press 12
```

`--shot` 把界面画进一个 DIB 而不是窗口，所以不受当前前台窗口遮挡影响；`--press <编号>` 在渲染前多走一次点击，用来验证控件真的写进了注册表（编号见 `settings.cpp` 顶部的 `kSchemeBase` / `kAnimations` 等常量）。

### 自己做皮肤

皮肤就是一个 `skins\*.openime-skin` 文件，内容是 UTF-8 的 JSON 对象。放进去以后在面板里点一下就能用；**正在打开的候选框会在下次弹出时自动重载**，改颜色不用重启任何程序。

```json
{
  "name": "我的皮肤",
  "version": 3,
  "corner_radius": 18,
  "padding": 14,
  "candidate_gap": 8,
  "max_width": 640,
  "light_background": "#ffffffee",
  "light_border":   "#7c3aedff",
  "light_text":     "#1f2937ff",
  "light_muted":    "#6b7280ff",
  "dark_background":"#14121fee",
  "dark_border":    "#a855f7ff",
  "dark_text":      "#f5f3ffff",
  "dark_muted":     "#9ca3afff",
  "fade_ms": 120,
  "border_reveal_ms": 1100,
  "sparkles": 60,
  "orbit": 1,
  "mist_motion": 1,
  "image_png": "<base64 of a PNG>",
  "layer_count": 1,
  "layer_0": "image,0,0,640,140,200,#000000"
}
```

规则有意做得宽松：

- 没写的字段用默认值，写错的字段被夹到合法范围（`corner_radius: 999` 会变成 48），不会整份失效。
- 不认识的键只记一条日志，不影响加载——可以给自己的皮肤写 `"my_note": "..."` 当注释。
- 只有 JSON 语法错误才算失败，这时候继续用上一套皮肤。

鼠标悬停在候选上时会有一档比键盘选中弱的反馈。默认从底色往 `selected_background` 走四成当悬停底，
字色在 `text` 和 `selected_text` 里挑在悬停底上更醒目的那个；想自己定就写（明暗各一套，可只写一个）：

```json
  "light_hover_background": "#EEF4FF",
  "light_hover_text":       "#1B2838",
  "dark_hover_background":  "#24324A",
  "dark_hover_text":        "#E7EEF8"
```

墨韵、将进酒这类整窗自绘的皮肤会按自己的画风画悬停（淡墨一笔、浅杯一只），颜色同样取这两个键。

候选不止一页时，候选行右侧会出现 ‹ › 两个翻页小箭头：悬停有一层浅底，按下有一下压感，翻不了的那边变淡。
默认用 `text` 色画箭头、用悬停底色当箭头底；可以单独定色，也可以换成贴图：

```json
  "light_arrow":                  "#3A4A60",
  "light_arrow_hover_background": "#E3ECFA",
  "dark_arrow":                   "#C9D6EA",
  "dark_arrow_hover_background":  "#2A3A55",
  "arrow_png":  "<base64 of a PNG，画朝右的箭头，朝左的自动镜像>",
  "arrow_size": 22
```

`arrow_size` 是按钮边长（14–48，按 DPI 缩放）。在 `modules` 里加上 `arrow_glow`，悬停时箭头外会亮一圈光、按下时炸开一圈，颜色取皮肤的辉光色。

### 装别人的皮肤

皮肤网格一行 4 个，超过 3 行就用滚轮翻页（右上角显示「滚轮翻页 · 1/2」）。最后一格是虚线框的 **＋ 添加皮肤**：

1. 点它，弹出「从 GitHub 导入皮肤」；
2. 粘贴一个地址，回车或点「查找」：
   - `https://github.com/作者/仓库` → 取最新发布
   - `https://github.com/作者/仓库/releases/tag/v1.2.3` → 取指定发布
3. 面板会把那次发布里所有 `.openime-skin` 资产列出来，点一个就下载到 `%LOCALAPPDATA%\OpenIME\skins\`，列表立刻多出一张；如果发布里还有同名 `.png`，预览图也一并拉下来。

输入框有悬停高亮、点击后变实边框并显示闪烁光标，地址框外的按钮按下会下沉一像素、松开才触发——点错位置不会误操作。

导入的皮肤和自带皮肤一样用，不需要重启；对方发布里如果还带了同名 `.png` 预览图，把它一起放进 `skins\` 就有图。

### 皮肤预览图

面板里每个皮肤格子上面那张图，就是同目录下**同名的 `.png`**：

```
skins/
  墨韵.openime-skin
  墨韵.png          ← 面板读到就画在格子上
```

没有 `.png` 就显示「预览图」占位，不影响选择和使用。想换图直接覆盖同名文件即可，面板下次打开就生效。

生成预览图的现成办法（自己做了新皮肤时）：

```bat
Addons\tools\out\preview.exe nihao
```

它会把候选框渲染出来并截一张 `panel-screen.bmp`，再裁成 176 像素宽存成同名 `.png` 就是预览图。截图前工具会自动铺一层深色底板，所以半透明皮肤不会把桌面壁纸一起抓进去。
- 加载结果写在 `%LOCALAPPDATA%\OpenIME\skin.log`，例如 `ok | unknown key: my_note`。
- `image_png` 是整张底图（base64），配合 `layer_N` 摆位置；`mist_motion` 需要同时开 `orbit` 且有 `image_png`，否则自动降级为 0。

### 自由舞台（可以往屏幕上任意位置放东西）

默认皮肤只管候选框自己那一小块。给皮肤加上 `stage`，坐标就变成**整块虚拟屏幕**的坐标，候选框和装饰都能摆在任何地方，不避让、不吸附、不夹紧工作区。

```json
{
  "name": "舞台示例",
  "stage": 1,
  "persistent": 1,
  "panel_x": 900,
  "panel_y": 640,
  "layer_count": 3,
  "layer_0": "rect,0,0,10000,260,120,#7c3aed",
  "layer_1": "rect,0,9740,10000,260,120,#22d3ee",
  "layer_2": "ellipse,8300,300,1400,1400,110,#f472b6"
}
```

| 字段 | 含义 |
|---|---|
| `stage` | 1 = 坐标按整块虚拟屏幕算。关掉则一切照旧 |
| `panel_x` / `panel_y` | 候选框的左上角，单位是物理像素；写 `-1` 就跟着光标 |
| `persistent` | 1 = 输入结束、候选框收起后装饰仍然留在屏幕上（常驻显示） |
| `layer_N` | `形状,x,y,w,h,opacity,#RRGGBB[,动作]`，**x/y/w/h 是舞台的万分比**：`0..10000` 映射整块屏幕，`10000` = 屏幕宽/高，和 DPI 无关 |
| 动作（可选） | `settings` 打开设置面板 · `toggle` 切中英文 · `traditional` 切简繁。不写就只是一块静态装饰 |

要点：

- 图层是**静态画面**，只在皮肤变化时画一次，之后就是一块常驻的透明窗口（`WS_EX_TRANSPARENT`，不挡鼠标点击）。所以整屏铺满装饰也不会拖慢打字——候选框自己的窗口仍然只有面板那么大（实测 14.85 ms CPU/帧，和没有装饰时一致）。
- 舞台模式下候选框**完全不夹紧**：`panel_x: 20000` 就把面板放到第二块屏幕外面去，不做任何纠正。
- 装饰的透明度是「黑底亮度反推 alpha」，所以 `opacity` 偏低会显得更淡，想要实心就用 200 以上。
- 带动作的图层会**单独占一块和它自己一样大的窗口**，所以只有它画出来的那些像素可点，透明的地方照旧穿透到下面的程序。写成 `"layer_3": "rect,0,0,5000,5000,200,#a855f7,settings"` 就是「点左上半屏打开设置」。
- 参考文件：`skins/舞台示例.openime-skin`（顶部紫条 + 底部青条 + 右侧粉圆），可直接改数值试。

### 扩充词库

自造词表是 `%LOCALAPPDATA%\OpenIME\phrases.txt`（面板「导入自造词」会往里追加），一行一条：

```
# 词<TAB>全拼编码<TAB>权重（权重可省略，默认 200）
输入法测试	shurufaceshi	900
自定义皮肤	zidingyipifu	800
```

- 编码写全拼；双拼输入时引擎会先展开成全拼再匹配，所以两种输入法共用一张词表。
- 权重越大排得越前；编码完全相等的排在前缀匹配之前。
- 文件改动会被自动察觉（比修改时间），不用重启。
- 例表见 `docs/phrases.example.txt`。


### 预置产物与词典同步

`resources\rime\runtime\rime-data\build\` 里的 `*.bin` 是部署产物，不进版本库。改了词典却忘记重编时，
`build.cmd` 的 robocopy 会把旧表一起带进安装包——词典有 21 万词、引擎的表还停在 6.5 万词，新词打不出来，
而且**不会报任何错**。

- `python Addons\tools\check_bins.py` 比对词典/方案/默认配置的联合指纹（写在 `build\.source-hash`），
  `App\build.cmd` 已经接入：过期就中止构建，并打印修法。
- `--refresh` 重新生成产物。它在 `App\build` 的一份临时副本里跑部署，靠副本目录下的 `rime-user.txt`
  把 Rime 的用户目录指到 temp（`OPENIME_RIME_USER` 环境变量在部分宿主里传不进去，所以留了这个文件版），
  因此**完全不碰**你正在用的 `%LOCALAPPDATA%\XiangLocalPinyin\Rime`——浏览器开着输入法也能刷新。
- 完全没有产物不算错：新克隆首次启动会自己编译（约 8 秒）。

## English

**OpenIME for Windows** — an offline Simplified Chinese pinyin IME built on TSF and librime.

- Full pinyin, abbreviated pinyin, typo tolerance and whole-sentence candidates, powered by librime with a built-in dictionary fallback
- Fuzzy sounds (`zh/z`, `ch/c`, `sh/s`, `n/l`), simplified/traditional switching (OpenCC), 50 candidates with paging
- Three Shuangpin layouts sharing one parser: Xiaohe, Ziranma, Microsoft
- Custom Direct2D candidate window: nebula particles, per-cell border reveal, particle dissolve on exit; skins are JSON files
- Standalone settings app (Win32 + Direct2D), no installer, no network, no telemetry

Build: download the librime 1.18.0 Windows MSVC x64 package into `resources/rime/`, then run `App/build.cmd` (Visual Studio C++ x64 + Windows SDK). See the Chinese section above for details.

License: GPL-3.0-or-later for the core, skins and word lists; MIT for the skin SDK ([LICENSE-MIT](LICENSE-MIT)). Trademarks are not licensed — see [TRADEMARK.md](TRADEMARK.md). Third-party notices in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

## 许可证

核心代码、`skins/` 下的皮肤与 `rime-data/` 下的词库按 **[GPL-3.0-or-later](LICENSE)** 发布：
改了再分发就得给出对应源码与词库原文件——这也意味着别人做的好词库可以合法地并回主词库。

| 部分 | 许可证 |
| --- | --- |
| `App/src/`、`settings/`、`build.cmd`、`Addons/tools/` | GPL-3.0-or-later |
| `skins/*.openime-skin`、`rime-data/*.dict.yaml` | GPL-3.0-or-later |
| `Addons/skin-sdk/`（皮肤 SDK 与示例） | [MIT](LICENSE-MIT) |
| 名称、图标、logo | 不授权，见 [TRADEMARK.md](TRADEMARK.md) |

两条常见误解，先说清楚：

- **你自己打出来的词不用公开**。`phrases.txt`、`context.tsv` 是你本机的数据，GPL 只管分发程序本身。
- **公司内部用自己的词库不用公开**。GPL 的义务在「分发」时触发，内部部署不构成分发。

运行时依赖 librime、OpenCC 等上游组件，各自许可证见 [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md)。
v0.1.x 曾按 MIT 发布，那些版本对已获得副本的人仍然有效；从 v0.2.0 起按 GPLv3。

## 已知限制

- 只有简体拼音方案；拼音码上限 32 字符。
- 没有云候选、emoji 面板、图形化造词。
- 候选右侧的拼音注释（`Choice::hint`）链路已通，但 librime 1.18 的 `script_translator` 对本方案不吐 `comment`，目前恒为空。

## 崩溃日志

输入法 DLL 在宿主程序里出错时，会往 `%LOCALAPPDATA%\OpenIME\crash.log` 记一条：时间、版本、宿主程序名、
系统版本、异常码和 `LocalPinyin.dll+0x…` 形式的调用栈。**不记任何打过的字**，也不改变宿主程序的行为
（只旁听，不拦截、不弹窗）。设置面板「维护 → 崩溃日志」可以直接打开它，反馈问题时把它贴进 Issue。

- 只记故障地址在本 DLL 里、或调用栈里有本 DLL 的异常；每个进程最多 3 条，文件过 256 KB 挪成 `crash.old.log`。
- 栈溢出、`/GS` 检测到的缓冲区溢出、堆损坏这几类由系统直接终止进程，记不到。
- 还原成函数名和行号：用**同一次构建**的 `LocalPinyin.dll` + `LocalPinyin.pdb`（构建时生成在 `App\build\`，
  不进安装包，发版时要一起留档）：

```powershell
python Addons\tools\symbolize.py crash.log --dll App\build\LocalPinyin.dll
```

## 版本与更新

面板右上角显示当前版本，打开面板时会自动向 GitHub Releases 查一次最新版本；
发现更新的版本会**直接开始下载**（`%LOCALAPPDATA%\OpenIME\updates\<tag>.zip`），
下载过程中显示进度条与转圈，完成后按钮变成「打开目录」，解压替换即可。

### 只下主体，皮肤按需取

一条发布里可以挂多种资产，面板会自动分类：

| 资产名 | 用途 |
|---|---|
| 名字里带 `core` 的 `.zip` | **主体包**（程序本体 + 设置面板 + `rime.dll`），更新只下这个 |
| `*.openime-skin` | 单张皮肤，本地没有时显示成「皮肤名 ↓」的待下载项（格子上显示「点击下载」，点了才转圈） |
| `skins.json` | 皮肤清单（`{"skins":[{"file":"moyun.openime-skin","name":"墨韵"}]}`），用来给英文资产名配中文显示名 |

更新**不会**把 `skins/`、`Addons/` 一起拖下来：包里有主体就替换主体，皮肤和附件分别走各自的下载。
GitHub 的资产名不接受非 ASCII，所以皮肤文件名用拼音，中文名写在 `skins.json` 里。

面板里的皮肤网格会随数量自己换列（4/5/6 列）并让卡片长高，装不下时整块面板按工作区等比缩小。

版本号只有一处定义：[App/src/version.h](App/src/version.h)。改它，面板显示、
自检输出、更新比较的基准一起变。

调试时可以用环境变量指向别处，不必真的发版：

```
set OPENIME_UPDATE_URL=http://127.0.0.1:8731/latest.json
set OPENIME_UPDATE_ZIP=http://127.0.0.1:8731/fake.zip
```
