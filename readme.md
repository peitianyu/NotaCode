# NotaCode

**NotaCode** 是基于 [Notepad2⨯2 / Notepad2++](https://github.com/zufuliu/notepad4)（源自 Florian's [Notepad2](https://www.flos-freeware.ch/notepad2.html) 与 XhmikosR's [Notepad2-mod](https://xhmikosr.github.io/notepad2-mod/)）的轻量级 Windows 文本 / 代码编辑器。

在保留「**单 exe、零运行时依赖、秒开**」特性的同时，补上了 VS Code 式的日常开发体验：**工作区文件树、集成终端（ConPTY，多标签 + 拆分 + WSL/SSH）、快速打开、搜索、文档标签栏、AI Agent** 等。`matepath` 是基于 Florian's [metapath](https://www.flos-freeware.ch/archive.html) 的文件浏览器插件。

![NotaCode 界面：文件树、编辑器、集成终端与 AI Agent](doc/screenshot.png)

[![License](https://img.shields.io/badge/License-BSD%203--Clause-blue.svg)](License.txt)

---

## ✨ 功能亮点

| 功能 | 说明 | 快捷键 |
|---|---|---|
| **打开文件夹** | 选择工作区根目录，文件树 / 终端 cwd / 窗口标题随之生效；命令行或拖入文件夹也可直接打开 | — |
| **文件树** | 懒加载 + 系统图标，双击打开，右键新建 / 重命名 / 删除 / 复制路径 / 在终端中打开 / 添加到聊天（插入 @路径 到 Agent 输入框）/ Git 图谱；支持 WSL 软链接 | <kbd>Alt</kbd>+<kbd>Shift</kbd>+<kbd>E</kbd> |
| **快速打开** | 工作区文件名模糊匹配，回车即开 | <kbd>Ctrl</kbd>+<kbd>Alt</kbd>+<kbd>P</kbd> |
| **集成终端** | ConPTY 原生终端，256 色、滚动回滚、resize、鼠标选区、`Ctrl+C` 智能复制/中断、右键菜单、内置查找 | <kbd>Ctrl</kbd>+<kbd>`</kbd> |
| **终端多标签 + 拆分** | 左右 / 上下拆分窗格，拖动分隔条调大小；隐藏面板不杀进程 | <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>`</kbd> 新建<br><kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>5</kbd> 左右拆<br><kbd>Alt</kbd>+<kbd>Shift</kbd>+<kbd>+</kbd>/<kbd>-</kbd> 上下拆<br><kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>Q</kbd> 关闭窗格<br><kbd>Ctrl</kbd>+<kbd>Alt</kbd>+<kbd>L</kbd> 切标签 |
| **WSL / SSH** | 自动检测 WSL 并优先使用，标签显示发行版名，Windows ↔ WSL 路径自动转换；状态栏一键切换 cmd / PowerShell / pwsh / WSL | — |
| **搜索** | 搜索当前文件与所有已打开标签，结果按文件分组显示在下方搜索结果面板，跨标签跳转 | <kbd>Alt</kbd>+<kbd>Shift</kbd>+<kbd>F</kbd> |
| **文档标签栏** | 多文档标签切换；右键菜单可「关闭 / 关闭其他标签 / 关闭右侧 / 关闭左侧 / 全部关闭」 | <kbd>Ctrl</kbd>+<kbd>PgUp</kbd>/<kbd>PgDn</kbd><br><kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>F4</kbd> 关闭 |
| **检查更新** | 帮助菜单检查 GitHub 最新 Release，一键下载安装并自动重启 | — |
| **AI Agent** | 右侧 Copilot 风格 Chat 面板：对话、流式回复、代码块、工具卡片（读写/编辑工作区文件、执行命令）；`Ctrl+V` 可直接粘贴图片给 Agent，Agent 读取的图片 / 截图在对话里直接显示缩略图，点击即可弹出完整图片查看器（滚轮缩放 / 拖动平移 / 双击 100%）；运行中可直接输入并回车插入补充输入（下一个模型请求前生效）；支持运行中并行新开 Agent、按工作区保存/恢复历史并随时切回之前的 Agent；需 `hax_core.dll`（用 `build\hax\build_hax_core.ps1` 构建） | <kbd>Ctrl</kbd>+<kbd>Alt</kbd>+<kbd>A</kbd> |
| **远程控制** | 状态栏 `远程` 按钮打开对话框：电脑端启动/停止内置 HTTP 服务、复制访问地址（含 6 位数字密钥）、重置密钥，启动后在对话框显示连接**二维码**；手机浏览器扫码或打开 `http://<局域网IP>:<端口>/?token=<密钥>` 即可查看/控制对应**工作区**的 Agent：页面顶部可按 `#编号 + 标题` 切换不同聊天窗口，对话（含思考过程，默认折叠）、工具卡片与图片、发送消息（运行中即补充输入）、停止、新会话；每次请求都显示工作区名称与路径，多开不同工作区时各自独立端口 | — |
| **Git 图谱** | 状态栏 `Git: 分支名` 按钮（每 2 秒从 `.git/HEAD` 自动更新当前分支）或文件树右键「Git 图谱」打开：彩色分支泳道、分支/标签徽标、提交详情与彩色 unified diff；首行「工作区改动」列出未提交文件及差异（含 Agent 的编辑），支持刷新 / 拖拽分隔条 / 滚轮与键盘浏览 | — |
| **最近常用** | 空白文档时在编辑区显示最近打开的 6 个文件夹（工作区），每个条目右侧标注当时的终端环境（如 `u20` / `pwsh` / `powershell` / `cmd`），点击直接用对应环境打开该工作区；任务栏跳转菜单同步显示「最近常用」分类；最多保存 12 条（`%LOCALAPPDATA%\NotaCode\recent.ini`） | — |
| **Markdown 预览** | 活动标签是 Markdown 文件时标签栏右侧出现「预览」按钮：渲染标题、强调、行内/围栏代码、列表、引用、表格、链接、分隔线与图片（相对路径图片按窗口宽度缩放显示），跟随编辑内容刷新，滚轮/滚动条/PgUp/PgDn 浏览，`Ctrl+左键` 点击链接/图片跳转（URL 用浏览器打开，本地文件在 NotaCode 打开），`Esc` 或按钮关闭 | — |
| **图片预览** | 打开 PNG / JPEG / GIF / BMP / TIFF / ICO / WebP 文件时在编辑区直接显示图片（不再显示乱码字节）：滚轮缩放、拖动平移、双击 100%、`0` 适应窗口，状态栏显示格式与尺寸；图片标签页只读，标签切换 / 重新加载 / 文件变动提示照常工作 | — |

**编辑与外观（继承自 Notepad2++）**

- 100+ 语言语法高亮、代码折叠、API 列表（完整清单见下方）
- 单词 / 函数自动完成、上下文补全、自动缩进、括号引号自动配对、书签
- Boost 正则搜索、Base64、进制转换、GUID / 时间戳、表达式求值、CSS/JS/JSON 压缩美化
- 暗色主题、高 DPI、Direct2D 渲染（连字 / 彩色 Emoji）、全屏、编码转换、中日韩输入法支持
- 资源管理器右键「用 NotaCode 打开」、任务栏跳转列表（最近文件夹）、多语言界面

---

##  构建

环境：Visual Studio（MSVC）或 Clang / GCC（MSYS2），Windows SDK。

```bat
:: 编译 NotaCode（x64 Release）
build\VisualStudio\build.bat Build x64 Release nopause
:: 产物：build\bin\Release\x64\NotaCode.exe

:: 编译汉化语言包（可选）
cd locale
build.bat Build x64 Release nopause
:: 产物：build\bin\Release\x64\locale\zh-Hans\NotaCode.dll
```

其他编译器与平台见 `build/VisualStudio/build_*.bat` 与 [Wiki](https://github.com/zufuliu/notepad4/wiki/Build-Notepad4)。

### AI Agent / API 配置

Agent 使用内置的 hax 核心，配置保存在：

- `%APPDATA%\hax\config.json` —— provider / model / base_url / api_key 等
- `%LOCALAPPDATA%\hax\state.json` —— 交互选择记忆（不要手改）
- 会话记录：`%LOCALAPPDATA%\hax\sessions\`

`config.json` 示例（OpenAI 兼容接口）：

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

也支持环境变量：`HAX_PROVIDER`、`HAX_MODEL`、`HAX_API_KEY`（按 provider 也可用 `OPENAI_API_KEY` / `DEEPSEEK_API_KEY` 等），优先级高于配置文件。

Chat 面板右上角 `⋯` 可快速「打开 hax 配置文件」和「重新加载 Agent 配置」。首次打开面板或重新加载时读取配置。

---

<details>
<summary><b>相比 Notepad2 / Notepad2-mod 的上游改动（点击展开）</b></summary>

* 书签，高亮所有匹配项并显示匹配数
* 增强的自动完成（单词 / 函数 / 上下文）、自动缩进、括号引号自动配对
* Boost regex 正则搜索、颜色预览 CallTip
* Base64 编解码、GUID / 时间戳、进制转换、表达式求值、文本转写
* 折叠指定层级（`Alt+数字`）、折叠当前块（`Alt+C`）
* CSS / JS / JSON / JSON5 压缩与美化、复制为 RTF、URL 高亮
* 暗色主题、高 DPI、Direct2D / DirectWrite（连字、彩色 Emoji、双向文本）、全屏
* 中日韩输入法内联模式、按字符统计光标位置、分数字号
* 从 VS / Android Studio / IntelliJ IDEA 拖放文件，各种 Windows 系统集成
* 100+ 语言语法高亮 / 代码折叠 / API 列表（见下）

<details>
<summary><b>支持的语言列表（点击展开）</b></summary>

* Plain Text
* ABAQUS、ANSYS APDL、Asymptote、AWK、ActionScript、AutoHotkey、AutoIt3、AviSynth
* Android Smali（javap、Jasmin）、ANSI Art
* Assembler（MASM、GNU Assembler、NASM）
* C/C++、Objective-C/C++（含 C Standard Library、C++ STL）
* C#、Vala、Visual Basic / VB.NET / VBA / VBScript
* Cangjie（仓颉）、D、Dart、Go / Go+、Zig、Nim、Rust、Swift、Kotlin、Scala、Haxe
* CSS / SCSS / Less / HSS、HTML（ASP、ASP.NET、JSP、PHP）、XML / SVG / SGML / DTD
* CMake、Gradle、GN、Makefile（nmake / gmake / qmake / ninja）、Boost Jam、Inno Setup、NSIS
* CoffeeScript、JavaScript（ES2026、JSX）、TypeScript
* JSON / JSON5、YAML、TOML、INI / Properties、CSV
* Diff/Patch、Markdown（CommonMark / GFM / GitLab / Pandoc）、LaTeX、Typst、Texinfo
* Elixir、Erlang、F#、Haskell、OCaml、Lisp（Common Lisp / Clojure / Scheme）、REBOL / Red
* Fortran、Julia、MATLAB / Octave / Scilab / Gnuplot、Mathematica / WolframScript、R、SAS
* Java / BeanShell、Groovy、Lua、Perl、PHP、Python、Ruby、TCL、Vim Script
* PowerShell、Batch、Shell（Bash 等、C Shell、M4 / Autoconf）、Windows Resource Script
* SQL（Standard、MySQL、SQLite3、PostgreSQL、Transact-SQL、Oracle）
* Pascal / Delphi、PowerBuilder、VHDL、Verilog / SystemVerilog、WinHex Script
* LLVM IR / MLIR、WebAssembly、GraphViz Dot、blockdiag 系列、Common Intermediate Language
* 以及更多（完整清单见 `doc/FileExt.txt`）

</details>

</details>

## 支持的操作系统

* Windows Vista / 7 / 8 / 8.1 / 10 / 11，Windows Server 2008–2025（32 位与 64 位）
* Windows 10 / 11 on ARM64
* 老系统（XP / Windows RT）请使用上游 [v25.06r5696](https://github.com/zufuliu/notepad4/releases/tag/v25.06r5696)；其他系统可经 [Wine](https://www.winehq.org/) 运行

> 集成终端（ConPTY）需要 Windows 10 1809（build 17763）及以上，系统不支持时终端自动隐藏，其余功能不受影响。

## 更多信息

* [Notepad2](https://www.flos-freeware.ch/notepad2.html) / [Notepad2-mod](https://xhmikosr.github.io/notepad2-mod/) / [Scintilla](https://www.scintilla.org/)
* [Notepad4 Wiki](https://github.com/zufuliu/notepad4/wiki)（构建、本地化、系统集成）
* 贡献者：Florian Balmer、XhmikosR、Kai Liu、RL Vision 及 [GitHub 贡献者](https://github.com/zufuliu/notepad4/graphs/contributors)
* 项目内文档：`doc/notacode-mvp.md`（功能进度）、`doc/notacode-vscode-minimal-plan.md`（架构设计）