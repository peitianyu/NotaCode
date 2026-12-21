// This file is part of Notepad4.
// See License.txt for details about distribution and modification.
//======================================================================
// FileTree.cpp - lazy-loading folder tree for the sidebar panel (M2)
//
//  - root = workspace folder (M1)
//  - children are populated on TVN_ITEMEXPANDING (lazy)
//  - double-click / Enter opens a file with FileLoad()
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>
#include <string>
#include <vector>
#include <algorithm>
#include "SciCall.h"
#include "config.h"
#include "Helpers.h"
#include "DarkMode.h"
#include "Notepad4.h"
#include "Panel.h"
#include "Workspace.h"
#include "FileTree.h"

#define FILETREE_CLASS_NAME		L"NP4FileTree"

static HWND hwndTreeHost;		// container window (child of sidebar slot)
static HWND hwndTree;			// SysTreeView32
static HIMAGELIST himlTree;
static std::vector<WCHAR*> g_treePaths;

static LRESULT CALLBACK FileTreeWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept;

static LPARAM TreeDupPath(LPCWSTR psz) {
	const int len = lstrlen(psz);
	WCHAR* p = new WCHAR[len + 1];
	lstrcpy(p, psz);
	g_treePaths.push_back(p);
	return reinterpret_cast<LPARAM>(p);
}

static void TreeFreePaths() {
	for (WCHAR* p : g_treePaths) {
		delete[] p;
	}
	g_treePaths.clear();
}

static int TreeGetIconIndex(LPCWSTR pszPath, bool bDir) {
	SHFILEINFOW sfi;
	memset(&sfi, 0, sizeof(sfi));
	SHGetFileInfoW(pszPath, bDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
		SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES);
	return sfi.iIcon;
}

static bool TreeHasEntries(LPCWSTR pszDir) {
	WCHAR pattern[MAX_PATH + 8];
	lstrcpynW(pattern, pszDir, MAX_PATH);
	lstrcatW(pattern, L"\\*");
	WIN32_FIND_DATAW fd;
	HANDLE hFind = FindFirstFileW(pattern, &fd);
	if (hFind == INVALID_HANDLE_VALUE) {
		return false;
	}
	bool bFound = false;
	do {
		if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
			bFound = true;
			break;
		}
	} while (FindNextFileW(hFind, &fd));
	FindClose(hFind);
	return bFound;
}

struct TreeEntry {
	std::wstring name;
	bool bDir;
};

static void TreePopulate(HTREEITEM hItem, LPCWSTR pszDir) {
	// drop existing children first (refresh)
	HTREEITEM hChild = TreeView_GetChild(hwndTree, hItem);
	while (hChild != nullptr) {
		HTREEITEM hNext = TreeView_GetNextSibling(hwndTree, hChild);
		TreeView_DeleteItem(hwndTree, hChild);
		hChild = hNext;
	}

	std::vector<TreeEntry> dirs, files;
	WCHAR pattern[MAX_PATH + 8];
	lstrcpynW(pattern, pszDir, MAX_PATH);
	lstrcatW(pattern, L"\\*");
	WIN32_FIND_DATAW fd;
	HANDLE hFind = FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
	if (hFind != INVALID_HANDLE_VALUE) {
		do {
			if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
				continue;
			}
			const bool bDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
			TreeEntry e;
			e.name = fd.cFileName;
			e.bDir = bDir;
			if (bDir) {
				dirs.push_back(e);
			} else {
				files.push_back(e);
			}
		} while (FindNextFileW(hFind, &fd));
		FindClose(hFind);
	}

	auto cmp = [](const TreeEntry &a, const TreeEntry &b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; };
	std::sort(dirs.begin(), dirs.end(), cmp);
	std::sort(files.begin(), files.end(), cmp);

	auto insertOne = [&](const TreeEntry &e) {
		std::wstring full(pszDir);
		full += L'\\';
		full += e.name;

		TVINSERTSTRUCTW tvi;
		memset(&tvi, 0, sizeof(tvi));
		tvi.hParent = hItem;
		tvi.hInsertAfter = TVI_LAST;

		WCHAR text[MAX_PATH];
		lstrcpynW(text, e.name.c_str(), COUNTOF(text));

		tvi.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_IMAGE | TVIF_SELECTEDIMAGE;
		tvi.item.pszText = text;
		tvi.item.lParam = TreeDupPath(full.c_str());
		const int icon = TreeGetIconIndex(full.c_str(), e.bDir);
		tvi.item.iImage = icon;
		tvi.item.iSelectedImage = icon;
		if (e.bDir) {
			tvi.item.mask |= TVIF_CHILDREN;
			tvi.item.cChildren = TreeHasEntries(full.c_str()) ? 1 : 0;
		}
		TreeView_InsertItem(hwndTree, &tvi);
	};

	for (const TreeEntry &e : dirs) {
		insertOne(e);
	}
	for (const TreeEntry &e : files) {
		insertOne(e);
	}

	// keep the expand button in sync (an empty folder has no children)
	TVITEMW parentItem;
	memset(&parentItem, 0, sizeof(parentItem));
	parentItem.mask = TVIF_CHILDREN;
	parentItem.hItem = hItem;
	parentItem.cChildren = (dirs.empty() && files.empty()) ? 0 : 1;
	TreeView_SetItem(hwndTree, &parentItem);
}

void FileTreeSetRoot(LPCWSTR lpszFolder) noexcept {
	if (hwndTree == nullptr) {
		return;
	}
	TreeView_DeleteAllItems(hwndTree);
	TreeFreePaths();
	if (lpszFolder == nullptr || *lpszFolder == L'\0') {
		return;
	}

	TVINSERTSTRUCTW tvi;
	memset(&tvi, 0, sizeof(tvi));
	tvi.hParent = TVI_ROOT;
	tvi.hInsertAfter = TVI_LAST;

	WCHAR text[MAX_PATH];
	const WCHAR *pszName = PathFindFileNameW(lpszFolder);
	if (pszName != nullptr && *pszName != L'\0') {
		lstrcpynW(text, pszName, COUNTOF(text));
	} else {
		lstrcpynW(text, lpszFolder, COUNTOF(text));
	}

	tvi.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_IMAGE | TVIF_SELECTEDIMAGE | TVIF_CHILDREN;
	tvi.item.pszText = text;
	tvi.item.lParam = TreeDupPath(lpszFolder);
	const int icon = TreeGetIconIndex(lpszFolder, true);
	tvi.item.iImage = icon;
	tvi.item.iSelectedImage = icon;
	tvi.item.cChildren = 1;

	HTREEITEM hRoot = TreeView_InsertItem(hwndTree, &tvi);
	if (hRoot != nullptr) {
		TreeView_Expand(hwndTree, hRoot, TVE_EXPAND);
	}
}

static void TreeActivate(HTREEITEM hItem, bool bFromKey) noexcept {
	if (hItem == nullptr) {
		return;
	}
	TVITEMW item;
	memset(&item, 0, sizeof(item));
	item.mask = TVIF_PARAM;
	item.hItem = hItem;
	if (!TreeView_GetItem(hwndTree, &item)) {
		return;
	}
	LPCWSTR pszPath = reinterpret_cast<LPCWSTR>(item.lParam);
	if (pszPath == nullptr || *pszPath == L'\0') {
		return;
	}
	if (PathIsDirectoryW(pszPath)) {
		// double-click: the tree control has already expanded/collapsed the folder
		if (!bFromKey) {
			return;
		}
		if (TreeView_GetChild(hwndTree, hItem) == nullptr) {
			TreePopulate(hItem, pszPath);
		}
		const UINT state = TreeView_GetItemState(hwndTree, hItem, TVIS_EXPANDED);
		TreeView_Expand(hwndTree, hItem, (state & TVIS_EXPANDED) ? TVE_COLLAPSE : TVE_EXPAND);
	} else {
		FileLoad(FileLoadFlag_Default, pszPath);
	}
}

static LRESULT CALLBACK FileTreeWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	switch (umsg) {
	case WM_SIZE:
		if (hwndTree != nullptr) {
			MoveWindow(hwndTree, 0, 0, LOWORD(lParam), HIWORD(lParam), TRUE);
		}
		return 0;

	case WM_NOTIFY: {
		const NMHDR *nmh = reinterpret_cast<const NMHDR *>(lParam);
		if (nmh != nullptr && nmh->hwndFrom == hwndTree) {
			const int code = static_cast<int>(nmh->code);
			if (code == static_cast<int>(TVN_ITEMEXPANDINGW)) {
				const NMTREEVIEWW *nmtv = reinterpret_cast<const NMTREEVIEWW *>(lParam);
				if (nmtv->action == TVE_EXPAND && TreeView_GetChild(hwndTree, nmtv->itemNew.hItem) == nullptr) {
					TVITEMW item;
					memset(&item, 0, sizeof(item));
					item.mask = TVIF_PARAM;
					item.hItem = nmtv->itemNew.hItem;
					if (TreeView_GetItem(hwndTree, &item)) {
						LPCWSTR pszPath = reinterpret_cast<LPCWSTR>(item.lParam);
						if (pszPath != nullptr && *pszPath != L'\0') {
							TreePopulate(nmtv->itemNew.hItem, pszPath);
						}
					}
				}
			} else if (code == static_cast<int>(NM_DBLCLK)) {
				TreeActivate(TreeView_GetSelection(hwndTree), false);
			} else if (code == static_cast<int>(NM_RETURN)) {
				TreeActivate(TreeView_GetSelection(hwndTree), true);
			}
		}
		return 0;
	}
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

void FileTreeCreate(HWND hwndMain) noexcept {
	(void)hwndMain;
	if (hwndTreeHost != nullptr) {
		return;
	}

	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = FileTreeWndProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpszClassName = FILETREE_CLASS_NAME;
	RegisterClassExW(&wc);

	HWND hSlot = PanelGetSlotWindow(PanelSlot_Sidebar);
	if (hSlot == nullptr) {
		return;
	}
	hwndTreeHost = CreateWindowExW(0, FILETREE_CLASS_NAME, nullptr,
		WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, 0, 0, 0, 0, hSlot, nullptr, GetModuleHandleW(nullptr), nullptr);
	if (hwndTreeHost == nullptr) {
		return;
	}

	hwndTree = CreateWindowExW(0, WC_TREEVIEWW, nullptr,
		WS_CHILD | WS_VISIBLE | TVS_HASBUTTONS | TVS_HASLINES | TVS_LINESATROOT | TVS_SHOWSELALWAYS,
		0, 0, 0, 0, hwndTreeHost, nullptr, GetModuleHandleW(nullptr), nullptr);

	if (DarkMode_IsActive()) {
		TreeView_SetBkColor(hwndTree, RGB(37, 37, 38));
		TreeView_SetTextColor(hwndTree, RGB(220, 220, 220));
	}
	DarkMode_InitTreeView(hwndTree);

	SHFILEINFOW sfi;
	memset(&sfi, 0, sizeof(sfi));
	himlTree = reinterpret_cast<HIMAGELIST>(SHGetFileInfoW(L"C:\\", 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_SMALLICON));
	if (himlTree != nullptr) {
		TreeView_SetImageList(hwndTree, himlTree, TVSIL_NORMAL);
	}

	PanelSetSlotContent(PanelSlot_Sidebar, hwndTreeHost);
	FileTreeSetRoot(WorkspaceGetFolder());
}

void FileTreeFocus() noexcept {
	if (hwndTree != nullptr) {
		SetFocus(hwndTree);
	}
}
