// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// ShellMenu.h - Explorer right-click integration ("Open with NotaCode")
//
// Registers per-user entries under HKCU\Software\Classes so a folder (and a
// folder background / drive / file) can be opened with NotaCode from the
// Windows Explorer context menu, the same idea as VS Code's "Open with Code".
// Folder arguments start the app with that folder as the workspace root.
//======================================================================
#pragma once

// bInstall true: (re)write the registry entries pointing at the current exe,
// false: remove them. Returns false when a registry write failed.
bool ShellMenuInstall(bool bInstall) noexcept;
// true when the entries are currently registered
bool ShellMenuIsInstalled() noexcept;

// Recent workspace folders shown in the taskbar jump list ("最近使用的文件夹"),
// like VS Code's "Recent folders". Persisted by the caller (ini RecentFolder0..N).
void ShellFoldersReset() noexcept;						// empty the list (while loading settings)
void ShellFoldersAppend(LPCWSTR lpszFolder) noexcept;	// add at the end (loading settings)
void ShellFoldersAdd(LPCWSTR lpszFolder) noexcept;		// add at the front (folder opened)
void ShellFoldersRemove(LPCWSTR lpszFolder) noexcept;	// remove one entry (user hid it from recent list)
int  ShellFoldersCount() noexcept;
LPCWSTR ShellFoldersGet(int index) noexcept;
// Rebuild the taskbar jump list: recent folders category only (no recent files) + "New Window".
void ShellJumpListUpdate() noexcept;
// Coalesces jump-list rebuilds requested during startup/workspace switches and
// runs them from a short timer instead of blocking window creation.
#define IDT_SHELL_JUMPLIST 0x7B53
void ShellJumpListScheduleUpdate() noexcept;
void ShellJumpListRunPendingUpdate() noexcept;
