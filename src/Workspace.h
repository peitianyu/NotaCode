// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Workspace.h - "open folder" workspace root (M1)
//======================================================================
#pragma once

#include <windows.h>

// last used "Connect to SSH Folder..." values (saved in the ini file)
struct WorkspaceSshProfile {
	WCHAR host[128];
	WCHAR user[64];
	WCHAR folder[260];
	int port;
};

void WorkspaceLoad(LPCWSTR lpszFolder) noexcept;		// from LoadSettings; no UI access
LPCWSTR WorkspaceGetFolder() noexcept;
void WorkspaceSetFolder(LPCWSTR lpszFolder) noexcept;
void WorkspaceRefreshUI() noexcept;					// statusbar + file tree (after window created)
void WorkspaceStartupDone() noexcept;				// command line folder applied: allow remote connection
bool WorkspaceOpenFolderDlg(HWND hwnd) noexcept;	// folder picker; returns true if changed
// Map a local folder to the WSL UNC path for the given distribution (D:\work -> \\wsl.localhost\<distro>\mnt\d\work).
bool WorkspaceWslPathFromLocal(LPCWSTR lpszLocal, LPCWSTR lpszDistro, LPWSTR pszOut, int cchOut) noexcept;

// SSH remote folder: "ssh://user@host:port/folder" is used as the workspace root
bool WorkspaceOpenSshDlg(HWND hwnd) noexcept;		// "Connect to SSH Folder..." dialog
bool WorkspaceConnectSsh(LPCWSTR lpszHost, int port, LPCWSTR lpszUser, LPCWSTR lpszPassword, LPCWSTR lpszFolder) noexcept;
void WorkspaceGetSshProfile(WorkspaceSshProfile &profile) noexcept;
void WorkspaceSetSshProfile(const WorkspaceSshProfile &profile) noexcept;

// Named SSH environment (a [SshEnvs] entry of NotaCode.ini) that the current
// remote workspace belongs to; empty for local workspaces / ad-hoc connections
LPCWSTR WorkspaceCurrentSshEnv() noexcept;
void WorkspaceSetCurrentSshEnv(LPCWSTR lpszName) noexcept;
// Opens the folder of a [SshEnvs] entry; asks for the password only when the
// server cannot be reached with keys/agent or a password cached this session
bool WorkspaceOpenSshEnv(LPCWSTR lpszName) noexcept;
