// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Tabs.cpp - lightweight document tabs (P8)
//
// A tab bar is drawn above the editor. Each tab owns a Scintilla document
// plus a snapshot of the globals NotaCode keeps per document.
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>
#include <algorithm>
#include <vector>
#include "SciCall.h"
#include "config.h"
#include "Helpers.h"
#include "NotaUtil.h"
#include "DarkMode.h"
#include "NotaCode.h"
#include "Edit.h"
#include "Styles.h"
#include "Tabs.h"
#include "ImagePreview.h"
#include "MarkdownPreview.h"
#include "RecentView.h"
#include "Workspace.h"

#define TABBAR_CLASS_NAME	L"NP4TabBar"

extern HWND hwndMain;
extern HWND hwndEdit;

static const int kTabBarHeight = 26;		// px at 96 DPI
static const int kTabMinWidth = 90;
static const int kTabMaxWidth = 220;
static const int kTabPadding = 10;
static const int kTabCloseWidth = 18;

static HWND hwndTabBar;
static std::vector<TabDocState> g_tabs;
static std::vector<RECT> g_tabRects;
static RECT g_rcMdPreview = { 0, 0, 0, 0 };
static int g_active = -1;
static int g_tabScrollX = 0;
static bool g_bTabBarShown = true;
static HWND g_paneEdit[2] = { nullptr, nullptr };
static WNDPROC g_paneOldProc[2] = { nullptr, nullptr };
static int g_paneTab[2] = { -1, -1 };
static int g_activePane = 0;
static bool g_split = false;
static bool g_restoringWorkspace = false;
static bool g_sessionAutoSave = false;
static std::wstring g_lastAutoSaveKey;

static LRESULT CALLBACK TabBarWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept;
static void TabShowContextMenu(HWND hwnd, int index) noexcept;
static void TabsAutoSaveWorkspace() noexcept;

static bool TabsIsBlankTab(const TabDocState *st) noexcept {
	return st->file[0] == L'\0' && st->excerpt[0] == L'\0' && !st->modified;
}

static void TabsSyncActive() noexcept {
	if (g_active >= 0 && g_active < static_cast<int>(g_tabs.size())) {
		TabBridgeCapture(&g_tabs[g_active]);
		g_paneTab[g_activePane] = g_active;
	}
}

static void TabTitleOf(const TabDocState *st, WCHAR *pszTitle, int cchTitle) noexcept {
	LPCWSTR name = UiText(L"Untitled", L"未命名");
	if (st->file[0] != L'\0') {
		LPCWSTR base = PathFindFileNameW(st->file);
		name = (base != nullptr && *base != L'\0') ? base : st->file;
	}
	if (st->modified) {
		wsprintfW(pszTitle, L"*%s", name);
	} else {
		lstrcpynW(pszTitle, name, cchTitle);
	}
}

static void ComputeTabWidths(HDC hdc, std::vector<int> &widths, int &total) noexcept {
	widths.clear();
	widths.reserve(g_tabs.size());
	total = 0;
	const HGDIOBJ hOldFont = SelectObject(hdc, GetStockObject(DEFAULT_GUI_FONT));
	for (const TabDocState &tab : g_tabs) {
		WCHAR szTitle[128];
		TabTitleOf(&tab, szTitle, COUNTOF(szTitle));
		SIZE szText;
		GetTextExtentPoint32W(hdc, szTitle, lstrlenW(szTitle), &szText);
		int w = szText.cx + NcScale(kTabPadding * 2 + kTabCloseWidth);
		if (w < NcScale(kTabMinWidth)) w = NcScale(kTabMinWidth);
		if (w > NcScale(kTabMaxWidth)) w = NcScale(kTabMaxWidth);
		widths.push_back(w);
		total += w;
	}
	SelectObject(hdc, hOldFont);
}

static int TabsAvailableWidth() noexcept {
	if (hwndTabBar == nullptr) return 0;
	RECT rc;
	GetClientRect(hwndTabBar, &rc);
	LPCWSTR curFile = TabBridgeCurrentFile();
	const bool bMarkdown = curFile != nullptr && MarkdownPreviewIsMarkdownFile(curFile);
	const int avail = rc.right - (bMarkdown ? NcScale(74) : 0);
	return avail > 0 ? avail : 0;
}

static void TabsEnsureActiveVisible() noexcept {
	if (hwndTabBar == nullptr || g_active < 0 || g_active >= static_cast<int>(g_tabs.size())) return;
	HDC hdc = GetDC(hwndTabBar);
	if (hdc == nullptr) return;
	std::vector<int> widths;
	int total = 0;
	ComputeTabWidths(hdc, widths, total);
	ReleaseDC(hwndTabBar, hdc);
	const int avail = TabsAvailableWidth();
	if (avail <= 0 || widths.empty()) {
		g_tabScrollX = 0;
		return;
	}
	const int maxScroll = total > avail ? total - avail : 0;
	int activeLeft = 0;
	for (int i = 0; i < g_active && i < static_cast<int>(widths.size()); ++i) activeLeft += widths[i];
	const int activeRight = activeLeft + widths[g_active];
	int scroll = g_tabScrollX;
	if (activeLeft - scroll < 0) scroll = activeLeft;
	else if (activeRight - scroll > avail) scroll = activeRight - avail;
	if (scroll < 0) scroll = 0;
	if (scroll > maxScroll) scroll = maxScroll;
	if (scroll != g_tabScrollX) {
		g_tabScrollX = scroll;
		InvalidateRect(hwndTabBar, nullptr, FALSE);
	}
}

static void TabsScrollBy(int dx) noexcept {
	if (hwndTabBar == nullptr || g_tabs.empty()) return;
	HDC hdc = GetDC(hwndTabBar);
	if (hdc == nullptr) return;
	std::vector<int> widths;
	int total = 0;
	ComputeTabWidths(hdc, widths, total);
	ReleaseDC(hwndTabBar, hdc);
	const int avail = TabsAvailableWidth();
	const int maxScroll = total > avail ? total - avail : 0;
	int next = g_tabScrollX + dx;
	if (next < 0) next = 0;
	if (next > maxScroll) next = maxScroll;
	if (next != g_tabScrollX) {
		g_tabScrollX = next;
		InvalidateRect(hwndTabBar, nullptr, TRUE);
	}
}
static void TabsActivatePane(int pane) noexcept {
	if (!g_split || pane == g_activePane || pane < 0 || pane > 1) return;
	if (g_paneEdit[pane] == nullptr) return;
	if (g_active >= 0 && g_active < static_cast<int>(g_tabs.size())) {
		TabBridgeCapture(&g_tabs[g_active]);
		g_paneTab[g_activePane] = g_active;
	}
	g_activePane = pane;
	hwndEdit = g_paneEdit[pane];
	InitScintillaHandle(hwndEdit);
	g_active = g_paneTab[pane];
	if (g_active < 0 || g_active >= static_cast<int>(g_tabs.size())) g_active = 0;
	if (!g_tabs.empty()) TabBridgeActivate(&g_tabs[g_active]);
	TabsRefresh();
	TabsEnsureActiveVisible();
	if (hwndMain != nullptr) SendWMSize(hwndMain);
}

static LRESULT CALLBACK PaneEditProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	const int pane = (g_paneEdit[1] != nullptr && hwnd == g_paneEdit[1]) ? 1 : 0;
	if (umsg == WM_SETFOCUS && g_split) {
		TabsActivatePane(pane);
	}
	if (g_paneOldProc[pane] != nullptr) {
		return CallWindowProcW(g_paneOldProc[pane], hwnd, umsg, wParam, lParam);
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}
static void TabsRegisterClass() noexcept {
	static bool bRegistered = false;
	if (bRegistered) {
		return;
	}
	WNDCLASSEXW wc;
	ZeroMemory(&wc, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpfnWndProc = TabBarWndProc;
	wc.lpszClassName = TABBAR_CLASS_NAME;
	RegisterClassExW(&wc);
	bRegistered = true;
}

// Create a blank tab: new Scintilla document + fresh globals.
static bool TabsCreateBlankTab() noexcept {
	HANDLE hDoc = reinterpret_cast<HANDLE>(SendMessageW(hwndEdit, SCI_CREATEDOCUMENT, 0, SC_DOCUMENTOPTION_DEFAULT));
	if (hDoc == nullptr) {
		return false;
	}
	// SetDocPointer() adds a reference, the creator reference stays with the tab.
	SciCall_SetDocPointer(hDoc);
	TabBridgeResetToNew();

	TabDocState st;
	ZeroMemory(&st, sizeof(st));
	TabBridgeCapture(&st);
	g_tabs.push_back(st);
	g_active = static_cast<int>(g_tabs.size()) - 1;
	g_paneTab[g_activePane] = g_active;
	TabsRefresh();
	TabsEnsureActiveVisible();
	return true;
}

static void TabsSwitchTo(int index) noexcept {
	if (index < 0 || index >= static_cast<int>(g_tabs.size()) || index == g_active) {
		return;
	}
	if (g_active >= 0) {
		TabBridgeCapture(&g_tabs[g_active]);
	}
	g_active = index;
	g_paneTab[g_activePane] = g_active;
	TabBridgeActivate(&g_tabs[g_active]);
	TabsRefresh();
	TabsEnsureActiveVisible();
}

static bool TabsCloseAt(int index) noexcept {
	if (index < 0 || index >= static_cast<int>(g_tabs.size())) {
		return false;
	}
	if (index != g_active) {
		TabsSwitchTo(index);
	}
	return TabsCloseCurrent();
}

static int TabHitTest(int x, bool *pbClose) noexcept {
	if (pbClose != nullptr) {
		*pbClose = false;
	}
	const int closeWidth = NcScale(kTabCloseWidth);
	for (size_t i = 0; i < g_tabRects.size(); i++) {
		const RECT &r = g_tabRects[i];
		if (r.right <= r.left) continue;
		if (x >= r.left && x < r.right) {
			if (pbClose != nullptr && x >= r.right - closeWidth) {
				*pbClose = true;
			}
			return static_cast<int>(i);
		}
	}
	return -1;
}

static LRESULT CALLBACK TabBarWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	switch (umsg) {
	case WM_ERASEBKGND:
		return 1;

	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC hdc = BeginPaint(hwnd, &ps);
		RECT rcClient;
		GetClientRect(hwnd, &rcClient);

		TabsSyncActive();

		const bool bDark = DarkMode_IsActive() != 0;
		const COLORREF crBack = bDark ? RGB(45, 45, 48) : RGB(236, 236, 236);
		const COLORREF crActiveBack = bDark ? RGB(30, 30, 30) : RGB(255, 255, 255);
		const COLORREF crText = bDark ? RGB(225, 225, 225) : RGB(30, 30, 30);
		const COLORREF crInactiveText = bDark ? RGB(140, 140, 140) : RGB(110, 110, 110);
		const COLORREF crLine = bDark ? RGB(63, 63, 70) : RGB(200, 200, 200);

		const HBRUSH hbrBack = CreateSolidBrush(crBack);
		FillRect(hdc, &rcClient, hbrBack);
		DeleteObject(hbrBack);

		const HGDIOBJ hOldFont = SelectObject(hdc, GetStockObject(DEFAULT_GUI_FONT));
		SetBkMode(hdc, TRANSPARENT);

		LPCWSTR curFile = TabBridgeCurrentFile();
		const bool bMarkdown = curFile != nullptr && MarkdownPreviewIsMarkdownFile(curFile);
		const int barRight = rcClient.right - (bMarkdown ? NcScale(74) : 0);
		const int availWidth = barRight > 0 ? barRight : 0;
		const int tabH = rcClient.bottom;
		std::vector<int> tabWidths;
		int totalTabWidth = 0;
		ComputeTabWidths(hdc, tabWidths, totalTabWidth);
		const int maxScroll = totalTabWidth > availWidth ? totalTabWidth - availWidth : 0;
		if (g_tabScrollX > maxScroll) g_tabScrollX = maxScroll;
		if (g_tabScrollX < 0) g_tabScrollX = 0;
		g_tabRects.assign(g_tabs.size(), RECT{ 0, 0, 0, 0 });
		const int savedDc = SaveDC(hdc);
		IntersectClipRect(hdc, 0, 0, availWidth, rcClient.bottom);
		int x = -g_tabScrollX;
		for (size_t i = 0; i < g_tabs.size(); i++) {
			WCHAR szTitle[128];
			TabTitleOf(&g_tabs[i], szTitle, COUNTOF(szTitle));
			const int w = i < tabWidths.size() ? tabWidths[i] : 0;
			const int left = x;
			const int right = x + w;
			x = right;
			if (w <= 0 || right <= 0 || left >= availWidth) continue;
			RECT rcTab = { left, 0, right, tabH };
			g_tabRects[i] = rcTab;
			const bool bActive = (static_cast<int>(i) == g_active);

			const HBRUSH hbr = CreateSolidBrush(bActive ? crActiveBack : crBack);
			FillRect(hdc, &rcTab, hbr);
			DeleteObject(hbr);

			SetTextColor(hdc, bActive ? crText : crInactiveText);
			RECT rcText = rcTab;
			rcText.left += NcScale(kTabPadding);
			rcText.right -= NcScale(kTabCloseWidth);
			DrawTextW(hdc, szTitle, -1, &rcText, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

			RECT rcClose = rcTab;
			rcClose.left = rcTab.right - NcScale(kTabCloseWidth);
			DrawTextW(hdc, L"\x00D7", 1, &rcClose, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		}
		RestoreDC(hdc, savedDc);

		// Markdown preview toggle button (only for Markdown documents)
		g_rcMdPreview = { 0, 0, 0, 0 };
		if (bMarkdown) {
			const bool bOn = MarkdownPreviewIsOn();
			RECT r = { rcClient.right - NcScale(68), NcScale(4), rcClient.right - NcScale(6), rcClient.bottom - NcScale(5) };
			if (r.bottom > r.top) {
				const HBRUSH hbrBtn = CreateSolidBrush(bOn ? RGB(0, 122, 204) : (bDark ? RGB(62, 62, 68) : RGB(226, 226, 230)));
				const HPEN penBtn = CreatePen(PS_SOLID, 1, crLine);
				const HGDIOBJ oldBr = SelectObject(hdc, hbrBtn);
				const HGDIOBJ oldPen = SelectObject(hdc, penBtn);
				RoundRect(hdc, r.left, r.top, r.right, r.bottom, NcScale(6), NcScale(6));
				SelectObject(hdc, oldBr);
				SelectObject(hdc, oldPen);
				DeleteObject(hbrBtn);
				DeleteObject(penBtn);
				SetTextColor(hdc, bOn ? RGB(255, 255, 255) : crText);
				DrawTextW(hdc, UiText(L"Preview", L"预览"), -1, &r,
					DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
				g_rcMdPreview = r;
			}
		}

		// bottom border line
		RECT rcBottom = { 0, rcClient.bottom - 1, rcClient.right, rcClient.bottom };
		const HBRUSH hbrLine = CreateSolidBrush(crLine);
		FillRect(hdc, &rcBottom, hbrLine);
		DeleteObject(hbrLine);

		SelectObject(hdc, hOldFont);
		EndPaint(hwnd, &ps);
		return 0;
	}

	case WM_MOUSEWHEEL:
		TabsScrollBy(-(GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA) * NcScale(90));
		return 0;

	case WM_MOUSEHWHEEL:
		TabsScrollBy((GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA) * NcScale(90));
		return 0;

	case WM_LBUTTONDOWN: {
		const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (g_rcMdPreview.right > g_rcMdPreview.left && PtInRect(&g_rcMdPreview, pt)) {
			MarkdownPreviewToggle();
			TabsRefresh();
			return 0;
		}
		const int x = pt.x;
		bool bClose = false;
		const int index = TabHitTest(x, &bClose);
		if (index >= 0) {
			if (bClose) {
				TabsCloseAt(index);
			} else {
				TabsSwitchTo(index);
			}
			ImagePreviewFocus();
		}
		return 0;
	}

	case WM_MBUTTONDOWN: {
		const int x = GET_X_LPARAM(lParam);
		const int index = TabHitTest(x, nullptr);
		if (index >= 0) {
			TabsCloseAt(index);
			ImagePreviewFocus();
		}
		return 0;
	}

	case WM_RBUTTONUP: {
		const int x = GET_X_LPARAM(lParam);
		int index = TabHitTest(x, nullptr);
		if (index < 0) index = g_active;
		if (index >= 0) TabShowContextMenu(hwnd, index);
		return 0;
	}

	default:
		break;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

bool TabsIsEnabled() noexcept {
	return hwndTabBar != nullptr;
}

int TabsCount() noexcept {
	return static_cast<int>(g_tabs.size());
}

void TabsInit(HWND hwndParent) noexcept {
	if (hwndTabBar != nullptr) {
		return;
	}
	TabsRegisterClass();
	hwndTabBar = CreateWindowExW(0, TABBAR_CLASS_NAME, nullptr,
		WS_CHILD | WS_CLIPSIBLINGS | (g_bTabBarShown ? WS_VISIBLE : 0),
		0, 0, 0, 0, hwndParent,
		reinterpret_cast<HMENU>(static_cast<INT_PTR>(0x7A20)),
		GetModuleHandleW(nullptr), nullptr);
	if (hwndTabBar == nullptr) {
		return;
	}

	// the first tab takes the document created by EditCreate()
	TabDocState st;
	ZeroMemory(&st, sizeof(st));
	TabBridgeCapture(&st);
	// own a reference so the document survives when the tab is not active
	SendMessageW(hwndEdit, SCI_ADDREFDOCUMENT, 0, reinterpret_cast<LPARAM>(st.doc));
	g_tabs.push_back(st);
	g_active = 0;
	ShowWindow(hwndTabBar, SW_HIDE);
	g_paneEdit[0] = hwndEdit;
	if (hwndEdit != nullptr && g_paneOldProc[0] == nullptr) {
		g_paneOldProc[0] = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwndEdit, GWLP_WNDPROC,
			reinterpret_cast<LONG_PTR>(PaneEditProc)));
	}
}

bool TabsIsShown() noexcept {
	return g_bTabBarShown;
}

void TabsSetShown(bool bShow) noexcept {
	g_bTabBarShown = bShow;
	if (hwndTabBar != nullptr) {
		ShowWindow(hwndTabBar, bShow ? SW_SHOWNA : SW_HIDE);
		if (hwndMain != nullptr) {
			SendWMSize(hwndMain);
		}
	}
}

static bool TabsOnlyBlankActive() noexcept {
	return g_tabs.size() == 1 && g_active == 0 && TabsIsBlankTab(&g_tabs[0]) && WelcomeViewIsVisible();
}

int TabsBarHeight() noexcept {
	TabsSyncActive();
	return (g_bTabBarShown && hwndTabBar != nullptr && !TabsOnlyBlankActive()) ? NcScale(kTabBarHeight) : 0;
}

void TabsBarLayout(int x, int y, int cx) noexcept {
	if (hwndTabBar != nullptr) {
		const int h = TabsBarHeight();
		SetWindowPos(hwndTabBar, nullptr, x, y, (cx > 0) ? cx : 0, h, SWP_NOZORDER | SWP_NOACTIVATE);
		if (h > 0) TabsEnsureActiveVisible();
	}
}

void TabsRefresh() noexcept {
	if (hwndTabBar == nullptr) return;
	TabsSyncActive();
	const bool shouldShow = g_bTabBarShown && !TabsOnlyBlankActive();
	if ((IsWindowVisible(hwndTabBar) != FALSE) != shouldShow) {
		ShowWindow(hwndTabBar, shouldShow ? SW_SHOWNA : SW_HIDE);
		if (hwndMain != nullptr) SendWMSize(hwndMain);
	}
	InvalidateRect(hwndTabBar, nullptr, TRUE);
	TabsAutoSaveWorkspace();
}

void TabsBeforeNewDocument() noexcept {
	if (!TabsIsEnabled()) {
		return;
	}
	TabsSyncActive();
	if (g_active >= 0 && TabsIsBlankTab(&g_tabs[g_active])) {
		return;	// reuse the blank tab
	}
	TabsCreateBlankTab();
}

bool TabsBeforeOpenFile(LPCWSTR path) noexcept {
	if (!TabsIsEnabled() || path == nullptr || *path == L'\0') {
		return false;
	}
	TabsSyncActive();
	for (int i = 0; i < static_cast<int>(g_tabs.size()); i++) {
		if (g_tabs[i].file[0] != L'\0' && _wcsicmp(g_tabs[i].file, path) == 0) {
			TabsSwitchTo(i);
			return true;	// already open, just activate it
		}
	}
	if (g_active >= 0 && TabsIsBlankTab(&g_tabs[g_active])) {
		return false;	// reuse the blank tab
	}
	TabsCreateBlankTab();
	return false;
}

static bool TabsCloseCurrentInternal(bool skipSavePrompt) noexcept {
	if (!TabsIsEnabled() || g_active < 0 || g_active >= static_cast<int>(g_tabs.size())) {
		return false;
	}
	TabsSyncActive();
	if (!skipSavePrompt && g_tabs[g_active].modified) {
		if (!FileSave(FileSaveFlag_Ask)) {
			return false;	// cancelled by the user
		}
		TabsSyncActive();
	}

	HANDLE hDoc = g_tabs[g_active].doc;
	const int oldActive = g_active;
	const int otherPane = 1 - g_activePane;
	const bool hadSplit = g_split && g_paneEdit[otherPane] != nullptr;
	const int otherTab = hadSplit ? g_paneTab[otherPane] : -1;
	const bool otherShowedClosed = hadSplit && otherTab == oldActive;
	g_tabs.erase(g_tabs.begin() + g_active);

	if (g_tabs.empty()) {
		g_active = -1;
		TabsCreateBlankTab();
	} else {
		int next = oldActive;
		if (next >= static_cast<int>(g_tabs.size())) {
			next = static_cast<int>(g_tabs.size()) - 1;
		}
		g_active = next;
		g_paneTab[g_activePane] = g_active;
		TabBridgeActivate(&g_tabs[g_active]);
	}
	if (hadSplit) {
		if (otherShowedClosed) {
			int replacement = oldActive;
			if (replacement >= static_cast<int>(g_tabs.size())) {
				replacement = static_cast<int>(g_tabs.size()) - 1;
			}
			if (replacement < 0) replacement = 0;
			g_paneTab[otherPane] = replacement;
			SendMessageW(g_paneEdit[otherPane], SCI_SETDOCPOINTER, 0, reinterpret_cast<LPARAM>(g_tabs[replacement].doc));
		} else if (otherTab > oldActive) {
			g_paneTab[otherPane] = otherTab - 1;
		}
	}
	SciCall_ReleaseDocument(hDoc);
	TabsRefresh();
	TabsEnsureActiveVisible();
	return true;
}

bool TabsCloseCurrent() noexcept {
	return TabsCloseCurrentInternal(false);
}

void TabsFileDeleted(LPCWSTR path) noexcept {
	if (!TabsIsEnabled() || path == nullptr || *path == L'\0') return;
	TabsSyncActive();
	const LPCWSTR curFile = TabBridgeCurrentFile();
	const std::wstring originalPath = curFile != nullptr ? std::wstring(curFile) : std::wstring();
	for (int guard = 0; guard < 1024; ++guard) {
		TabsSyncActive();
		int match = -1;
		for (int i = 0; i < static_cast<int>(g_tabs.size()); ++i) {
			if (g_tabs[static_cast<size_t>(i)].file[0] != L'\0'
				&& _wcsicmp(g_tabs[static_cast<size_t>(i)].file, path) == 0) {
				match = i;
				break;
			}
		}
		if (match < 0) break;
		if (match != g_active) TabsSwitchTo(match);
		TabsCloseCurrentInternal(true);
	}
	if (originalPath.empty()) {
		for (int i = 0; i < static_cast<int>(g_tabs.size()); ++i) {
			if (TabsIsBlankTab(&g_tabs[static_cast<size_t>(i)])) {
				if (i != g_active) TabsSwitchTo(i);
				break;
			}
		}
	} else if (_wcsicmp(originalPath.c_str(), path) != 0) {
		for (int i = 0; i < static_cast<int>(g_tabs.size()); ++i) {
			if (g_tabs[static_cast<size_t>(i)].file[0] != L'\0'
				&& _wcsicmp(g_tabs[static_cast<size_t>(i)].file, originalPath.c_str()) == 0) {
				if (i != g_active) TabsSwitchTo(i);
				break;
			}
		}
	}
}

enum {
	TabCtx_Close = 1,
	TabCtx_CloseOthers,
	TabCtx_CloseRight,
	TabCtx_CloseLeft,
	TabCtx_CloseAll,
	TabCtx_ToggleSplit,
	TabCtx_OpenRight,
};

static void TabsCloseMany(int anchor, int mode) noexcept {
	if (anchor < 0 || anchor >= static_cast<int>(g_tabs.size())) return;
	const HANDLE protect = (mode == TabCtx_CloseOthers) ? g_tabs[anchor].doc : nullptr;
	for (int i = static_cast<int>(g_tabs.size()) - 1; i >= 0; --i) {
		if (i >= static_cast<int>(g_tabs.size())) continue;
		if (protect != nullptr && g_tabs[i].doc == protect) continue;
		bool kill = false;
		switch (mode) {
		case TabCtx_Close: kill = (i == anchor); break;
		case TabCtx_CloseOthers: kill = true; break;
		case TabCtx_CloseRight: kill = (i > anchor); break;
		case TabCtx_CloseLeft: kill = (i < anchor); break;
		case TabCtx_CloseAll: kill = true; break;
		default: break;
		}
		if (!kill) continue;
		if (!TabsCloseAt(i)) return;	// save prompt cancelled: stop
	}
}

static void TabShowContextMenu(HWND hwnd, int index) noexcept {
	HMENU menu = CreatePopupMenu();
	if (menu == nullptr) return;
	const int count = static_cast<int>(g_tabs.size());
	AppendMenuW(menu, MF_STRING, TabCtx_Close, UiText(L"Close", L"关闭"));
	AppendMenuW(menu, MF_STRING | (count > 1 ? 0 : MF_GRAYED), TabCtx_CloseOthers,
		UiText(L"Close Others", L"关闭其他标签"));
	AppendMenuW(menu, MF_STRING | (index + 1 < count ? 0 : MF_GRAYED), TabCtx_CloseRight,
		UiText(L"Close to the Right", L"关闭右侧标签"));
	AppendMenuW(menu, MF_STRING | (index > 0 ? 0 : MF_GRAYED), TabCtx_CloseLeft,
		UiText(L"Close to the Left", L"关闭左侧标签"));
	AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
	if (TabsIsSplit()) {
		AppendMenuW(menu, MF_STRING, TabCtx_OpenRight, UiText(L"Open in Right Pane", L"\u5728\u53f3\u4fa7\u7a97\u683c\u6253\u5f00"));
		AppendMenuW(menu, MF_STRING, TabCtx_ToggleSplit, UiText(L"Unsplit Editor", L"\u53d6\u6d88\u5206\u5217"));
	} else {
		AppendMenuW(menu, MF_STRING, TabCtx_ToggleSplit, UiText(L"Split Editor Right", L"\u5411\u53f3\u5206\u5217"));
	}
	AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
	AppendMenuW(menu, MF_STRING, TabCtx_CloseAll, UiText(L"Close All", L"全部关闭"));
	POINT pt;
	GetCursorPos(&pt);
	const int cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, hwnd, nullptr);
	DestroyMenu(menu);
	if (cmd == TabCtx_ToggleSplit) {
		if (TabsIsSplit()) {
			TabsToggleSplit();
		} else {
			TabsSplitWithTab(index);
		}
		if (hwndEdit != nullptr) SetFocus(hwndEdit);
		return;
	}
	if (cmd == TabCtx_OpenRight) {
		TabsSplitWithTab(index);
		if (hwndEdit != nullptr) SetFocus(hwndEdit);
		return;
	}
	if (cmd >= TabCtx_Close && cmd <= TabCtx_CloseAll) {
		TabsCloseMany(index, cmd);
		TabsRefresh();
		ImagePreviewFocus();
	}
}

void TabsNext() noexcept {
	if (g_tabs.size() < 2) {
		return;
	}
	TabsSyncActive();
	TabsSwitchTo((g_active + 1) % static_cast<int>(g_tabs.size()));
}

void TabsPrev() noexcept {
	if (g_tabs.size() < 2) {
		return;
	}
	TabsSyncActive();
	int next = g_active - 1;
	if (next < 0) {
		next = static_cast<int>(g_tabs.size()) - 1;
	}
	TabsSwitchTo(next);
}

int TabsGetOpenDocs(TabOpenDoc *out, int maxCount) noexcept {
	if (out == nullptr || maxCount <= 0 || !TabsIsEnabled()) {
		return 0;
	}
	TabsSyncActive();
	int n = 0;
	auto add = [&](int i) {
		if (n >= maxCount || i < 0 || i >= static_cast<int>(g_tabs.size())) {
			return;
		}
		out[n].doc = g_tabs[i].doc;
		lstrcpynW(out[n].file, g_tabs[i].file, COUNTOF(out[n].file));
		out[n].active = (i == g_active);
		n++;
	};
	add(g_active);
	for (int i = 0; i < static_cast<int>(g_tabs.size()); i++) {
		if (i != g_active) {
			add(i);
		}
	}
	return n;
}

bool TabsActivateDoc(HANDLE doc) noexcept {
	if (!TabsIsEnabled() || doc == nullptr) {
		return false;
	}
	TabsSyncActive();
	for (int i = 0; i < static_cast<int>(g_tabs.size()); i++) {
		if (g_tabs[i].doc == doc) {
			if (i != g_active) {
				TabsSwitchTo(i);
			}
			return true;
		}
	}
	return false;
}

bool TabsSaveAllOnExit() noexcept {
	if (!TabsIsEnabled() || g_tabs.empty()) {
		return true;
	}
	TabsSyncActive();
	const int original = g_active;
	for (int i = 0; i < static_cast<int>(g_tabs.size()); i++) {
		if (!g_tabs[i].modified) {
			continue;
		}
		if (i != g_active) {
			TabsSwitchTo(i);
		}
		if (!FileSave(FileSaveFlag_Ask)) {
			if (g_active != original) {
				TabsSwitchTo(original);
			}
			return false;
		}
	}
	if (g_active != original) {
		TabsSwitchTo(original);
	}
	return true;
}
void TabsToggleSplit() noexcept {
	if (!TabsIsEnabled() || hwndMain == nullptr) return;
	if (g_split) {
		TabsSyncActive();
		g_paneTab[g_activePane] = g_active;
		if (g_activePane != 0) {
			hwndEdit = g_paneEdit[0];
			InitScintillaHandle(hwndEdit);
			g_activePane = 0;
			g_active = g_paneTab[0];
			if (g_active < 0 || g_active >= static_cast<int>(g_tabs.size())) g_active = 0;
			if (!g_tabs.empty()) TabBridgeActivate(&g_tabs[g_active]);
		}
		g_split = false;
		if (g_paneEdit[1] != nullptr) {
			if (g_paneOldProc[1] != nullptr) {
				SetWindowLongPtrW(g_paneEdit[1], GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_paneOldProc[1]));
			}
			DestroyWindow(g_paneEdit[1]);
			g_paneEdit[1] = nullptr;
			g_paneOldProc[1] = nullptr;
		}
		g_paneTab[1] = -1;
		TabsRefresh();
		TabsEnsureActiveVisible();
		SendWMSize(hwndMain);
		return;
	}

	TabsSyncActive();
	const int currentTab = g_active;
	const HWND left = g_paneEdit[0] != nullptr ? g_paneEdit[0] : hwndEdit;
	if (left == nullptr || currentTab < 0 || currentTab >= static_cast<int>(g_tabs.size())) return;
	g_paneEdit[0] = left;

	EditCreate(hwndMain);
	HWND right = hwndEdit;
	if (right == nullptr || right == left) return;
	g_paneEdit[1] = right;

	hwndEdit = right;
	InitScintillaHandle(right);
	TabBridgeActivate(&g_tabs[currentTab]);

	hwndEdit = left;
	InitScintillaHandle(left);
	g_active = currentTab;
	TabBridgeActivate(&g_tabs[g_active]);

	if (g_paneOldProc[0] == nullptr) {
		g_paneOldProc[0] = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(left, GWLP_WNDPROC,
			reinterpret_cast<LONG_PTR>(PaneEditProc)));
	}
	g_paneOldProc[1] = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(right, GWLP_WNDPROC,
		reinterpret_cast<LONG_PTR>(PaneEditProc)));

	g_split = true;
	g_activePane = 0;
	g_paneTab[0] = currentTab;
	g_paneTab[1] = currentTab;
	TabsRefresh();
	TabsEnsureActiveVisible();
	SendWMSize(hwndMain);
}

void TabsSplitWithTab(int index) noexcept {
	if (!TabsIsEnabled() || hwndMain == nullptr) return;
	if (!g_split) {
		TabsToggleSplit();
		if (g_split && index >= 0 && index < static_cast<int>(g_tabs.size())) {
			g_paneTab[1] = index;
			if (g_paneEdit[1] != nullptr) {
				SendMessageW(g_paneEdit[1], SCI_SETDOCPOINTER, 0, reinterpret_cast<LPARAM>(g_tabs[index].doc));
			}
		}
		TabsRefresh();
		return;
	}
	if (index < 0 || index >= static_cast<int>(g_tabs.size())) return;
	if (g_activePane == 1) {
		TabsSwitchTo(index);
	} else if (g_paneEdit[1] != nullptr) {
		TabsSyncActive();
		g_paneTab[1] = index;
		SendMessageW(g_paneEdit[1], SCI_SETDOCPOINTER, 0, reinterpret_cast<LPARAM>(g_tabs[index].doc));
		TabsRefresh();
	}
}

bool TabsIsSplit() noexcept {
	return g_split;
}

void TabsLayoutEditors(int x, int y, int cx, int cy,
	int *activeX, int *activeY, int *activeCX, int *activeCY) noexcept {
	int ax = x, ay = y, acx = cx, acy = cy;
	if (hwndEdit != nullptr) {
		if (!g_split || g_paneEdit[0] == nullptr || g_paneEdit[1] == nullptr) {
			SetWindowPos(hwndEdit, nullptr, x, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE);
		} else {
			const int gap = NcScale(6);
			int leftW = (cx - gap) / 2;
			if (leftW < 1) leftW = 0;
			const int rightX = x + leftW + gap;
			int rightW = cx - leftW - gap;
			if (rightW < 0) rightW = 0;
			SetWindowPos(g_paneEdit[0], nullptr, x, y, leftW, cy, SWP_NOZORDER | SWP_NOACTIVATE);
			SetWindowPos(g_paneEdit[1], nullptr, rightX, y, rightW, cy, SWP_NOZORDER | SWP_NOACTIVATE);
			if (g_activePane == 1) {
				ax = rightX;
				acx = rightW;
			} else {
				ax = x;
				acx = leftW;
			}
		}
	}
	if (activeX != nullptr) *activeX = ax;
	if (activeY != nullptr) *activeY = ay;
	if (activeCX != nullptr) *activeCX = acx;
	if (activeCY != nullptr) *activeCY = acy;
}

//----------------------------------------------------------------------
// per-workspace open-file session
//----------------------------------------------------------------------

static const int kMaxWorkspaceTabs = 64;
static const int kMaxWorkspaceSessions = 12;	// match the recent projects list size

static std::wstring WorkspaceSessionSection(LPCWSTR workspace) noexcept {
	std::wstring norm = (workspace != nullptr) ? workspace : L"";
	while (norm.size() > 3 && (norm.back() == L'\\' || norm.back() == L'/')) norm.pop_back();
	for (WCHAR &c : norm) {
		if (c >= L'A' && c <= L'Z') c = static_cast<WCHAR>(c - L'A' + L'a');
		if (c == L'/') c = L'\\';
	}
	unsigned long long hash = 1469598103934665603ULL;
	const unsigned char *bytes = reinterpret_cast<const unsigned char *>(norm.data());
	for (size_t i = 0; i < norm.size() * sizeof(WCHAR); ++i) {
		hash ^= bytes[i];
		hash *= 1099511628211ULL;
	}
	WCHAR key[32];
	swprintf_s(key, COUNTOF(key), L"ws_%08x%08x",
		static_cast<unsigned>(hash >> 32), static_cast<unsigned>(hash & 0xffffffffULL));
	return key;
}

static unsigned long long TabsWorkspaceSessionUsed(const std::wstring &section, const std::wstring &cfg) noexcept {
	WCHAR buf[32];
	buf[0] = L'\0';
	GetPrivateProfileStringW(section.c_str(), L"used", L"", buf, COUNTOF(buf), cfg.c_str());
	unsigned long long v = 0;
	for (const WCHAR *p = buf; *p != L'\0'; ++p) {
		if (*p >= L'0' && *p <= L'9') {
			v = v * 10ULL + static_cast<unsigned long long>(*p - L'0');
		}
	}
	return v;
}

static void TabsPruneWorkspaceSessions(const std::wstring &keepSection, const std::wstring &cfg) noexcept {
	struct SessionEntry {
		std::wstring section;
		unsigned long long used;
	};
	std::vector<SessionEntry> others;
	std::vector<WCHAR> names(262144, L'\0');
	const DWORD len = GetPrivateProfileSectionNamesW(names.data(), static_cast<DWORD>(names.size()), cfg.c_str());
	if (len == 0) return;
	const WCHAR *p = names.data();
	while (*p != L'\0') {
		std::wstring name = p;
		p += lstrlenW(p) + 1;
		if (_wcsicmp(name.c_str(), keepSection.c_str()) == 0) continue;
		others.push_back({ name, TabsWorkspaceSessionUsed(name, cfg) });
	}
	if (static_cast<int>(others.size()) <= kMaxWorkspaceSessions - 1) return;
	std::sort(others.begin(), others.end(), [](const SessionEntry &a, const SessionEntry &b) {
		return a.used > b.used;
	});
	for (size_t i = kMaxWorkspaceSessions - 1; i < others.size(); ++i) {
		WritePrivateProfileStringW(others[i].section.c_str(), nullptr, nullptr, cfg.c_str());
	}
}

static void TabsSaveWorkspaceStateInternal(LPCWSTR workspace) noexcept {
	if (!TabsIsEnabled() || workspace == nullptr || *workspace == L'\0') return;
	TabsSyncActive();
	const std::wstring cfg = NotaLocalDataPath(L"workspace_sessions.ini", false);
	if (cfg.empty()) return;
	const std::wstring section = WorkspaceSessionSection(workspace);
	WCHAR key[32];
	for (int i = 0; i < kMaxWorkspaceTabs; ++i) {
		swprintf_s(key, COUNTOF(key), L"file%d", i);
		WritePrivateProfileStringW(section.c_str(), key, nullptr, cfg.c_str());
	}
	int count = 0;
	int active = -1;
	for (int i = 0; i < static_cast<int>(g_tabs.size()) && count < kMaxWorkspaceTabs; ++i) {
		const TabDocState &t = g_tabs[static_cast<size_t>(i)];
		if (t.file[0] == L'\0') continue;
		const DWORD attr = GetFileAttributesW(t.file);
		if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
		if (i == g_active) active = count;
		swprintf_s(key, COUNTOF(key), L"file%d", count);
		WritePrivateProfileStringW(section.c_str(), key, t.file, cfg.c_str());
		++count;
	}
	if (count > 0 && active < 0) active = 0;
	WCHAR val[32];
	swprintf_s(val, COUNTOF(val), L"%d", count);
	WritePrivateProfileStringW(section.c_str(), L"count", val, cfg.c_str());
	if (count > 0) {
		swprintf_s(key, COUNTOF(key), L"%d", active);
		WritePrivateProfileStringW(section.c_str(), L"active", key, cfg.c_str());
	} else {
		WritePrivateProfileStringW(section.c_str(), L"active", nullptr, cfg.c_str());
	}
	FILETIME ft;
	GetSystemTimeAsFileTime(&ft);
	const unsigned long long used = (static_cast<unsigned long long>(ft.dwHighDateTime) << 32)
		| static_cast<unsigned long long>(ft.dwLowDateTime);
	WCHAR usedStr[32];
	swprintf_s(usedStr, COUNTOF(usedStr), L"%llu", used);
	WritePrivateProfileStringW(section.c_str(), L"used", usedStr, cfg.c_str());
	TabsPruneWorkspaceSessions(section, cfg);
}

void TabsSaveWorkspaceState(LPCWSTR workspace) noexcept {
	TabsSaveWorkspaceStateInternal(workspace);
}

void TabsForgetWorkspaceState(LPCWSTR workspace) noexcept {
	if (workspace == nullptr || *workspace == L'\0') return;
	const std::wstring cfg = NotaLocalDataPath(L"workspace_sessions.ini", false);
	if (cfg.empty()) return;
	const std::wstring section = WorkspaceSessionSection(workspace);
	WritePrivateProfileStringW(section.c_str(), nullptr, nullptr, cfg.c_str());
}

static void TabsAutoSaveWorkspace() noexcept {
	if (!g_sessionAutoSave || g_restoringWorkspace) return;
	LPCWSTR workspace = WorkspaceGetFolder();
	if (workspace == nullptr || *workspace == L'\0') return;
	TabsSyncActive();
	std::wstring key = workspace;
	key += L'|';
	key += std::to_wstring(g_active);
	for (const TabDocState &t : g_tabs) {
		if (t.file[0] == L'\0') continue;
		key += L'|';
		key += t.file;
	}
	if (key == g_lastAutoSaveKey) return;
	g_lastAutoSaveKey = key;
	TabsSaveWorkspaceStateInternal(workspace);
}

static bool TabsReadWorkspaceState(LPCWSTR workspace, std::vector<std::wstring> &files, std::wstring &activePath) noexcept {
	files.clear();
	activePath.clear();
	if (workspace == nullptr || *workspace == L'\0') return false;
	const std::wstring cfg = NotaLocalDataPath(L"workspace_sessions.ini", false);
	if (cfg.empty()) return false;
	const std::wstring section = WorkspaceSessionSection(workspace);
	int count = GetPrivateProfileIntW(section.c_str(), L"count", 0, cfg.c_str());
	if (count <= 0) return false;
	if (count > kMaxWorkspaceTabs) count = kMaxWorkspaceTabs;
	const int active = GetPrivateProfileIntW(section.c_str(), L"active", 0, cfg.c_str());
	for (int i = 0; i < count; ++i) {
		WCHAR key[32];
		swprintf_s(key, COUNTOF(key), L"file%d", i);
		WCHAR buf[MAX_PATH + 40];
		buf[0] = L'\0';
		GetPrivateProfileStringW(section.c_str(), key, L"", buf, COUNTOF(buf), cfg.c_str());
		if (buf[0] == L'\0') continue;
		const DWORD attr = GetFileAttributesW(buf);
		if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
		if (i == active) activePath = buf;
		files.push_back(buf);
	}
	if (!files.empty() && activePath.empty()) activePath = files.front();
	return !files.empty();
}

bool TabsRestoreWorkspaceState(LPCWSTR workspace, bool replaceExisting) noexcept {
	if (!TabsIsEnabled() || workspace == nullptr || *workspace == L'\0') return false;
	std::vector<std::wstring> files;
	std::wstring activePath;
	const bool hasSaved = TabsReadWorkspaceState(workspace, files, activePath);
	if (!replaceExisting && !hasSaved) return false;

	g_restoringWorkspace = true;
	bool aborted = false;
	if (replaceExisting) {
		for (int guard = 0; guard < 2048; ++guard) {
			TabsSyncActive();
			if (g_tabs.size() == 1 && TabsIsBlankTab(&g_tabs[0])) break;
			const int target = static_cast<int>(g_tabs.size()) - 1;
			if (!TabsCloseAt(target)) {
				aborted = true;
				break;
			}
		}
	}
	int opened = 0;
	if (!aborted) {
		bool keepCurrent = false;
		std::wstring keepPath;
		if (!replaceExisting) {
			TabsSyncActive();
			if (g_active >= 0 && g_active < static_cast<int>(g_tabs.size())
					&& g_tabs[static_cast<size_t>(g_active)].file[0] != L'\0') {
				keepCurrent = true;
				keepPath = g_tabs[static_cast<size_t>(g_active)].file;
			}
		}
		for (const std::wstring &path : files) {
			bool alreadyOpen = false;
			if (!replaceExisting) {
				for (const TabDocState &t : g_tabs) {
					if (t.file[0] != L'\0' && _wcsicmp(t.file, path.c_str()) == 0) {
						alreadyOpen = true;
						break;
					}
				}
			}
			if (alreadyOpen) continue;
			if (FileLoad(FileLoadFlag_Default, path.c_str())) {
				++opened;
			}
		}
		if (hasSaved && (replaceExisting || opened > 0)) {
			const std::wstring &targetPath = (keepCurrent && !keepPath.empty()) ? keepPath : activePath;
			if (!targetPath.empty()) {
				TabsSyncActive();
				for (int i = 0; i < static_cast<int>(g_tabs.size()); ++i) {
					if (g_tabs[static_cast<size_t>(i)].file[0] != L'\0'
							&& _wcsicmp(g_tabs[static_cast<size_t>(i)].file, targetPath.c_str()) == 0) {
						if (i != g_active) TabsSwitchTo(i);
						break;
					}
				}
			}
		}
		if (replaceExisting || opened > 0) {
			TabsRefresh();
			TabsEnsureActiveVisible();
			if (hwndEdit != nullptr) SetFocus(hwndEdit);
		}
	}
	g_restoringWorkspace = false;
	g_lastAutoSaveKey.clear();
	if (!aborted && g_sessionAutoSave) {
		TabsAutoSaveWorkspace();
	}
	return !aborted && opened > 0;
}

void TabsWorkspaceSessionEnableAutoSave() noexcept {
	g_sessionAutoSave = true;
	g_lastAutoSaveKey.clear();
	TabsAutoSaveWorkspace();
}
