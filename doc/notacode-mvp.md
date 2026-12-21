# NotaCode 极简 VS Code 化 —— 最小 MVP 方案 + TODO

> 配套全量设计：`notacode-vscode-minimal-plan.md`（§2 架构、§3.1 终端、§3.3 文件树、§3.5 Agent、§4 快捷键/ini）。
> 本文件只定 **MVP 切片** 与 **逐步实现的 TODO**。

---

## 0. 定位

- **MVP 先做不依赖 AI 的基础功能**：面板框架 → 打开文件夹 / 文件树 → 内置终端。先把「像 VS Code 一样用」的骨架跑起来。
- 同时 **给 hax / Agent 留好接口**（面板槽位、命令 ID、菜单位、目录命名、工作区根 getter），后续接入不返工。
- 使用方式与 UI 参考 VS Code（左 Side Bar / 下 Panel / 右 Secondary Side Bar；快捷键尽量同键，被占的用最接近的空键）。

---

## 1. MVP 范围（M0–M3，不含 AI）

| 模块 | 内容 | VS Code 对应 |
|---|---|---|
| **M0 面板框架** | 左侧 Sidebar 槽位 + 下方 Bottom 槽位 + 右侧 Chat 槽位（**留空**）+ 3 条分隔条；显隐/尺寸存 ini；`Alt+Shift+E` 侧栏、`` Ctrl+` `` 下方面板、`Ctrl+Alt+A` Chat 槽位（占位）；`MsgSize()` 让位 | Side Bar / Panel / Secondary Side Bar |
| **M1 工作区根** | `文件 > 打开文件夹…`（`IFileOpenDialog(FOS_PICKFOLDERS)`）；ini `WorkspaceFolder`；打开/保存对话框默认目录；状态栏显示根目录 | File > Open Folder |
| **M2 文件树** | 左侧 `SysTreeView32` 懒加载 + `SHGetFileInfo` 图标 + 双击/回车打开 + 刷新 + 暗色 | Explorer |
| **M3 终端** | 下方面板 `ConPTY` 单会话 + 最小 VT 解析 + GDI 渲染 + 键盘/粘贴 + resize + cwd = 工作区根 | Integrated Terminal |

**明确不做（后续阶段）**：多终端切分（P6）、快速打开（P4）、远程 WSL/SSH（P5）、**hax Agent（P7，本 MVP 只留接口）**、Markdown、ghost text、inline chat。

---

## 2. 为 hax / Agent 预留的接口（重要）

| 预留点 | 做法（M0 就做） |
|---|---|
| **面板宿主通用化** | `Panel.cpp` 不把槽位写死成「侧栏=文件树」「底部=终端」：每个槽位只是一个 `HWND` 容器（`PanelGetSlotWindow(slot)`），内容窗口由后续模块 `PanelSetSlotContent(slot, hwndChild)` 挂进去；`PanelWndProc` 的 `WM_SIZE` 自动把子窗口铺满 |
| **右侧 Chat 槽位** | M0 就把 `hwndSplitterR` + `hwndChat` 容器建好（默认隐藏，`ChatVisible=0`、`ChatWidth=380`）。P7 只需要把 Chat 内容挂进 `PanelSlot_Chat`，**不改 `MsgSize()`、不改 Panel.cpp** |
| **命令 ID 先占位** | `IDM_VIEW_SIDEBAR=40542`、`IDM_VIEW_BOTTOMPANEL=40543`、`IDM_VIEW_CHAT=40544`、`IDM_FILE_OPENFOLDER=40545`（resource.h）。`IDM_VIEW_CHAT` 的菜单项现在就加，但 **disabled**（提示：需要 hax_core.dll）；P7 直接把 enabled 打开 |
| **快捷键位先占** | `Alt+Shift+E` 侧栏、`` Ctrl+` `` 下方面板、`Ctrl+Alt+A` Chat 槽位（VS Code 是 `Ctrl+Alt+I`，I 已被 num2hex 占） |
| **目录命名预留** | 现在不拷，但名字定死：`3rd/hax/`、`3rd/jansson/`、`src/HaxHost/`、`src/AgentPanel.cpp/.h`、`src/Markdown.cpp/.h`、`build/hax/`（P7 按设计文档 §3.5 直接搬 hax_edit） |
| **工作区根 getter** | M1 的 `GetWorkspaceFolder()` 一份数据三处用：M3 终端 `lpCurrentDirectory`、P5 远程命令 cwd、P7 `hax_init(cwd)`。**不要**让终端和 Agent 各存一份 |
| **终端输出可复用** | M3 的终端输出面板以后可直接接收 P5 远程命令 / P7 工具结果（同一套绘制），无需新写 |

---

## 3. 验收标准（MVP Done）

1. `Alt+Shift+E` 开/关左侧栏；`` Ctrl+` `` 开/关下方面板；分隔条可拖；重启后记住开关与尺寸
2. `File > Open Folder…` 选目录 → 状态栏显示根目录；打开对话框从它开始
3. 左侧文件树显示目录（懒加载、图标），双击打开文件到编辑器；暗色跟随
4. `` Ctrl+` `` 打开终端，能跑 `cmd` / `powershell`，`dir`/`cls`/颜色正常、可输入、随面板 resize
5. 右侧 Chat 槽位存在但默认隐藏；`View > Show Chat Panel` 可见但 disabled（预留）
6. 全部面板关闭时，NotaCode 行为与改前完全一致

---

## 4. TODO 列表

### M0 面板框架（先做）
- [x] M0-1 `src/Panel.h/.cpp`：注册窗口类；3 个槽位容器（Sidebar/Bottom/Chat）+ 3 条分隔条；`PanelCreate / PanelLayout / PanelToggle / PanelIsVisible / PanelSetVisible / PanelGetSize / PanelSetSize / PanelGetSlotWindow / PanelSetSlotContent`
- [x] M0-2 `PanelLayout(hwnd, &x, &y, &cx, &cy)` 在 `MsgSize()` 里调用：左侧让出 Sidebar+split，右侧让出 Chat+split，下方让出 Bottom+split；隐藏时 `ShowWindow(SW_HIDE)`
- [x] M0-3 分隔条：`WM_SETCURSOR`（`IDC_SIZEWE` / `IDC_SIZENS`）、`SetCapture` 拖拽、`DeferWindowPos`/`SendWMSize` 实时重排、松手写 ini
- [x] M0-4 `NotaCode.cpp` 接线：`#include "Panel.h"`；`MsgCreate()` 调 `PanelCreate(hwnd)`；`MsgSize()` 调 `PanelLayout`；`MsgCommand` 加 3 个 case
- [x] M0-5 `LoadSettings()` 读 6 个 ini 项、`SaveSettings()` 写 6 个（键名：`SidebarVisible`、`SidebarWidth`、`BottomPanelVisible`、`BottomPanelHeight`、`ChatVisible`、`ChatWidth`）
- [x] M0-6 `MsgInitMenu()`：`CheckCmd` 3 个面板项；`IDM_VIEW_CHAT` 暂 `DisableCmd`
- [x] M0-7 `resource.h`：`IDM_VIEW_SIDEBAR=40542`、`IDM_VIEW_BOTTOMPANEL=40543`、`IDM_VIEW_CHAT=40544`、`IDM_FILE_OPENFOLDER=40545`
- [x] M0-8 `NotaCode.rc`：Appearance 菜单加 3 项（Show Sidebar / Show Bottom Panel / Show Chat Panel）；加速键 `Alt+Shift+E`、`` Ctrl+` ``、`Ctrl+Alt+A`
- [x] M0-9 `NotaCode.vcxproj` + `.filters` 加入 `Panel.cpp` / `Panel.h`
- [x] M0-10 `build.bat Build x64 Release nopause` 编译通过 + 手工验证（开合、拖拽、重启记忆）

### M1 工作区根
- [x] M1-1 `src/Workspace.h/.cpp`：`GetWorkspaceFolder()` / `SetWorkspaceFolder(path)`；ini `WorkspaceFolder`（`LoadSettings` / `SaveSettings`）
- [x] M1-2 `IDM_FILE_OPENFOLDER`：`File` 菜单项 + `IFileOpenDialog(FOS_PICKFOLDERS)`（`shobjidl.h` 已有）
- [x] M1-3 打开/保存对话框默认目录、`IDM_FILE_RUN` cwd 用 `GetWorkspaceFolder()`；状态栏显示根目录
- [x] M1-4 打开文件夹后侧栏显示文件树（M2）

### M2 文件树（挂到 `PanelSlot_Sidebar`）
- [x] M2-1 `src/FileTree.cpp/.h`：`SysTreeView32` 子窗口，`PanelSetSlotContent(PanelSlot_Sidebar, hwndTree)`
- [x] M2-2 懒加载（`TVN_ITEMEXPANDING` → `FindFirstFileExW`）、图标（`SHGetFileInfo` `SHGFI_SYSICONINDEX` + `TVSIL_NORMAL`）
- [x] M2-3 双击/回车 → `FileLoad(FileLoadFlag_Default, path)`；打开文件时树里选中
- [x] M2-4 刷新（`ReadDirectoryChangesW`，或 `WM_ACTIVATE` 时整树刷新）；暗色（`SetWindowTheme(hwnd, L"Explorer", nullptr)` + `NM_CUSTOMDRAW`）
- [ ] M2-5 右键菜单：新建/重命名/删除/在资源管理器显示/复制路径【可延后】

### M3 终端（挂到 `PanelSlot_Bottom`）
- [x] M3-1 `src/Terminal.cpp/.h`：ConPTY 动态加载（`GetProcAddress` `CreatePseudoConsole` 等，`_WIN32_WINNT=0x0600` 不能直链）；`TermSession`（HPCON、pipe、读线程、VT screen）
- [x] M3-2 最小 VT 解析（~400 行：SGR 16/256 色、`CUP/CUU/CUD/CUF/CUB`、`ED/EL`、`DECSTBM`、`\a`）
- [x] M3-3 GDI 渲染（双缓冲）+ 键盘映射（`Enter→\r`、`Backspace→\x7f`、方向键 `\x1b[A/B/C/D`、`Ctrl+C→\x03`）+ 粘贴 + 滚轮
- [x] M3-4 resize（`WM_SIZE` → 行列数 → `ResizePseudoConsole`）；cwd = `GetWorkspaceFolder()`
- [x] M3-5 挂到 `PanelSlot_Bottom`；隐藏面板不杀进程；退出时 `ClosePseudoConsole` + 等进程

### M4 收尾
- [x] M4-1 回归：面板全关时与改前行为一致；对比 `git diff`（只增不改）
- [x] M4-2 `IDM_VIEW_CHAT` 保持 disabled + 状态栏提示“需要 hax_core.dll”（P7 接）
- [x] M4-3 勾选本文件；`notacode-vscode-minimal-plan.md` 同步状态

### 后续阶段（不在本 MVP）
- [x] P4 快速打开 `Ctrl+Alt+P`（`src/QuickOpen.cpp/.h`：工作区扫描 + 子序列模糊匹配 + 回车打开；顶部搜索框带边框与占位提示）
- [x] 文本搜索（`src/Search.cpp/.h`：`Alt+Shift+F` / `Search > Search in Open Files...`，搜索当前文件与所有已打开标签，下方列表显示 `文件:行号  匹配行`，↑↓ 选条目、回车/双击跳转到对应标签并选中匹配文本、Esc 关闭）
- [x] 搜索结果显示面板（`src/Results.cpp/.h`，编辑器下方停靠：`搜索结果 - (匹配N次)` / `搜索 "xxx"（M 个文件中匹配到N次，总计查找N次）` / 文件分组 / `行 N: 文本`，匹配文字红色高亮；`Ctrl+F → Find All` 与 `Alt+Shift+F` 的结果都进这个面板；单击结果跳到对应文件/行（跨标签自动切标签），↑↓ 选择、回车跳转、Esc 或标题栏 × 关闭、`View > Show Search Results` 切换；同时放通了终端/搜索弹窗里的 `Ctrl+F`、`F3`）
- [x] 文件树右键菜单（`src/FileTree.cpp`，鼠标右键 + 键盘菜单键）：新建文件/文件夹、在资源管理器中显示、在集成终端中打开（WSL 自动转路径）、复制路径（跟随当前终端环境：WSL 环境→ `/mnt/d/...`，本地环境→ `D:\...`，`Helpers.h WslPathFromWinPath`）/ 复制相对路径（WSL 下用 `/`）、重命名、删除（回收站）、刷新；新建/重命名用内置输入弹窗（回车确认、Esc 取消），根目录禁用重命名/删除
- [x] 界面汉化：`locale\build.bat Build x64 Release nopause` 生成 `build\bin\Release\x64\locale\<lang>\NotaCode.dll`（`zh-Hans` 资源补齐了本 fork 新增的菜单/快捷键）；`uiLanguage=2052` 或默认系统语言时自动加载，面板内置文案用 `UiIsChinese()/UiText()`（`Helpers.h`）中英切换
- [x] P5 远程 wsl / ssh（ini `[Settings] TerminalShell=`）：默认自动优先 WSL（注册表 `HKCU\...\Lxss` 有发行版时用 `wsl.exe`，否则 `cmd.exe`；ini 里可写 `cmd.exe` / `wsl.exe -d u20` / `ssh.exe -tt user@host` 覆盖）；WSL 会话自动追加 `--cd` 并做 Windows→Linux 路径转换（无工作区时 `~`，已有 `--cd` / `-e` 时不追加）；标签显示发行版名（如 `u20 #1`）；拆分窗格继承 shell 与起始目录；**状态栏最右侧环境切换按钮**（`WSL: u20` / `本地: cmd`，`StatusItem_Terminal`）：点击弹出菜单选 cmd.exe / Windows PowerShell / pwsh / 任一 WSL 发行版（注册表枚举），选中即写入 ini 并对后续新标签生效；菜单命令：`新建 WSL 终端标签` / `新建本地终端标签` / `新建 WSL 终端（选择发行版）...`；进程退出/启动失败在窗格内提示，按 Enter 原地重启；`TerminalNewTabAt(dir)` 给右键“在集成终端中打开”用
- [x] P6 多终端标签页 + 标签内拆分（顶部 tab 条 + `+` 新建，每个标签持有一棵 `PaneNode` 拆分树：`Ctrl+Shift+` ` 新建标签、`Ctrl+Shift+5` 左右拆分当前窗格、`Alt+Shift++/-` 上下拆分当前窗格、`Ctrl+Shift+Q` 关闭当前窗格（单窗格时关闭标签）、`Ctrl+Alt+L` 循环切换标签；中键关闭标签；点击标签/窗格切换，焦点窗格有蓝框；**tab 条上的按钮**：`+` 新建标签、`◫` 左右拆分当前窗格、`⊟` 上下拆分当前窗格（标签很多时标签宽度自动压缩给按钮让位），有多个窗格时标签显示 `(N)` 窗格数）
- [x] 修复面板分隔条残影（`src/Panel.cpp` `SplitterWndProc`）：分隔条窗口没有背景刷也没有 WM_PAINT/WM_ERASEBKGND，布局变化后没被重绘，会残留旧像素（表现为终端/文本旁边出现半截字符）；现在分隔条自己填背景色并在中间画 1px 把手线，`WM_SIZE`/`WM_MOVE` 时重绘
- [x] 文件树支持 WSL 软链接（`ln -s`）：WSL 在 drvfs (`/mnt/...`) 上把软链接存成 `IO_REPARSE_TAG_LX_SYMLINK` 重解析点（Win32 显示成 0 字节文件、打不开）。`Helpers.cpp` 新增 `WslSymlinkReadTarget`（读重解析点里的 Linux 目标路径）、`WinPathFromWslPath`（`/mnt/x/...` → `X:\...`，其它绝对路径 → `\\wsl$\<发行版>\...`，`Terminal.h` 加 `TerminalWslDefaultDistroName`）、`WslResolveSymlink`（最多跟 16 跳、相对目标按链接所在目录解析）；`FileTree.cpp` 在列举（软链接文件夹按文件夹显示并可展开、子项按解析后的目录枚举）、图标、回车/双击（打开目标文件）、右键菜单（在资源管理器中显示目标、在终端中打开实际目录、新建文件放进目标目录）里都跟到真实路径
- [x] 类似 VS Code “通过 Code 打开” 的资源管理器右键集成（`src/ShellMenu.cpp/.h`）：在 `HKCU\Software\Classes` 写 `Directory` / `Directory\Background` / `Drive`（`"%V"`）与 `*`（`"%1"`）下的 `shell\NotaCode` → 菜单文字「用 NotaCode 打开」+ 图标 + `command`，改完调 `SHChangeNotify(SHCNE_ASSOCCHANGED)`；`File > Explorer Right-click: Open with NotaCode` 可勾选开关（ini `[Settings] ShellContextMenu=`，默认开，每次启动按当前 exe 路径刷新并清掉旧 `shell\Notepad4` 项）；命令行/拖放/第二实例转发传入**文件夹**时不再弹打开文件对话框，而是把该目录直接设为工作区根（文件树 + 终端 cwd + 状态栏），并自动展开侧边栏
- [x] 类似 VS Code 的任务栏跳转列表「最近使用的文件夹」（`ShellMenu.cpp` `ShellFoldersAdd/ShellJumpListUpdate`）：每次 `WorkspaceSetFolder`（打开文件夹/命令行/拖放/右键打开）把文件夹记到最近列表（去重、最多 12 个、置顶），ini `[Settings] RecentFolder0..N` 持久化；用 `ICustomDestinationList`（`_WIN32_WINNT=0x0600` 下接口在本地声明）+ `CLSID_EnumerableObjectCollection` 构建：自定义分类「最近使用的文件夹」（每条是 `NotaCode.exe "<文件夹>"` 的 `IShellLink`，`PKEY_Title` 设为文件夹名，已删除的目录自动跳过）+ `AppendKnownCategory(KDC_RECENT)`（保留「最近」文件，上游已在 FileLoad/Save 调 `SHAddToRecentDocs`）+ `AddUserTasks`「新窗口」（`-n`）；`CommitList` 失败时按文档先 `DeleteList` 再重试；启动后与打开文件夹时刷新
- [x] 终端交互增强（`Terminal.cpp`）：鼠标拖选/双击选词/Shift+点击扩选，选中区高亮；`Ctrl+C` 有选区→复制、无选区→SIGINT（`Ctrl+Shift+C` 必复制），`Ctrl+V` / `Shift+Insert` 粘贴，`Ctrl+Insert` 复制；**Windows Terminal 风格右键**：有选区→复制并取消选区，无选区→粘贴，`Shift+右键` 或标签栏右键→菜单（复制/粘贴/全选/查找）；`Ctrl+F` 打开标签栏右侧的终端查找框（输入高亮全部匹配，`Enter`/`F3` 下一个、`Shift+Enter` 上一个，自动滚动到匹配并选中，`Esc` 或失焦关闭，查找框内 `Ctrl+C` 复制匹配、`Ctrl+V` 粘贴剪贴板首行）；配色改为 VS Code 风格亮/暗两套 ANSI 调色板，并对前景色做对比度自适应（白底不出现亮黄/纯白，彩色底如 `ls` 蓝字配绿底也会压暗），解决“颜色看不清”；WSL 发行版名不再加引号（`wsl.exe -d u20`，`wsl.exe` 会按字面量解析引号导致 `WSL_E_DISTRO_NOT_FOUND`），ini 里旧的 `-d "u20"` 读取时自动去掉引号
- [x] 终端窗格可拖动改变大小 + 窗格分界更明显（`Terminal.cpp`）：`TermLayoutNode` 布局时顺手收集每条分隔条矩形（`struct SplitRect { PaneNode *node; RECT rc; RECT total; bool vertical; }` 存进 `gSplits`），`TermPaint` 把分隔条画成 6px 宽的明显分隔条（深色底 `RGB(60,60,64)` / 浅色底 `RGB(214,214,214)` + 中间 1px 亮线），不再只靠焦点蓝框区分；鼠标移到分隔条上光标变 `IDC_SIZEWE` / `IDC_SIZENS`（`WM_SETCURSOR` + `TermSplitHitTest`，带 2px 容差），按下拖动实时改 `PaneNode::ratio` 并 `TermRelayout()`，两个窗格连同 ConPTY（`ResizePseudoConsole`）一起变宽/变高、文字重新折行；双击分隔条恢复 50/50；底部面板分隔条（`NP4Splitter`）上下拖动同样实时改变整个终端高度
- [x] P8 文档标签栏（`src/Tabs.cpp/.h`：每标签一个 `SCI_CREATEDOCUMENT` 文档 + 全局状态快照；`Ctrl+PgUp/PgDn` 切换、`Ctrl+Shift+F4` 关闭、`File > Close Tab`、`View > Show Tab Bar`、ini `ShowTabs`）
- [x] 窗口标题显示当前工作区文件夹名：未命名文档时不再显示「未命名」而是工作区文件夹名（如 `pet_slam - NotaCode`，`UpdateWindowTitle()` 读 `WorkspaceGetFolder()`+`PathFindFileName`，无工作区时才回退 `IDS_UNTITLED`）；`WorkspaceRefreshUI()` 里顺手调 `UpdateWindowTitle()`，通过命令行/拖放/`打开文件夹` 换工作区时标题立刻变
- [x] 开始菜单快捷方式 + AppUserModelID（`ShellMenu.cpp` `ShellShortcutInstall`）：随右键集成开关同步维护 `%APPDATA%\Microsoft\Windows\Start Menu\Programs\NotaCode.lnk`（目标/图标 = 当前 exe，`PKEY_AppUserModel_ID` = 当前 AppID，标题 `NotaCode`），Explorer 的任务栏跳转列表「应用入口」从此显示「NotaCode」而不是 AppID/FileDescription 的 `NotaCode Text Editor`；启动时额外 `SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, exe)` 让资源管理器重读 exe 图标
- [ ] P7 hax Agent（Copilot 风格右侧 Chat，用 §2 的预留接口 + 设计文档 §3.5）

---

## 5. 环境 & 命令

| 项 | 值 |
|---|---|
| 源码 | `d:\work\notepad\`（MSVC + Win32；`src/` `build/` `locale/` `res/`，第三方库在 `3rd/`） |
| 构建 | `cmd /c "D:\work\notepad\build\VisualStudio\build.bat Build x64 Release nopause > %TEMP%\build.log 2>&1"` |
| 汉化语言包 | `cmd /c "cd /d d:\work\notepad\locale && build.bat Build x64 Release nopause"`（产物 `build\bin\Release\x64\locale\zh-Hans\NotaCode.dll`，必须与 exe 的 `locale\zh-Hans\` 目录并存） |
| 产物 | `build\bin\Release\x64\NotaCode.exe` |
| 已核实键位 | `Ctrl+Shift+<字母>` 只剩 H、Q 空；`Ctrl+Alt+<字母>` 空：A G J K L M N P Q V W Y Z；`Alt+Shift+<字母>` 全空；`Ctrl+OEM3`（`` Ctrl+` ``）空 |
| 关键落点 | `NotaCode.cpp:1729 EditCreate()`、`:2136 MsgSize()`、`:2693 MsgCommand()`、`:2588 MsgInitMenu`、`:5126 LoadSettings()`、`:5448 SaveSettings()`；`NotaCode.rc:858 ACCELERATORS`；`resource.h` |

---

## 6. 项目名与目录整理（Notepad4 → NotaCode）

- **改名范围**：可执行文件 `NotaCode.exe`、配置文件 `NotaCode.ini`（及 `NotaCode DarkTheme.ini`）、窗口类名/标题、`%LOCALAPPDATA%\NotaCode`、本地化资源 `locale\<lang>\NotaCode.dll`、注册表右键 `shell\NotaCode`（「用 NotaCode 打开」）、任务栏跳转列表 AppID `NotaCode Text Editor`；源码文件 `src/NotaCode.cpp/.h/.rc/.ver`、`build/VisualStudio/NotaCode.sln/.vcxproj(.filters)`、`locale\<lang>\NotaCode.rc`、`NotaCode(<lang>).vcxproj`；宏 `WC_NOTACODE` / `DATA_NOTACODE_PARAMS` / `INI_SECTION_NAME_NOTACODE`
- **旧配置迁移**：`FindIniFile()` 找不到 `NotaCode.ini` 时会看同目录的 `Notepad4.ini`（非绿色安装则是 `%LOCALAPPDATA%\Notepad4\Notepad4.ini`），拷过来当 `NotaCode.ini`，顺便把 `Notepad4 DarkTheme.ini` 拷成 `NotaCode DarkTheme.ini`；`ShellMenuInstall()` 每次都删掉旧的 `shell\Notepad4` 注册表项（旧 exe 已不存在）
- **目录扁平化**：代码直接在项目根目录（`src/` `build/` `locale/` `res/` `doc/`），不再有 `notepad4/` 子目录；第三方库统一放 `3rd/`：`3rd/hax`（Agent 内核）、`3rd/jansson`（JSON）、`3rd/scintilla`（编辑控件 + Lexilla）、`3rd/matepath`（外部文件浏览器插件）；`vcxproj` 里的包含目录/源文件路径同步为 `..\..\3rd\...`
- **新应用图标**：靛蓝→紫渐变圆角方块 + 白色 `N` + `</>`（`res/NotaCode.ico` 16–256px 全尺寸，`res/NotaCode_min.ico` 小尺寸，生成脚本 `res/make_icon.py`），和 Notepad4 的记事本图标明显区分
- **删除的上游无用文件**：`.github/`、`appveyor.yml`、`build/CodeLite`、`build/mingw`、`build/*.py`、`build/make_zip.bat`、`build/install_*.bat`、`build/readme.txt`、`build/.pylintrc`、`tools/`、`doc/upstream/`、`ruff.toml`、`NotaCode.cppcheck`、`version.sh`、`wiki` 子模块（`.gitmodules`）；构建目录里旧名字的文件（`Notepad4.exe/.pdb/.ini`、`obj\Notepad4*`、`locale\*\Notepad4.dll`、`locale\*\matepath.dll`）已清掉
