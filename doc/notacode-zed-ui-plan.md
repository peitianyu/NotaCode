# NotaCode UI 现代化方案（对标 Zed 视觉语言）

> 状态：方案设计（未实现）
> 范围：`src/` 下的 Win32 外壳（窗口边框、标题栏、标签栏、面板、状态栏、命令面板、对话框）与编辑器外观参数；不动 Scintilla 内核、不动已有功能逻辑。
> 硬约束沿用 `doc/notacode-vscode-minimal-plan.md` §1：单 exe、无运行时依赖、仅系统自带 API（`gdiplus.dll` / `dwmapi.dll` 按现有 `ImageViewer.cpp:106` 的方式按需 `LoadLibrary`）、新代码独立成文件 + ini 开关、默认行为可一键回退。

---

## 0. 结论：能到几成

Zed 好看不是因为它用了 GPU，而是因为 10 件具体的事：

| # | Zed 的观感来源 | NotaCode 可达性 | 说明 |
|---|---|---|---|
| 1 | 无边框窗口 + 自绘标题栏，窗口按钮融入主题 | ✅ 完全可达 | `WM_NCCALCSIZE`/`WM_NCHITTEST` + 自绘，Win11 圆角用 `DWMWA_WINDOW_CORNER_PREFERENCE` |
| 2 | 顶栏只有一行：应用菜单 / 工作区名 / 标签 / 窗口按钮同排 | ✅ 完全可达 | 现在占用了 3 行（标题栏 31 + 菜单 24 + 标签栏 26 ≈ 81px），合成 1 行 36px 后编辑器多出 ~45px 高度 |
| 3 | 没有原生菜单栏，命令走菜单按钮 + 命令面板 | ✅ 可达 | `IDM_VIEW_MENU`/`bShowMenu` 已存在（`NotaCode.cpp:4410`），改成默认隐藏即可 |
| 4 | 统一的中性色 token（One Dark / One Light），低对比 1px 分隔线 | ✅ 可达，**当前最大短板** | chrome 颜色散落在 13 个文件、211 处 `RGB()`，每个组件各自硬编码 |
| 5 | 6px 圆角、扁平无渐变、hover 态只做一个浅色底 | ✅ 可达 | 需要抗锯齿圆角 → GDI+ 双缓冲绘制（GDI `RoundRect` 是硬锯齿） |
| 6 | 精准的排版层级（11/13/15px，正文/次要/代码各司其职） | ✅ 可达 | 现在 `Tabs.cpp:295`、`Panel.cpp:133` 还在用 `DEFAULT_GUI_FONT`（宋体时代的 bitmap 字体），Agent/GitView 各自 `MakeFont(13)` |
| 7 | 细滚动条、行高 24 的文件树、圆角选中条 | ⚠️ 半可达 | 需要替换/深度自绘 `SysTreeView32`（`FileTree.cpp:1570`）和原生滚动条，工作量大但可行 |
| 8 | 命令面板：居中浮层、模糊匹配高亮、圆角阴影 | ✅ 可达 | `QuickOpen.cpp` 现在用原生 `EDIT`+`LISTBOX` 子控件，风格受限；需改成单窗口自绘 |
| 9 | 全窗口 GPU 合成、60fps 滑动动画、macOS 级字形渲染 | ❌ 不可完全复刻 | Win32 子窗口无 alpha 合成；GDI 无平滑动画。小面积浮层/顶栏可以用 GDI+ 32bpp DIB 做 120–160ms 过渡；整窗级动效不建议追 |
| 10 | 系统对话框（打开/保存/设置） | ⚠️ 半可达 | `comdlg32` 的打开/保存对话框无法换皮；自绘设置/查找对话框可以统一风格 |

**综合判断**：静态观感（配色、间距、层级、字体、圆角、图标、窗口 chrome）在现有约束下能做到 Zed 的 **85–90%**；动态手感（过渡动画、滚动惯性）能做到 **70%**，且足够“不像老 Win32 程序”；剩下 10% 是 GPU 合成和 macOS 字体渲染，不值得为它引入 Direct2D 全链路改造。真正需要投入的是 **3 个自绘控件**（标题栏+标签、状态栏、命令面板）和 **1 次全局换肤**，其余都是参数调整。

---

## 1. 现状盘点（差距的根源）

| 区域 | 现状 | 关键代码 | 问题 |
|---|---|---|---|
| 窗口边框/标题栏 | 系统 caption（深色） | `NotaCode.cpp:1176-1190` | 标题文字/按钮不可控，与下方标签栏形成两条视觉水平线 |
| 菜单栏 | 原生 `HMENU`，`DarkMode` owner-draw | `NotaCode.cpp:4412`, `DarkMode.cpp` | 无法圆角、无法融入顶栏，纯增量高度 |
| 标签栏 | 自绘 `NP4TabBar`，26px | `Tabs.cpp:271-372` | `DEFAULT_GUI_FONT`，5 个硬编码 `RGB()`，无 hover、无图标、关闭按钮是 `×` 字符 |
| 面板宿主 | 4px 实心分隔条 | `Panel.cpp:149-187` | 硬编码 `RGB(37,37,38)`/`RGB(77,77,82)`，分隔条过粗且抢视线 |
| 状态栏 | 原生 `msctls_statusbar32` | `NotaCode.cpp:2205` | 只能改底色，hover/分段/图标不可控 |
| 文件树 | `SysTreeView32` + 子类化 | `FileTree.cpp:1437,1570` | 行高、缩进、选中态、圆角均受控于系统；图标是位图 |
| Agent 面板 | 自绘 GDI | `AgentPanel.cpp:229,445,3707` | 有自己的 `Palette` 和 9 种字体，用户消息是大蓝气泡，卡片边框偏重 |
| 终端 | 自绘 GDI | `Terminal.cpp` | 30 处 `RGB()` 独立配色，未跟主题 token |
| 其他自绘 | Git 图谱 / Markdown / 图片查看 / 结果列表 / 最近列表 | 各 8–40 处 `RGB()` | 六套互不相干的调色板 |
| 编辑器样式 | ini scheme 系统（较完整） | `Styles.cpp` | 与 chrome 主题没有联动；默认配色不是 One Dark 基线 |
| 字体 | 每组件自建，单位不统一 | `AgentPanel.cpp:445-454` 等 | 无统一字体角色表；`DEFAULT_GUI_FONT` 混用 |
| 浮动窗 | `WS_POPUP` + 原生子控件 | `QuickOpen.cpp:248`, `Search.cpp:468` | 方角、系统边框 |

**结论**：不是“从零造 UI”，而是“已有 80% 自绘基础，但缺一个设计系统（token）+ 三块没自绘的骨架（窗口框、状态栏、文件树）”。

---

## 2. 目标设计

### 2.1 设计 token：`src/UiTheme.h` / `src/UiTheme.cpp`

单一事实来源，所有 chrome 只准从 token 取色/取尺寸。

```cpp
struct UiColors {
    COLORREF window;        // 标题栏 / 标签栏 / 面板 / 状态栏底色
    COLORREF surface;       // 编辑器外的面板内容区
    COLORREF elevated;      // 卡片 / 浮层 / hover 底
    COLORREF border;        // 1px 主分隔线
    COLORREF borderSubtle;  // 更弱的内部线（列表行之间）
    COLORREF text;          // 主文字
    COLORREF textMuted;     // 次要文字 / 面板标题
    COLORREF textDim;       // 占位符、禁用
    COLORREF accent;        // 强调色（选中、按钮、链接）
    COLORREF accentFg;      // 强调色上的文字
    COLORREF hover;         // hover 底
    COLORREF active;        // 按下 / 选中底
    COLORREF danger, warn, ok;
};
struct UiMetrics {
    int radiusSmall;   // 4  (按钮、列表项)
    int radiusCard;    // 8  (卡片、浮层)
    int titlebarH;     // 36
    int statusbarH;    // 24
    int panelHeaderH;  // 32
    int treeRowH;      // 24
    int splitterHit;   // 6  (可见线 1px)
    int scrollbarW;    // 10 (圆角 5)
};
enum UiFontRole { UiFont_Body, UiFont_Small, UiFont_Headline, UiFont_Mono, UiFont_Icon, UiFont_Count };
```

**建议默认色板（One Dark 基线，暗色）**

| token | 值 | 用途 |
|---|---|---|
| window | `#21252B` | 标题栏、标签栏、状态栏、面板头 |
| surface | `#282C34` | 面板内容区底色（= 编辑器底色，视觉连贯） |
| elevated | `#2C313A` | hover 底、卡片、输入框 |
| border | `#181A1F` | 主分隔线 |
| borderSubtle | `#2E333C` | 行间细线 |
| text | `#ABB2BF` | 主文字 |
| textMuted | `#7F848E` | 次要文字 |
| textDim | `#5C6370` | 占位符/禁用 |
| accent | `#61AFEF` | 选中条、链接、主按钮 |
| accentFg | `#FFFFFF` | 强调色上的文字 |
| hover | `#2C313A` | 控件 hover |
| active | `#3A3F4B` | 按下/激活 |
| danger / warn / ok | `#E06C75` / `#E5C07B` / `#98C379` | 语义色 |

**亮色（One Light 基线）**：window `#F0F0F0`、surface `#FAFAFA`、elevated `#FFFFFF`、border `#E5E5E6`、borderSubtle `#ECECED`、text `#383A42`、textMuted `#696C77`、textDim `#A0A1A7`、accent `#4078F2`、hover `#E8E8E9`、active `#DEDEDF`。

**来源与开关**：内置上述两套；ini `[UiTheme]` 可逐项覆盖（`window=#21252B` …）；明暗跟随 `StyleTheme`（System/Light/Dark）与编辑器配色方案同步切换（详见 §2.11）。变更入口统一走 `UiTheme_Refresh()`，向所有自绘子窗口 `PostMessage(WM_UI_THEMECHANGED)`，避免现在 `MsgThemeChanged` 里手工逐个通知（`NotaCode.cpp:2316-2318`）。

**字体角色**（96 DPI 逻辑值，渲染时乘 `g_uCurrentDPI`）：

| 角色 | Win11 首选 | Win10 回退 | 字号 | 用途 |
|---|---|---|---|---|
| Body | Segoe UI Variable Text | Segoe UI | 13px | 面板正文、菜单 |
| Small | 同上 | 同上 | 11px | 面板标题、状态栏、元信息 |
| Headline | Segoe UI Variable Display | Segoe UI | 15px Semibold | Agent 标题、空态标题 |
| Mono | Cascadia Mono | JetBrains Mono → Consolas | 13px | 代码块、终端 fallback |
| Icon | Segoe Fluent Icons | Segoe MDL2 Assets → 自绘路径 | 16px | 统一线性图标（见 §2.2） |

中文界面自动回退 `Microsoft YaHei UI`（沿用 `Helpers.cpp:2944` 的逻辑）。

### 2.2 绘图层：`src/UiDraw.h` / `src/UiDraw.cpp`

- 所有自绘控件统一 **双缓冲 32bpp DIB + GDI 文字（ClearType）+ GDI+ 抗锯齿几何**（圆角矩形、圆、1px 无锯齿描边、路径图标）。GDI+ 按 `ImageViewer.cpp:106` 同款方式按需加载，缺失时退化到 GDI `RoundRect`/`FillRect`。
- 提供的原语：`FillRoundRect`、`StrokeRoundRect`、`FillRect`、`DrawTextElided`、`DrawTextHighlighted`（命令面板高亮分段）、`DrawLine1px`（对齐像素）、`DrawIconPath`、`BeginBufferedPaint/EndBufferedPaint` 同款封装。
- **图标**：弃用现有 BMP/字符图标（`res/Toolbar*.bmp`、`×`、`…`、`⚙` 等混用），改成 24 个 16×16 的 GDI+ 矢量路径（文件、文件夹、搜索、终端、Git、聊天、分屏、关闭、加号、设置、箭头、远程…），一套代码同源，DPI 无损，可随主题变色。现有 BMP 资源保持不变以兼容旧路径。
- **阴影/浮层**：命令面板、菜单等顶层浮层用 `WS_POPUP` + `CS_DROPSHADOW`（简单）或 `UpdateLayeredWindow` 32bpp 自绘阴影（精致，做命令面板时用）。Win11 可额外给顶层浮层设置 `DWMWA_SYSTEMBACKDROP_TYPE = DWMSBT_TRANSIENTWINDOW` 获得亚克力背景，Win10 保持不透明 —— 只对顶层窗口有效，子控件不要指望。

### 2.3 窗口 chrome

**目标结构（一行顶栏）**

```
┌────────────────────────────────────────────────────────────────────────────┐
│ ☰  ▤  notacode-demo / src   │ main.cpp ×  utils.h ×  +  │       ─  □  ✕ │ 36px
├───────────────┬────────────────────────────────────────────┬───────────────┤
│ EXPLORER      │  (Scintilla 编辑器)                        │ CHAT          │
│  ▾ src        │                                            │               │
│    main.cpp   │                                            │               │
│    utils.h    │                                            │               │
├───────────────┴────────────────────────────────────────────┴───────────────┤
│ 行 1/9  列 1/17  UTF-8  LF  C++   本地 pwsh  Agent  Git:main  远程          │ 24px
└────────────────────────────────────────────────────────────────────────────┘
```

- **无边框**：保留 `WS_OVERLAPPEDWINDOW` 样式（系统阴影、Aero Snap、任务栏缩略图仍正常），`WM_NCCALCSIZE` 返回 0 去掉系统标题栏；`WM_NCHITTEST` 顶部 6px 返回 `HTTOP` 等做缩放边，标题栏空白区返回 `HTCAPTION`，窗口按钮区先内部命中测试（并返回 `HTMAXBUTTON` 以获得 Win11 Snap Layouts 悬停浮层），再 `DefWindowProc`。最大化时去掉窗口内边距，`WM_GETMINMAXINFO` 用当前显示器工作区。
- **圆角**：Win11 `DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, DWMWCP_ROUND)`，`DWMWA_BORDER_COLOR` 跟 token 的 `border`；Win10 保持直角（不强行 `SetWindowRgn`，避免缩放时抖动）。
- **窗口按钮**：自绘 46×36 三枚，hover 底 `hover`/`active`，关闭 hover 用 `#E81123` + 白字；遵循系统判断（是否最大化显示还原图标）。
- **系统菜单**：`Alt+Space`、右键标题栏、任务栏右键仍走 `GetSystemMenu`；双击标题栏空白=最大化/还原；顶部拖动=移动（`HTCAPTION` 交给系统，保留 Snap）。
- **标签集成**：新控件 `UiTitleBar`（`src/UiChrome.h/.cpp`）接管顶栏：左（☰ 应用菜单、侧栏开关、工作区面包屑）——中（文档标签，复用 `Tabs.cpp` 现有状态与交互，`TabsBarLayout/TabsRefresh` 变成向 `UiTitleBar` 汇报）——右（窗口按钮）。溢出策略：先隐藏面包屑 → 再标签横向滚动（沿用现有滚轮滚动）。标签样式：高 32、活动标签底色 = `surface`、顶部 6px 圆角、标题 13px、右侧矢量关闭按钮（hover 才显示）、未活动标签 hover 显示 `hover` 底；保留中键关闭、右键菜单、分屏逻辑。
- **菜单**：默认隐藏原生菜单栏（`bShowMenu` 默认改为 0，可 ini 改回 1）。`☰` 弹出主菜单：第一版直接用 owner-draw `TrackPopupMenu`（复用 `DarkMode_DrawUAHMenu`），第二版（P4）换成自绘圆角浮层。`Alt`/`F10` 仍可临时唤出原生菜单栏，兼容老用户。所有命令复用现有 `IDM_*` 消息，不新建命令表。

**收益**：垂直方向从 81px 系统 chrome 降到 36px，屏幕观感立刻现代；这是单点性价比最高的一步。

### 2.4 面板与分隔条（`Panel.cpp`）

- 面板头统一为 32px：左侧 `Small` 字号 + `textMuted` 标题 + 10px 左侧内边距，右侧 24×24 图标按钮（hover 圆角 4 底），头部底部 1px `border`；终端/Chat/Explorer 共用这一套 `UiPanelHeader`。
- 分隔条：可见线 1px `border`，命中宽度 6px（鼠标进入显示 `accent` 50% 或 `hover`），去掉了现在 4px 宽的实心条（`Panel.cpp:174-183`）。拖拽时禁用内容重排中的冗余刷新（`AgentPanel` 已有 90ms 节流，保留）。
- 面板底色统一 `surface`，与编辑器底同色，只靠 1px 线区分 —— 这是 Zed 的关键手法（现在 `RGB(37,37,38)` 与编辑器底不一致造成“拼贴感”）。

### 2.5 状态栏：`UiStatusBar`（替换 `msctls_statusbar32`）

- 新自绘控件 `src/UiStatusBar.h/.cpp`：左组（行/列/字符/选中/查找），右组（语言、编码、换行、缩进、缩放、终端环境、Agent、Git 分支、远程）；高度 24px，`Small` 11px 字体，`textMuted`，分段之间不画竖线（Zed 风格：靠间距），可点击项 hover 时文字变 `text` + `hover` 底圆角 4。
- 保留现有功能接口：`StatusSetText`、`UpdateStatusbar`、`SB_GETRECT` 点击命中（`NotaCode.cpp:5194` 终端按钮、Git/远程按钮）、`SB_SETTIPTEXT` 提示、`DisableDelayedStatusBarRedraw` 节流。内部维护 item→rect 表，点击分发到现有命令。
- 保留开关 `bShowStatusbar`。原生状态栏代码路径先并存，ini `UseNativeStatusbar=1` 可回退。

### 2.6 文件树（`FileTree.cpp`）

两个方案，建议 **先 B 后 A**：

- **B（P3 先做，3–4 天）**：保留 `SysTreeView32`，但通过 `NM_CUSTOMDRAW` 完全接管绘制：行高 24（`TVM_SETITEMHEIGHT`）、底色 `surface`、hover 行（子类化跟踪 `TVN_HOTTRACK`/鼠标位置）画 `hover`、选中行画 `accent` 15% 底 + 文字 `text`、去掉 `TVS_HASLINES`、自定义缩进 14px、图标换成 §2.2 矢量图标，滚动条用 `DarkMode_UseDarkScrollBar`（已是细暗条）。限制：选中态仍是直角，无法做到 Zed 的圆角选中条与 8px 缩进。
- **A（可选，1.5–2 周）**：自绘虚拟列表树控件（仅渲染可见行、展开/折叠、键盘导航、多选、内联重命名、拖拽移动/复制、右键菜单、文件监听增量刷新、DPI 缩放）。达到 Zed 观感的最后一块拼图。风险集中在拖拽与重命名，可保留现有 `FileTree.cpp` 的接口与 `TreeSubclassProc` 语义，内部换渲染。

### 2.7 命令面板：`src/CommandPalette.h/.cpp`（替换/包装 `QuickOpen.cpp`）

- 单窗口自绘浮层（不再用原生 `EDIT`+`LISTBOX`），宽 620px、居中偏上（顶部 12%）、圆角 8、1px `border`、投影（`UpdateLayeredWindow`）、`elevated` 底，可选 Win11 亚克力。
- 输入行 40px（自绘光标，或保留一个无边框 `EDIT` 子控件做输入法/中文 IME 兼容——**建议保留原生 `EDIT`**，因为自绘控件的 IME 组合串处理成本高、中文输入体验风险大；把它嵌在浮层里仅画底色和文字颜色）。
- 结果行 32px：图标 + 路径（`text`）+ 目录段 `textMuted` + 匹配字符 `accent` 高亮 + 右侧快捷键提示；hover/选中行 `hover` 底圆角 4。分组标题 `Small` 11px `textMuted`。
- 模式：空输入=最近文件；无前缀=文件（沿用现有子序列+评分 `QOUpdateFilter/QOScore`）；`>`=命令（遍历 `hmenuMain` 的菜单项与快捷键，映射到 `IDM_*`）；`@`=当前文件符号（可选，P4 后期）；`#`=跨文件搜索（复用 `Search`）。
- 快捷键：`Ctrl+Alt+P` 保留；新增 `Ctrl+P`（文件）与 `Ctrl+Shift+P`（命令），与 Zed/VS Code 一致（需在 `NotaCode.rc` 空键位中注册）。`Esc`/点击外部关闭，失焦关闭，记住上次查询。

### 2.8 Agent / 终端 / 其它自绘面板换肤

- **Agent**（`AgentPanel.cpp`）：`Palette` 改为读 `UiColors`；用户消息从大蓝气泡改成 `elevated` 底 + 1px `borderSubtle` 圆角 8 的安静卡片（Zed 的 user message 就是低对比卡片），助手正文直接铺在 `surface` 上；代码块 `elevated` 底、圆角 6、1px 线、`Mono` 13px；工具调用/思考过程行用 `Small` + `textMuted` + 可折叠箭头图标；字体角色并入 §2.1（去掉 9 种临时字体）。
- **终端**（`Terminal.cpp`）：ANSI 16 色换成 One Dark 调色板；字体 `Mono`；行高加 2px 内边距；光标用 `accent`；选中底 `accent` 30%。
- **GitView / Markdown / 图片查看 / 结果列表 / 最近列表 / 搜索框**：逐个把硬编码 `RGB()` 映射到 token（纯机械替换，预计 60–80 处），边框统一 1px `border`，卡片圆角 8。
- **对话框**（`Dialogs.cpp` / `DarkMode.cpp`）：沿用现有 `DarkMode` owner-draw 机制，统一成：控件高 28、圆角 4、按钮 hover `elevated`、主按钮 `accent` 底、去斜面、统一 13px Segoe UI、`border` 1px 分组框。系统文件对话框不动（不可控，接受）。

### 2.9 编辑器观感（不改 Scintilla 内核，只调参数/样式）

- 默认 scheme 对齐 One Dark（前景 `#ABB2BF`、背景 `#282C34`、行号 `#4B5263`、当前行 `#2C313C`、选区 `#3E4451`、匹配括号 `#3E4451`、缩进参考线 `#3B4048`），并保证用户 ini 覆盖仍优先（`Styles.cpp` 机制不变）。
- 行高：`SCI_SETEXTRAASCENT/SCI_SETEXTRADESCENT` 各 +1px（中文混排时保持可读）。
- 插入符宽 2px、`accent` 色；行号栏背景与编辑器同色、无分隔线。
- 滚动条：先保留 `DarkMode_UseDarkScrollBar`（细暗条），P3 再评估是否隐藏原生滚动条、自绘 10px 圆角叠加条（读 `SCI_GETFIRSTVISIBLELINE/SCI_VISIBLEDISPLAYLINES/SCI_GETSCROLLINFO` 自绘，交互走 `SCI_LINESCROLL/SETFIRSTVISIBLELINE`）。这是可选项，不影响主体观感。

### 2.10 动效（可关）

- 系统“显示动画”设置关闭时全部禁用（复用 `DarkMode.cpp:220` 的查询，导出为 `UiAnim_Enabled()`）。
- 实现：`UiAnim` 小工具，对单个控件用 32bpp DIB + GDI+ per-pixel alpha 做 120–160ms ease-out 交叉淡入/位移，只用于：标签 hover、按钮 hover、选中条、命令面板出现（淡入 + 上移 6px）、面板显示/隐藏（宽高 140ms，可选，默认只做工具栏/状态栏/命令面板，避免 Agent 面板重排卡顿）。
- 不做：整窗缩放动画、编辑器内容滚动动画（Scintilla 自己处理）。

### 2.11 字体与颜色配置（配置面设计）

Zed 观感的一半在默认值，另一半在“用户能按自己的口味改”。现有项目里**编辑器文字的字体/颜色已经有一整套成熟配置**，本方案不重造，只把它扩展到界面 chrome 与各面板。

#### 现有机制（保留不动）

| 项 | 现状 | 代码 |
|---|---|---|
| 主题文件双份 | 亮色 = 主 ini：`[Global Styles]` + 各语言段（`[C/C++ Source]` …）+ `[Custom Colors]`；暗色 = 同目录 `NotaCode DarkTheme.ini`（首次从 `doc/NotaCode DarkTheme.ini-default` 复制） | `Styles.cpp:650-669` |
| 明暗开关 | `[Styles] StyleTheme` = System / Light / Dark，`DarkMode_ResolveStyleTheme` 解析 | `Styles.cpp:825-830` |
| 样式语法 | `font:$(Code); size:-2; fore:#D4D4D4; back:#1E1E1E; bold; italic; alpha:25; outline:25`，`$(Code)/$(Text)` 引用默认字体 | `Styles.cpp:1576-1585` |
| 编辑器全局样式 | Default Code/Text Style、行号栏、选区、空白符、当前行、插入符、缩进参考线、超长线、换行距（`ExtraLineSpacing`）、折叠、匹配括号、CallTip、链接、书签、修改标记…… 全部可在 ini 里配 | `Styles.cpp:415-445` |
| 插入符样式 | `[Settings] CaretStyle`（块/1–3px） | `NotaCode.cpp:5935` |
| 编辑入口 | `IDD_STYLECONFIG` “Customize Schemes”：左侧样式树，右侧 `fore`/`back` 取色（`Style_SelectColor`→`ChooseColor`）、字体（`Style_SelectFont`→`ChooseFont`）、预览、重置、导入/导出（整段 ini 复制） | `Styles.cpp:4233-4764`、`NotaCode.rc:1350-1378` |

**缺口**：只有编辑器文字可配；界面 chrome 与各面板完全不可配，且各文件各自硬编码——`DarkMode.cpp:141-160` 一套对话框深色常量、`AgentPanel.cpp:229` 一套 `Palette`、`Terminal.cpp` 30 处、`GitView.cpp` 40 处、`MarkdownPreview.cpp` 22 处等。用户换一个亮色/高对比方案时，chrome 仍是一套死值。

#### 新机制：同一主题文件里增加 4 个段

`[UiTheme]`（chrome token，键名即 §2.1 的 token 名）、`[UiFonts]`（界面字体角色）、`[TerminalColors]`、`[GitColors]`；样式值语法全部复用现有解析器（`Style_StrGetFontEx` / `Style_StrGetSize` / `Style_StrGetForeColor`），不发明新语法。

主 ini（亮色）：

```ini
[UiTheme]
; 缺键 = 使用内置 One Light 基线
window=#F0F0F0
surface=#FAFAFA
elevated=#FFFFFF
border=#E5E5E6
borderSubtle=#ECECED
text=#383A42
textMuted=#696C77
textDim=#A0A1A7
accent=#4078F2
accentFg=#FFFFFF
hover=#E8E8E9
active=#DEDEDF
danger=#C0392B
warn=#B7791F
ok=#2F855A

[UiFonts]
ui=font:Segoe UI Variable Text; size:13
small=font:Segoe UI Variable Text; size:11
headline=font:Segoe UI Variable Display; size:15; bold
mono=font:$(Code); size:13
icon=font:Segoe Fluent Icons; size:16

[UiMetrics]
density=default          ; default | compact | comfortable，只影响圆角/行高/内边距的一组预设

[TerminalColors]
fore=#ABB2BF
back=#282C34
cursor=#61AFEF
selection=#3E4451
ansi0=#282C34
ansi1=#E06C75
; … ansi2..ansi15

[GitColors]
lane0=#61AFEF
lane1=#C678DD
lane2=#98C379
lane3=#E5C07B
lane4=#E06C75
lane5=#56B6C2
lane6=#D19A66
lane7=#7F848E
added=#98C379
deleted=#E06C75
context=#7F848E
header=#61AFEF
```

`NotaCode DarkTheme.ini` 里放同名段的暗色值（One Dark 基线，§2.1 那张表）。这样：

- **一个 `StyleTheme` 开关同时切编辑器与界面**：`DarkMode_ResolveStyleTheme` 不变，`UiTheme_Load()` 按 `styleThemeActive` 决定读主 ini 还是 `darkStyleThemeFilePath`，与 `GetStyleThemeFilePath()`（`Styles.cpp:650`）同一来源。
- **缺键回退**：内置默认（One Dark/Light）→ 主题文件 → 用户覆盖；旧 ini 没有新段也能直接跑出 Zed 观感，不需要迁移步骤。
- **不自动推导**：不从语法配色反推 chrome 颜色（用户换高饱和 scheme 会导致界面失控），只做明暗联动；颜色全部显式 token。
- **只写差异**：落盘沿用 `IniSetXxxEx` 的「等于默认值就不写」策略，不污染 ini。
- **范围边界**：Agent / Markdown 预览 / 文件树 / 结果列表 / 最近列表 / 对话框只消费 `[UiTheme]`，不设独立配置段；终端和 Git 图谱因为色板语义不同（ANSI 16 色、分支泳道色）各给一段。

#### 配置界面

- 扩展现有 `IDD_STYLECONFIG`（“Customize Schemes”）：顶部或左侧加一个「界面 / Interface」节点，右侧列表分三组：
  - 颜色 token：名称 + 色块 + 当前值，点击色块直接调现有取色封装（`Style_SelectColor` 同类）；hover 显示该 token 用在哪里（如 `accent` → 选中条/链接/主按钮）。
  - 字体角色：`ui / small / headline / mono / icon`，点击调 `Style_SelectFont` 同款字体选择器；`mono` 默认显示 `$(Code)`（跟随编辑器默认等宽字体）。
  - 密度：下拉 3 项。
- 右侧带一条 **1:1 预览条**（模拟标题栏+标签+状态栏+一小段 Agent 卡片+一行代码块），改一项即时刷新；OK 才写回 ini。
- **导入/导出**：`Style_Import` / `Style_Export`（`Styles.cpp:1010-1100`）扩展到把 `[UiTheme]` `[UiFonts]` `[UiMetrics]` `[TerminalColors]` `[GitColors]` 一并带上，一个 `.ini` 文件就是一个可分享的完整主题。旧版 NotaCode 打开新版导出的主题文件不会报错（按段读取，未知段被忽略）。
- **生效时机**：对话框 OK → `Style_LoadAll` + `UiTheme_Load()` + `UiTheme_Refresh()`；系统明暗切换 `WM_SETTINGCHANGE`（`NotaCode.cpp:1302`）与 `WM_THEMECHANGED`（`:2293`）走同一函数；外部手改 ini 后由现有重载路径（“重新载入”/重启）生效。
- **模板文件**：`doc/NotaCode.ini-default` 与 `doc/NotaCode DarkTheme.ini-default` 增补上述段作为模板与文档；后者同时把默认暗色语法配色从现在的 VS 风（`#1E1E1E` 底 + `#00B050` 关键字，见 `doc/NotaCode DarkTheme.ini-default:11`）调成 One Dark 基线（前景 `#ABB2BF`、关键字 `#C678DD`、字符串 `#98C379`、数字 `#D19A66`、注释 `#5C6370` 等），并设置 `Selection` / `Current Line` / `Indentation Guide` / `Caret` / `Extra Line Spacing` 的 One Dark 取值——这些都属于现有 Global Styles，不改任何代码路径。
- **明确不可配**（避免配置面膨胀）：图标路径形状、动画时长（只有开关，且跟随系统“显示动画”）、窗口按钮布局、DPI 逻辑（不提供自造的界面缩放，跟随系统 DPI）。

#### 编辑器侧顺带说明

- 现有 `CaretStyle`、`ExtraLineSpacing`（行距）、缩进参考线、当前行、匹配括号、选区、空白符等已是 ini 可配项，方案只改 `DarkTheme.ini-default` 的默认值（§2.9），`Styles.cpp` 解析逻辑不动。
- 终端字体：默认取 `[UiFonts] mono`；需要单独指定时在 `[TerminalColors]` 里加 `font=...`（同一套语法），本阶段只支持 ini 配置与配色对话框内修改，不新增终端设置窗口。

---

## 3. 分阶段计划

| 阶段 | 内容 | 主要文件 | 估时 | 验收标准 |
|---|---|---|---|---|
| **P0 地基** | `UiTheme`（token+ini+字体角色+DPI，解析 `[UiTheme]`/`[UiFonts]`/`[UiMetrics]`/`[TerminalColors]`/`[GitColors]` 五段，缺键回退内置 One Dark/Light）、`UiDraw`（GDI+ 圆角/路径/文字）、`UiAnim`；把所有 chrome 硬编码 `RGB()` 迁到 token；不改任何布局 | 新增 `UiTheme.*` `UiDraw.*` `UiAnim.*`；改 `Tabs.cpp` `Panel.cpp` `AgentPanel.cpp` `Terminal.cpp` `GitView.cpp` `MarkdownPreview.cpp` `FileTree.cpp` `RecentView.cpp` `Results.cpp` `Search.cpp` `ImageViewer.cpp` `DarkMode.cpp` | 1–2 天 | 外观基本不变（只统一配色），ini 换色即时生效，亮/暗切换正常，DPI 150%/200% 无错位；无新增 ini 段的旧配置行为不变 |
| **P1 顶栏前哨 + 换肤** | 标签栏重绘（字体、hover、圆角活动标签、矢量关闭/新建按钮）；面板头 `UiPanelHeader` + 1px 分隔条；Agent/终端/Git 配色与排版按 §2.8/§2.11 调整；去除 `DEFAULT_GUI_FONT` | `Tabs.cpp`, `Panel.cpp`, `AgentPanel.cpp`, `Terminal.cpp`, `GitView.cpp`, `Helpers.*` | 3–5 天 | 截图对比已具现代感；标签中键/右键/滚轮/溢出行为不回归；Agent 渲染耗时不变（布局缓存保留） |
| **P2 无边框标题栏** | `UiTitleBar`：去系统标题栏、圆角/边框色、缩放边、窗口按钮、Snap Layouts、拖拽/双击、标签并入顶栏、面包屑、`☰` 应用菜单；默认隐藏原生菜单栏；`Alt/F10` 唤出 | 新增 `UiChrome.*`；改 `NotaCode.cpp`（`WM_NCCALCSIZE/WM_NCHITTEST/WM_GETMINMAXINFO/MsgSize/MsgDPIChanged`）、`Tabs.cpp` | 4–6 天 | Win10/11 上拖动、Aero Snap、最大化、多显示器 DPI 迁移、全屏、托盘恢复、Alt+Tab 缩略图正常；关闭按钮 hover 正常；标签交互不回归；ini 可退回原生边框 |
| **P3 自绘基础控件 + 主题配置界面** | `UiStatusBar` 替换原生状态栏；文件树方案 B（custom draw）+ 矢量图标；对话框控件统一 owner-draw；`IDD_STYLECONFIG` 增加「界面 / Interface」页（token 色块取色、字体角色、密度、1:1 预览）、导入/导出扩展含 UI 段；`doc/*.ini-default` 模板补段 + 暗色语法配色调成 One Dark；滚动条自绘（可选） | 新增 `UiStatusBar.*` `UiIcons.*`；改 `NotaCode.cpp` 状态栏创建/更新/点击、`FileTree.cpp`、`DarkMode.cpp`、`Styles.cpp`（导入/导出与对话框）、`NotaCode.rc`（`IDD_STYLECONFIG`）、`Edit*.cpp`、`doc/NotaCode*.ini-default` | 7–11 天 | 状态栏 9+ 个可点击项和 tooltip 全部可用、节流不闪；文件树所有交互（多选/拖拽/重命名/刷新）正常；配色对话框改色 OK 后全界面即时生效、Cancel 不写 ini；导出再导入往返一致；内存/启动时间增幅 < 5% |
| **P4 命令面板 + 浮层 + 动效** | `CommandPalette`（文件/`>`命令/最近，模糊高亮，圆角阴影）；统一弹出菜单浮层；hover/浮层动效；可选：编辑器内查找条（Zed 风格替换查找对话框） | 新增 `CommandPalette.*`；改 `QuickOpen.cpp`（保留旧入口）、`NotaCode.rc`、`Search.cpp` | 4–6 天 | `Ctrl+P`/`Ctrl+Shift+P`/`Ctrl+Alt+P` 可用；命令面板能执行所有主要 `IDM_*`；中文 IME 输入正常；关闭动画设置后 0 动画 |
| **P5 打磨** | 亮色主题补齐、高对比度检查、键盘可达性（Tab/方向键/Enter/Esc）、减少动效开关、可选内嵌开源字体子集、截图/文档更新 | 全局 | 2–4 天 | 亮色下对比度合格；无键盘死角；README 截图更新 |

**总计约 4–5.5 周（单人）**；P0–P2（约 8–13 天）就能拿到 70% 的观感提升，是建议先落地的范围。

**风险与对策**

| 风险 | 对策 |
|---|---|
| 无边框窗口在 Snap/最大化/DPI 切换/全屏/多显示器出边界问题 | 保留 `WS_OVERLAPPEDWINDOW`，不自己实现拖动；`ini UseNativeFrame=1` 一键退回；按 `NotaCode.cpp` 现有 `MsgDPIChanged/MsgSize` 路径做回归矩阵 |
| 自绘控件失去无障碍/系统行为（IME、右键、Tab 焦点） | 输入框一律保留原生 `EDIT`（只换皮）；自定义控件至少支持键盘导航；原生控件路径保留做 fallback |
| Agent/终端在动画期间卡顿 | 动效默认只做小面积控件；面板显隐动画默认关闭/可关；保留现有 90ms 节流与布局缓存 |
| Win10 没有圆角/亚克力/暗色标题栏 API | 所有 DWM 属性按可用性检测；Win10 走直角 + 纯色，视觉仍成立 |
| 与 Notepad4 上游继续分叉 | 新能力全进新文件 + `ini` 开关；不改 `Edit*.cpp` 内核逻辑（仅样式参数） |
| 字体差异（没有 Zed Sans/Mono） | 用 Segoe UI Variable + Cascadia Mono/JetBrains Mono 回退；高 DPI 下矢量图标保证清晰；可选内嵌开源字体子集（Inter/JetBrains Mono，SIL OFL，随 exe 内嵌资源，不新增文件） |

---

## 4. 明确不做

- 不引入 WebView2 / Electron / Node / Rust / .NET / 新 DLL 运行时依赖。
- 不重写 Scintilla，不做 GPU 全窗口合成，不做整窗过渡动画。
- 不替换系统文件打开/保存对话框。
- 不改变已有交互语义（快捷键、菜单项、文件树/终端/Agent 的功能逻辑），只改外观与呈现层。

---

## 5. 需要拍板的三个决定

1. **原生菜单栏是否默认隐藏**：建议隐藏（`☰` 菜单 + 命令面板 + `Alt` 唤出），ini 可恢复 —— 这是 Zed 观感的关键一步，但比颜色改动更“伤筋动骨”。
2. **文件树是否最终自绘**：建议先方案 B（custom draw，低风险）观察，如果确实需要圆角选中/8px 缩进再上方案 A。
3. **渲染底座**：建议 GDI 文字 + GDI+ 几何（复用 `ImageViewer.cpp` 的动态加载方式），不引入 Direct2D 全链路；若 P4 后觉得文字/动效不够细腻再评估 D2D。
4. **界面主题配置放在哪**：建议并入现有 `IDD_STYLECONFIG`（“Customize Schemes”）新增「界面 / Interface」页，主题仍是 `主 ini + NotaCode DarkTheme.ini` 两份文件，导入导出一起带走；不新建独立设置窗口。


---

## 6. 实现进度（分支 `zed-ui`，worktree `D:\work\notepad-ui`）

已在独立 git worktree（分支 `zed-ui`）落地并验证了第一批改动（对应 P0 + P1 部分 + P2），未提交：

| 项 | 状态 | 说明 |
|---|---|---|
| `src/UiTheme.h/.cpp` | 已实现 | One Dark / One Light 内置 token，`[UiTheme]` `[UiFonts]` `[UiMetrics]` `[TerminalColors]` `[GitColors]` 五段 ini 覆盖（缺键回退内置），字体角色与 DPI 缓存，`WM_UI_THEMECHANGED` 广播；接入 `Style_Load` / `Style_OnStyleThemeChanged` / `MsgDPIChanged` / `MsgThemeChanged` |
| `src/UiDraw.h/.cpp` | 已实现 | 32bpp DIB 双缓冲 + GDI 文字 + 按需加载 `gdiplus.dll` 的抗锯齿圆角/线条/矢量图标（`Gdip*` flat API，缺失时回退 GDI） |
| `src/UiChrome.h/.cpp` | 已实现 | 无边框窗口（`WM_NCCALCSIZE` / `WM_NCHITTEST` 缩放边 / 最大化补偿）、Win11 圆角与边框色、自绘 36px 顶栏（应用菜单按钮、工作区名、窗口按钮）、标签栏并入顶栏、`☰` 应用菜单（包装子菜单为临时 popup，不改主菜单所有权）、`UseNativeFrame=1` 回退原生边框。窗口按钮点击改为显式处理 `WM_NCLBUTTONDOWN`（`HTMAXBUTTON` 在最大化时切换 `SW_RESTORE`，原生 `DefWindowProc` 只会发 `SC_MAXIMIZE` 导致还原无效）；hover 通过 `WM_NCMOUSEMOVE` + `TME_NONCLIENT`/`TME_LEAVE` 按命中区域分别追踪；工作区标题色改用 `text` token（与文件树一致），按钮 hover 与亮色窗口边框用窗口/文字混合色保证对比度；标签栏窗口类补上 `CS_DBLCLKS`，并显式处理 `WM_NCLBUTTONDBLCLK`（`HTCAPTION`）与标签栏空白区 `WM_LBUTTONDBLCLK` 双击最大化/还原 |
| 标签栏 (`Tabs.cpp`) | 已实现 | token 配色、`UiTheme` 字体、圆角活动标签、hover 态、矢量关闭/新建 `+` 按钮（中键关闭/右键菜单/滚轮滚动/空区拖动窗口保留）；底部分隔线先画、活动标签再覆盖，使活动标签与编辑区使用同一 `surface` 底色并无缝融合（VS Code / Zed 风格，亮/暗两套均验证：活动标签底部行无分隔线，其它区域保留 1px `border`） |
| 分隔条 / 面板 (`Panel.cpp`) | 已实现 | 6px 命中区 + 1px token 分隔线、hover/拖拽强调色、surface 底色；占位文字字体与颜色 |
| 各面板调色板 | 已实现 | Agent / Terminal（含 ANSI 16 色读取 `[TerminalColors]`）/ GitView / MarkdownPreview / RecentView / ImageViewer / Results / Search / FileTree / 原生状态栏（暗色下）统一改读 `UiTheme` token |
| 默认主题模板 | 已实现 | 改为 VS Code「2026」风格：暗色取自截图采样（编辑器 `#121314`、外壳 `#191A1B`、边框 `#242526`、文字 `#C9D1D9`、弱文字 `#8B949E`、强调 `#569CD6`、类型 `#4EC9B0`、关键字 `#FF7B72`、字符串 `#A5D6FF`、数字 `#79C0FF`），亮色为对应 Light 配色（编辑器 `#FFFFFF`、外壳 `#F3F3F3`、边框 `#D8D8D8`、文字 `#3B3B3B`、强调 `#007ACC`、关键字 `#CF222E` 等）；`[Global Styles]` 与全部 82 个语言段由 `src/EditLexers/stl*.cpp` 的样式表自动生成完整覆盖（C/C++ 含 Comment/Doc Comment/String/Preprocessor/Type/Class/Function/Enumeration/Constant/Macro/Label/Escape 等全部样式），不再保留内置浅色默认值；仍支持用户 ini 覆盖 |
| 亮色主题优化 | 已实现 | 亮色 token 微调（`border` `#DFDFE2`、`borderSubtle` `#EAEAEC`、`hover` `#E7E7E9`、`active` `#DCDCDF`）；原生状态栏在亮/暗两套主题都改用 token 绘制（底色 `window`、文字 `textMuted`、顶部 1px `border` 分隔线、去掉分段竖线）；亮色窗口外框与按钮 hover 提升对比度；编辑器亮色默认切到 One Light 基线（背景 `#FAFAFA`，与 `surface` 一致） |
| `src/CommandPalette.h/.cpp` | 已实现 | 居中浮层命令面板：`Ctrl+P` 文件、`Ctrl+Shift+P` 命令（`>` 前缀，随时可删前缀切回文件）；`Ctrl+Alt+P` 旧 Quick Open 入口（`QuickOpen.cpp`）退化为转发层，直接复用同一命令面板文件模式（原 `NP4QuickOpen` 原生白底列表框弹窗已移除，启动时自动沿用命令面板的圆角/主题 token/动画与键盘交互）；圆角窗口区域 + token 配色；细分隔线输入行（无边框 EDIT + IME 可用）；模糊子序列匹配并高亮命中字符；路径目录段弱化；命令条目显示「动作 · 分类」与右对齐快捷键；↑↓/PgUp/PgDn/Enter/Esc/滚轮/鼠标点击；按结果数动态调整高度；`WM_ACTIVATE` 失焦关闭；`CommandPaletteEatsKey` 让普通按键不进主窗口加速键 |
| `src/UiThemeConfig.h/.cpp` + `IDD_UITHEME` | 已实现 | 「Customize Interface...」对话框（`Scheme` 菜单）：自绘列表展示 15 个颜色 token（色块+hex）、5 个字体角色（规格字符串）、密度；`Edit...` 取色/字体选择（复用 `Style_SelectColor` 与 `ChooseFont` 暗色钩子）、`Reset`/`Reset All`；OK 写回当前主题文件（亮色主 ini / 暗色 `NotaCode DarkTheme.ini`）并 `UiTheme_Refresh` 即时生效 |
| 文件树 custom draw | 已实现 | 虚拟根（不显示工作区根行，根的子项直接为顶层项）；`NM_CUSTOMDRAW` 使用 token 选中色（`surface`+`accent` 混合）与文字色，行高读取 `[UiMetrics] density`；`CDDS_ITEMPREPAINT` 清除 `CDIS_SELECTED | CDIS_FOCUS`，去掉 Win11 自带的灰色选中底 + 亮蓝 `#60CDFF` 焦点框；不用原生展开按钮（`TVS_HASBUTTONS`），每行挂带全透明 mask 的空白 spacer image list 预留图标列（`ILC_COLOR24 | ILC_MASK` + 全 1 mask，避免 `ILC_COLOR32` 全零位图被树画成黑块），`CDDS_ITEMPOSTPAINT` 在按行背景色（`surface` / 选中混合色）填充的 32bpp DIB 小缓冲上绘制（避免 GDI+ 直接在窗口 DC 上抗锯齿产生的黑底与图标 alpha 露底）：文件夹只画矢量折叠箭头 `>`/`v`（`UiDraw::Icon_ChevronRight/Down`，`textMuted`，选中时 `text`），文件画系统 shell 图标，文件夹标签与文件标签同一 x 对齐；`WM_LBUTTONDOWN` 命中箭头区域直接展开/折叠；仍是 `SysTreeView32`，未换自绘树/矢量文件图标 |
| Agent 输入框 (`AgentPanel.cpp`) | 已实现 | token 配色；去掉底部提示/状态行与圆形发送按钮：发送箭头 `↑`（忙碌时 `■`）画在输入框内部右端（`SendAreaWidth()` 预留），输入区为多行 EDIT + IME；`AdjustEditHeight()` 按 `EM_GETLINECOUNT` 1..5 行自适应高度（`g_editH = lines * lineH + 2 * EditPadY()`），箭头固定在输入框右下角 |
| 自定义状态栏 (`src/UiStatusBar.h/.cpp`) | 已实现 | `NP4UiStatusBar` 自绘窗口，实现标准 statusbar 消息协议（`SB_SETPARTS` / `SB_SETTEXT` / `SB_GETTEXT` / `SB_GETTEXTLENGTH` / `SB_GETRECT` / `SB_GETBORDERS` / `SB_SIMPLE` / `SB_ISSIMPLE` / `SB_SETTIPTEXT` / `SB_GETTIPTEXT`）并发送 `NM_CLICK` / `NM_DBLCLK`（`NMMOUSE` 的 `dwItemSpec` + 屏幕坐标 `pt`），`NotaCode.cpp` 现有状态栏逻辑零改动；`window` 底色 + 顶部 1px `border` + `Small` 13px `textMuted` 文字，可点击项 hover 圆角 `hover` 底 + `text` 文字，文字截断时用标准 tooltip 显示完整内容/`SB_SETTIPTEXT` 提示（路径栏用完整目录）；WM_SIZE/主题变化时自适应字体高度并贴到主窗口底部；`[Settings] UseNativeStatusbar=1` 回退原生状态栏（`DarkMode_ApplyToBars` 跳过自定义类） |
| 导入/导出扩展 | 已实现 | `Style_Export` 在写入全部编辑器样式段后把当前主题文件的 `[UiTheme]` `[UiFonts]` `[UiMetrics]` `[TerminalColors]` `[GitColors]` 一并写入导出文件；`Style_Import` 读取这 5 段暂存内存，仅在 `Style_ConfigDlg` 点 OK 时写入当前主题文件（`UiTheme_ActiveThemeFilePath()`）并随 `Style_OnStyleThemeChanged` → `UiTheme_Refresh` 即时生效，Cancel 丢弃不写盘 |
| 字体统一（`UiTheme` 字体角色） | 已实现 | `[UiFonts]` 默认值对齐编辑器 11pt：`ui 15px`、`small 13px`、`headline 17px bold`、`mono 15px ($(Code))`、`icon 18px`；新增派生角色 `BodyBold/BodyItalic/BodyBoldItalic/SmallBold/MonoBold`、`UiTheme_FontPx()`、`UiTheme_FontRevision()`；AgentPanel / GitView / RecentView / MarkdownPreview / ImageViewer / ImagePreview / Results / FileTree 全部改用 UiTheme 字体并在 `UiTheme_Message()` 里随字体变更重建，文件树 Ctrl+滚轮改为按 Body 字体百分比缩放（70–200%）；终端默认字号 10→11pt 且字体族跟随 `UiFonts mono`（`$(Code)`）；Agent 聊天的 markdown 正文行距 +5px、代码行 +3px、标题后 +8px，Markdown 预览每行 +4px 行距 |
| 浮层动画 / 减少动效 (`src/UiAnim.*`, `CommandPalette.cpp`) | 已实现 | 新增 `UiAnim_Enabled()`：系统 `SPI_GETCLIENTAREAANIMATION` 关闭或主题文件 `[UiTheme] animations=0` 时返回 false（`DarkMode.cpp` 的按钮 hover 过渡也改用它）；命令面板打开时 `WS_EX_LAYERED` 淡入 + 6px 上移动画（130ms ease-out cubic，15ms 定时器，结束后恢复 alpha 255 与最终位置，隐藏/销毁时停止并复位），`animations=0` 时不加分层窗口、无动画；两份 ini 模板的 `[UiTheme]` 增加 `animations=1` 文档项 |
| 对比度与高对比度 (`UiTheme.cpp` / `NotaCode.cpp`) | 已实现 | 亮色默认 token 按 WCAG AA 调整：`textMuted #5B6470`、`textDim #7F868F`、`accent #0069AE`、`warn #8F6500`、`ok #087D52`（`text`/`textMuted`/`accent` 在 `window`/`surface`/`elevated` ≥4.5:1，`textDim` ≥3:1，`accentFg` 在 `accent` 上 ≥4.5:1）；暗色 `accentFg` 改为 `#0B1220`（白字在 `#569CD6` 上仅 2.95:1 → 6.35:1）；新增 `UiTheme_IsHighContrast()`：Windows 高对比度开启时 `UiTheme_Load()` 用系统色覆盖全部 UI token（`COLOR_WINDOW`/`COLOR_WINDOWTEXT`/`COLOR_HIGHLIGHT`/`COLOR_HIGHLIGHTTEXT`/`COLOR_GRAYTEXT`/`COLOR_BTNSHADOW`）与终端前景/背景/选区色，`WM_SETTINGCHANGE("HighContrast")` 与 `WM_SYSCOLORCHANGE` 时 `UiTheme_Refresh` 即时生效；`readme.md` 主截图更新为新版 UI（自定义标题栏、标签栏、文件树、终端、自定义状态栏）；两份 ini 模板同步新默认 token |
| 对话框 token 换肤 (`src/UiDialog.*`) | 已实现 | `UiDialog_Init()` 由 `DarkMode_InitDialog` 对应用自有对话框（CenterParent / RightBottom / DefaultPosition，排除 MessageBox 与系统公共对话框）在亮/暗两套主题下统一挂载：对话框/静态文本/编辑框/列表框/组合框列表颜色改读 `UiTheme` token（`window` 底、`elevated` 输入底、`textMuted`/`textDim`）；按钮控件子类化自绘（32bpp DIB + `UiDraw` 圆角）：普通按钮 `elevated` 填色 + 1px `border`、hover 混合底、按下 `active`、禁用 `textDim`；默认/IDOK 主按钮 `accent` 底 + `accentFg` 文字；Checkbox/Radio/三态以 `accent` 勾选态绘制矢量勾/圆点；GroupBox 1px `borderSubtle` 圆角框 + `textMuted` 标题；焦点描边/焦点框；带图片列表的按钮（取色按钮）与 OwnerDraw/位图按钮自动走原生绘制；新增子控件通过 `WM_PARENTNOTIFY` 自动挂皮肤，颜色 change 时通过 WM_CTLCOLOR* 即时生效 |

**已验证**（x64 Release，MSVC 2022 BuildTools）：构建通过；启动加载工作区 4 个标签、切换/新建标签、应用菜单（`☰` 左键与真实鼠标点击）、`UseNativeFrame=1` 回退；窗口按钮真实鼠标点击：最大化/还原/最小化/关闭逐项验证（rect 在 `120,60,1620,1010` 与最大化 `-11,-11,2891,1739` 间来回正确恢复，最小化 `IsIconic=1`）；关闭按钮 hover 红色高亮生效（`#E81123`），最大化/还原按钮 hover 触发 Windows 11 Snap Layouts；标题栏双击：标签栏空白区真实鼠标双击在普通/最大化间切换，`HTCAPTION` 区域与空标签栏双击消息直接验证均正确切换，双击标签标题不触发；文件树选中行截图检查：亮蓝焦点框 `#60CDFF` 与灰色选中底 `#626262` 像素均为 0，选中底色为 token 混合色 `(53,75,96)`；命令面板文件过滤（`main` → `src\main.cpp`，Enter 打开为新标签）、命令过滤（`>save`）、Esc 关闭；Interface 对话框打开、主题化、Reset/OK 写回 `NotaCode DarkTheme.ini` 并继续运行；亮色主题截图检查：标题栏/标签栏/状态栏 `#F0F0F0`、侧栏/编辑器 `#FAFAFA`、边框 `#DFDFE2`、状态栏文字 `#696C77`。文件树（亮/暗）：文件夹行仅矢量箭头 + 标签，无黑底方块（亮色截图纯黑像素 0），标签与文件标签同 x 对齐，箭头点击可展开/折叠（`>`↔`v`、子项缩进对齐），选中底为 token 混合色无亮蓝框；Agent 输入框：3 行文本高度 44→100px、8 行封顶 5 行 156px，箭头始终位于输入框内右下角，无底部提示文字。测试脚本与截图在 `D:\work\`（不在仓库内）。。对话框换肤/动画：`IDD_UITHEME` 与 `IDD_TABSETTINGS` 亮/暗截图检查通过（主按钮 accent 圆角、普通按钮扁平平滑、Checkbox 矢量勾、GroupBox 细线框、Edit 深色输入底）；命令面板动画：开启时 `WS_EX_LAYERED=True` 且中途 alpha<255、结束后 alpha=255、位置回到最终坐标，`animations=0` 时 `WS_EX_LAYERED=False`、无动画直接显示；对比度审计（Python WCAG 计算）：亮/暗各 18 组核心前景/背景配对全部通过（亮色 0 失败，暗色 0 失败）；新版截图 1500×900 检查：自定义标题栏/圆角标签/文件树/终端/自定义状态栏显示正常，`accentFg` 新值在暗色主按钮上可读。；自定义状态栏：`NP4UiStatusBar` 子窗口 2880×42@150%，文字完整显示（Markdown/UTF-8/CR+LF/INS/100%/187 字节/WSL: u20/终端/Agent/Git/远程），hover 高亮为 `#E8E8E8` 圆角底，点击 Git 项弹出 `NP4GitView`，点击 Agent 项折叠/展开聊天面板，`UseNativeStatusbar=1` 回退为 `msctls_statusbar32`；字体统一：目录树 15px 与编辑器 11pt（约 22–23px 字体高度 @150%）一致，状态栏 13px
