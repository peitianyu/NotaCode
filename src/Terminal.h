// This file is part of Notepad4.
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
