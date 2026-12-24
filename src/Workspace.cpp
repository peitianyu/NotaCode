// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Workspace.cpp - "open folder" workspace root (M1)
//
// The workspace folder is used by:
//   - file tree root (M2)
//   - terminal working directory (M3)
//   - open/save dialog initial directory
//   - hax agent cwd (P7)
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>
#include "SciCall.h"
#include "config.h"
#include "Helpers.h"
#include "NotaCode.h"
#include "Panel.h"
#include "Workspace.h"
#include "FileTree.h"
#include "ShellMenu.h"
#include "AgentPanel.h"
#include "Terminal.h"
#include "RecentView.h"
#include "Tabs.h"

extern HWND hwndMain;
extern HWND hwndStatus;

static WCHAR szWorkspaceFolder[MAX_PATH] = L"";

LPCWSTR WorkspaceGetFolder() noexcept {
	return szWorkspaceFolder;
}

static void WorkspaceNormalize() noexcept {
	const int len = lstrlen(szWorkspaceFolder);
	// strip trailing backslash unless it is a drive root like "C:\"
	if (len > 3 && szWorkspaceFolder[len - 1] == L'\\') {
		szWorkspaceFolder[len - 1] = L'\0';
	}
}

void WorkspaceLoad(LPCWSTR lpszFolder) noexcept {
	if (lpszFolder == nullptr) {
		szWorkspaceFolder[0] = L'\0';
		return;
	}
	lstrcpyn(szWorkspaceFolder, lpszFolder, COUNTOF(szWorkspaceFolder));
	WorkspaceNormalize();
}

void WorkspaceRefreshUI() noexcept {
	if (hwndStatus != nullptr) {
		// the flexible (empty) status bar part shows the workspace root
		StatusSetText(hwndStatus, StatusItem_Empty, szWorkspaceFolder);
	}
	FileTreeSetRoot(szWorkspaceFolder);
	AgentPanelOnWorkspaceChanged();
	TerminalOnWorkspaceChanged();
	WelcomeViewOnWorkspaceChanged();
	UpdateWindowTitle();	// untitled window title shows the folder name
}

void WorkspaceSetFolder(LPCWSTR lpszFolder) noexcept {
	const std::wstring oldFolder = szWorkspaceFolder;
	const bool bInitialized = NotaCodeIsInitialized();
	if (bInitialized && !oldFolder.empty()) {
		TabsSaveWorkspaceState(oldFolder.c_str());
	}
	WorkspaceLoad(lpszFolder);
	WorkspaceRefreshUI();
	if (szWorkspaceFolder[0] != L'\0') {
		// remember it for the taskbar jump list ("最近常用") + the in-app list
		ShellFoldersAdd(szWorkspaceFolder);
		RecentItemsRecord(szWorkspaceFolder, true);	// also refreshes the jump list
	}
	if (bInitialized && _wcsicmp(oldFolder.c_str(), szWorkspaceFolder) != 0) {
		TabsRestoreWorkspaceState(szWorkspaceFolder, true);
	}
}

bool WorkspaceOpenFolderDlg(HWND hwnd) noexcept {
	IFileOpenDialog *pDlg = nullptr;
	const HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pDlg));
	if (FAILED(hr) || pDlg == nullptr) {
		return false;
	}
	DWORD dwOptions = 0;
	pDlg->GetOptions(&dwOptions);
	pDlg->SetOptions(dwOptions | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
	bool bOk = false;
	if (SUCCEEDED(pDlg->Show(hwnd))) {
		IShellItem *pItem = nullptr;
		if (SUCCEEDED(pDlg->GetResult(&pItem))) {
			PWSTR pszPath = nullptr;
			if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &pszPath))) {
				WorkspaceSetFolder(pszPath);
				CoTaskMemFree(pszPath);
				bOk = true;
			}
			pItem->Release();
		}
	}
	pDlg->Release();
	if (bOk && !PanelIsVisible(PanelSlot_Sidebar)) {
		PanelToggle(PanelSlot_Sidebar, hwndMain);
		FileTreeFocus();
	}
	return bOk;
}
