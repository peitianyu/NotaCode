# NotaCode

### 轻量如记事本，顺手如 IDE

**NotaCode 是一款面向 Windows 的原生代码编辑器：免安装、启动快，常驻内存通常只有几十 MB，却内置工作区文件树、分屏编辑、集成终端、Git 图谱、Markdown 与图片预览、AI Agent，以及用手机远程操控 Agent 的能力。相比 VS Code 这类基于 Electron 的编辑器，它没有 Chromium / Node 的庞大开销，在内存占用和启动速度上轻量得多。**

它基于经典的 [Notepad4 / Notepad2++](https://github.com/zufuliu/notepad4) 打造，保留了 Notepad2 家族「小、快、纯 Win32」的灵魂，同时补齐了现代开发者在日常编码中真正离不开的工作流。压缩包还附带了基于 metapath 的 `matepath` 文件浏览器插件。

[![License](https://img.shields.io/badge/License-BSD%203--Clause-blue.svg)](License.txt)
[![Platform](https://img.shields.io/badge/Platform-Windows%2010%20%7C%2011%20%7C%20ARM64-0078D4.svg)](#系统要求)
[![Latest Release](https://img.shields.io/github/v/release/peitianyu/NotaCode)](https://github.com/peitianyu/NotaCode/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/peitianyu/NotaCode/total)](https://github.com/peitianyu/NotaCode/releases)
[![Stars](https://img.shields.io/github/stars/peitianyu/NotaCode)](https://github.com/peitianyu/NotaCode/stargazers)

**[⬇ 下载最新 Windows 便携版](https://github.com/peitianyu/NotaCode/releases/latest)** · 解压即用，无需安装 · [English README](README_EN.md)

![NotaCode 界面：自定义标题栏与标签栏、工作区文件树、C++ 编辑器、内置终端与状态栏](doc/screenshot.png)

| 命令面板（`Ctrl+P` / `Ctrl+Shift+P`） | 界面主题定制（Customize Interface） |
|---|---|
| <img src="doc/command-palette.png" width="520" alt="命令面板"> | <img src="doc/interface-customization.png" width="520" alt="界面主题定制"> |

---

## 为什么选择 NotaCode？

- **快**：原生 Win32 + Scintilla，双击即开，不背 Electron 的包袱
- **省内存**：不跑 Chromium / Node / 多进程 JS 运行时，常驻通常几十 MB；VS Code 这类 Electron 编辑器往往数百 MB 起步
- **小**：绿色免安装，解压即用，无需额外运行时
- **全**：文件树、多标签、分屏编辑、终端、搜索、Git 图谱，一个编辑器全搞定
- **懂 AI**：内置可调用工具读写项目、执行命令的 Agent，支持多会话并行
- **能远程**：扫码用手机查看进度、继续对话，离开电脑也不断线
- **本地优先**：AI 密钥与配置由你自己掌控，支持任意 OpenAI 兼容接口

无论你是想快速改一个配置文件，还是想在一个安静的轻量编辑器里完成整个项目开发，NotaCode 都是一个「打开就能进入状态」的选择。

---

## 内存与性能：为什么比 VS Code 更轻？

很多现代编辑器把浏览器内核一起塞进了桌面：Chromium 渲染进程、Node 服务、扩展宿主、语言服务器各自占内存，开一个项目动辄数百 MB，多开几个窗口风扇就开始转。

NotaCode 走的是完全不同的路线：

| 对比项 | NotaCode | VS Code |
|---|---|---|
| 技术栈 | 原生 Win32 + Scintilla（C++） | Electron + Chromium + Node.js |
| 常驻内存 | **通常几十 MB**（随文件、终端与 Agent 使用而变化） | 数百 MB 起步，窗口/扩展越多越高 |
| 启动速度 | 双击即开，无插件加载等待 | 需要加载内核与扩展，通常更慢 |
| 安装体积 | 单 exe + 少量 DLL，解压即用 | 数百 MB 安装包 |
| 运行时依赖 | 无 Electron / Node / 浏览器内核 | 自带完整浏览器运行时 |
| 内置 AI Agent | 开箱即用，支持多会话并行 | 需安装扩展并配置 |
| 手机远程控制 | 内置，扫码即连 | 非原生能力，需要额外方案 |
| 配置与密钥 | 本地 JSON，自选任意 OpenAI 兼容接口 | 依赖扩展配置体系 |

**你要的不是用完即走的纪念品，而是从早开到晚都不心疼内存的工作台。** NotaCode 在保留语法高亮、工作区、终端、Git 与 AI Agent 的同时，把常驻成本压到最低——适合长时间挂着、同时开很多窗口、或者机器配置不算宽裕的开发者。

VS Code 拥有庞大的扩展生态，适合重度依赖扩展的团队；NotaCode 则把最常用的能力内置化，专注于轻量、快速和开箱即用。两者定位不同，选择适合自己工作流的那一个就好。

**适合谁**

- 想要秒开、低内存、便携的 Windows 编辑器，经常改配置、脚本或单文件
- 希望把常用工作流（文件树、终端、Git、Markdown、Agent）装进一个原生小工具
- 自选模型与 API 接口，偏好本地优先、没有账号和遥测的 AI 工作流
- 需要离开工位时用手机查看进度、继续推进 Agent 任务

**不适合谁**

- 重度依赖 VS Code 扩展市场、语言服务器或远程容器开发的团队
- 需要 macOS / Linux 桌面版，或大型团队协作 IDE 功能
- 只想要一个传统纯文本记事本、完全不需要工作区与 Agent 的用户

---

## 核心能力

### 🎨 现代界面与主题

在新版中，NotaCode 基于原有 Win32 基因重做了整套视觉层：

- **自绘无边框标题栏**：圆角标签、面包屑、应用菜单；`Alt` / `F10` 可唤出原生菜单，`[Settings] UseNativeFrame=1` 可退回系统标题栏
- **自绘状态栏**：编码、换行符、光标位置、Git 分支、终端环境、Agent、远程等 9+ 个可点击项，统一 tooltip 与点击行为
- **命令面板**：`Ctrl+P` 搜索工作区文件，`Ctrl+Shift+P` 搜索并执行全部菜单命令，模糊匹配高亮、中文 IME 可用；旧入口 `Ctrl+Alt+P` 复用同一面板
- **主题系统**：`[UiTheme]` / `[UiFonts]` / `[UiMetrics]` / `[TerminalColors]` / `[GitColors]` 五段 ini 配置，内置 One Dark / One Light，支持 3 档密度与字体角色
- **Customize Interface 对话框**：颜色 token 取色、字体角色、密度与 1:1 预览；主题导入/导出可分享完整 `.ini` 主题
- **可访问性**：亮/暗核心配色通过 WCAG AA 对比度检查；Windows 高对比度模式下自动使用系统色并即时刷新
- **轻量动效**：命令面板浮现、hover 反馈等；`animations=0` 或系统关闭「显示动画」时完全关闭

### 🗂 工作区与顺手的编辑体验

打开一个文件夹，文件树、终端工作目录和窗口标题立即就位。

- 多标签编辑、左右分屏（菜单「查看 → 向右分屏编辑器」或标签右键）、快速打开、跨标签搜索；文件树右键「在文件夹中搜索」可递归搜索目录内文件并点击结果定位
- 文件树轻量直观：文件使用紧凑图标，整行选中，支持多选、Ctrl+滚轮调整字号
- 右键新建/重命名/删除/复制路径；右键「在文件夹中搜索」递归扫描目录内 UTF-8 / ANSI / UTF-16 文本（跳过 `.git`、`node_modules` 与二进制文件），点击结果自动打开并定位到匹配项；删除走回收站并避免重复确认
- 文件同步刷新：外部新增、删除或重命名文件自动更新，已删除文件的未修改标签自动关闭
- 空白欢迎页提供「+ New File」，也可从最近常用列表一键回到工作区

### 🤖 内置 AI Agent

右侧 Chat 面板是你的开发搭档：

- 对话式读写、编辑工作区文件，执行终端命令
- 工具调用卡片与实时输出，思考过程可折叠查看
- `Ctrl+V` 直接粘贴截图或图片给 Agent，回复中的图片可点开大图查看
- 支持**多聊天窗口并行运行**，按工作区自动保存/恢复历史
- 右键「Add to Chat」可将当前文件或选中行范围加入上下文（如 `@src/main.cpp:25-30`）
- Windows、PowerShell、WSL 环境下自动使用对应的工具与路径习惯
- 兼容 OpenAI 兼容 API，模型、接口、密钥完全自定义

### 📱 手机远程控制

点击状态栏「远程」启动内置服务，对话框立即显示连接二维码：

- 手机扫码即可打开专属控制页面
- 查看完整对话、思考过程、工具输出与图片
- 直接发消息、追加指令、停止任务或新建会话
- 页面顶部按编号切换不同聊天窗口
- 多开工作区时各自独立端口，互不干扰

离开工位，手机上也能继续推进任务。

### 💻 原生集成终端

基于 ConPTY 的终端，支持多标签、左右/上下拆分与滚动回滚：

- 自动检测并使用 WSL，Windows ↔ WSL 路径自动转换
- 状态栏一键切换 cmd / Windows PowerShell / PowerShell 7 / WSL
- `Ctrl+左键` 直接打开终端里的链接或本地文件路径
- 切换工作区时自动重启终端并进入新目录
- 隐藏面板不杀进程，多窗格拖拽调整大小

### 🌿 Git 图谱与分支状态

状态栏实时显示当前分支（`Git: 分支名`），点击打开 Git 图谱窗口：

- 彩色分支泳道与提交历史，含提交者信息
- 分支/标签徽标、提交详情与彩色 unified diff
- 「工作区改动」首行列出未提交文件及差异，包括 Agent 的编辑
- 右键「Git History for Current Line」查看当前行的 `git blame` 历史
- 终端里切换分支后状态栏自动更新

### 📝 Markdown 与图片预览

在编辑器里直接查看最终效果：

- Markdown：标题、表格（对齐与斑马纹）、代码块、列表、引用、链接与内联图片，编辑时实时刷新
- `Ctrl+左键` 点击链接/图片跳转，本地图片按窗口宽度自适应显示
- PNG / JPEG / GIF / BMP / TIFF / ICO / WebP 图片直接以图片方式打开，支持滚轮缩放、拖动平移与 100% 查看

### 🕘 最近常用，一触即达

空白页展示最近打开的 6 个文件夹，条目带有打开时的终端环境标签（如 `u20`、`pwsh`、`cmd`），点击后自动切回对应环境并打开工作区。任务栏跳转列表同步提供「最近常用」入口。

### ⚡ 不只是编辑器

继承 Notepad2++ 的深厚功底：

- 100+ 语言语法高亮、代码折叠、API 自动完成
- 单词/函数/上下文补全、自动缩进、括号引号配对、书签
- Boost 正则搜索、Base64、进制转换、GUID/时间戳、表达式求值
- JSON/CSS/JS 格式化与压缩、文本转写
- 暗色主题、高 DPI、Direct2D/DirectWrite 连字与彩色 Emoji
- 系统右键菜单集成、任务栏跳转列表、多语言界面

---

## 高频快捷键

| 操作 | 快捷键 |
|---|---|
| 命令面板：搜索文件 | <kbd>Ctrl</kbd>+<kbd>P</kbd> |
| 命令面板：搜索并执行命令 | <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>P</kbd> |
| 快速打开工作区文件（兼容旧入口） | <kbd>Ctrl</kbd>+<kbd>Alt</kbd>+<kbd>P</kbd> |
| 显示/隐藏文件树 | <kbd>Alt</kbd>+<kbd>Shift</kbd>+<kbd>E</kbd> |
| 打开/聚焦终端面板 | <kbd>Ctrl</kbd>+<kbd>`</kbd> |
| 新建终端标签 | <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>`</kbd> |
| 打开 AI Agent 面板 | <kbd>Ctrl</kbd>+<kbd>Alt</kbd>+<kbd>A</kbd> |
| 跨标签搜索 | <kbd>Alt</kbd>+<kbd>Shift</kbd>+<kbd>F</kbd> |
| 上一个/下一个标签 | <kbd>Ctrl</kbd>+<kbd>PgUp</kbd> / <kbd>Ctrl</kbd>+<kbd>PgDn</kbd> |
| 关闭当前标签 | <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>F4</kbd> |
| 打开最近常用 | <kbd>Alt</kbd>+<kbd>H</kbd> |

---

## 下载与开始使用

前往 [GitHub Releases](https://github.com/peitianyu/NotaCode/releases/latest) 下载最新版压缩包，解压后直接运行 `NotaCode.exe`。

- 便携使用：整个程序与语言包放在同一目录即可
- 状态栏「远程」按钮可开启手机控制
- 首次使用 AI Agent 时按下方说明配置模型接口

### 从源码构建

环境：Visual Studio（MSVC），Windows SDK。

```bat
:: 编译 NotaCode（x64 Release）
build\VisualStudio\build.bat Build x64 Release nopause

:: 编译 AI 内核（MinGW gcc）
powershell -ExecutionPolicy Bypass -File build\hax\build_hax_core.ps1

:: 编译语言包（可选）
cd locale
build.bat Build x64 Release nopause
```

### 配置 AI Agent

Agent 使用内置 hax 核心，支持任意 OpenAI 兼容接口。配置文件位于 `%APPDATA%\hax\config.json`：

```json
{
  "provider": "openai-compatible",
  "model": "deepseek-chat",
  "providers": {
    "openai-compatible": {
      "base_url": "https://api.deepseek.com/v1",
      "api_key": "sk-..."
    }
  }
}
```

也支持环境变量 `HAX_PROVIDER`、`HAX_MODEL`、`HAX_API_KEY`。Chat 面板右上角 `⋯` 菜单可快速打开配置并重新加载。

配置好 provider 后，点击 Chat 面板标题栏的模型行（或 `⋯` 菜单里的「选择模型…」）会向 `<base_url>/models` 拉取该接口的模型列表并弹窗选择，**随时切换模型且不丢当前对话上下文**；选择结果写入 `%LOCALAPPDATA%\hax\state.json`，下次启动沿用。

`/models` 里带 `supported_endpoint_types` 的网关（比如同一接口同时提供 chat / responses 协议）会被自动适配：不支持 Chat Completions、只支持 Responses 的模型（如 `gpt-6*`、`codex-*`）在列表拉取后会自动改走 `/responses`。混合协议也可以用更清晰的数组语法配置：

```json
"model_apis": [
  { "match": "codex-*", "api": "openai-responses" },
  { "match": "gpt-6*", "api": "openai-responses" }
]
```

规则按数组顺序匹配，第一条匹配的规则生效。旧版对象语法 `{ "codex-*": "openai-responses" }` 仍然兼容。

<details>
<summary><b>AI 配置与数据位置</b></summary>

- `%APPDATA%\hax\config.json`：provider / model / base_url / api_key
- `%LOCALAPPDATA%\hax\state.json`：交互中选择的 provider / model（优先级高于 config.json）
- `%LOCALAPPDATA%\hax\sessions\`：按工作区保存的会话记录
- `%LOCALAPPDATA%\NotaCode\recent.ini`：最近常用文件夹
- `%LOCALAPPDATA%\NotaCode\remote.ini`：远程控制端口与密钥

</details>

---

## 隐私与安全

- 没有账号系统，也不收集遥测数据；编辑器本身没有项目后端服务
- 模型地址、API key 与会话记录保存在本机；AI 请求直接发往你配置的模型服务
- 手机远程控制页面由本机内置服务提供；不用时可在状态栏关闭
- Agent 对文件和命令的调用会以工具卡片展示在对话中；敏感项目请先确认模型服务商，并避免把密钥或私密文件加入上下文

---

## 系统要求

- Windows 10 / 11、Windows Server 2016+（32 位与 64 位）
- Windows 10 / 11 on ARM64
- 集成终端需要 Windows 10 1809（build 17763）及以上；不支持时终端自动隐藏，其余功能正常
- 更老的 Windows 版本可使用上游 [v25.06r5696](https://github.com/zufuliu/notepad4/releases/tag/v25.06r5696)

---

<details>
<summary><b>支持的编辑语言（100+）</b></summary>

Plain Text、C/C++、C#、Rust、Go、Python、Java、JavaScript / TypeScript、JSON / JSON5、YAML、TOML、HTML、CSS / SCSS / Less、Markdown、SQL、Shell / PowerShell / Batch、Lua、PHP、Ruby、Swift、Kotlin、Dart、Scala、Haskell、OCaml、F#、Erlang、Elixir、Fortran、Julia、MATLAB、R、LaTeX、Typst、CMake、Makefile、Dockerfile、Diff/Patch、汇编、VHDL、Verilog、WebAssembly 等，完整列表见 `doc/FileExt.txt`。

</details>

<details>
<summary><b>致谢与项目链接</b></summary>

- [Notepad2](https://www.flos-freeware.ch/notepad2.html) / [Notepad2-mod](https://xhmikosr.github.io/notepad2-mod/) / [Scintilla](https://www.scintilla.org/)
- [Notepad4 Wiki](https://github.com/zufuliu/notepad4/wiki)
- 贡献者：Florian Balmer、XhmikosR、Kai Liu、RL Vision 及上游 GitHub 贡献者
- 项目内文档：`doc/notacode-mvp.md`、`doc/notacode-vscode-minimal-plan.md`

</details>

---

如果 NotaCode 对你有帮助，欢迎在 GitHub 点个 Star、提 Issue，或分享给同样喜欢轻量原生工具的朋友。
