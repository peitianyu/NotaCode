// This file is part of NotaCode.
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
#include <shobjidl.h>
#include <objbase.h>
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
#include "NotaUtil.h"
#include "DarkMode.h"
#include "UiTheme.h"
#include "UiDraw.h"
#include "NotaCode.h"
#include "Panel.h"
#include "Workspace.h"
#include "Remote.h"
#include "FileTree.h"
#include "Tabs.h"
#include "Terminal.h"
#include "GitView.h"
#include "AgentPanel.h"
#include "Search.h"

#define FILETREE_CLASS_NAME		L"NP4FileTree"
#define WM_APP_FILETREE_CHANGED	(WM_APP + 0x81)
#define IDT_FILETREE_REFRESH		0x7B51
#define IDT_FILETREE_POLL		0x7B52
#define FILETREE_POLL_LOCAL_MS	1500
#define FILETREE_POLL_REMOTE_MS	5000

static HWND g_hwndMain;
static HWND hwndTreeHost;		// container window (child of sidebar slot)
static HWND hwndTree;			// SysTreeView32
static WNDPROC g_treeOldProc;
static HIMAGELIST himlTree;
static HIMAGELIST g_treeBlankImages;	// blank spacer list: reserves the icon column for every row
static std::vector<WCHAR*> g_treePaths;
static std::vector<std::wstring> g_treeSel;
static std::wstring g_treeAnchor;
static void TreeApplySelectionVisuals() noexcept;
static HANDLE g_watchThread;
static HANDLE g_watchStopEvent;
static HFONT g_treeFont;
static int g_treeFontScale = 100;	// percent of the UiTheme body font
static void TreeStopWatcher() noexcept;
static void TreeStartWatcher(LPCWSTR root) noexcept;
static bool g_treeDragging = false;
static HTREEITEM g_treeDragDropTarget = nullptr;
static std::vector<std::wstring> g_treeDragPaths;


static LRESULT CALLBACK FileTreeWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept;

// The workspace root name is already shown in the title bar, so the tree shows the
// root's children directly at the top level. TVI_ROOT is used as a sentinel parent
// meaning "children of the workspace root" in the helpers below.
static HTREEITEM TreeFirstChild(HTREEITEM hParent) noexcept {
	if (hwndTree == nullptr) return nullptr;
	return (hParent == TVI_ROOT) ? TreeView_GetRoot(hwndTree) : TreeView_GetChild(hwndTree, hParent);
}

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

// Transient files created while the agent or the remote editor writes a file
// atomically must never show up as random-looking entries in the tree.
static bool TreeIsInternalTempName(LPCWSTR lpszName) noexcept {
	if (lpszName == nullptr) return false;
	if (wcsncmp(lpszName, L".hax-write-", 11) == 0) return true;
	const size_t len = wcslen(lpszName);
	return len > 6 && _wcsicmp(lpszName + len - 6, L".nctmp") == 0;
}

static bool TreeResolvePath(LPCWSTR pszPath, std::wstring &out) noexcept;

static bool TreeHasEntries(LPCWSTR pszDir) {
	if (RemoteIsPath(pszDir)) {
		return RemoteHasEntries(pszDir);
	}
	// WSL symlinks cannot be enumerated through the link path itself.
	std::wstring realDir;
	TreeResolvePath(pszDir, realDir);
	LPCWSTR pszEnum = realDir.c_str();
	WCHAR pattern[MAX_PATH + 8];
	lstrcpynW(pattern, pszEnum, MAX_PATH);
	lstrcatW(pattern, L"\\*");
	WIN32_FIND_DATAW fd;
	HANDLE hFind = FindFirstFileW(pattern, &fd);
	if (hFind == INVALID_HANDLE_VALUE) {
		return false;
	}
	bool bFound = false;
	do {
		if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0
			&& !TreeIsInternalTempName(fd.cFileName)) {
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

// WSL symlinks (created with `ln -s` inside WSL) show up on Windows as reparse
// points that Win32 cannot open: follow them so folders expand and files open.
// Returns true when pszPath is a WSL symlink; out gets the resolved Windows path.
static bool TreeResolvePath(LPCWSTR pszPath, std::wstring &out) noexcept {
	if (RemoteIsPath(pszPath)) {
		out = pszPath;
		return false;
	}
	WCHAR buf[2 * MAX_PATH];
	if (WslResolveSymlink(pszPath, buf, COUNTOF(buf))) {
		out = buf;
		return true;
	}
	out = pszPath;
	return false;
}

// directory test that follows WSL symlinks (PathIsDirectoryW returns false for them)
static int TreeIconWidth() noexcept {
	int w = 16, h = 16;
	if (himlTree != nullptr) {
		ImageList_GetIconSize(himlTree, &w, &h);
	}
	if (w <= 0) w = 16;
	return w;
}

static bool TreeIsDir(LPCWSTR pszPath, std::wstring *pResolved = nullptr) noexcept {
	std::wstring resolved;
	TreeResolvePath(pszPath, resolved);
	if (RemoteIsPath(resolved.c_str())) {
		if (pResolved != nullptr) {
			*pResolved = resolved;
		}
		return RemoteIsDir(resolved.c_str());
	}
	const DWORD attr = GetFileAttributesW(resolved.c_str());
	const bool bDir = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
	if (pResolved != nullptr) {
		*pResolved = resolved;
	}
	return bDir;
}

static void TreeEnumerateDir(LPCWSTR pszDir, std::vector<TreeEntry> &dirs, std::vector<TreeEntry> &files) {
	dirs.clear();
	files.clear();
	if (RemoteIsPath(pszDir)) {
		// the listing comes from the ssh session: the remote folder is the file system
		std::vector<RemoteEntry> remoteDirs, remoteFiles;
		std::wstring err;
		if (RemoteListDir(pszDir, remoteDirs, remoteFiles, err)) {
			for (const RemoteEntry &e : remoteDirs) {
				if (TreeIsInternalTempName(e.name.c_str())) continue;
				TreeEntry t;
				t.name = e.name;
				t.bDir = true;
				dirs.push_back(t);
			}
			for (const RemoteEntry &e : remoteFiles) {
				if (TreeIsInternalTempName(e.name.c_str())) continue;
				TreeEntry t;
				t.name = e.name;
				t.bDir = false;
				files.push_back(t);
			}
		}
		return;
	}
	std::wstring realDir;
	TreeResolvePath(pszDir, realDir);
	LPCWSTR pszEnum = realDir.c_str();

	WCHAR pattern[MAX_PATH + 8];
	lstrcpynW(pattern, pszEnum, MAX_PATH);
	lstrcatW(pattern, L"\\*");
	WIN32_FIND_DATAW fd;
	HANDLE hFind = FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
	if (hFind != INVALID_HANDLE_VALUE) {
		do {
			if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0
				|| TreeIsInternalTempName(fd.cFileName)) {
				continue;
			}
			bool bDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
			if (!bDir && (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
				// WSL symlink to a folder: show it as a folder (expandable)
				std::wstring full(pszEnum);
				full += L'\\';
				full += fd.cFileName;
				bDir = TreeIsDir(full.c_str());
			}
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
}

static void TreePopulate(HTREEITEM hItem, LPCWSTR pszDir) {
	// drop existing children first (refresh)
	HTREEITEM hChild = TreeFirstChild(hItem);
	while (hChild != nullptr) {
		HTREEITEM hNext = TreeView_GetNextSibling(hwndTree, hChild);
		TreeView_DeleteItem(hwndTree, hChild);
		hChild = hNext;
	}

	// a symlinked folder is enumerated through its target: Win32 cannot list "link\*"
	std::wstring realDir;
	TreeResolvePath(pszDir, realDir);

	std::vector<TreeEntry> dirs, files;
	TreeEnumerateDir(pszDir, dirs, files);

	auto insertOne = [&](const TreeEntry &e) {
		// '/' separator for remote folders, '\' for local ones
		std::wstring full = RemoteJoin(realDir.c_str(), e.name.c_str());

		TVINSERTSTRUCTW tvi;
		memset(&tvi, 0, sizeof(tvi));
		tvi.hParent = hItem;
		tvi.hInsertAfter = TVI_LAST;

		// Every row uses a blank spacer image so the tree reserves the icon
		// column and folder labels line up with file labels. Folder chevrons and
		// file icons are painted in NM_CUSTOMDRAW POSTPAINT.
		WCHAR text[MAX_PATH];
		lstrcpynW(text, e.name.c_str(), COUNTOF(text));

		tvi.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_IMAGE | TVIF_SELECTEDIMAGE;
		tvi.item.pszText = text;
		tvi.item.lParam = TreeDupPath(full.c_str());
		tvi.item.iImage = 0;
		tvi.item.iSelectedImage = 0;
		if (e.bDir) {
			tvi.item.mask |= TVIF_CHILDREN;
			std::wstring childDir;
			TreeResolvePath(full.c_str(), childDir);
			tvi.item.cChildren = TreeHasEntries(childDir.c_str()) ? 1 : 0;
		}
		TreeView_InsertItem(hwndTree, &tvi);
	};

	for (const TreeEntry &e : dirs) {
		insertOne(e);
	}
	for (const TreeEntry &e : files) {
		insertOne(e);
	}

	if (hItem != TVI_ROOT) {
		// keep the expand button in sync (an empty folder has no children)
		TVITEMW parentItem;
		memset(&parentItem, 0, sizeof(parentItem));
		parentItem.mask = TVIF_CHILDREN;
		parentItem.hItem = hItem;
		parentItem.cChildren = (dirs.empty() && files.empty()) ? 0 : 1;
		TreeView_SetItem(hwndTree, &parentItem);
	}
}

void FileTreeSetRoot(LPCWSTR lpszFolder) noexcept {
	if (hwndTree == nullptr) {
		return;
	}
	TreeStopWatcher();
	if (hwndTreeHost != nullptr) {
		KillTimer(hwndTreeHost, IDT_FILETREE_POLL);
	}
	TreeView_DeleteAllItems(hwndTree);
	TreeFreePaths();
	if (lpszFolder == nullptr || *lpszFolder == L'\0') {
		return;
	}

	// No workspace-root row: its children are inserted at the top level.
	TreePopulate(TVI_ROOT, lpszFolder);
	TreeStartWatcher(lpszFolder);
	if (hwndTreeHost != nullptr) {
		// FindFirstChangeNotification does not cover remote folders, and WSL or
		// other non-NTFS writers can modify a local folder without notifying
		// Win32 directory watchers; poll as a fallback.
		SetTimer(hwndTreeHost, IDT_FILETREE_POLL,
			RemoteIsPath(lpszFolder) ? FILETREE_POLL_REMOTE_MS : FILETREE_POLL_LOCAL_MS, nullptr);
	}
}

void FileTreeNotifyChanged() noexcept {
	if (hwndTreeHost != nullptr && IsWindow(hwndTreeHost)) {
		PostMessageW(hwndTreeHost, WM_APP_FILETREE_CHANGED, 0, 0);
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
	std::wstring resolved;
	if (TreeIsDir(pszPath, &resolved)) {
		// double-click: the tree control has already expanded/collapsed the folder
		if (!bFromKey) {
			return;
		}
		const UINT state = TreeView_GetItemState(hwndTree, hItem, TVIS_EXPANDED);
		TreeView_Expand(hwndTree, hItem, (state & TVIS_EXPANDED) ? TVE_COLLAPSE : TVE_EXPAND);
	} else {
		// a WSL symlink opens its target file
		FileLoad(FileLoadFlag_Default, resolved.c_str());
	}
}

// ------------------------------------------------------------------ context menu

enum {
	TreeCmd_NewFile = 0xB300,
	TreeCmd_NewFolder,
	TreeCmd_Reveal,
	TreeCmd_OpenTerminal,
	TreeCmd_CopyPath,
	TreeCmd_CopyRelPath,
	TreeCmd_Rename,
	TreeCmd_Delete,
	TreeCmd_Refresh,
	TreeCmd_GitGraph,
	TreeCmd_GitHistory,
	TreeCmd_AddToChat,
	TreeCmd_SearchInFolder,
};

struct TreePromptData {
	HWND hwndEdit;
	HWND hwndHint;
	HBRUSH brWindow;
	HBRUSH brEdit;
	bool done;
	bool ok;
};

static WNDPROC g_promptOldEditProc;

static LRESULT CALLBACK TreePromptEditProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	TreePromptData *pd = reinterpret_cast<TreePromptData *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	if (pd != nullptr && umsg == WM_KEYDOWN) {
		if (wParam == VK_RETURN) {
			pd->ok = true;
			pd->done = true;
			return 0;
		}
		if (wParam == VK_ESCAPE) {
			pd->ok = false;
			pd->done = true;
			return 0;
		}
	}
	return CallWindowProcW(g_promptOldEditProc, hwnd, umsg, wParam, lParam);
}

static LRESULT CALLBACK TreePromptWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	TreePromptData *pd = reinterpret_cast<TreePromptData *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	if (umsg == WM_CLOSE) {
		if (pd != nullptr) {
			pd->done = true;
			pd->ok = false;
		}
		return 0;
	}
	if (pd != nullptr) {
		const UiColors &c = UiTheme_Colors();
		if (umsg == WM_ERASEBKGND) {
			RECT rc;
			GetClientRect(hwnd, &rc);
			FillRect(reinterpret_cast<HDC>(wParam), &rc, pd->brWindow);
			return 1;
		}
		if (umsg == WM_CTLCOLORSTATIC) {
			HDC dc = reinterpret_cast<HDC>(wParam);
			SetBkMode(dc, TRANSPARENT);
			SetBkColor(dc, c.window);
			SetTextColor(dc, reinterpret_cast<HWND>(lParam) == pd->hwndHint ? c.textDim : c.textMuted);
			return reinterpret_cast<LRESULT>(pd->brWindow);
		}
		if (umsg == WM_CTLCOLOREDIT) {
			HDC dc = reinterpret_cast<HDC>(wParam);
			SetBkColor(dc, c.elevated);
			SetTextColor(dc, c.text);
			return reinterpret_cast<LRESULT>(pd->brEdit);
		}
		if (umsg == WM_PAINT) {
			PAINTSTRUCT ps;
			HDC dc = BeginPaint(hwnd, &ps);
			if (dc != nullptr && pd->hwndEdit != nullptr) {
				RECT rc;
				GetWindowRect(pd->hwndEdit, &rc);
				MapWindowPoints(nullptr, hwnd, reinterpret_cast<LPPOINT>(&rc), 2);
				InflateRect(&rc, 1, 1);
				UiDraw::StrokeRoundRect(dc, rc, NcScale(4), c.border, 1);
			}
			EndPaint(hwnd, &ps);
			return 0;
		}
		if (umsg == UiTheme_Message()) {
			InvalidateRect(hwnd, nullptr, TRUE);
			return 0;
		}
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

// simple modal single line text prompt (Enter = OK, Esc = Cancel)
static bool TreePromptText(HWND owner, LPCWSTR lpszTitle, LPCWSTR lpszLabel, LPCWSTR lpszInitial, std::wstring &strOut) noexcept {
	static bool bRegistered = false;
	HINSTANCE hInst = GetModuleHandleW(nullptr);
	if (!bRegistered) {
		WNDCLASSEXW wc;
		memset(&wc, 0, sizeof(wc));
		wc.cbSize = sizeof(wc);
		wc.lpfnWndProc = TreePromptWndProc;
		wc.hInstance = hInst;
		wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
		wc.lpszClassName = L"NP4TreePrompt";
		RegisterClassExW(&wc);
		bRegistered = true;
	}
	const int dpi = g_uCurrentDPI ? static_cast<int>(g_uCurrentDPI) : 96;
	const int w = MulDiv(440, dpi, 96);
	const int h = MulDiv(150, dpi, 96);
	RECT rcOwner;
	GetWindowRect(owner, &rcOwner);
	const int x = rcOwner.left + ((rcOwner.right - rcOwner.left) - w) / 2;
	const int y = rcOwner.top + ((rcOwner.bottom - rcOwner.top) - h) / 2;
	HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"NP4TreePrompt", lpszTitle,
		WS_POPUP | WS_CAPTION | WS_SYSMENU,
		x, y, w, h, owner, nullptr, hInst, nullptr);
	if (hwnd == nullptr) {
		return false;
	}
	TreePromptData pd;
	memset(&pd, 0, sizeof(pd));

	const int pad = MulDiv(16, dpi, 96);
	const int lineH = MulDiv(20, dpi, 96);
	const int editH = MulDiv(24, dpi, 96);
	HFONT hFont = UiTheme_Font(UiFont_Body);
	HWND hLabel = CreateWindowExW(0, WC_STATICW, lpszLabel, WS_CHILD | WS_VISIBLE | SS_LEFT,
		pad, pad, w - pad * 2 - 16, lineH, hwnd, nullptr, hInst, nullptr);
	HWND hEdit = CreateWindowExW(0, WC_EDITW, lpszInitial,
		WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
		pad, pad + lineH + 4, w - pad * 2 - 16, editH, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(1)), hInst, nullptr);
	HWND hHint = CreateWindowExW(0, WC_STATICW, UiText(L"Enter = OK    Esc = Cancel", L"回车确认 · Esc 取消"),
		WS_CHILD | WS_VISIBLE | SS_LEFT,
		pad, pad + lineH + editH + 12, w - pad * 2 - 16, lineH, hwnd, nullptr, hInst, nullptr);
	if (hLabel == nullptr || hEdit == nullptr || hHint == nullptr) {
		DestroyWindow(hwnd);
		return false;
	}
	SendMessageW(hLabel, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);
	SendMessageW(hEdit, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);
	SendMessageW(hHint, WM_SETFONT, reinterpret_cast<WPARAM>(UiTheme_Font(UiFont_Small)), TRUE);
	SendMessageW(hEdit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELONG(NcScale(6), NcScale(6)));

	pd.hwndEdit = hEdit;
	pd.hwndHint = hHint;
	pd.brWindow = CreateSolidBrush(UiTheme_Colors().window);
	pd.brEdit = CreateSolidBrush(UiTheme_Colors().elevated);
	SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&pd));
	DarkMode_SetDarkTitleBar(hwnd, DarkMode_IsActive());
	g_promptOldEditProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(TreePromptEditProc)));
	SetWindowLongPtrW(hEdit, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&pd));

	EnableWindow(owner, FALSE);
	ShowWindow(hwnd, SW_SHOW);
	UpdateWindow(hwnd);
	SetForegroundWindow(hwnd);
	SetFocus(hEdit);
	SendMessageW(hEdit, EM_SETSEL, 0, -1);

	MSG msg;
	while (!pd.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}
	EnableWindow(owner, TRUE);
	bool bOk = false;
	if (pd.ok) {
		WCHAR buf[MAX_PATH];
		GetWindowTextW(hEdit, buf, COUNTOF(buf));
		WCHAR *p = buf;
		while (*p == L' ' || *p == L'\t') p++;
		int len = lstrlenW(p);
		while (len > 0 && (p[len - 1] == L' ' || p[len - 1] == L'\t')) p[--len] = L'\0';
		if (p[0] != L'\0') {
			strOut = p;
			bOk = true;
		}
	}
	SetWindowLongPtrW(hEdit, GWLP_USERDATA, 0);
	SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
	DestroyWindow(hwnd);
	if (pd.brWindow != nullptr) DeleteObject(pd.brWindow);
	if (pd.brEdit != nullptr) DeleteObject(pd.brEdit);
	SetForegroundWindow(owner);
	if (hwndTree != nullptr) {
		SetFocus(hwndTree);
	}
	return bOk;
}

static bool TreeGetItemPath(HTREEITEM hItem, LPWSTR pszPath, int cchPath) noexcept {
	if (pszPath != nullptr && cchPath > 0) pszPath[0] = L'\0';
	if (hItem == nullptr || hwndTree == nullptr) return false;
	TVITEMW item;
	memset(&item, 0, sizeof(item));
	item.mask = TVIF_PARAM;
	item.hItem = hItem;
	if (!TreeView_GetItem(hwndTree, &item)) return false;
	LPCWSTR psz = reinterpret_cast<LPCWSTR>(item.lParam);
	if (psz == nullptr || *psz == L'\0') return false;
	lstrcpynW(pszPath, psz, cchPath);
	return true;
}

static bool TreeCopyText(LPCWSTR lpszText) noexcept {
	return lpszText != nullptr && *lpszText != L'\0' && SetClipboardText(g_hwndMain, std::wstring(lpszText));
}

static bool TreeIsValidName(LPCWSTR lpszName) noexcept {
	if (lpszName == nullptr || lpszName[0] == L'\0') return false;
	if (wcscmp(lpszName, L".") == 0 || wcscmp(lpszName, L"..") == 0) return false;
	const int len = lstrlenW(lpszName);
	if (lpszName[len - 1] == L'.' || lpszName[len - 1] == L' ') return false;
	for (LPCWSTR p = lpszName; *p != L'\0'; p++) {
		if (*p < 0x20) return false;
		if (wcschr(L"\\/:*?\"<>|", *p) != nullptr) return false;
	}
	return true;
}

static void TreeRefreshDir(HTREEITEM hDirItem, bool bExpand) noexcept {
	if (hwndTree == nullptr) return;
	WCHAR path[MAX_PATH];
	if (hDirItem == TVI_ROOT) {
		LPCWSTR ws = WorkspaceGetFolder();
		if (ws == nullptr || *ws == L'\0') return;
		TreePopulate(TVI_ROOT, ws);
		return;
	}
	if (hDirItem == nullptr) return;
	if (!TreeGetItemPath(hDirItem, path, COUNTOF(path))) return;
	const bool bWasPopulated = (TreeView_GetChild(hwndTree, hDirItem) != nullptr);
	if (bWasPopulated || bExpand) {
		TreePopulate(hDirItem, path);
		if (bExpand) {
			TreeView_Expand(hwndTree, hDirItem, TVE_EXPAND);
		}
	} else {
		TVITEMW it;
		memset(&it, 0, sizeof(it));
		it.mask = TVIF_CHILDREN;
		it.hItem = hDirItem;
		it.cChildren = TreeHasEntries(path) ? 1 : 0;
		TreeView_SetItem(hwndTree, &it);
	}
}

static void TreeCollectExpanded(HTREEITEM hItem, std::vector<std::wstring> &expanded) noexcept {
	for (HTREEITEM h = TreeFirstChild(hItem); h != nullptr; h = TreeView_GetNextSibling(hwndTree, h)) {
		TVITEMW it;
		memset(&it, 0, sizeof(it));
		it.mask = TVIF_PARAM | TVIF_STATE;
		it.stateMask = TVIS_EXPANDED;
		it.hItem = h;
		if (!TreeView_GetItem(hwndTree, &it)) continue;
		LPCWSTR path = reinterpret_cast<LPCWSTR>(it.lParam);
		if (path != nullptr && (it.state & TVIS_EXPANDED)) expanded.emplace_back(path);
		TreeCollectExpanded(h, expanded);
	}
}

static bool TreePathInList(const std::vector<std::wstring> &paths, LPCWSTR path) noexcept {
	for (const std::wstring &p : paths) {
		if (_wcsicmp(p.c_str(), path) == 0) return true;
	}
	return false;
}

static void TreeRestoreExpanded(HTREEITEM hParent, const std::vector<std::wstring> &expanded) noexcept {
	for (HTREEITEM h = TreeFirstChild(hParent); h != nullptr; h = TreeView_GetNextSibling(hwndTree, h)) {
		WCHAR path[MAX_PATH];
		if (!TreeGetItemPath(h, path, COUNTOF(path))) continue;
		if (TreePathInList(expanded, path) && TreeIsDir(path)) {
			// Expanding re-populates the folder from disk via TVN_ITEMEXPANDING.
			TreeView_Expand(hwndTree, h, TVE_EXPAND);
			TreeRestoreExpanded(h, expanded);
		}
	}
}

static HTREEITEM TreeFindItemByPath(HTREEITEM hParent, LPCWSTR lpszPath) noexcept {
	for (HTREEITEM h = TreeFirstChild(hParent); h != nullptr; h = TreeView_GetNextSibling(hwndTree, h)) {
		WCHAR path[MAX_PATH];
		if (!TreeGetItemPath(h, path, COUNTOF(path))) continue;
		if (_wcsicmp(path, lpszPath) == 0) return h;
		if (TreeView_GetChild(hwndTree, h) != nullptr) {
			HTREEITEM found = TreeFindItemByPath(h, lpszPath);
			if (found != nullptr) return found;
		}
	}
	return nullptr;
}

static bool TreeDirChildrenMatchDisk(HTREEITEM hItem, LPCWSTR pszDir) noexcept {
	std::vector<TreeEntry> dirs, files;
	TreeEnumerateDir(pszDir, dirs, files);
	std::vector<const TreeEntry *> expected;
	expected.reserve(dirs.size() + files.size());
	for (const TreeEntry &e : dirs) expected.push_back(&e);
	for (const TreeEntry &e : files) expected.push_back(&e);
	std::wstring realDir;
	TreeResolvePath(pszDir, realDir);
	size_t index = 0;
	for (HTREEITEM h = TreeFirstChild(hItem); h != nullptr; h = TreeView_GetNextSibling(hwndTree, h)) {
		if (index >= expected.size()) return false;
		WCHAR path[MAX_PATH];
		if (!TreeGetItemPath(h, path, COUNTOF(path))) return false;
		LPCWSTR base = RemoteBaseNamePtr(path);
		if (base == nullptr || _wcsicmp(base, expected[index]->name.c_str()) != 0) return false;
		std::wstring full = RemoteJoin(realDir.c_str(), expected[index]->name.c_str());
		if (_wcsicmp(path, full.c_str()) != 0) return false;
		++index;
	}
	return index == expected.size();
}

static bool TreeVisibleStructureMatchesDisk(HTREEITEM hItem, LPCWSTR pszDir) noexcept {
	if (!TreeDirChildrenMatchDisk(hItem, pszDir)) return false;
	for (HTREEITEM h = TreeFirstChild(hItem); h != nullptr; h = TreeView_GetNextSibling(hwndTree, h)) {
		TVITEMW it;
		memset(&it, 0, sizeof(it));
		it.mask = TVIF_PARAM | TVIF_STATE;
		it.stateMask = TVIS_EXPANDED;
		it.hItem = h;
		if (!TreeView_GetItem(hwndTree, &it)) continue;
		if ((it.state & TVIS_EXPANDED) == 0) continue;
		LPCWSTR path = reinterpret_cast<LPCWSTR>(it.lParam);
		if (path == nullptr || !TreeIsDir(path)) continue;
		if (!TreeVisibleStructureMatchesDisk(h, path)) return false;
	}
	return true;
}

// Keep the expand arrow of visible, unexpanded folders in sync with the disk.
// An empty folder that gains a file externally must become expandable; otherwise
// the user has no way to open its new contents. Remote folders are skipped here
// because each check would spawn an ssh command.
static void TreeRefreshFolderMarkers(HTREEITEM hParent) noexcept {
	for (HTREEITEM h = TreeFirstChild(hParent); h != nullptr; h = TreeView_GetNextSibling(hwndTree, h)) {
		WCHAR path[MAX_PATH];
		if (!TreeGetItemPath(h, path, COUNTOF(path))) continue;
		if (!TreeIsDir(path)) continue;
		TVITEMW it;
		memset(&it, 0, sizeof(it));
		it.mask = TVIF_STATE | TVIF_CHILDREN;
		it.stateMask = TVIS_EXPANDED;
		it.hItem = h;
		if (!TreeView_GetItem(hwndTree, &it)) continue;
		if ((it.state & TVIS_EXPANDED) != 0) {
			TreeRefreshFolderMarkers(h);
		} else if (!RemoteIsPath(path)) {
			const bool hasEntries = TreeHasEntries(path);
			if ((it.cChildren != 0) != hasEntries) {
				TVITEMW setItem;
				memset(&setItem, 0, sizeof(setItem));
				setItem.mask = TVIF_CHILDREN;
				setItem.hItem = h;
				setItem.cChildren = hasEntries ? 1 : 0;
				TreeView_SetItem(hwndTree, &setItem);
			}
		}
	}
}

static void TreeRefreshFromDisk() noexcept {
	if (hwndTree == nullptr) return;
	LPCWSTR ws = WorkspaceGetFolder();
	if (ws == nullptr || *ws == L'\0') return;
	const std::wstring rootPath = ws;
	if (!RemoteIsPath(ws)) {
		TreeRefreshFolderMarkers(TVI_ROOT);
	}
	if (TreeVisibleStructureMatchesDisk(TVI_ROOT, rootPath.c_str())) return;

	std::vector<std::wstring> expanded;
	TreeCollectExpanded(TVI_ROOT, expanded);
	std::wstring selected;
	HTREEITEM sel = TreeView_GetSelection(hwndTree);
	if (sel != nullptr) {
		WCHAR path[MAX_PATH];
		if (TreeGetItemPath(sel, path, COUNTOF(path))) selected = path;
	}
	std::wstring topPath;
	HTREEITEM top = reinterpret_cast<HTREEITEM>(SendMessageW(hwndTree, TVM_GETNEXTITEM, TVGN_FIRSTVISIBLE, 0));
	if (top != nullptr) {
		WCHAR path[MAX_PATH];
		if (TreeGetItemPath(top, path, COUNTOF(path))) topPath = path;
	}

	const size_t oldCount = g_treePaths.size();
	TreePopulate(TVI_ROOT, rootPath.c_str());
	if (oldCount > 0) {
		for (size_t i = 0; i < oldCount; ++i) delete[] g_treePaths[i];
		g_treePaths.erase(g_treePaths.begin(), g_treePaths.begin() + static_cast<ptrdiff_t>(oldCount));
	}
	TreeRestoreExpanded(TVI_ROOT, expanded);
	TreeApplySelectionVisuals();
	if (!selected.empty()) {
		HTREEITEM h = TreeFindItemByPath(TVI_ROOT, selected.c_str());
		if (h != nullptr) {
			TreeView_SelectItem(hwndTree, h);
			TreeView_EnsureVisible(hwndTree, h);
		}
	} else if (!topPath.empty()) {
		HTREEITEM h = TreeFindItemByPath(TVI_ROOT, topPath.c_str());
		if (h != nullptr) {
			SendMessageW(hwndTree, TVM_SELECTITEM, TVGN_FIRSTVISIBLE, reinterpret_cast<LPARAM>(h));
		}
	}
}

struct TreeWatchCtx {
	std::wstring root;
	HANDLE stopEvent;
};

static DWORD WINAPI TreeWatchProc(LPVOID param) noexcept {
	TreeWatchCtx *ctx = static_cast<TreeWatchCtx *>(param);
	HANDLE change = FindFirstChangeNotificationW(ctx->root.c_str(), TRUE,
		FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME);
	if (change == INVALID_HANDLE_VALUE) {
		delete ctx;
		return 0;
	}
	HANDLE handles[2] = { ctx->stopEvent, change };
	for (;;) {
		const DWORD wait = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
		if (wait == WAIT_OBJECT_0) break;
		if (wait == WAIT_OBJECT_0 + 1) {
			if (hwndTreeHost != nullptr && IsWindow(hwndTreeHost)) {
				PostMessageW(hwndTreeHost, WM_APP_FILETREE_CHANGED, 0, 0);
			}
			if (!FindNextChangeNotification(change)) break;
		} else {
			break;
		}
	}
	FindCloseChangeNotification(change);
	delete ctx;
	return 0;
}

static void TreeStopWatcher() noexcept {
	if (g_watchStopEvent != nullptr) SetEvent(g_watchStopEvent);
	if (g_watchThread != nullptr) {
		WaitForSingleObject(g_watchThread, 1000);
		CloseHandle(g_watchThread);
		g_watchThread = nullptr;
	}
	if (g_watchStopEvent != nullptr) {
		CloseHandle(g_watchStopEvent);
		g_watchStopEvent = nullptr;
	}
}

static void TreeStartWatcher(LPCWSTR root) noexcept {
	TreeStopWatcher();
	if (root == nullptr || *root == L'\0') return;
	if (RemoteIsPath(root)) return;		// no change notifications over ssh
	HANDLE stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (stopEvent == nullptr) return;
	TreeWatchCtx *ctx = new TreeWatchCtx();
	ctx->root = root;
	ctx->stopEvent = stopEvent;
	g_watchStopEvent = stopEvent;
	g_watchThread = CreateThread(nullptr, 0, TreeWatchProc, ctx, 0, nullptr);
	if (g_watchThread == nullptr) {
		CloseHandle(stopEvent);
		g_watchStopEvent = nullptr;
		delete ctx;
	}
}
static void TreeSelectPath(HTREEITEM hDirItem, LPCWSTR lpszFullPath) noexcept {
	if (hDirItem == nullptr || hwndTree == nullptr) return;
	for (HTREEITEM h = TreeFirstChild(hDirItem); h != nullptr; h = TreeView_GetNextSibling(hwndTree, h)) {
		WCHAR path[MAX_PATH];
		if (TreeGetItemPath(h, path, COUNTOF(path)) && _wcsicmp(path, lpszFullPath) == 0) {
			g_treeSel.clear();
			g_treeSel.push_back(path);
			g_treeAnchor = path;
			TreeView_SelectItem(hwndTree, h);
			TreeView_EnsureVisible(hwndTree, h);
			TreeApplySelectionVisuals();
			break;
		}
	}
}

static HTREEITEM TreeParentDirItem(HTREEITEM hItem) noexcept {
	if (hwndTree == nullptr) return nullptr;
	if (hItem == nullptr || hItem == TVI_ROOT) {
		return TVI_ROOT;
	}
	HTREEITEM hParent = TreeView_GetParent(hwndTree, hItem);
	return (hParent != nullptr) ? hParent : TVI_ROOT;
}

//---------------------------------------------------------------- remote commands
static void TreeCmdNewFileRemote(HTREEITEM hDirItem, LPCWSTR lpszDir) noexcept {
	std::wstring name;
	if (!TreePromptText(g_hwndMain, UiText(L"New File", L"新建文件"), UiText(L"File name:", L"文件名:"), L"", name)) return;
	if (!TreeIsValidName(name.c_str())) {
		MessageBoxW(g_hwndMain, UiText(L"Invalid file name.", L"文件名无效。"), UiText(L"New File", L"新建文件"), MB_OK | MB_ICONWARNING);
		return;
	}
	const std::wstring full = RemoteJoin(lpszDir, name.c_str());
	std::wstring err;
	if (!RemoteCreateFile(full.c_str(), err)) {
		MessageBoxW(g_hwndMain, err.c_str(), UiText(L"New File", L"新建文件"), MB_OK | MB_ICONWARNING);
		return;
	}
	TreeRefreshDir(hDirItem, true);
	TreeSelectPath(hDirItem, full.c_str());
	FileLoad(FileLoadFlag_Default, full.c_str());
}

static void TreeCmdNewFolderRemote(HTREEITEM hDirItem, LPCWSTR lpszDir) noexcept {
	std::wstring name;
	if (!TreePromptText(g_hwndMain, UiText(L"New Folder", L"新建文件夹"), UiText(L"Folder name:", L"文件夹名:"), L"", name)) return;
	if (!TreeIsValidName(name.c_str())) {
		MessageBoxW(g_hwndMain, UiText(L"Invalid folder name.", L"文件夹名无效。"), UiText(L"New Folder", L"新建文件夹"), MB_OK | MB_ICONWARNING);
		return;
	}
	const std::wstring full = RemoteJoin(lpszDir, name.c_str());
	std::wstring err;
	if (!RemoteMkdir(full.c_str(), err)) {
		MessageBoxW(g_hwndMain, err.c_str(), UiText(L"New Folder", L"新建文件夹"), MB_OK | MB_ICONWARNING);
		return;
	}
	TreeRefreshDir(hDirItem, true);
	TreeSelectPath(hDirItem, full.c_str());
}

static void TreeCmdRenameRemote(HTREEITEM hItem, LPCWSTR lpszPath) noexcept {
	std::wstring name = RemoteBaseName(lpszPath);
	if (!TreePromptText(g_hwndMain, UiText(L"Rename", L"重命名"), UiText(L"New name:", L"新名称:"), name.c_str(), name)) return;
	if (!TreeIsValidName(name.c_str())) {
		MessageBoxW(g_hwndMain, UiText(L"Invalid name.", L"名称无效。"), UiText(L"Rename", L"重命名"), MB_OK | MB_ICONWARNING);
		return;
	}
	const std::wstring newUri = RemoteJoin(RemoteParent(lpszPath).c_str(), name.c_str());
	if (_wcsicmp(newUri.c_str(), lpszPath) == 0) return;
	std::wstring err;
	if (!RemoteRename(lpszPath, newUri.c_str(), err)) {
		MessageBoxW(g_hwndMain, err.c_str(), UiText(L"Rename", L"重命名"), MB_OK | MB_ICONWARNING);
		return;
	}
	HTREEITEM hParent = TreeParentDirItem(hItem);
	TreeRefreshDir(hParent, true);
	TreeSelectPath(hParent, newUri.c_str());
}

static void TreeDeletePathsRemote(const std::vector<std::wstring> &paths) noexcept {
	std::vector<std::wstring> valid;
	LPCWSTR root = WorkspaceGetFolder();
	for (const std::wstring &p : paths) {
		if (p.empty()) continue;
		if (root != nullptr && *root != L'\0' && _wcsicmp(p.c_str(), root) == 0) continue;
		if (RemoteFileExists(p.c_str())) valid.push_back(p);
	}
	if (valid.empty()) return;
	WCHAR msg[MAX_PATH + 256];
	if (valid.size() == 1) {
		wsprintfW(msg, UiText(L"Delete \"%s\" on the server?", L"确定要在服务器上删除 \"%s\" 吗？"), valid[0].c_str());
	} else {
		wsprintfW(msg, UiText(L"Delete %u selected items on the server?",
			L"确定要在服务器上删除所选 %u 个项目吗？"), static_cast<unsigned>(valid.size()));
	}
	if (MessageBoxW(g_hwndMain, msg, UiText(L"Delete", L"删除"), MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
	std::wstring err;
	for (const std::wstring &path : valid) {
		if (RemoteDelete(path.c_str(), true, err)) {
			TabsFileDeleted(path.c_str());
		} else {
			MessageBoxW(g_hwndMain, err.c_str(), UiText(L"Delete", L"删除"), MB_OK | MB_ICONWARNING);
		}
	}
	g_treeSel.clear();
	g_treeAnchor.clear();
	TreeRefreshFromDisk();
}

static void TreeCmdNewFile(HTREEITEM hDirItem, LPCWSTR lpszDir) noexcept {
	if (RemoteIsPath(lpszDir)) {
		TreeCmdNewFileRemote(hDirItem, lpszDir);
		return;
	}
	std::wstring name;
	if (!TreePromptText(g_hwndMain, UiText(L"New File", L"新建文件"), UiText(L"File name:", L"文件名:"), L"", name)) return;
	if (!TreeIsValidName(name.c_str())) {
		MessageBoxW(g_hwndMain, UiText(L"Invalid file name.", L"文件名无效。"), UiText(L"New File", L"新建文件"), MB_OK | MB_ICONWARNING);
		return;
	}
	WCHAR full[MAX_PATH];
	lstrcpynW(full, lpszDir, COUNTOF(full));
	PathAppendW(full, name.c_str());
	HANDLE hFile = CreateFileW(full, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		MessageBoxW(g_hwndMain, UiText(L"Could not create the file (it may already exist).", L"无法创建文件（可能已存在同名文件）。"),
			UiText(L"New File", L"新建文件"), MB_OK | MB_ICONWARNING);
		return;
	}
	CloseHandle(hFile);
	TreeRefreshDir(hDirItem, true);
	TreeSelectPath(hDirItem, full);
	FileLoad(FileLoadFlag_Default, full);
}

static void TreeCmdNewFolder(HTREEITEM hDirItem, LPCWSTR lpszDir) noexcept {
	if (RemoteIsPath(lpszDir)) {
		TreeCmdNewFolderRemote(hDirItem, lpszDir);
		return;
	}
	std::wstring name;
	if (!TreePromptText(g_hwndMain, UiText(L"New Folder", L"新建文件夹"), UiText(L"Folder name:", L"文件夹名:"), L"", name)) return;
	if (!TreeIsValidName(name.c_str())) {
		MessageBoxW(g_hwndMain, UiText(L"Invalid folder name.", L"文件夹名无效。"), UiText(L"New Folder", L"新建文件夹"), MB_OK | MB_ICONWARNING);
		return;
	}
	WCHAR full[MAX_PATH];
	lstrcpynW(full, lpszDir, COUNTOF(full));
	PathAppendW(full, name.c_str());
	if (!CreateDirectoryW(full, nullptr)) {
		MessageBoxW(g_hwndMain, UiText(L"Could not create the folder (it may already exist).", L"无法创建文件夹（可能已存在同名文件夹）。"),
			UiText(L"New Folder", L"新建文件夹"), MB_OK | MB_ICONWARNING);
		return;
	}
	TreeRefreshDir(hDirItem, true);
	TreeSelectPath(hDirItem, full);
}

static void TreeCmdRename(HTREEITEM hItem, LPCWSTR lpszPath) noexcept {
	if (RemoteIsPath(lpszPath)) {
		TreeCmdRenameRemote(hItem, lpszPath);
		return;
	}
	LPCWSTR pszName = PathFindFileNameW(lpszPath);
	std::wstring name = (pszName != nullptr) ? pszName : L"";
	if (!TreePromptText(g_hwndMain, UiText(L"Rename", L"重命名"), UiText(L"New name:", L"新名称:"), name.c_str(), name)) return;
	if (!TreeIsValidName(name.c_str())) {
		MessageBoxW(g_hwndMain, UiText(L"Invalid name.", L"名称无效。"), UiText(L"Rename", L"重命名"), MB_OK | MB_ICONWARNING);
		return;
	}
	WCHAR newPath[MAX_PATH];
	lstrcpynW(newPath, lpszPath, COUNTOF(newPath));
	PathRemoveFileSpecW(newPath);
	PathAppendW(newPath, name.c_str());
	if (_wcsicmp(newPath, lpszPath) == 0) return;
	if (!MoveFileExW(lpszPath, newPath, 0)) {
		MessageBoxW(g_hwndMain, UiText(L"Rename failed (the target may already exist).", L"重命名失败（目标可能已存在）。"),
			UiText(L"Rename", L"重命名"), MB_OK | MB_ICONWARNING);
		return;
	}
	HTREEITEM hParent = TreeParentDirItem(hItem);
	TreeRefreshDir(hParent, true);
	TreeSelectPath(hParent, newPath);
}

static bool TreeItemPath(HTREEITEM hItem, std::wstring &out) noexcept {
	if (hItem == nullptr || hwndTree == nullptr) return false;
	WCHAR path[MAX_PATH];
	if (!TreeGetItemPath(hItem, path, COUNTOF(path))) return false;
	out = path;
	return true;
}

static bool TreePathSelected(const std::wstring &path) noexcept {
	for (const std::wstring &p : g_treeSel) {
		if (_wcsicmp(p.c_str(), path.c_str()) == 0) return true;
	}
	return false;
}

static void TreeCollectAllItems(HTREEITEM hItem, std::vector<HTREEITEM> &out) noexcept {
	if (hItem == nullptr) return;
	out.push_back(hItem);
	for (HTREEITEM h = TreeView_GetChild(hwndTree, hItem); h != nullptr; h = TreeView_GetNextSibling(hwndTree, h)) {
		TreeCollectAllItems(h, out);
	}
}

static void TreeCollectVisiblePaths(HTREEITEM hItem, std::vector<std::wstring> &out) noexcept {
	if (hItem == nullptr) return;
	std::wstring path;
	if (TreeItemPath(hItem, path)) out.push_back(path);
	TVITEMW it;
	memset(&it, 0, sizeof(it));
	it.mask = TVIF_STATE;
	it.stateMask = TVIS_EXPANDED;
	it.hItem = hItem;
	if (!TreeView_GetItem(hwndTree, &it)) return;
	if ((it.state & TVIS_EXPANDED) == 0) return;
	for (HTREEITEM h = TreeView_GetChild(hwndTree, hItem); h != nullptr; h = TreeView_GetNextSibling(hwndTree, h)) {
		TreeCollectVisiblePaths(h, out);
	}
}

static void TreeApplySelectionVisuals() noexcept {
	if (hwndTree == nullptr) return;
	std::vector<HTREEITEM> items;
	for (HTREEITEM top = TreeView_GetRoot(hwndTree); top != nullptr; top = TreeView_GetNextSibling(hwndTree, top)) {
		TreeCollectAllItems(top, items);
	}
	for (HTREEITEM h : items) {
		std::wstring path;
		const bool selected = TreeItemPath(h, path) && TreePathSelected(path);
		const bool wasSelected = (TreeView_GetItemState(hwndTree, h, TVIS_SELECTED) & TVIS_SELECTED) != 0;
		if (selected != wasSelected) {
			TreeView_SetItemState(hwndTree, h, selected ? TVIS_SELECTED : 0, TVIS_SELECTED);
		}
	}
}

static void TreeHandleLeftClick() noexcept {
	if (hwndTree == nullptr) return;
	POINT pt;
	GetCursorPos(&pt);
	ScreenToClient(hwndTree, &pt);
	TVHITTESTINFO ht;
	memset(&ht, 0, sizeof(ht));
	ht.pt = pt;
	HTREEITEM h = TreeView_HitTest(hwndTree, &ht);
	if (h == nullptr || (ht.flags & TVHT_ONITEMBUTTON) != 0) return;
	std::wstring path;
	if (!TreeItemPath(h, path)) return;
	const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
	const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
	const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
	if (shift && !g_treeAnchor.empty()) {
		std::vector<std::wstring> visible;
		for (HTREEITEM top = TreeView_GetRoot(hwndTree); top != nullptr; top = TreeView_GetNextSibling(hwndTree, top)) {
			TreeCollectVisiblePaths(top, visible);
		}
		int a = -1, b = -1;
		for (int i = 0; i < static_cast<int>(visible.size()); ++i) {
			if (_wcsicmp(visible[static_cast<size_t>(i)].c_str(), g_treeAnchor.c_str()) == 0) a = i;
			if (_wcsicmp(visible[static_cast<size_t>(i)].c_str(), path.c_str()) == 0) b = i;
		}
		g_treeSel.clear();
		if (a >= 0 && b >= 0) {
			if (a > b) { const int tmp = a; a = b; b = tmp; }
			for (int i = a; i <= b; ++i) g_treeSel.push_back(visible[static_cast<size_t>(i)]);
		} else {
			g_treeSel.push_back(path);
		}
	} else if (ctrl || alt) {
		bool erased = false;
		for (size_t i = 0; i < g_treeSel.size(); ++i) {
			if (_wcsicmp(g_treeSel[i].c_str(), path.c_str()) == 0) {
				g_treeSel.erase(g_treeSel.begin() + static_cast<ptrdiff_t>(i));
				erased = true;
				break;
			}
		}
		if (!erased) g_treeSel.push_back(path);
		g_treeAnchor = path;
	} else {
		g_treeSel.clear();
		g_treeSel.push_back(path);
		g_treeAnchor = path;
	}
	TreeApplySelectionVisuals();
	if (!shift && !ctrl && !alt && TreeIsDir(path.c_str())) {
		// single click on a folder opens or closes it
		const UINT state = TreeView_GetItemState(hwndTree, h, TVIS_EXPANDED);
		TreeView_Expand(hwndTree, h, (state & TVIS_EXPANDED) ? TVE_COLLAPSE : TVE_EXPAND);
	}
}

static void TreeSyncSelectionFromControl() noexcept {
	if (hwndTree == nullptr) return;
	HTREEITEM sel = TreeView_GetSelection(hwndTree);
	std::wstring path;
	if (sel != nullptr && TreeItemPath(sel, path)) {
		if (g_treeSel.size() != 1 || _wcsicmp(g_treeSel[0].c_str(), path.c_str()) != 0) {
			g_treeSel.clear();
			g_treeSel.push_back(path);
			g_treeAnchor = path;
			TreeApplySelectionVisuals();
		}
	} else if (!g_treeSel.empty()) {
		g_treeSel.clear();
		g_treeAnchor.clear();
		TreeApplySelectionVisuals();
	}
}

static void TreeSelectAllVisible() noexcept {
	if (hwndTree == nullptr) return;
	std::vector<std::wstring> visible;
	for (HTREEITEM top = TreeView_GetRoot(hwndTree); top != nullptr; top = TreeView_GetNextSibling(hwndTree, top)) {
		TreeCollectVisiblePaths(top, visible);
	}
	LPCWSTR root = WorkspaceGetFolder();
	g_treeSel.clear();
	for (const std::wstring &p : visible) {
		if (root != nullptr && *root != L'\0' && _wcsicmp(p.c_str(), root) == 0) continue;
		g_treeSel.push_back(p);
	}
	g_treeAnchor = g_treeSel.empty() ? std::wstring() : g_treeSel[0];
	TreeApplySelectionVisuals();
}

static void TreeDeletePaths(const std::vector<std::wstring> &paths) noexcept {
	if (RemoteIsPath(WorkspaceGetFolder())) {
		TreeDeletePathsRemote(paths);
		return;
	}
	std::vector<std::wstring> valid;
	LPCWSTR root = WorkspaceGetFolder();
	for (const std::wstring &p : paths) {
		if (p.empty()) continue;
		if (root != nullptr && *root != L'\0' && _wcsicmp(p.c_str(), root) == 0) continue;
		if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) valid.push_back(p);
	}
	if (valid.empty()) return;

	WCHAR msg[MAX_PATH + 256];
	if (valid.size() == 1) {
		wsprintfW(msg, UiText(L"Delete \"%s\" to the Recycle Bin?", L"\u786e\u5b9a\u8981\u5c06 \"%s\" \u79fb\u5230\u56de\u6536\u7ad9\u5417\uff1f"), valid[0].c_str());
	} else {
		wsprintfW(msg, UiText(L"Delete %u selected items to the Recycle Bin?",
			L"\u786e\u5b9a\u8981\u5c06\u6240\u9009 %u \u4e2a\u9879\u76ee\u79fb\u5230\u56de\u6536\u7ad9\u5417\uff1f"), static_cast<unsigned>(valid.size()));
	}
	if (MessageBoxW(g_hwndMain, msg, UiText(L"Delete", L"\u5220\u9664"), MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;

	HRESULT hr = E_FAIL;
	IFileOperation *pfo = nullptr;
	if (SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&pfo))) && pfo != nullptr) {
		pfo->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOFX_RECYCLEONDELETE);
		HRESULT addHr = S_OK;
		for (const std::wstring &path : valid) {
			IShellItem *pItem = nullptr;
			if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&pItem))) && pItem != nullptr) {
				const HRESULT dhr = pfo->DeleteItem(pItem, nullptr);
				pItem->Release();
				if (FAILED(dhr)) addHr = dhr;
			} else {
				addHr = E_FAIL;
			}
		}
		hr = SUCCEEDED(addHr) ? pfo->PerformOperations() : addHr;
		if (SUCCEEDED(hr)) {
			BOOL aborted = FALSE;
			if (SUCCEEDED(pfo->GetAnyOperationsAborted(&aborted)) && aborted) hr = E_ABORT;
		}
		pfo->Release();
	}
	if (FAILED(hr)) {
		bool anyOk = false;
		for (const std::wstring &path : valid) {
			WCHAR from[MAX_PATH + 2];
			memset(from, 0, sizeof(from));
			lstrcpynW(from, path.c_str(), MAX_PATH);
			SHFILEOPSTRUCTW op;
			memset(&op, 0, sizeof(op));
			op.hwnd = g_hwndMain;
			op.wFunc = FO_DELETE;
			op.pFrom = from;
			op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
			if (SHFileOperationW(&op) == 0) anyOk = true;
		}
		if (!anyOk) {
			MessageBoxW(g_hwndMain, UiText(L"Delete failed.", L"\u5220\u9664\u5931\u8d25\u3002"), UiText(L"Delete", L"\u5220\u9664"), MB_OK | MB_ICONWARNING);
			return;
		}
	}
	for (const std::wstring &path : valid) {
		TabsFileDeleted(path.c_str());
	}
	g_treeSel.clear();
	g_treeAnchor.clear();
	TreeRefreshFromDisk();
}

static void TreeDeleteSelected() noexcept {
	if (!g_treeSel.empty()) {
		TreeDeletePaths(g_treeSel);
		return;
	}
	if (hwndTree != nullptr) {
		HTREEITEM sel = TreeView_GetSelection(hwndTree);
		std::wstring path;
		if (sel != nullptr && TreeItemPath(sel, path)) {
			std::vector<std::wstring> paths;
			paths.push_back(path);
			TreeDeletePaths(paths);
		}
	}
}
static void TreeCmdReveal(LPCWSTR lpszPath, bool bIsDir) noexcept {
	WCHAR args[MAX_PATH + 32];
	if (bIsDir) {
		wsprintfW(args, L"\"%s\"", lpszPath);
	} else {
		wsprintfW(args, L"/select,\"%s\"", lpszPath);
	}
	ShellExecuteW(g_hwndMain, nullptr, L"explorer.exe", args, nullptr, SW_SHOWNORMAL);
}

static void TreeCmdOpenTerminal(LPCWSTR lpszDir) noexcept {
	if (g_hwndMain == nullptr) return;
	if (!PanelIsVisible(PanelSlot_Bottom)) {
		PanelSetVisible(PanelSlot_Bottom, true);
		SendWMSize(g_hwndMain);
	}
	if (!TerminalIsCreated()) {
		if (!TerminalCreate(g_hwndMain)) return;
	}
	TerminalNewTabAt(lpszDir);
	TerminalFocus();
}

static void TreeShowContextMenu(int screenX, int screenY, HTREEITEM hItem) noexcept {
	WCHAR path[MAX_PATH];
	path[0] = L'\0';
	if (hItem == nullptr) {
		// empty area: act on the workspace root
		lstrcpynW(path, WorkspaceGetFolder(), COUNTOF(path));
		hItem = TVI_ROOT;
	} else {
		TreeGetItemPath(hItem, path, COUNTOF(path));
	}
	if (path[0] == L'\0') return;
	std::wstring resolvedPath;
	const bool bIsDir = TreeIsDir(path, &resolvedPath);
	const bool bIsLink = resolvedPath != path;
	const bool bRoot = (hItem == TVI_ROOT);
	HTREEITEM hDirItem = bIsDir ? hItem : TreeParentDirItem(hItem);
	WCHAR dirPath[MAX_PATH];
	if (bIsDir) {
		lstrcpynW(dirPath, resolvedPath.c_str(), COUNTOF(dirPath));
	} else {
		lstrcpynW(dirPath, path, COUNTOF(dirPath));
		PathRemoveFileSpecW(dirPath);
	}

	// Copy Path follows the terminal environment: WSL -> /mnt/d/..., local -> D:\...
	WCHAR wslPath[MAX_PATH + 32];
	const bool bHasWslPath = !RemoteIsPath(path) && WslPathFromWinPath(path, wslPath, COUNTOF(wslPath));
	const bool bWslEnv = TerminalIsWslEnvironment();
	WCHAR copyPath[MAX_PATH + 32];
	if (bWslEnv && bHasWslPath) {
		lstrcpynW(copyPath, wslPath, COUNTOF(copyPath));
	} else {
		lstrcpynW(copyPath, path, COUNTOF(copyPath));
	}
	WCHAR relPath[MAX_PATH + 32];
	relPath[0] = L'\0';
	bool bInsideRoot = false;
	LPCWSTR ws = WorkspaceGetFolder();
	if (ws != nullptr && *ws != L'\0') {
		const int rootLen = lstrlenW(ws);
		if (_wcsnicmp(ws, path, rootLen) == 0 && (path[rootLen] == L'\\' || path[rootLen] == L'/')) {
			lstrcpynW(relPath, path + rootLen + 1, COUNTOF(relPath));
			bInsideRoot = true;
		}
	}
	if (bWslEnv) {
		if (bInsideRoot) {
			for (WCHAR *q = relPath; *q != L'\0'; q++) {
				if (*q == L'\\') *q = L'/';
			}
		} else {
			lstrcpynW(relPath, copyPath, COUNTOF(relPath));
		}
	} else if (!bInsideRoot) {
		lstrcpynW(relPath, path, COUNTOF(relPath));
	}

	HMENU hMenu = CreatePopupMenu();
	if (hMenu == nullptr) return;
	AppendMenuW(hMenu, MF_STRING, TreeCmd_NewFile, UiText(L"New File...", L"新建文件..."));
	AppendMenuW(hMenu, MF_STRING, TreeCmd_NewFolder, UiText(L"New Folder...", L"新建文件夹..."));
	AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
	AppendMenuW(hMenu, MF_STRING, TreeCmd_Reveal, UiText(L"Reveal in File Explorer", L"在资源管理器中显示"));
	AppendMenuW(hMenu, MF_STRING, TreeCmd_OpenTerminal, UiText(L"Open in Integrated Terminal", L"在集成终端中打开"));
	AppendMenuW(hMenu, MF_STRING, TreeCmd_AddToChat, UiText(L"Add to Chat", L"添加到聊天"));
	AppendMenuW(hMenu, MF_STRING, TreeCmd_SearchInFolder, UiText(L"Search in Folder", L"在文件夹中搜索"));
	AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
	AppendMenuW(hMenu, MF_STRING, TreeCmd_CopyPath, UiText(L"Copy Path", L"复制路径"));
	AppendMenuW(hMenu, MF_STRING, TreeCmd_CopyRelPath, UiText(L"Copy Relative Path", L"复制相对路径"));
	AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
	AppendMenuW(hMenu, MF_STRING | (bRoot ? MF_GRAYED : 0), TreeCmd_Rename, UiText(L"Rename...", L"重命名..."));
	AppendMenuW(hMenu, MF_STRING | (bRoot ? MF_GRAYED : 0), TreeCmd_Delete, UiText(L"Delete", L"删除"));
	AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
	AppendMenuW(hMenu, MF_STRING, TreeCmd_Refresh, UiText(L"Refresh", L"刷新"));
	AppendMenuW(hMenu, MF_STRING, TreeCmd_GitGraph, UiText(L"Git Graph", L"Git 图谱"));
	AppendMenuW(hMenu, MF_STRING | (bIsDir ? MF_GRAYED : 0), TreeCmd_GitHistory,
		UiText(L"Git History", L"Git 历史"));

	if (RemoteIsPath(path)) {
		// these commands only make sense on the local disk
		EnableMenuItem(hMenu, TreeCmd_Reveal, MF_BYCOMMAND | MF_GRAYED);
		EnableMenuItem(hMenu, TreeCmd_AddToChat, MF_BYCOMMAND | MF_GRAYED);
		EnableMenuItem(hMenu, TreeCmd_GitGraph, MF_BYCOMMAND | MF_GRAYED);
		EnableMenuItem(hMenu, TreeCmd_GitHistory, MF_BYCOMMAND | MF_GRAYED);
	}
	const UINT cmd = TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN,
		screenX, screenY, 0, hwndTree, nullptr);
	DestroyMenu(hMenu);
	switch (cmd) {
	case TreeCmd_NewFile:
		TreeCmdNewFile(hDirItem, dirPath);
		break;
	case TreeCmd_NewFolder:
		TreeCmdNewFolder(hDirItem, dirPath);
		break;
	case TreeCmd_Reveal:
		TreeCmdReveal(bIsLink ? resolvedPath.c_str() : path, bIsDir);
		break;
	case TreeCmd_OpenTerminal:
		TreeCmdOpenTerminal(dirPath);
		break;
	case TreeCmd_CopyPath:
		TreeCopyText(copyPath);
		break;
	case TreeCmd_CopyRelPath:
		TreeCopyText(relPath);
		break;
	case TreeCmd_Rename:
		if (!bRoot) TreeCmdRename(hItem, path);
		break;
	case TreeCmd_Delete:
		if (!bRoot) {
			if (g_treeSel.size() > 1) {
				TreeDeletePaths(g_treeSel);
			} else {
				std::vector<std::wstring> paths;
				paths.push_back(path);
				TreeDeletePaths(paths);
			}
		}
		break;
	case TreeCmd_Refresh:
		if (hDirItem != nullptr) TreeRefreshDir(hDirItem, false);
		break;
	case TreeCmd_GitGraph:
		GitViewToggle(g_hwndMain);
		break;
	case TreeCmd_GitHistory:
		if (!bIsDir) GitViewShowFileHistory(g_hwndMain, bIsLink ? resolvedPath.c_str() : path);
		break;
	case TreeCmd_AddToChat:
		AgentPanelAddContextPath(bIsLink ? resolvedPath.c_str() : path);
		break;
	case TreeCmd_SearchInFolder:
		SearchShowInFolder(g_hwndMain, dirPath);
		break;
	default:
		break;
	}
}

static void TreeApplyFont() noexcept {
	if (hwndTree == nullptr) return;
	if (g_treeFont != nullptr) {
		DeleteObject(g_treeFont);
		g_treeFont = nullptr;
	}
	LOGFONTW lf;
	if (GetObjectW(UiTheme_Font(UiFont_Body), sizeof(lf), &lf) == 0) {
		memset(&lf, 0, sizeof(lf));
		lf.lfHeight = -NcScale(15);
		lf.lfWeight = FW_NORMAL;
		lf.lfCharSet = DEFAULT_CHARSET;
		lf.lfQuality = CLEARTYPE_QUALITY;
		lstrcpynW(lf.lfFaceName, L"Segoe UI", COUNTOF(lf.lfFaceName));
	}
	lf.lfHeight = MulDiv(lf.lfHeight, g_treeFontScale, 100);
	g_treeFont = CreateFontIndirectW(&lf);
	if (g_treeFont != nullptr) {
		SendMessageW(hwndTree, WM_SETFONT, reinterpret_cast<WPARAM>(g_treeFont), TRUE);
		SendMessageW(hwndTree, TVM_SETITEMHEIGHT, static_cast<WPARAM>(UiTheme_Metric(UiMetric_TreeRowHeight)), 0);
		InvalidateRect(hwndTree, nullptr, TRUE);
	}
}
static bool TreeIsSameOrSubPath(LPCWSTR pszPath, LPCWSTR pszBase) noexcept {
	if (pszPath == nullptr || pszBase == nullptr || *pszBase == L'\0') return false;
	const int len = lstrlenW(pszBase);
	if (_wcsnicmp(pszPath, pszBase, len) != 0) return false;
	return pszPath[len] == L'\0' || pszPath[len] == L'\\' || pszPath[len] == L'/';
}

static std::wstring TreeNormalizeDir(const std::wstring &path) noexcept {
	std::wstring s = path;
	while (s.size() > 3 && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
	if (s.size() == 2 && s[1] == L':') s += L'\\';
	return s;
}

static HTREEITEM TreeDropTargetFromPoint(POINT pt) noexcept {
	if (hwndTree == nullptr) return nullptr;
	TVHITTESTINFO ht;
	memset(&ht, 0, sizeof(ht));
	ht.pt = pt;
	HTREEITEM h = TreeView_HitTest(hwndTree, &ht);
	if (h == nullptr) return TVI_ROOT;
	std::wstring path;
	if (!TreeItemPath(h, path)) return TVI_ROOT;
	std::wstring resolved;
	if (TreeIsDir(path.c_str(), &resolved)) return h;
	HTREEITEM parent = TreeView_GetParent(hwndTree, h);
	return (parent != nullptr) ? parent : TVI_ROOT;
}

static bool TreeDropTargetDir(HTREEITEM hItem, std::wstring &dir, std::wstring &itemPath) noexcept {
	if (hItem == nullptr) return false;
	std::wstring path;
	if (hItem == TVI_ROOT) {
		LPCWSTR ws = WorkspaceGetFolder();
		if (ws == nullptr || *ws == L'\0') return false;
		path = ws;
	} else if (!TreeItemPath(hItem, path)) {
		return false;
	}
	std::wstring resolved;
	if (!TreeIsDir(path.c_str(), &resolved)) return false;
	dir = resolved.empty() ? path : resolved;
	itemPath = path;
	return true;
}

static bool TreePerformTransfer(std::vector<std::wstring> sources, LPCWSTR pszDestDir, bool bMove) noexcept {
	if (sources.empty() || pszDestDir == nullptr || *pszDestDir == L'\0') return false;
	if (RemoteIsPath(pszDestDir)) return false;	// drag and drop inside a remote folder is not supported
	LPCWSTR rootWs = WorkspaceGetFolder();
	const std::wstring destNorm = TreeNormalizeDir(pszDestDir);
	std::vector<std::wstring> filtered;
	for (const std::wstring &src : sources) {
		if (src.empty()) continue;
		if (rootWs != nullptr && *rootWs != L'\0' && _wcsicmp(src.c_str(), rootWs) == 0) continue;
		const DWORD attr = GetFileAttributesW(src.c_str());
		if (attr == INVALID_FILE_ATTRIBUTES) continue;
		if (TreeIsSameOrSubPath(pszDestDir, src.c_str())) continue;
		const std::wstring srcNorm = TreeNormalizeDir(src);
		const std::wstring parentNorm = TreeNormalizeDir(DirNameOf(srcNorm));
		if (_wcsicmp(parentNorm.c_str(), destNorm.c_str()) == 0) continue;
		bool nestedInSource = false;
		for (const std::wstring &other : sources) {
			if (_wcsicmp(other.c_str(), src.c_str()) != 0 && TreeIsSameOrSubPath(src.c_str(), other.c_str())) {
				nestedInSource = true;
				break;
			}
		}
		if (nestedInSource) continue;
		filtered.push_back(src);
	}
	if (filtered.empty()) return false;

	bool bOk = false;
	IFileOperation *pfo = nullptr;
	if (SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&pfo))) && pfo != nullptr) {
		pfo->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_RENAMEONCOLLISION);
		IShellItem *pDest = nullptr;
		if (SUCCEEDED(SHCreateItemFromParsingName(pszDestDir, nullptr, IID_PPV_ARGS(&pDest))) && pDest != nullptr) {
			HRESULT addHr = S_OK;
			for (const std::wstring &src : filtered) {
				IShellItem *pSrc = nullptr;
				if (SUCCEEDED(SHCreateItemFromParsingName(src.c_str(), nullptr, IID_PPV_ARGS(&pSrc))) && pSrc != nullptr) {
					const HRESULT hr = bMove ? pfo->MoveItem(pSrc, pDest, nullptr, nullptr) : pfo->CopyItem(pSrc, pDest, nullptr, nullptr);
					pSrc->Release();
					if (FAILED(hr)) addHr = hr;
				} else {
					addHr = E_FAIL;
				}
			}
			HRESULT hr = SUCCEEDED(addHr) ? pfo->PerformOperations() : addHr;
			if (SUCCEEDED(hr)) {
				BOOL aborted = FALSE;
				if (SUCCEEDED(pfo->GetAnyOperationsAborted(&aborted)) && aborted) hr = E_ABORT;
			}
			if (SUCCEEDED(hr)) bOk = true;
			pDest->Release();
		}
		pfo->Release();
	}
	if (!bOk) {
		MessageBoxW(g_hwndMain,
			UiText(L"Drag and drop failed (the target may already exist).",
				L"\u62d6\u62fd\u5931\u8d25\uff08\u76ee\u6807\u53ef\u80fd\u5df2\u5b58\u5728\uff09\u3002"),
			UiText(L"Drag and Drop", L"\u62d6\u62fd"), MB_OK | MB_ICONWARNING);
	}
	return bOk;
}

static void TreeRefreshAfterTransfer(LPCWSTR targetItemPath) noexcept {
	if (hwndTree == nullptr) return;
	TreeRefreshFromDisk();
	if (targetItemPath == nullptr || *targetItemPath == L'\0') return;
	LPCWSTR ws = WorkspaceGetFolder();
	if (ws != nullptr && _wcsicmp(ws, targetItemPath) == 0) {
		return;	// dropped on the workspace root: top level was already refreshed
	}
	HTREEITEM hTarget = TreeFindItemByPath(TVI_ROOT, targetItemPath);
	if (hTarget != nullptr) {
		TreeRefreshDir(hTarget, true);
		TreeView_EnsureVisible(hwndTree, hTarget);
	}
}

static void TreeCancelInternalDrag() noexcept {
	if (!g_treeDragging) return;
	g_treeDragging = false;
	if (hwndTree != nullptr) {
		if (GetCapture() == hwndTree) ReleaseCapture();
		TreeView_SelectDropTarget(hwndTree, nullptr);
	}
	g_treeDragDropTarget = nullptr;
	g_treeDragPaths.clear();
}

static bool TreeStartInternalDrag(HTREEITEM hItem) noexcept {
	if (hwndTree == nullptr || hItem == nullptr) return false;
	std::wstring path;
	if (!TreeItemPath(hItem, path)) return false;
	if (RemoteIsPath(path.c_str())) return false;
	g_treeDragPaths.clear();
	LPCWSTR rootWs = WorkspaceGetFolder();
	if (TreePathSelected(path)) {
		for (const std::wstring &p : g_treeSel) {
			if (p.empty()) continue;
			if (rootWs != nullptr && *rootWs != L'\0' && _wcsicmp(p.c_str(), rootWs) == 0) continue;
			if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
			g_treeDragPaths.push_back(p);
		}
	}
	if (g_treeDragPaths.empty()) {
		if (rootWs != nullptr && *rootWs != L'\0' && _wcsicmp(path.c_str(), rootWs) == 0) return false;
		g_treeDragPaths.push_back(path);
	}
	g_treeDragging = true;
	g_treeDragDropTarget = nullptr;
	SetCapture(hwndTree);
	return true;
}

static void TreeDropExternalFiles(HDROP hDrop) noexcept {
	if (hDrop == nullptr || hwndTree == nullptr) return;
	POINT pt;
	DragQueryPoint(hDrop, &pt);
	HTREEITEM hTarget = TreeDropTargetFromPoint(pt);
	std::wstring destDir, targetItemPath;
	if (!TreeDropTargetDir(hTarget, destDir, targetItemPath)) {
		LPCWSTR ws = WorkspaceGetFolder();
		if (ws != nullptr && *ws != L'\0') {
			destDir = ws;
			targetItemPath = ws;
		}
	}
	if (!destDir.empty()) {
		std::vector<std::wstring> sources;
		const UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
		for (UINT i = 0; i < count; ++i) {
			WCHAR path[1024];
			if (DragQueryFileW(hDrop, i, path, COUNTOF(path)) > 0) {
				sources.emplace_back(path);
			}
		}
		bool bMove = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
		if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) bMove = false;
		if (TreePerformTransfer(std::move(sources), destDir.c_str(), bMove)) {
			TreeRefreshAfterTransfer(targetItemPath.c_str());
		}
	}
	DragFinish(hDrop);
}

// True when `pt` (client coords) is on the chevron slot of a folder that has children.
static bool TreeChevronHitTest(HWND hwnd, POINT pt, HTREEITEM *pItem) noexcept {
	if (hwndTree == nullptr) return false;
	TVHITTESTINFO ht;
	memset(&ht, 0, sizeof(ht));
	ht.pt = pt;
	HTREEITEM hHit = TreeView_HitTest(hwnd, &ht);
	std::wstring hitPath;
	if (hHit == nullptr || !TreeItemPath(hHit, hitPath) || !TreeIsDir(hitPath.c_str())) {
		return false;
	}
	RECT rc;
	if (!TreeView_GetItemRect(hwnd, hHit, &rc, TRUE)) {
		return false;
	}
	const int iconW = TreeIconWidth();
	const int gap = NcScale(4);
	const int slack = NcScale(2);
	const int left = static_cast<int>(rc.left) - gap - iconW - slack;
	const int right = static_cast<int>(rc.left) - gap + slack;
	if (pt.x < left || pt.x > right || pt.y < rc.top - slack || pt.y > rc.bottom + slack) {
		return false;
	}
	TVITEMW it;
	memset(&it, 0, sizeof(it));
	it.mask = TVIF_CHILDREN;
	it.hItem = hHit;
	if (!TreeView_GetItem(hwnd, &it) || it.cChildren == 0) {
		return false;
	}
	if (pItem != nullptr) {
		*pItem = hHit;
	}
	return true;
}

static LRESULT CALLBACK TreeSubclassProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	if (umsg == WM_DROPFILES) {
		TreeDropExternalFiles(reinterpret_cast<HDROP>(wParam));
		return 0;
	}
	if (g_treeDragging) {
		if (umsg == WM_MOUSEMOVE) {
			const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			HTREEITEM hTarget = TreeDropTargetFromPoint(pt);
			if (hTarget != g_treeDragDropTarget) {
				g_treeDragDropTarget = hTarget;
				TreeView_SelectDropTarget(hwnd, hTarget == TVI_ROOT ? nullptr : hTarget);
			}
			return 0;
		}
		if (umsg == WM_LBUTTONUP) {
			POINT pt;
			GetCursorPos(&pt);
			ScreenToClient(hwnd, &pt);
			HTREEITEM hTarget = TreeDropTargetFromPoint(pt);
			std::vector<std::wstring> dragPaths = std::move(g_treeDragPaths);
			g_treeDragDropTarget = nullptr;
			g_treeDragging = false;
			if (GetCapture() == hwnd) ReleaseCapture();
			TreeView_SelectDropTarget(hwnd, nullptr);
			std::wstring destDir, targetItemPath;
			if (hTarget != nullptr && TreeDropTargetDir(hTarget, destDir, targetItemPath)) {
				const bool bCopy = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
				if (TreePerformTransfer(std::move(dragPaths), destDir.c_str(), !bCopy)) {
					TreeRefreshAfterTransfer(targetItemPath.c_str());
				}
			}
			g_treeDragPaths.clear();
			return 0;
		}
		if (umsg == WM_KEYDOWN && wParam == VK_ESCAPE) {
			TreeCancelInternalDrag();
			return 0;
		}
		if (umsg == WM_CANCELMODE || umsg == WM_CAPTURECHANGED) {
			TreeCancelInternalDrag();
			if (umsg == WM_CAPTURECHANGED) return 0;
		}
	}
	if (umsg == WM_MOUSEWHEEL && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
		const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
		if (delta != 0) {
			const int next = std::max(70, std::min(200, g_treeFontScale + (delta > 0 ? 10 : -10)));
			if (next != g_treeFontScale) {
				g_treeFontScale = next;
				TreeApplyFont();
			}
		}
		return 0;
	}
	if (umsg == WM_LBUTTONDOWN) {
		const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		HTREEITEM hChevron = nullptr;
		if (TreeChevronHitTest(hwnd, pt, &hChevron)) {
			const UINT state = TreeView_GetItemState(hwnd, hChevron, TVIS_EXPANDED);
			TreeView_Expand(hwnd, hChevron, (state & TVIS_EXPANDED) ? TVE_COLLAPSE : TVE_EXPAND);
			return 0;
		}
	}
	if (umsg == WM_LBUTTONDBLCLK) {
		// folders open on the first click already; swallow the double-click so the
		// control does not toggle the same folder a second time
		const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		TVHITTESTINFO ht;
		memset(&ht, 0, sizeof(ht));
		ht.pt = pt;
		HTREEITEM hHit = TreeView_HitTest(hwnd, &ht);
		std::wstring hitPath;
		if (hHit != nullptr && TreeItemPath(hHit, hitPath) && TreeIsDir(hitPath.c_str())) {
			return 0;
		}
	}
	if (umsg == WM_KEYDOWN) {
		if (wParam == VK_DELETE) {
			TreeDeleteSelected();
			return 0;
		}
		if (wParam == 'A' && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
			TreeSelectAllVisible();
			return 0;
		}
		const LRESULT r = CallWindowProcW(g_treeOldProc, hwnd, umsg, wParam, lParam);
		TreeSyncSelectionFromControl();
		return r;
	}
	if (umsg == WM_CONTEXTMENU) {
		if (lParam != -1) {
			return 0;	// mouse right-click is handled by NM_RCLICK
		}
		// keyboard (Apps key / Shift+F10): use the selected item
		HTREEITEM hItem = TreeView_GetSelection(hwnd);
		POINT pt;
		RECT rc;
		if (hItem != nullptr && TreeView_GetItemRect(hwnd, hItem, &rc, TRUE)) {
			pt.x = rc.left;
			pt.y = rc.bottom;
			ClientToScreen(hwnd, &pt);
		} else {
			GetCursorPos(&pt);
		}
		TreeShowContextMenu(pt.x, pt.y, hItem);
		return 0;
	}
	return CallWindowProcW(g_treeOldProc, hwnd, umsg, wParam, lParam);
}

// Paints one tree row (background, icon slot, label) with the theme tokens so the
// selection uses our palette instead of the system highlight and focus frame.
static void TreeDrawRow(NMTVCUSTOMDRAW *cd) noexcept {
	HTREEITEM hItem = reinterpret_cast<HTREEITEM>(cd->nmcd.dwItemSpec);
	std::wstring path;
	if (hItem == nullptr || !TreeItemPath(hItem, path)) {
		return;
	}
	RECT rcLabel;
	if (!TreeView_GetItemRect(hwndTree, hItem, &rcLabel, TRUE)) {
		return;
	}
	RECT rcClient;
	GetClientRect(hwndTree, &rcClient);
	const HDC hdc = cd->nmcd.hdc;
	const UiColors &colors = UiTheme_Colors();
	const bool selected = (TreeView_GetItemState(hwndTree, hItem, TVIS_SELECTED) & TVIS_SELECTED) != 0
		|| TreePathSelected(path);
	const COLORREF bg = selected ? UiTheme_Blend(colors.surface, colors.accent, 24) : colors.surface;

	const RECT row = { rcClient.left, rcLabel.top, rcClient.right, rcLabel.bottom };
	const HBRUSH br = CreateSolidBrush(bg);
	FillRect(hdc, &row, br);
	DeleteObject(br);

	const int iconW = TreeIconWidth();
	const int gap = NcScale(4);
	RECT slot;
	slot.right = static_cast<LONG>(rcLabel.left) - gap;
	slot.left = slot.right - iconW;
	if (slot.left < 0) {
		slot.left = 0;
		slot.right = iconW;
	}
	const int cy = static_cast<int>(rcLabel.top + rcLabel.bottom) / 2;
	slot.top = cy - iconW / 2;
	slot.bottom = slot.top + iconW;

	const bool isDir = TreeIsDir(path.c_str());
	bool hasChildren = false;
	bool expanded = false;
	if (isDir) {
		TVITEMW it;
		memset(&it, 0, sizeof(it));
		it.mask = TVIF_CHILDREN | TVIF_STATE;
		it.stateMask = TVIS_EXPANDED;
		it.hItem = hItem;
		if (TreeView_GetItem(hwndTree, &it)) {
			hasChildren = it.cChildren != 0;
			expanded = (it.state & TVIS_EXPANDED) != 0;
		}
	}
	UiDraw::Surface surf;
	if (UiDraw::Begin(hdc, slot, bg, &surf)) {
		const RECT local = { 0, 0, iconW, iconW };
		if (isDir) {
			const COLORREF ink = selected ? colors.text : colors.textMuted;
			if (hasChildren) {
				UiDraw::DrawIcon(surf.dc,
					expanded ? UiDraw::Icon_ChevronDown : UiDraw::Icon_ChevronRight,
					local, ink);
			} else {
				// an empty folder (a freshly created one too) still shows a glyph
				UiDraw::DrawIcon(surf.dc, UiDraw::Icon_Folder, local, ink);
			}
		} else if (himlTree != nullptr) {
			ImageList_Draw(himlTree, TreeGetIconIndex(path.c_str(), false),
				surf.dc, 0, 0, ILD_TRANSPARENT);
		}
		UiDraw::End(&surf);
	}

	WCHAR text[MAX_PATH];
	text[0] = L'\0';
	TVITEMW ti;
	memset(&ti, 0, sizeof(ti));
	ti.mask = TVIF_TEXT;
	ti.hItem = hItem;
	ti.pszText = text;
	ti.cchTextMax = COUNTOF(text);
	if (TreeView_GetItem(hwndTree, &ti) && text[0] != L'\0') {
		const HFONT hFont = reinterpret_cast<HFONT>(SendMessageW(hwndTree, WM_GETFONT, 0, 0));
		const HGDIOBJ oldFont = (hFont != nullptr) ? SelectObject(hdc, hFont) : nullptr;
		SetBkMode(hdc, TRANSPARENT);
		SetTextColor(hdc, colors.text);
		RECT textRc = rcLabel;
		textRc.right = rcClient.right - NcScale(4);
		if (textRc.right < textRc.left) {
			textRc.right = textRc.left;
		}
		DrawTextW(hdc, text, -1, &textRc,
			DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
		if (oldFont != nullptr) {
			SelectObject(hdc, oldFont);
		}
	}
}

static LRESULT CALLBACK FileTreeWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	if (umsg == UiTheme_Message()) {
		if (hwndTree != nullptr) {
			TreeView_SetBkColor(hwndTree, UiTheme_Colors().surface);
			TreeView_SetTextColor(hwndTree, UiTheme_Colors().text);
			TreeApplyFont();
			InvalidateRect(hwndTree, nullptr, TRUE);
		}
		InvalidateRect(hwnd, nullptr, TRUE);
		return 0;
	}
	switch (umsg) {
	case WM_SIZE:
		if (hwndTree != nullptr) {
			const int pad = NcScale(8);
			const int w = std::max(0, static_cast<int>(LOWORD(lParam)) - pad * 2);
			MoveWindow(hwndTree, pad, 0, w, static_cast<int>(HIWORD(lParam)), TRUE);
		}
		return 0;

	case WM_ERASEBKGND: {
		RECT rc;
		GetClientRect(hwnd, &rc);
		const COLORREF bg = UiTheme_Colors().surface;
		const HBRUSH br = CreateSolidBrush(bg);
		FillRect(reinterpret_cast<HDC>(wParam), &rc, br);
		DeleteObject(br);
		return 1;
	}

	case WM_TIMER:
		if (wParam == IDT_FILETREE_REFRESH) {
			KillTimer(hwnd, IDT_FILETREE_REFRESH);
			TreeRefreshFromDisk();
		} else if (wParam == IDT_FILETREE_POLL) {
			if (IsWindowVisible(hwnd)
				&& (g_hwndMain == nullptr || !IsIconic(g_hwndMain))) {
				TreeRefreshFromDisk();
			}
		}
		return 0;

	case WM_APP_FILETREE_CHANGED:
		SetTimer(hwnd, IDT_FILETREE_REFRESH, 200, nullptr);
		return 0;

	case WM_DESTROY:
		KillTimer(hwnd, IDT_FILETREE_REFRESH);
		KillTimer(hwnd, IDT_FILETREE_POLL);
		TreeStopWatcher();
		if (g_treeBlankImages != nullptr) {
			ImageList_Destroy(g_treeBlankImages);
			g_treeBlankImages = nullptr;
		}
		if (g_treeFont != nullptr) {
			DeleteObject(g_treeFont);
			g_treeFont = nullptr;
		}
		return 0;

	case WM_NOTIFY: {
		const NMHDR *nmh = reinterpret_cast<const NMHDR *>(lParam);
		if (nmh != nullptr && nmh->hwndFrom == hwndTree) {
			const int code = static_cast<int>(nmh->code);
			if (code == static_cast<int>(NM_CUSTOMDRAW)) {
				NMTVCUSTOMDRAW *cd = reinterpret_cast<NMTVCUSTOMDRAW *>(lParam);
				if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) {
					return CDRF_NOTIFYITEMDRAW;
				}
				if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
					TreeDrawRow(cd);
					return CDRF_SKIPDEFAULT;
				}
				return CDRF_DODEFAULT;
			}			if (code == static_cast<int>(TVN_ITEMEXPANDINGW)) {
				const NMTREEVIEWW *nmtv = reinterpret_cast<const NMTREEVIEWW *>(lParam);
				if (nmtv->action == TVE_EXPAND) {
					// Always re-read the folder: it may have been modified while
					// collapsed, in which case cached children would be stale.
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
			} else if (code == static_cast<int>(TVN_BEGINDRAGW)) {
				const NMTREEVIEWW *nmtv = reinterpret_cast<const NMTREEVIEWW *>(lParam);
				TreeStartInternalDrag(nmtv->itemNew.hItem);
				return 0;
			} else if (code == static_cast<int>(NM_CLICK)) {
				TreeHandleLeftClick();
				return 0;
			} else if (code == static_cast<int>(NM_DBLCLK)) {
				TreeActivate(TreeView_GetSelection(hwndTree), false);
			} else if (code == static_cast<int>(NM_RETURN)) {
				TreeActivate(TreeView_GetSelection(hwndTree), true);
			} else if (code == static_cast<int>(NM_RCLICK)) {
				POINT pt;
				GetCursorPos(&pt);
				POINT cpt = pt;
				ScreenToClient(hwndTree, &cpt);
				TVHITTESTINFO ht;
				memset(&ht, 0, sizeof(ht));
				ht.pt = cpt;
				HTREEITEM hItem = TreeView_HitTest(hwndTree, &ht);
				if (hItem != nullptr) {
					std::wstring rightPath;
					if (TreeItemPath(hItem, rightPath) && !TreePathSelected(rightPath)) {
						g_treeSel.clear();
						g_treeSel.push_back(rightPath);
						g_treeAnchor = rightPath;
					}
					TreeView_SelectItem(hwndTree, hItem);
					TreeApplySelectionVisuals();
				}
				TreeShowContextMenu(pt.x, pt.y, hItem);
				return 0;
			}
		}
		return 0;
	}
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

void FileTreeCreate(HWND hwndMain) noexcept {
	g_hwndMain = hwndMain;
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
		WS_CHILD | WS_VISIBLE | TVS_SHOWSELALWAYS | TVS_FULLROWSELECT,
		0, 0, 0, 0, hwndTreeHost, nullptr, GetModuleHandleW(nullptr), nullptr);
	if (hwndTree != nullptr) {
		TreeView_SetExtendedStyle(hwndTree, TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);
		g_treeOldProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwndTree, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(TreeSubclassProc)));
		DragAcceptFiles(hwndTree, TRUE);
		TreeApplyFont();
	}

	DarkMode_InitTreeView(hwndTree);
	TreeView_SetBkColor(hwndTree, UiTheme_Colors().surface);
	TreeView_SetTextColor(hwndTree, UiTheme_Colors().text);

	SHFILEINFOW sfi;
	memset(&sfi, 0, sizeof(sfi));
	himlTree = reinterpret_cast<HIMAGELIST>(SHGetFileInfoW(L"C:\\", 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_SMALLICON));

	// Attach a fully masked (transparent) spacer image list of the shell icon size
	// so the tree reserves the icon column for both folders and files (labels
	// aligned) without drawing anything; icons/chevrons are painted in POSTPAINT.
	if (hwndTree != nullptr) {
		const int iw = TreeIconWidth();
		g_treeBlankImages = ImageList_Create(iw, iw, ILC_COLOR24 | ILC_MASK, 1, 1);
		if (g_treeBlankImages != nullptr) {
			HBITMAP mask = CreateBitmap(iw, iw, 1, 1, nullptr);
			if (mask != nullptr) {
				HDC mem = CreateCompatibleDC(nullptr);
				if (mem != nullptr) {
					const HGDIOBJ old = SelectObject(mem, mask);
					const RECT r = { 0, 0, iw, iw };
					FillRect(mem, &r, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
					SelectObject(mem, old);
					DeleteDC(mem);
				}
			}
			BITMAPINFO bi;
			memset(&bi, 0, sizeof(bi));
			bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
			bi.bmiHeader.biWidth = iw;
			bi.bmiHeader.biHeight = -iw;
			bi.bmiHeader.biPlanes = 1;
			bi.bmiHeader.biBitCount = 24;
			bi.bmiHeader.biCompression = BI_RGB;
			void *bits = nullptr;
			HBITMAP bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
			if (bmp != nullptr) {
				if (bits != nullptr) memset(bits, 0, static_cast<size_t>(iw) * iw * 3);
				ImageList_Add(g_treeBlankImages, bmp, mask);
				DeleteObject(bmp);
			}
			if (mask != nullptr) DeleteObject(mask);
			TreeView_SetImageList(hwndTree, g_treeBlankImages, TVSIL_NORMAL);
		}
	}

	PanelSetSlotContent(PanelSlot_Sidebar, hwndTreeHost);
	FileTreeSetRoot(WorkspaceGetFolder());
}

void FileTreeNewFileInWorkspace() noexcept {
	LPCWSTR folder = WorkspaceGetFolder();
	if (folder == nullptr || *folder == L'\0' || hwndTree == nullptr) return;
	TreeCmdNewFile(TVI_ROOT, folder);
}

void FileTreeFocus() noexcept {
	if (hwndTree != nullptr) {
		SetFocus(hwndTree);
	}
}
