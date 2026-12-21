// This file is part of Notepad4.
// See License.txt for details about distribution and modification.
//======================================================================
// QuickOpen.cpp - quick file open popup for the workspace (P4)
//
//  Ctrl+Alt+P opens a borderless popup with an edit box + list box.
//  Typing filters all files of the workspace by case-insensitive
//  subsequence match; Enter opens the selected file.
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
#include <cwctype>
#include "SciCall.h"
#include "config.h"
#include "Helpers.h"
#include "DarkMode.h"
#include "Notepad4.h"
#include "Workspace.h"
#include "QuickOpen.h"

#define QUICKOPEN_CLASS		L"NP4QuickOpen"
#define QO_EDIT_ID			1
#define QO_LIST_ID			2
#define QO_MAX_FILES		20000
#define QO_MAX_RESULTS		200

static HWND hwndQO;
static HWND hwndQOEdit;
static HWND hwndQOList;
static WNDPROC g_qoEditOldProc;
static HWND g_qoPrevFocus;
static std::vector<std::wstring> g_allFiles;
static std::vector<int> g_filtered;
static std::wstring g_workspace;

static LRESULT CALLBACK QOWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept;
static LRESULT CALLBACK QOEditProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept;

static bool QOIsIgnoredDir(const WCHAR *name) noexcept {
	static const WCHAR *const kIgnore[] = {
		L".git", L".vs", L".svn", L".idea", L".cache",
		L"node_modules", L"obj", L"bin", L"__pycache__",
	};
	for (const WCHAR *p : kIgnore) {
		if (_wcsicmp(name, p) == 0) return true;
	}
	return false;
}

static void QOScanDir(const std::wstring &dirAbs, const std::wstring &rel, int depth) noexcept {
	if (depth > 16 || g_allFiles.size() >= QO_MAX_FILES) return;
	std::wstring pattern = dirAbs;
	pattern += L"\\*";
	WIN32_FIND_DATAW fd;
	HANDLE hFind = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
	if (hFind == INVALID_HANDLE_VALUE) return;
	do {
		if (g_allFiles.size() >= QO_MAX_FILES) break;
		const std::wstring name(fd.cFileName);
		if (name == L"." || name == L"..") continue;
		const bool bDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
		std::wstring full = dirAbs;
		full += L'\\';
		full += name;
		std::wstring relPath = rel.empty() ? name : rel + L"\\" + name;
		if (bDir) {
			if (QOIsIgnoredDir(name.c_str())) continue;
			QOScanDir(full, relPath, depth + 1);
		} else {
			g_allFiles.push_back(relPath);
		}
	} while (FindNextFileW(hFind, &fd));
	FindClose(hFind);
}

static bool QOMatch(const std::wstring &path, const std::wstring &needle) noexcept {
	size_t j = 0;
	for (size_t i = 0; i < path.size() && j < needle.size(); i++) {
		if (towlower(path[i]) == towlower(needle[j])) j++;
	}
	return j == needle.size();
}

static int QOScore(const std::wstring &path, const std::wstring &needle) noexcept {
	int score = 0;
	int streak = 0;
	size_t j = 0;
	for (size_t i = 0; i < path.size() && j < needle.size(); i++) {
		if (towlower(path[i]) == towlower(needle[j])) {
			streak++;
			score += 10 + streak * 5;
			j++;
		} else {
			streak = 0;
		}
	}
	// prefer shorter paths and matches near the file name
	score -= static_cast<int>(path.size()) / 4;
	return score;
}

static void QOUpdateFilter() noexcept {
	if (hwndQOList == nullptr) return;
	g_filtered.clear();

	WCHAR needle[256];
	GetWindowTextW(hwndQOEdit, needle, COUNTOF(needle));
	const std::wstring needleStr(needle);

	if (needleStr.empty()) {
		const size_t n = std::min(g_allFiles.size(), static_cast<size_t>(QO_MAX_RESULTS));
		for (size_t i = 0; i < n; i++) g_filtered.push_back(static_cast<int>(i));
	} else {
		std::vector<std::pair<int, int>> scored;
		scored.reserve(256);
		for (size_t i = 0; i < g_allFiles.size(); i++) {
			if (QOMatch(g_allFiles[i], needleStr)) {
				scored.push_back({ QOScore(g_allFiles[i], needleStr), static_cast<int>(i) });
			}
		}
		std::sort(scored.begin(), scored.end(), [](const std::pair<int, int> &a, const std::pair<int, int> &b) {
			return a.first > b.first;
		});
		const size_t n = std::min(scored.size(), static_cast<size_t>(QO_MAX_RESULTS));
		g_filtered.reserve(n);
		for (size_t i = 0; i < n; i++) g_filtered.push_back(scored[i].second);
	}

	SendMessageW(hwndQOList, LB_RESETCONTENT, 0, 0);
	for (int idx : g_filtered) {
		SendMessageW(hwndQOList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(g_allFiles[idx].c_str()));
	}
	if (!g_filtered.empty()) {
		SendMessageW(hwndQOList, LB_SETCURSEL, 0, 0);
	}
}

static void QOOpenSelected() noexcept {
	if (hwndQOList == nullptr) return;
	const int sel = static_cast<int>(SendMessageW(hwndQOList, LB_GETCURSEL, 0, 0));
	if (sel < 0 || sel >= static_cast<int>(g_filtered.size())) {
		QuickOpenHide();
		return;
	}
	std::wstring full = g_workspace;
	full += L'\\';
	full += g_allFiles[g_filtered[sel]];
	QuickOpenHide();
	FileLoad(FileLoadFlag_Default, full.c_str());
}

static int QoScale(int v) noexcept {
	UINT dpi = g_uCurrentDPI ? g_uCurrentDPI : 96;
	return MulDiv(v, static_cast<int>(dpi), 96);
}

static void QOLayout(int w, int h) noexcept {
	const int editH = QoScale(30);
	MoveWindow(hwndQOEdit, 0, 0, w, editH, TRUE);
	MoveWindow(hwndQOList, 0, editH, w, h - editH, TRUE);
}

static LRESULT CALLBACK QOEditProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	if (umsg == WM_KEYDOWN) {
		switch (wParam) {
		case VK_ESCAPE:
			QuickOpenHide();
			return 0;
		case VK_RETURN:
			QOOpenSelected();
			return 0;
		case VK_DOWN: {
			const int sel = static_cast<int>(SendMessageW(hwndQOList, LB_GETCURSEL, 0, 0));
			const int n = static_cast<int>(SendMessageW(hwndQOList, LB_GETCOUNT, 0, 0));
			if (sel + 1 < n) {
				SendMessageW(hwndQOList, LB_SETCURSEL, sel + 1, 0);
			}
			return 0;
		}
		case VK_UP: {
			const int sel = static_cast<int>(SendMessageW(hwndQOList, LB_GETCURSEL, 0, 0));
			if (sel > 0) {
				SendMessageW(hwndQOList, LB_SETCURSEL, sel - 1, 0);
			}
			return 0;
		}
		default:
			break;
		}
	}
	return CallWindowProcW(g_qoEditOldProc, hwnd, umsg, wParam, lParam);
}

static LRESULT CALLBACK QOWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	switch (umsg) {
	case WM_SIZE:
		QOLayout(LOWORD(lParam), HIWORD(lParam));
		return 0;
	case WM_COMMAND: {
		const int id = LOWORD(wParam);
		const int code = HIWORD(wParam);
		if (id == QO_EDIT_ID && code == EN_CHANGE) {
			QOUpdateFilter();
			return 0;
		}
		if (id == QO_LIST_ID && code == LBN_DBLCLK) {
			QOOpenSelected();
			return 0;
		}
		break;
	}
	case WM_ACTIVATE:
		if (LOWORD(wParam) == WA_INACTIVE) {
			QuickOpenHide();
			return 0;
		}
		break;
	case WM_DESTROY:
		hwndQO = nullptr;
		hwndQOEdit = nullptr;
		hwndQOList = nullptr;
		return 0;
	default:
		break;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

static void QOCreate(HWND hwndMain) noexcept {
	(void)hwndMain;
	HINSTANCE hInst = GetModuleHandleW(nullptr);
	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = QOWndProc;
	wc.hInstance = hInst;
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpszClassName = QUICKOPEN_CLASS;
	wc.hbrBackground = nullptr;
	RegisterClassExW(&wc);

	hwndQO = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, QUICKOPEN_CLASS, UiText(L"Quick Open", L"快速打开"),
		WS_POPUP | WS_BORDER, 0, 0, 600, 360, hwndMain, nullptr, hInst, nullptr);

	const bool bDark = DarkMode_IsActive() != 0;
	hwndQOEdit = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, nullptr,
		WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
		0, 0, 0, 0, hwndQO, reinterpret_cast<HMENU>(static_cast<INT_PTR>(QO_EDIT_ID)), hInst, nullptr);
	hwndQOList = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTBOXW, nullptr,
		WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
		0, 0, 0, 0, hwndQO, reinterpret_cast<HMENU>(static_cast<INT_PTR>(QO_LIST_ID)), hInst, nullptr);

	HFONT hFont = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
	SendMessageW(hwndQOEdit, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);
	SendMessageW(hwndQOList, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);
	SendMessageW(hwndQOEdit, EM_SETCUEBANNER, TRUE,
		reinterpret_cast<LPARAM>(UiText(L"Type a file name... (Enter opens, Esc closes)", L"输入文件名...（回车打开，Esc 关闭）")));

	(void)bDark;
	g_qoEditOldProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwndQOEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(QOEditProc)));
}

bool QuickOpenIsOpen() noexcept {
	return hwndQO != nullptr && IsWindowVisible(hwndQO) != 0;
}

void QuickOpenHide() noexcept {
	if (hwndQO != nullptr && IsWindowVisible(hwndQO)) {
		ShowWindow(hwndQO, SW_HIDE);
	}
	if (g_qoPrevFocus != nullptr && IsWindow(g_qoPrevFocus)) {
		SetFocus(g_qoPrevFocus);
		g_qoPrevFocus = nullptr;
	}
}

void QuickOpenShow(HWND hwndMain) noexcept {
	if (QuickOpenIsOpen()) {
		QuickOpenHide();
		return;
	}
	LPCWSTR ws = WorkspaceGetFolder();
	if (ws == nullptr || *ws == L'\0') {
		return;
	}
	if (hwndQO == nullptr) {
		QOCreate(hwndMain);
	}
	g_workspace = ws;
	g_allFiles.clear();
	QOScanDir(g_workspace, L"", 0);

	g_qoPrevFocus = GetFocus();
	RECT rcMain;
	GetWindowRect(hwndMain, &rcMain);
	UINT dpi = g_uCurrentDPI ? g_uCurrentDPI : 96;
	const int w = MulDiv(620, static_cast<int>(dpi), 96);
	const int h = MulDiv(380, static_cast<int>(dpi), 96);
	int x = rcMain.left + ((rcMain.right - rcMain.left) - w) / 2;
	int y = rcMain.top + MulDiv(90, static_cast<int>(dpi), 96);
	SetWindowPos(hwndQO, HWND_TOPMOST, x, y, w, h, SWP_SHOWWINDOW);

	SetWindowTextW(hwndQOEdit, L"");
	QOUpdateFilter();

	SetForegroundWindow(hwndQO);
	SetFocus(hwndQOEdit);
}

bool QuickOpenEatsKey(const MSG *msg) noexcept {
	if (hwndQO == nullptr || !IsWindowVisible(hwndQO) || msg == nullptr) return false;
	if (msg->hwnd == hwndQO || msg->hwnd == hwndQOEdit || msg->hwnd == hwndQOList) {
		// Ctrl+F / F3 close the popup and reach the main-window find accelerators
		if (msg->message == WM_KEYDOWN) {
			const UINT vk = static_cast<UINT>(msg->wParam);
			const bool bCtrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
			const bool bAlt = (GetKeyState(VK_MENU) & 0x8000) != 0;
			if (!bAlt && ((bCtrl && vk == 'F') || vk == VK_F3)) {
				QuickOpenHide();
				return false;
			}
		}
		return true;
	}
	return false;
}
