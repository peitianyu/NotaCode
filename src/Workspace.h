// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Workspace.h - "open folder" workspace root (M1)
//======================================================================
#pragma once

void WorkspaceLoad(LPCWSTR lpszFolder) noexcept;		// from LoadSettings; no UI access
LPCWSTR WorkspaceGetFolder() noexcept;
void WorkspaceSetFolder(LPCWSTR lpszFolder) noexcept;
void WorkspaceRefreshUI() noexcept;					// statusbar + file tree (after window created)
bool WorkspaceOpenFolderDlg(HWND hwnd) noexcept;	// folder picker; returns true if changed
