# NotaCode

### Lightweight like a notepad, handy like an IDE

[简体中文](readme.md) | **English**

[![License](https://img.shields.io/badge/License-BSD%203--Clause-blue.svg)](License.txt)
[![Platform](https://img.shields.io/badge/Platform-Windows%2010%20%7C%2011%20%7C%20ARM64-0078D4.svg)](#system-requirements)
[![Latest Release](https://img.shields.io/github/v/release/peitianyu/NotaCode)](https://github.com/peitianyu/NotaCode/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/peitianyu/NotaCode/total)](https://github.com/peitianyu/NotaCode/releases)
[![Stars](https://img.shields.io/github/stars/peitianyu/NotaCode)](https://github.com/peitianyu/NotaCode/stargazers)

**[⬇ Download latest Windows release](https://github.com/peitianyu/NotaCode/releases/latest)** · Portable zip · No installer required

**NotaCode is a native Windows code editor written in C++/Win32 on top of Scintilla. It starts instantly, usually stays within a few dozen MB of RAM, and ships with a workspace file tree, split editing, an integrated terminal, Git graph, Markdown and image preview, a built-in AI Agent, and remote control of that Agent from your phone — without Electron, Chromium, or Node.js.**

![NotaCode UI: custom title bar and tabs, workspace file tree, C++ editor, integrated terminal and status bar](doc/screenshot.png)

| Command palette | Interface customization |
|---|---|
| <img src="doc/command-palette.png" width="520" alt="Command palette"> | <img src="doc/interface-customization.png" width="520" alt="Customize Interface dialog"> |

---

## Why NotaCode?

- **Fast**: Native Win32 + Scintilla. Double-click and start editing; no plugin host to boot.
- **Light on memory**: No Chromium/Node/JS runtime. Typical resident footprint is a few dozen MB, while Electron editors often start at hundreds of MB.
- **Portable**: Unzip and run `NotaCode.exe`; no installer or extra runtime needed.
- **Complete**: File tree, multi-tab editing, split panes, terminal, cross-tab search and Git graph are built in.
- **AI-native**: A built-in Agent can read/edit project files and run commands, with multiple parallel chats.
- **Remote-friendly**: Scan a QR code to follow progress and keep chatting with the Agent from your phone.
- **Local-first**: Bring your own OpenAI-compatible endpoint, model and API key.

It is built on the classic [Notepad4 / Notepad2++](https://github.com/zufuliu/notepad4) heritage — small, fast, pure Win32 — and extends it with the workflow of a modern editor. The release archive also bundles the `matepath` file browser plugin.

---

## Memory & performance: why is it lighter than VS Code?

Electron-based editors ship a browser runtime, Node services, extension hosts and language servers. NotaCode takes a different route:

| | NotaCode | VS Code |
|---|---|---|
| Stack | Native Win32 + Scintilla (C++) | Electron + Chromium + Node.js |
| Typical memory | **A few dozen MB** (varies with files, terminal and Agent usage) | Hundreds of MB and up |
| Startup | Instant, no extension loading wait | Loads kernel and extensions, usually slower |
| Install size | Small portable zip | Hundreds of MB installer |
| Runtime deps | None of Electron/Node/browser runtime | Bundled browser runtime |
| Built-in AI Agent | Works out of the box, parallel chats | Needs extensions and setup |
| Remote from phone | Built in, QR code | Not native, needs extra setup |
| Config & API keys | Local config, any OpenAI-compatible API | Extension-driven |

**It is not trying to replace VS Code.** VS Code wins on extension ecosystem and remote/container workflows. NotaCode focuses on being an instant, low-memory, portable Windows editor with the common workflows built in. Pick the tool that fits your day.

**Good fit for**: quick edits to configs/scripts, long-running lightweight sessions on modest machines, portable use, and developers who want a local-first AI workflow with their own model endpoint.

**Not a good fit for**: heavy dependence on the VS Code extension marketplace or language servers, macOS/Linux desktop users, or large-team IDE features.

---

## Highlights

### Modern native UI & themes

- Custom borderless title bar with rounded tabs, breadcrumbs and an app menu; `Alt`/`F10` shows the native menu, and `[Settings] UseNativeFrame=1` restores the system frame.
- Custom-drawn status bar with clickable encoding/newline/cursor/Git/terminal/Agent/remote items and tooltips.
- Command palette: `Ctrl+P` opens workspace files, `Ctrl+Shift+P` searches and runs menu commands, with fuzzy-match highlighting and Chinese IME support.
- Theme system configured through five ini sections: `[UiTheme]`, `[UiFonts]`, `[UiMetrics]`, `[TerminalColors]`, `[GitColors]`, with built-in One Dark / One Light palettes, three density levels and font roles.
- **Customize Interface** dialog: color-token pickers, font roles, density and a 1:1 preview; theme import/export shares a complete `.ini` theme.
- Light/dark core tokens are checked against WCAG AA contrast; Windows High Contrast mode switches to system colors and refreshes immediately.
- Lightweight animations (palette reveal, hover feedback) that turn off with `animations=0` or the system "show animations" setting.

### Workspace & editing

- Multi-tab editing, left/right split view, quick open and cross-tab search. Right-click a folder in the file tree and choose "Search in Folder" to search text files recursively and open matches on click.
- Lightweight file tree with compact icons, full-row selection, multi-select and `Ctrl+wheel` font zoom.
- Context menu for new file/folder, rename, delete (to Recycle Bin) and copy path.
- File system watcher: external add/delete/rename refreshes the tree and closes unmodified deleted tabs.
- Blank welcome view with "New File" and recent workspaces.

### Built-in AI Agent

- Chat panel that reads/edits workspace files and runs terminal commands.
- Tool cards with live output and collapsible reasoning.
- `Ctrl+V` pastes screenshots/images into chat; images in replies open in a large viewer.
- Multiple chats run in parallel, with history saved/restored per workspace.
- "Add to Chat" adds the current file or selected line range as context (e.g. `@src/main.cpp:25-30`).
- Adapts tools and paths for Windows, PowerShell and WSL.
- Works with any OpenAI-compatible API; provider, model and key are fully user-controlled.

### Remote control from your phone

- Click **Remote** in the status bar to start the built-in server; a QR code appears.
- Scan it to open a dedicated mobile page: read the full conversation, reasoning, tool output and images, send follow-ups, stop tasks or start a new chat.
- Switch parallel chats by number at the top; multiple workspaces use independent ports.

### Integrated terminal

- ConPTY-based terminal with tabs, horizontal/vertical split panes and scrollback.
- Auto-detects WSL and converts Windows ↔ WSL paths.
- Switch shells from the status bar: cmd / Windows PowerShell / PowerShell 7 / WSL.
- `Ctrl+click` opens links or local file paths; switching workspace restarts the terminal in the new folder.

### Git graph & branch status

- Status bar shows `Git: <branch>`; click it to open the Git graph.
- Colored commit lanes, author info, branch/tag badges, commit details and colored unified diffs.
- Uncommitted changes, including Agent edits, appear at the top; right-click "Git History for Current Line" runs `git blame`.

### Markdown & image preview

- Markdown preview for headings, aligned tables, code blocks, lists, quotes, links and inline images, refreshed while editing.
- `Ctrl+click` opens links/images; local images scale to the window width.
- PNG / JPEG / GIF / BMP / TIFF / ICO / WebP open directly with wheel zoom, drag pan and 100% view.

### Recent workspaces

- Blank view shows the last six workspaces with the terminal environment tag (`u20`, `pwsh`, `cmd`); clicking restores the environment.
- Windows taskbar jump list exposes the same recent list.

### More than an editor

Inherited from Notepad2++:

- Syntax highlighting for 100+ languages, code folding, API autocomplete.
- Word/function/context completion, auto-indent, bracket/quote pairing, bookmarks.
- Boost regex search, Base64, number-base conversion, GUID/timestamp, expression evaluation.
- JSON/CSS/JS format/minify and text conversion tools.
- Dark themes, High DPI, Direct2D/DirectWrite ligatures and color emoji.
- Explorer context-menu integration, taskbar jump list and localized UI.

---

## Keyboard shortcuts

| Action | Shortcut |
|---|---|
| Command palette: files | <kbd>Ctrl</kbd>+<kbd>P</kbd> |
| Command palette: commands | <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>P</kbd> |
| Quick open workspace files (legacy entry) | <kbd>Ctrl</kbd>+<kbd>Alt</kbd>+<kbd>P</kbd> |
| Toggle file tree | <kbd>Alt</kbd>+<kbd>Shift</kbd>+<kbd>E</kbd> |
| Toggle/focus terminal panel | <kbd>Ctrl</kbd>+<kbd>`</kbd> |
| New terminal tab | <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>`</kbd> |
| Open AI Agent panel | <kbd>Ctrl</kbd>+<kbd>Alt</kbd>+<kbd>A</kbd> |
| Cross-tab search | <kbd>Alt</kbd>+<kbd>Shift</kbd>+<kbd>F</kbd> |
| Previous/next tab | <kbd>Ctrl</kbd>+<kbd>PgUp</kbd> / <kbd>Ctrl</kbd>+<kbd>PgDn</kbd> |
| Close current tab | <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>F4</kbd> |
| Recent workspaces | <kbd>Alt</kbd>+<kbd>H</kbd> |

---

## Download & quick start

1. Download the latest zip from [GitHub Releases](https://github.com/peitianyu/NotaCode/releases/latest).
2. Unzip it anywhere and run `NotaCode.exe`; language packs stay in `locale/` next to it.
3. To use the AI Agent, configure an OpenAI-compatible provider below.

### AI Agent configuration

The Agent uses the bundled `hax` core and supports any OpenAI-compatible endpoint. Config file: `%APPDATA%\hax\config.json`:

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

Environment variables `HAX_PROVIDER`, `HAX_MODEL`, `HAX_API_KEY` are also supported. The `⋯` menu in the Chat panel header opens the config and reloads it.

Click the model line in the Chat panel header (or "Select model…" in the `⋯` menu) to list the models of the configured provider (`GET <base_url>/models`) and switch at any time — the conversation context is kept. The choice is saved to `%LOCALAPPDATA%\hax\state.json` and reused on the next start.

Gateways whose `/models` reports `supported_endpoint_types` are handled automatically: models that don't speak Chat Completions but do speak OpenAI Responses (e.g. `gpt-6*`, `codex-*`) are routed to `/responses`. Mixed protocols can also be configured with the clearer ordered-array syntax:

```json
"model_apis": [
  { "match": "codex-*", "api": "openai-responses" },
  { "match": "gpt-6*", "api": "openai-responses" }
]
```

Rules are tried in array order and the first match wins. The legacy object syntax `{ "codex-*": "openai-responses" }` remains supported.

<details>
<summary><b>Local data locations</b></summary>

- `%APPDATA%\hax\config.json`: provider / model / base_url / api_key
- `%LOCALAPPDATA%\hax\state.json`: provider / model picked interactively (outranks config.json)
- `%LOCALAPPDATA%\hax\sessions\`: per-workspace chat history
- `%LOCALAPPDATA%\NotaCode\recent.ini`: recent workspaces
- `%LOCALAPPDATA%\NotaCode\remote.ini`: remote-control port and key

</details>

---

## Privacy & security

- No account system and no telemetry; the editor has no project-operated backend.
- Model endpoint, API key and chat history stay on your machine. AI requests go directly to the provider you configure.
- The mobile remote page is served by the local built-in server; stop it when you no longer need it.
- Agent file/command actions are shown as tool cards in the conversation. Review the provider and avoid adding secrets or private files to context.

---

## System requirements

- Windows 10 / 11, Windows Server 2016+ (32-bit and 64-bit)
- Windows 10 / 11 on ARM64
- Integrated terminal requires Windows 10 1809 (build 17763) or newer; it hides automatically when unavailable
- Older Windows versions can use upstream [v25.06r5696](https://github.com/zufuliu/notepad4/releases/tag/v25.06r5696)

---

## Build from source

Requirements: Visual Studio (MSVC) and Windows SDK.

```bat
:: Build NotaCode (x64 Release)
build\VisualStudio\build.bat Build x64 Release nopause

:: Build the AI core (MinGW gcc)
powershell -ExecutionPolicy Bypass -File build\hax\build_hax_core.ps1

:: Build language packs (optional)
cd locale
build.bat Build x64 Release nopause
```

---

## License & credits

BSD 3-Clause. Built on the shoulders of [Notepad2](https://www.flos-freeware.ch/notepad2.html), [Notepad2-mod](https://xhmikosr.github.io/notepad2-mod/), [Notepad4](https://github.com/zufuliu/notepad4) and [Scintilla](https://www.scintilla.org/). Thanks to Florian Balmer, XhmikosR, Kai Liu, RL Vision and all upstream contributors.

If NotaCode is useful to you, please star the repo, open an issue, or share it with someone who likes lightweight native tools.
