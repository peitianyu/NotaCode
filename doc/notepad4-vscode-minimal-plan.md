# Notepad4 极简 VS Code 化改造方案

> 目标：在不破坏 notepad4「单 exe、无运行时依赖」特性的前提下，补齐 VS Code 最常用的四件事：
> **内置终端（多会话 + 切分）**、**打开文件夹**、**远程 WSL / SSH 的轻量支持**、**Copilot 风格的 AI Agent（内置 hax 源码）**。
>
> 状态：方案设计（待实现）
> 适用于：notepad4 25.xx / 26.12 系列源码（`d:\work\notepad\notepad4`）

---

## 1. 原则（硬约束）

1. **零运行时依赖**：只用 Win32 API + 仓库内已 vendored 的源码（Scintilla；可选的 Agent 功能用 vendored 的 hax / jansson，由自建的 `hax_core.dll` 承载，缺席即隐藏该功能）；不引入 WebView2 / Node / Electron / Rust / .NET。
2. **不动上游既有行为**：所有新功能挂在独立源文件里，由 ini 开关控制，**默认关闭**；关掉后表现与现在完全一致。
3. **单文件、可丢弃**：每个新功能不超过一个 `.cpp`（≤ ~800 行），不想用可以直接删文件 + 删 hook。
4. **不做动全局状态的事**：**
   — 不做标签页（已改为 P8 的轻量方案：每标签一个 Scintilla 文档 + 全局状态快照，见 §3.9）**（notepad4 的文档状态是一堆全局变量：`szCurFile` / `iCurrentEncoding` / `iCurrentEOLMode` / `fvCurFile` …；P8 只在切换时存/取这些全局变量，不改 FileLoad/FileSave 逻辑）。
5. **快捷键向 VS Code 看齐**，但只在 `Notepad4.rc` 的空键位里选（见 §4）。
6. **成品仍是 `Notepad4.exe` + `matepath.exe` 两个文件**，不新增 DLL / 数据目录 / 安装器。

---

## 2. 总体架构：一套「面板宿主」撑三件事

```
hwndMain
├─ hwndReBar / hwndToolbar            （现有）
├─ hwndSidebar      WS_CHILD          左侧：文件树                   Alt+Shift+E
├─ hwndSplitterV    WS_CHILD          竖向分隔条（4~6px）
├─ hwndEdit         Scintilla         编辑器（不改）
├─ hwndSplitterR    WS_CHILD          竖向分隔条（右侧 Chat）
├─ hwndChat         WS_CHILD          右侧：Copilot 风格 Chat 面板    Ctrl+Alt+A
├─ hwndPanel        WS_CHILD          下方：终端 / 输出 / 构建         Ctrl+`
└─ hwndStatus                         状态栏（新增：显示工作区根目录）
```

- 布局入口只有一处：`src/Notepad4.cpp` 的 `MsgSize()`（约 2136 行）。
  现在只有 `SetWindowPos(hwndEdit, …, cx, cy, …)`；改成：
  ```cpp
  int left   = bSidebarVisible ? hSidebarWidth : 0;     // 左侧文件树
  int right  = bChatVisible    ? hChatWidth    : 0;     // 右侧 Chat（Copilot 风格）
  int bottom = bPanelVisible   ? hPanelHeight  : 0;     // 下方终端/输出
  // SetWindowPos: hwndSidebar, hwndSplitterV, hwndEdit（左右各让出）, hwndSplitterR, hwndChat, hwndPanel
  ```
- 分隔条：`WM_SETCURSOR` 返回 `IDC_SIZEWE` / `IDC_SIZENS`，`SetCapture` 拖拽时 `DeferWindowPos` 实时改尺寸。
- DPI：宽高按 `g_uCurrentDPI` 缩放，并 clamp 到最小宽度。
- 面板尺寸与开关状态存 ini（`LoadFlags()` / `SaveSettings()`，`src/Notepad4.cpp`）。

---

## 3. 三个功能的最小设计

### 3.1 内置终端（ConPTY）

**选型**：`ConPTY` + 自写最小 VT 解析 + GDI 渲染。

| 项 | 做法 |
|---|---|
| 伪控制台 | `CreatePseudoConsole` / `ResizePseudoConsole` / `ClosePseudoConsole`（kernel32，Win10 1809 / build 17763+） |
| 兼容老系统 | 工程里 `_WIN32_WINNT=0x0600`（Vista 目标），直接调用编不过 → **`GetProcAddress(GetModuleHandleW(L"kernel32"), …)` 动态取**；运行时 `GetProcAddress` 失败就不显示终端菜单项 |
| 管道 | `CreatePipe` 两根：`ours→terminal` 写输入，`terminal→ours` 读输出（读用线程 + `PostMessage` 回 UI 线程） |
| 启动子进程 | `STARTUPINFOEX` + `PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE` + `EXTENDED_STARTUPINFO_PRESENT`；`lpCurrentDirectory` = 工作区根 |
| 可选 shell | 用工作区根之外的 ini 项（vs 固定 `cmd.exe`） |
| VT 解析 | 自己写最小子集（~400 行）：`\x1b[...` 的 SGR 16 色/256 色、`CUP`/`CUU`/`CUD`/`CUF`/`CUB`、`ED`/`EL`、`DECSTBM` 滚动区、`\a` 忽略；不认的序列整段吞掉 |
| 渲染 | GDI（`TextOutW` + 双缓冲位图）或 Direct2D；等宽字体沿用 `lfMessage`/`lfFixed` 配置（`Styles.cpp` 那套） |
| 输入映射 | `Enter→\r`，`Backspace→\x7f`，`Tab→\t`，`Ctrl+C→\x03`，方向键 `\x1b[A/B/C/D`，`Esc→\x1b`，粘贴走 bracketed paste `\x1b[200~…\x1b[201~` |
| 尺寸同步 | 面板 `WM_SIZE` → 算行列数 → `ResizePseudoConsole` |
| 颜色 | 跟随 `DarkMode_IsActive()` 的配色；`ESC[0m` 恢复默认色 |
| 关闭 | `WM_DESTROY` 里 `ClosePseudoConsole` + `WaitForSingleObject(pi.hProcess)` |

**备选路线（不采用）**：WebView2 + xterm.js —— 效果最像 VS Code，但要带运行时（~100 MB 内存）+ WebView2Loader.dll，违背原则 1。

**附带能力**：`文件 > 运行（Ctrl+R）` 现在调外部程序；可加「在输出面板运行命令」模式 —— `CreateProcessW(CREATE_NO_WINDOW)` + 重定向 stdio → 只读输出到 `hwndPanel`（无输入，纯看结果）。

### 3.2 远程 WSL / SSH（轻量版）

**选型**：**不写 remote agent**，只做三件小事（符合原则 1、3）。

| 能力 | 实现 |
|---|---|
| 远程终端 | 终端的启动命令行可配：`wsl.exe -d Ubuntu --cd ~` 或 `ssh.exe -tt user@host`（`-tt` 必须，否则不分配 pty） |
| 远程命令 | 输出面板里跑 `wsl.exe -d Ubuntu -- bash -lc "make"` / `ssh host "make"`，cwd = 工作区根 |
| 远程文件 | **0 代码**：WSL 直接打开 `\\wsl$\Ubuntu\home\…`（Win11 用 `\\wsl.localhost\…`）；SSH 用 sshfs-win 挂成盘。notepad4 的 `EditLoadFile/EditSaveFile` 是标准 `CreateFileW` 全量读写（`src/Edit.cpp:962` / `:1137`），UNC 路径天然可用 |
| 编码 | ConPTY 输出是 UTF-8；远端建议 `LANG=C.UTF-8` |
| 限制 | 无远程 LSP（notepad4 只有词法高亮 + 词级自动完成，没有 LSP 客户端）；大文件在 9p/sshfs 上会慢（整文件读写） |

**明确不做**：vscode-server 式远端宿主、远程文件系统协议、端口转发面板。

### 3.3 打开文件夹

**选型**：工作区根 + 自写 `SysTreeView32` 树 + `Ctrl+P` 快速打开。**不做标签页**。

#### P0 工作区根
- 新增 `IDM_FILE_OPENFOLDER`：`IFileOpenDialog(FOS_PICKFOLDERS)` 选目录
- 存 ini：`section.SetString(L"WorkspaceFolder", …)`（`LoadFlags()` 那套）
- 生效点：
  - 打开/保存对话框默认到该目录（`tchInitialDir`）
  - 终端 `lpCurrentDirectory` = 工作区根
  - `IDM_FILE_RUN` / 输出面板命令的 cwd = 工作区根
  - 状态栏显示根目录
- 会话恢复：启动时若 `WorkspaceFolder` 存在则自动显示侧栏

#### P3 文件树
- 控件：`SysTreeView32`，`TVN_ITEMEXPANDING` 时才 `FindFirstFileExW` 子项（懒加载）
- 图标：`SHGetFileInfo(SHGFI_SYSICONINDEX | SHGFI_SMALLICON)` + `TVSIL_NORMAL`
- 双击/回车 → `FileLoad(FileLoadFlag_Default, path)`
- 刷新：`ReadDirectoryChangesW` 监听当前展开目录；偷懒版：`WM_ACTIVATE` 时整树刷新
- 外观：`SetWindowTheme(hwndTree, L"Explorer", nullptr)`；暗色主题用 `NM_CUSTOMDRAW`
- 右键菜单（可选，P4 之后）：新建/重命名/删除/在资源管理器显示/复制路径

#### P4 快速打开（Ctrl+P）
- 递归扫根目录（限制深度，跳过 `.git` / `node_modules` / `bin` / `obj`），建内存索引
- 输入框模糊匹配（子序列匹配 + 评分），Enter → `FileLoad`
- 扫描放在后台线程，按目录分段，UI 不阻塞

### 3.4 多终端与切分（P6，可选但建议预留接口）

单终端的三层结构（`Session` / `VT 屏幕` / `渲染`）天然可扩展成 N 个。

**数据模型（一棵二叉切分树，单终端就是只有 1 个叶子的树）**

```cpp
struct TermSession {          // 一个 ConPTY 会话
    HPCON hpc; HANDLE hInW, hOutR; HANDLE hProc; HANDLE hThread;
    VtScreen screen;          // cols × rows 的 cell 网格 + 滚动缓冲
    bool exited; DWORD exitCode;
};

struct PaneNode {             // 切分树
    bool leaf;
    TermSession *session;     // leaf 有效
    bool vertical;            // true = 左右切，false = 上下切
    float ratio;              // 0.2 ~ 0.8，默认 0.5，可拖
    PaneNode *a, *b;
};
```

- 布局：`WM_SIZE` 时递归遍历树，把面板矩形切给每个叶子（与 P1 的 `MsgSize()` 衔接）
- 分隔条：每个非叶节点一条可拖动的分隔条（改 `ratio`，拖动时重排）
- 焦点：点击哪个叶子就聚焦哪个叶子；`TermSession` 用 1px 边框高亮当前叶子
- 每叶子一行 20px 迷你标题栏：`cmd #1` + `×`（双击关闭）；不做 VS Code 的 tab 条
- 隐藏（`Ctrl+`` ` 合上底部面板）**不杀进程**；编辑器退出时才全部 `ClosePseudoConsole`
- 子进程退出后显示 `[进程已退出]`，按任意键/点 × 关闭该叶子
- 滚动缓冲：每会话环形缓存（默认 1000 行），鼠标滚轮滚动，新输出自动回到底部
- 内存：每会话约 `cols × (rows + 1000) × sizeof(Cell)` ≈ 1–2 MB，10 个会话也无压力

**范围与工期**

| 级别 | 内容 | 增量工期 |
|---|---|---|
| L1 | 多会话 + 切换（点击标题栏） | 0.5 天 |
| L2 | 二叉切分树 + 拖拽分隔条 + 焦点高亮 | 1 天 |
| L3 | 滚动缓冲、退出提示、`Ctrl+Alt+L` 会话列表 | 0.5 天 |
| ✗ | tab 条拖拽重排、终端主题/配色 UI、搜索 | 不做 |

> 预留接口：P2 写单终端时就按 `TermSession` + `PaneNode` 的模型写，**P6 只是把叶子从 1 个变成 N 个**，不算返工。

### 3.5 内置 hax 源码做 AI Agent（P7，Copilot 风格 UI）

> **决策（用户）**：直接把 hax 源码内置，**不要它的终端 UI（TUI）**。源码已下载在 `d:\work\notepad\hax`（514 个文件 / 4.5 MB，与 `D:\work\hax_edit\src\3dr\hax` 逐文件一致，已含 Windows 兼容层 `win/`）。

**一句话路线**：把 hax 的**内核**（agent loop / providers / tools / transport）作为源码 vendored 进 notepad4，配一层薄宿主编成 `hax_core.dll`（MinGW gcc，hax_edit 已验证），notepad4 用 `LoadLibraryW` + `GetProcAddress` 绑定它的 C API；hax 的 `src/render/`、`src/terminal/`、`agent.c`、`slash.c` 等 TUI 全部不编。

| 项 | 做法 |
|---|---|
| 参考实现 | `D:\work\hax_edit` 已是同一套架构：`src/3dr/hax`（vendored hax）+ `src/3dr/jansson` + `src/core/hax_*.c`（宿主层）+ `src/app/agent_panel.c`（面板）+ `build/list/hax_lib.txt`（源清单）+ `build-win.ps1`（构建）。**宿主层与清单可直接照搬** |
| 编译器 | `C:\msys64\mingw64\bin\gcc.exe`（本机已装、已在 PATH）。hax 是 POSIX/GNU C（`__attribute__`、`_Atomic`、`dirent.h`/`unistd.h`、`pthread`…），直接喂 MSVC 要改 30+ 个文件，不现实；hax_edit 用 MinGW 已编出 1 MB 的 `hax_core.dll` |
| 加载方式 | `LoadLibraryW(L"hax_core.dll")`：**DLL 不在 → Agent 入口隐藏**，Notepad4.exe 其余功能完全不受影响（保留“可丢弃”原则）；notepad4.exe 仍是 MSVC 编的单独文件 |
| DLL 依赖 | 实测 `hax_core.dll` 额外只导入 `libcurl-4.dll`、`libwinpthread-1.dll`（其余为系统 DLL）。见文末“风险”的静态链接选项 |

**仓库内布局**

```
notepad4/
├─ third_party/hax/        ← hax 原样源码（来自 d:\work\notepad\hax，含 win/，不修改）
├─ third_party/jansson/    ← hax 的 JSON 硬依赖（拷 hax_edit\src\3dr\jansson）
├─ src/HaxHost/            ← 薄宿主层（照搬 hax_edit\src\core\ 同名文件）：
│    hax_api.h  hax_api.c  hax_host.c  hax_hooks.c  hax_stubs.c  event_queue.c
├─ src/AgentPanel.cpp/.h   ← notepad4 的 Agent 面板（消息流 + 输入框 + 确认框）
└─ build/hax/
     hax_sources.txt       ← 源清单（= hax_edit build/list/hax_lib.txt，去 TUI 的保留集）
     build_hax_core.ps1    ← MinGW gcc：hax 保留集 + jansson + HaxHost → build/bin/hax_core.dll
```

**保留 / 剔除（hax_edit `build/list/hax_lib.txt` 已验证）**

- 保留：`agent_core / agent_loop / agent_stream / agent_tool / agent_stats / agent_usage / agent_env / item / turn / provider / config / session / cred_store / compact / compact_text / catalog / model_meta / model_sort / effort / tool_schema / trace / diag / buf / xalloc`、`providers/*`（去 `codex_login`、`usage_render`）、`text/*`、`tools/*`（`bash_process`、`task_registry` 用 `win/` 版）、`transport/{http,sse,ca,retry,api_error}`、`system/*`（`spawn`、`keepawake` 用 `win/` 版）、`render/ctrl_strip.c`、`terminal/width.c`、`win/{hax_win_compat,spawn_win,bash_process_win,task_registry_win,keepawake_win}.c`
- 剔除（TUI 专用）：`main.c`、`agent.c`、`agent_dispatch.c`、`banner.c`、`busy.c`、`cli.c`、`history.c`、`md_cli.c`、`oneshot.c`、`paste_image.c`、`select.c`、`session_picker.c`、`session_prune.c`、`slash.c`、`transcript.c`、`commands/*`、`render/*`（除 `ctrl_strip.c`）、`terminal/*`（除 `width.c`）、`transport/oauth.c`、`providers/codex_login.c`、`providers/usage_render.c`

**宿主 API（`HaxHost/hax_api.h`，C ABI；notepad4 通过 `GetProcAddress` 取）**

| 函数 | 作用 |
|---|---|
| `hax_init(cwd)` | locale / config / curl / CA 初始化，选 provider，建会话（`cwd` = 工作区根） |
| `hax_set_selection(provider, model)` | 可选：覆盖 provider/model（NULL = 按 hax 配置） |
| `hax_send(prompt)` | 发用户消息；内部起 worker 线程跑 `agent_loop_run`（忙时返回 -1） |
| `hax_cancel()` | 取消当前一轮（等价 Esc） |
| `hax_busy()` | 1 = 正在跑一轮 |
| `hax_poll(&ev)` / `hax_event_free(&ev)` | 非阻塞取一个事件 / 释放 |
| `hax_set_notify(fn, user)` | worker 入队事件后回调 → `PostMessage(hwndPanel, WM_APP+1, 0, 0)` 唤醒 UI |
| `hax_shutdown()` | 取消 + 等线程退出 + 释放会话/provider |
| `hax_has_previous_session()` / `hax_resume_last()` / `hax_session_new()` / `hax_session_path()` | 会话恢复（hax 自带 JSONL：`%LOCALAPPDATA%\hax\sessions\<cwd 桶>\*.jsonl`） |
| `hax_provider_name()` / `hax_model_name()` / `hax_last_error()` / `hax_version()` | 只读显示用 |

**事件流（`enum hax_event_kind`，面板只消费这些）**

`HAX_EV_TEXT` 正文增量 · `HAX_EV_REASONING` 思考增量 · `HAX_EV_TOOL_START`（`v1`=工具名）· `HAX_EV_TOOL_DISPLAY` 工具实时输出 · `HAX_EV_TOOL_SEEN`（`v1`=工具名，`v2`=参数 JSON）· `HAX_EV_TOOL_END`（`v1` = 0 run / 1 refuse / 2 skip）· `HAX_EV_RETRY` · `HAX_EV_PROGRESS` · `HAX_EV_NOTE` · `HAX_EV_DIAG` · `HAX_EV_ERROR` · `HAX_EV_STATE`（1=忙 0=闲）· `HAX_EV_DONE`（`sub`=outcome，`v1`=turns，`v2`=context tokens，`d1`=spend）· `HAX_EV_USER`（恢复会话时回放）

**权限确认（hax 没有权限提示，加在宿主层）**

hax 有意省略权限提示（`docs/philosophy.md` "No permission prompts"），但它的 `tool_call` 回调把工具执行交给了前端，所以审批在 `hax_hooks.c` 的 `tool_call` 里做：

1. `call->tool_name` 是 `write` / `edit` / `bash` 且 `AgentAutoApprove=0` → 发新事件 `HAX_EV_TOOL_ASK`（工具名 + 参数 JSON）并阻塞等 UI；
2. 面板弹「允许 / 拒绝」；
3. UI 调 **新增** 的 `hax_answer_tool(call_id, allow)` 唤醒 worker；
4. 允许 → `agent_tool_call_init` → `agent_tool_call_run` → `agent_tool_result_make`；拒绝 → `agent_tool_result_make(call, "user denied", NULL)`，`origin = ITEM_ORIGIN_REFUSED`；
5. `read` 等只读工具不询问。

> 这是宿主层相对 hax_edit 的**唯一新增逻辑**（约 60 行 + 一个等待事件对象）。

**notepad4 侧面板：Copilot 风格 Chat（`src/AgentPanel.cpp` + `src/Markdown.cpp`）**

布局照抄 VS Code 的 Copilot Chat（右侧 Secondary Side Bar，宽 ~380px，可拖拽；`Ctrl+Alt+A` 开关）：

```
┌───────────────────────────────┐
│ CHAT                     +  … │  标题栏：新建会话(+) / 模型下拉(…)
├───────────────────────────────┤
│ 你: 解释一下这段代码           │  用户消息：气泡、灰底
│                               │
│ Copilot: 这段代码做了……        │  助手消息：Markdown 渲染
│  [ 代码块 · cpp ] Copy Insert Apply   代码块：等宽字体 + 底色 + 按钮
│  ▸ ✓ bash  npm test (0.8s)     │  工具行：可折叠（点开看输出）
│  ▸ 读取 src/main.c             │
├───────────────────────────────┤
│ @当前文件 ×                    │  上下文 chips（可删）
│ ┌───────────────────────────┐ │
│ │ Ask Copilot…              │ │  多行输入（Enter 发送 / Shift+Enter 换行）
│ ├───────────────────────────┤ │
│ │ [+]  Agent ▾        [→]   │ │  底栏：附件 / 模式 / 模型 / 发送-停止
│ └───────────────────────────┘ │
└───────────────────────────────┘
```

| UI 元素 | 行为 | 实现要点 |
|---|---|---|
| 标题栏 `CHAT` + `+` + `…` | `+` = `hax_session_new()` 新会话；`…` 菜单：恢复上次会话 / 清空 / 复制会话 | hax API |
| 用户消息 | 右对齐气泡 | 自绘 |
| 助手消息 | **Markdown 渲染**：标题、列表、粗体/斜体、行内代码、代码块；流式追加（`HAX_EV_TEXT`） | `src/Markdown.cpp` 最小渲染（~300 行，GDI 画） |
| 代码块按钮 | `Copy`（剪贴板）、`Insert`（插到光标处）、`Apply`（替换选区/新开文档） | 读 Scintilla 选区与光标 |
| 工具行 | `▸ ✓ bash  npm test 0.8s` / `▸ read src/main.c`，点开看 `HAX_EV_TOOL_DISPLAY` 输出 | `HAX_EV_TOOL_START/SEEN/END/DISPLAY` |
| 思考（可选） | 灰字、可折叠 | `HAX_EV_REASONING` |
| 上下文 chips | 默认带「当前文件」，有选区时带「选区」；`@` 弹出文件列表（复用 P4 索引） | |
| 输入框 | 多行；`Enter` 发送、`Shift+Enter` 换行；忙碌时发送键变 **■ 停止**（`hax_cancel()`），`Esc` 同 | 自绘 Edit |
| 底栏 | `[+]` 把当前文件/选区加进上下文；模式切换 `Ask`（不带工具，纯聊天）/ `Agent`（带工具循环）；模型显示；发送 | Ask = 请求里不传 `tools` |
| 状态行 | `provider · model · hax vX.Y.Z · 上下文 12%` | `hax_provider_name()` / `hax_model_name()` 等 |

**编辑应用与确认（对应 Copilot 的「接受 / 拒绝」）**

- `write` / `edit` 工具：弹确认框，显示文件名 + 变更摘要（`+12 −3 行`）+ 可展开前几行 diff；「允许 / 拒绝」→ `hax_answer_tool(call_id, allow)`。
- `bash` 工具：确认框显示命令行 + cwd；允许后由 hax 执行，输出出现在工具行（可展开）。
- 想要更像 Copilot 的 inline diff：确认框里再给一个只读「变更后内容」预览（一个临时 Scintilla 控件即可，不做真正的 diff 视图）。

**打开 / 关闭**

- 打开面板 → `hax_init(工作区根)`；若 `hax_has_previous_session()` 提示「恢复上次会话？」→ `hax_resume_last()`
- 关窗 → `hax_shutdown()`

**配置**

- hax 自己读 `%APPDATA%\hax\config.json`（provider / model / preset / effort）、`%LOCALAPPDATA%\hax\state.json` 与环境变量 `DEEPSEEK_API_KEY` / `OPENAI_API_KEY` / `ANTHROPIC_API_KEY` / `OPENROUTER_API_KEY` / `HAX_PROVIDER` / `HAX_MODEL`。
  → **notepad4 不再自己存 API Key、也不写 HTTP/JSON**。
- notepad4 的 ini 只留 3 项（§4.2）：`AgentEnabled`、`AgentDll`、`AgentAutoApprove`。
- 工作区根有 `AGENTS.md` 时 hax 会自动读（可用来写项目约定）。

**工期**：迁入 + 构建脚本（0.5 天，直接搬 hax_edit 的 `src/core/`、`hax_lib.txt`、`jansson`）+ Copilot 风格 Chat 面板（1.5 天，含 Markdown 渲染）+ 审批（0.5 天）≈ **3 天**。

**风险**

- `hax_core.dll` 目前动态链 `libcurl-4.dll` + `libwinpthread-1.dll`（依赖 `C:\msys64\mingw64\bin` 在 PATH）：要么 `build_hax_core.ps1` 改用静态 curl / `-static` 消掉外部 DLL，要么把这两个 DLL 与 `hax_core.dll` 放一起。
- 升级 hax 上游时要重跑构建脚本；`win/` 兼容层基于 MinGW（GCC 扩展），不能换 MSVC。
- hax 的后台任务在 Windows `win/task_registry_win.c` 下被禁用（`background` 退化成同步执行 + 超时），是上游移植层限制。

---

## 4. 快捷键与 ini 配置

### 4.1 快捷键（`src/Notepad4.rc:858 IDR_MAINWND ACCELERATORS`）

> 下表键位已用脚本逐条比对 `IDR_MAINWND ACCELERATORS`（858–1054 行）核实；`Ctrl+Shift+<字母>` 里**只有 H、Q 是空的**，`Ctrl+<字母>` 全部被占。

| 键 | 状态 | 用途 |
|---|---|---|
| `` Ctrl+` ``（`VK_OEM_3`） | 空 | 终端 / 下方面板开关（同 VS Code） |
| `` Ctrl+Shift+` `` | 空 | 新建终端会话（同 VS Code） |
| `Ctrl+Shift+5` | 空 | 当前终端向右切分（同 VS Code） |
| `Alt+Shift+Plus` / `Alt+Shift+Minus` | 空 | 向下 / 向右切分（Windows Terminal 键位） |
| `Ctrl+Shift+Q` | 空 | 关闭当前终端叶子 |
| `Alt+Shift+E` | 空 | 侧栏开关（`Ctrl+Shift+E` 已被 URL 编码占用，退而求其次） |
| `Ctrl+Alt+P` | 空 | 快速打开文件（`Ctrl+P` 是打印） |
| `Ctrl+Alt+L` | 空 | 终端会话列表（切换焦点） |
| `Alt+Shift+F` | 空 | 文本搜索（当前文件 + 已打开标签，搜索框 + 下方匹配列表 + 底部“搜索结果”面板） |
| `Ctrl+Alt+A` | 空 | 右侧 Copilot 风格 Chat 面板开关（VS Code 用 `Ctrl+Alt+I`，I 被占） |
| `Ctrl+B` | 已占：`IDM_EDIT_FINDMATCHINGBRACE` | 不要动 |
| `Ctrl+P` | 已占：`IDM_FILE_PRINT` | 不要动 |
| `Ctrl+M` | 已占：`IDM_FILE_BROWSE`（matepath） | 不要动 |
| `Ctrl+Shift+E/F/T/O/P` | **已占**（URL 编码 / 高亮当前行框 / 转空格 / 重载 OEM / 默认窗口位置） | 不要动 |

### 4.2 ini 配置项（`[Notepad4]` 段）

```ini
WorkspaceFolder=                     ; 工作区根目录，空=未打开
SidebarVisible=0
SidebarWidth=240                     ; 像素，按 DPI 缩放
ChatVisible=0                        ; 右侧 Copilot 风格 Chat 面板
ChatWidth=380                        ; 像素，按 DPI 缩放
PanelVisible=0
PanelHeight=200
TerminalShell=cmd.exe                ; 终端启动命令（可填 wsl.exe -d Ubuntu / ssh -tt host）
TerminalFont=                        ; 空=跟随代码字体
TerminalScrollback=1000              ; 每个会话的回滚行数
QuickOpenIgnoreDir=.git;node_modules;bin;obj
AgentEnabled=0                       ; AI Agent 面板（默认关）
AgentDll=hax_core.dll                ; 与 Notepad4.exe 同目录；不在则隐藏 Agent 入口
AgentAutoApprove=0                   ; 1=写文件/跑命令免确认（不推荐）
; provider / model / API Key 都在 hax 自己的配置里：%APPDATA%\hax\config.json 与 DEEPSEEK_API_KEY 等环境变量
```

---

## 5. 需改动的现有文件（全部是增量）

| 文件 | 位置 | 改动 |
|---|---|---|
| `src/Notepad4.cpp` | `:1729 EditCreate()` | 入口处创建面板宿主（`PanelCreate()`） |
| `src/Notepad4.cpp` | `:2136 MsgSize()` | 按侧栏/面板开关分割客户区 |
| `src/Notepad4.cpp` | `LoadFlags()` / `SaveSettings()` | 读写 §4.2 的 ini 项 |
| `src/Notepad4.cpp` | `WM_COMMAND` switch | 新增 `IDM_FILE_OPENFOLDER` / `IDM_VIEW_TERMINAL` / `IDM_VIEW_SIDEBAR` / `IDM_FILE_QUICKOPEN` |
| `src/Notepad4.rc` + `resource.h` | 菜单、加速键表 | 新菜单项、`IDM_*`、加速键 |
| `src/Notepad4.vcxproj` / `Notepad4.vcxproj.filters` | — | 加入新 `.cpp` |
| **新增** `src/Panel.cpp/.h` | — | 面板宿主（左树 / 右 Chat / 下终端·输出）、分隔条、页签条、开关与尺寸持久化 |
| **新增** `src/Terminal.cpp/.h` | — | ConPTY 封装、VT 解析、渲染、输入映射 |
| **新增** `src/FileTree.cpp/.h` | — | 文件树 + 快速打开 |
| **新增** `third_party/hax/` | — | hax 原样源码（来自 `d:\work\notepad\hax`，含 `win/`，不修改；TUI 文件留在树里但不编译） |
| **新增** `third_party/jansson/` | — | hax 的 JSON 硬依赖（拷 `D:\work\hax_edit\src\3dr\jansson`） |
| **新增** `src/HaxHost/` | — | 宿主层 `hax_api.h/.c`、`hax_host.c`、`hax_hooks.c`、`hax_stubs.c`、`event_queue.c`（照搬 hax_edit `src/core/`，另加 `hax_answer_tool` 审批） |
| **新增** `src/AgentPanel.cpp/.h` | — | 右侧 Copilot 风格 Chat：消息流 + 代码块按钮 + 工具行 + 输入框 + 确认框 |
| **新增** `src/Markdown.cpp/.h` | — | 最小 Markdown 渲染（标题/列表/粗斜体/行内代码/代码块），~300 行 |
| **新增** `build/hax/hax_sources.txt` + `build_hax_core.ps1` | — | MinGW gcc 构建 `hax_core.dll`（源清单 = hax_edit `build/list/hax_lib.txt`） |

**不碰**：`Edit.cpp` 文件 IO、`Styles.cpp` 语法着色、`scintilla/` 全部。

---

## 6. 路线图

| 阶段 | 内容 | 工期 | 验收标准 |
|---|---|---|---|
| **P0** | 工作区根：菜单、ini、对话框默认目录、终端 cwd、状态栏 | 半天 | 选一个文件夹后重开程序仍生效，对话框从该目录打开 |
| **P1** | 面板宿主 + 分隔条（左/下）+ 页签条 + `MsgSize()` + ini 持久化 + `Alt+Shift+E` | 1 天 | 面板可开合、可拖拽、尺寸记住、关闭后行为与改前一致 |
| **P2** | 终端：ConPTY + 最小 VT 解析 + GDI 渲染 + 键盘/粘贴 + `` Ctrl+` `` | 1–2 天 | 能跑 `cmd`/`powershell`，`dir`/`cls`/颜色正常、可输入、可 resize |
| **P3** | 左侧文件树：懒加载、图标、双击打开、暗色 | 2 天 | 打开工作区后树可用，双击文件在主编辑器打开 |
| **P4** | `Ctrl+Alt+P` 快速打开 + 状态栏根目录 | 半天 | 输入文件名片段回车即可打开 |
| **P5** | 远程：`TerminalShell` 配 `wsl` / `ssh -tt`；输出面板执行远程命令；文档注明 `\\wsl$\` 与 sshfs-win | 半天 | `wsl.exe -d Ubuntu` 终端正常；能执行 `ssh host "ls"` 并看到输出 |
| **P6** | 多终端 + 切分（见 §3.4）：`PaneNode` 切分树、拖拽分隔条、叶子标题栏、退出提示、滚动缓冲 | 1.5–2 天 | 能同时开 3 个 shell，`Ctrl+Shift+5` 切成左右两块，拖动分隔条，关闭面板后进程仍在 |
| **P7** | 内置 hax Agent（见 §3.5）：vendored hax 源码（去 TUI）+ `third_party/jansson` + `src/HaxHost/` + `build/hax/build_hax_core.ps1`（→ `hax_core.dll`）+ 右侧 Copilot 风格 Chat（Markdown / 代码块按钮 / 工具行 / 输入框 / 确认框） | 3 天 | `hax_core.dll` 存在时右侧 Chat 可用：对工作区提问、读/改文件、跑命令（写/跑前确认）；DLL 缺失时无 Chat 入口且其余功能不变 |

**累计：约 10–12 个工作日**（含 P6、P7；不含调试细节）。

> 建议顺序：先把 P0–P2 的单终端跑通，**P2 代码按 `TermSession` + `PaneNode` 模型写**，P6 只需把叶子扩成 N 个，几乎不用改已写的代码。

---

## 7. 明确不做

| 不做 | 原因 |
|---|---|
| 标签页 / 分屏 | 已做轻量版（P8）：单窗口内的标签只换 Scintilla 文档指针 + 状态快照；仍不做分屏编辑区（§3.9） |
| remote agent / vscode-server | 需要远端部署 + 传输协议 + 守护进程，与零依赖冲突 |
| 远程 LSP / 智能补全 | notepad4 没有 LSP 客户端，等于重写 |
| 扩展机制 / 插件市场 | notepad4 本身定位就是"小而快" |
| 行内幽灵补全（ghost text，Copilot 的 Tab 补全） | hax 没有补全接口；需要额外请求通道与去抖缓存，留作 P8 可选 |
| inline chat（`Ctrl+I` 就地改写） | 与 Chat 面板重复，且要新增编辑器内浮层，暂不做 |
| 多模型对比 / 模型选择 UI | 模型在 hax 配置里选，Chat 面板只显示当前 `provider · model` |
| hax 的终端 UI（`render/*`、`terminal/*`、`agent.c`、`slash.c`、`commands/*`） | 用户明确不要；只取其内核（agent_loop / providers / tools） |
| WebView2 / xterm.js | 引入运行时依赖、内存暴涨 |
| 多根工作区、Git 装饰、文件图标主题、`.gitignore` 灰显 | 非必要，属于"锦上添花" |
| 本地推理引擎 / 内嵌模型 | 与极简冲突；本地模型走 Ollama 的 HTTP 接口即可 |
| 向量库 / 代码索引 / RAG | 超出极简范围，模型上下文只带当前文件 |
| 扩展 API / 插件市场 | notepad4 定位就是小而快 |

---

## 8. 保留的 VS Code 体验点

- `Ctrl+`` ` `` 开关终端 —— 与 VS Code 同键；侧栏 `Alt+Shift+E`（`Ctrl+Shift+E` 被占）
- 终端 cwd 自动跟随工作区根；终端 shell 可换 `wsl` / `ssh`
- 文件树双击直接打开、`Ctrl+Alt+P` 快速打开
- 暗色主题跟随 notepad4 自己的 `DarkMode`
- 状态栏显示工作区根目录
- 远程命令跑在底部输出面板里
- 右侧 Copilot 风格 Chat（`Ctrl+Alt+A`）：内置 hax 源码（去 TUI）；用户气泡 / Markdown + 代码块（Copy·Insert·Apply）/ 可折叠工具行 / 上下文 chips / 多行输入 + 停止键；写与跑前有确认框；会话可恢复
