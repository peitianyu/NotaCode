// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// RecentView.h - "最近常用" recent items + welcome overlay
//
//  - remembers recently opened workspace folders and files together with
//    the terminal environment used (WSL distro like "u20", or
//    "pwsh" / "powershell" / "cmd")
//  - persists them in %LOCALAPPDATA%\NotaCode\recent.ini (up to 12)
//  - the welcome overlay lists the newest 6 over an empty untitled editor;
//    clicking an entry applies its recorded environment and opens the
//    folder (workspace) or file directly
//======================================================================
#pragma once

#include <windows.h>
#include <string>

void RecentItemsInit() noexcept;
// Record `path` (folder or file) as most recent, tagged with the current env.
// Hide one recent item from the welcome view and the taskbar jump list.
void RecentItemsRemove(int index) noexcept;
// Hide one recent item by path (used for jump-list removal); caller updates jump list.
void RecentItemsRemovePath(LPCWSTR path) noexcept;
void RecentItemsRecord(LPCWSTR path, bool isDir) noexcept;
// Update the current workspace's entry with the current terminal environment.
void RecentItemsRecordCurrentEnv() noexcept;
int RecentItemsCount() noexcept;

struct RecentItemInfo {
	const WCHAR *path = nullptr;
	bool isDir = false;
	const WCHAR *env = nullptr;
};
bool RecentItemsGet(int index, RecentItemInfo &out) noexcept;

// "u20" for WSL (distro name), otherwise "pwsh" / "powershell" / "cmd" / ...
std::wstring RecentCurrentEnvLabel() noexcept;
// Switch the terminal environment to a recorded label (WSL distro / pwsh / ...).
bool RecentApplyEnvLabel(const std::wstring &label) noexcept;

// Welcome overlay over the editor area (recent items list).
void WelcomeViewInit(HWND hwndParent) noexcept;
void WelcomeViewDestroy() noexcept;
void WelcomeViewLayout(int x, int y, int cx, int cy) noexcept;
void WelcomeViewSync() noexcept;
// Called after opening/changing the workspace: re-shows the welcome panel on a blank editor.
void WelcomeViewOnWorkspaceChanged() noexcept;
// Hides the welcome overlay and lets the editor take focus (e.g. explicit File > New).
void WelcomeViewDismiss() noexcept;
bool WelcomeViewIsVisible() noexcept;
void WelcomeViewContentChanged() noexcept;
void WelcomeViewRefresh() noexcept;
