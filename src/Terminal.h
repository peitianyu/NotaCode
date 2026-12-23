// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Terminal.h - minimal ConPTY terminal for the bottom panel (M3 + P5 + P6 tabs)
//======================================================================
#pragma once

// Creates the terminal window + ConPTY session inside PanelSlot_Bottom (idempotent).
// Returns false if ConPTY (Win10 1809+) is not available.
bool TerminalCreate(HWND hwndMain) noexcept;
bool TerminalIsCreated() noexcept;
void TerminalFocus() noexcept;
// Message loop hook: true if the message belongs to the terminal and must not
// be eaten by the main window accelerator table (Ctrl+C, Ctrl+A, ...).
bool TerminalEatsKey(const MSG *msg) noexcept;

// P6: multiple terminal tabs in a tab bar, each tab can be split into panes
void TerminalNewTab() noexcept;					// Ctrl+Shift+` (new tab)
void TerminalSplit(bool vertical) noexcept;		// true = left/right, false = top/bottom (split active pane)
void TerminalCloseActive() noexcept;				// Ctrl+Shift+Q (close active pane, or tab if single pane)
void TerminalNext() noexcept;					// cycle active tab (Ctrl+Alt+L)

// P5: shell command line from ini (TerminalShell), default "cmd.exe",
// or WSL (wsl.exe) automatically when a WSL distribution is installed
void TerminalSetShell(LPCWSTR lpszShell) noexcept;
LPCWSTR TerminalGetShell() noexcept;

// New tab in the bottom panel starting in a specific Windows folder
// (WSL shells get the translated --cd path, cmd/pwsh use the folder as cwd)
void TerminalNewTabAt(LPCWSTR lpszDir) noexcept;
// New tab running wsl.exe explicitly (even when the default shell is cmd.exe)
void TerminalNewWslTab() noexcept;
// New tab running wsl.exe -d <distro> (empty distro = default distribution)
void TerminalNewWslTabDistro(LPCWSTR lpszDistro) noexcept;
// "wsl.exe -d <distro>" shell command line (quoted only if the name has spaces;
// wsl.exe takes a quoted distribution name literally and fails to find it)
void TerminalMakeWslShell(LPCWSTR lpszDistro, LPWSTR pszShell, int cchShell) noexcept;
// New tab running the local shell (cmd.exe / powershell.exe / ...), never WSL
void TerminalNewLocalTab() noexcept;
// Installed WSL distributions (registry), for the "choose distribution" menu
int  TerminalWslDistroCount() noexcept;
bool TerminalWslDistroName(int index, LPWSTR lpszName, int cchName) noexcept;
// Terminal font size in points (zoom, 6..20, default 10)
int  TerminalGetFontSize() noexcept;
void TerminalSetFontSize(int pt) noexcept;
// name of the default WSL distribution, e.g. "u20" (false when none is installed)
bool TerminalWslDefaultDistroName(LPWSTR pszName, int cchName) noexcept;
// true when the default terminal shell is WSL (for the status bar switch button
// and for context menu paths: WSL environment -> /mnt/... paths)
bool TerminalIsWslEnvironment() noexcept;
// e.g. "WSL: u20" / "本地: cmd" for the status bar switch button
void TerminalEnvLabel(LPWSTR pszLabel, int cchLabel) noexcept;
// Re-applies dark/light default colors to existing terminal sessions.
void TerminalRefreshTheme() noexcept;
// Restarts terminal sessions in the current workspace folder after it changes.
void TerminalOnWorkspaceChanged() noexcept;
// Converts an environment label ("u20", "pwsh", "powershell", "cmd") into the
// matching shell command line; returns false for unknown labels.
bool TerminalShellFromEnvLabel(LPCWSTR pszLabel, LPWSTR pszShell, int cchShell) noexcept;
// Short label of the current environment: WSL distro name or local shell name.
void TerminalShortEnvLabel(LPWSTR pszLabel, int cchLabel) noexcept;
// index in the TerminalWslDistroName list used by the current default shell, or -1
int  TerminalCurrentWslDistroIndex() noexcept;
// name of the WSL distribution used by the current default shell (false when not WSL)
bool TerminalCurrentWslDistroName(LPWSTR pszName, int cchName) noexcept;
