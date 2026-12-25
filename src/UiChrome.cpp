// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// UiChrome.cpp - frameless window frame and custom title bar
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
#include "SciCall.h"
#include "config.h"
#include "Helpers.h"
#include "NotaUtil.h"
#include "DarkMode.h"
#include "NotaCode.h"
#include "Edit.h"
#include "UiTheme.h"
#include "UiDraw.h"
#include "Tabs.h"
#include "Workspace.h"
#include "Remote.h"
#include "UiChrome.h"

static HWND s_hwndMain = nullptr;
static HMENU s_menu = nullptr;
static bool s_enabled = false;
static int s_titleH = 0;
static int s_cx = 0;
static int s_tracking = 0;
static int s_trackingNc = 0;

enum ChromeHot {
	Hot_None = 0,
	Hot_Menu,
	Hot_Min,
	Hot_Max,
	Hot_Close,
};
static int s_hot = Hot_None;

static RECT s_rcMenu = {};
static RECT s_rcLabel = {};
static RECT s_rcTabs = {};
static RECT s_rcMin = {};
static RECT s_rcMax = {};
static RECT s_rcClose = {};

//----------------------------------------------------------------------
// DWM helpers (dwmapi.dll is loaded on demand)
//----------------------------------------------------------------------

typedef HRESULT (WINAPI *DwmSetWindowAttributeFn)(HWND, DWORD, LPCVOID, DWORD);

static void ApplyFrame(HWND hwnd) noexcept {
	HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
	if (dwm == nullptr) return;
	auto setAttr = reinterpret_cast<DwmSetWindowAttributeFn>(
		reinterpret_cast<void *>(GetProcAddress(dwm, "DwmSetWindowAttribute")));
	if (setAttr == nullptr) return;
	// DWMWA_WINDOW_CORNER_PREFERENCE = 33, DWMWCP_ROUND = 2 (Windows 11)
	const int corner = 2;
	setAttr(hwnd, 33, &corner, sizeof(corner));
	// DWMWA_BORDER_COLOR = 34: light themes need a little more contrast
	const UiColors &c = UiTheme_Colors();
	const COLORREF border = UiTheme_IsDark() ? c.border : UiTheme_Blend(c.window, c.text, 22);
	setAttr(hwnd, 34, &border, sizeof(border));
}

//----------------------------------------------------------------------
// Layout
//----------------------------------------------------------------------

static void ComputeRects(int cx) noexcept {
	const int btnW = NcScale(46);
	const int menuW = NcScale(36);
	const int labelW = (cx >= NcScale(820)) ? NcScale(160) : 0;

	s_rcMenu = { 0, 0, menuW, s_titleH };
	s_rcLabel = { menuW, 0, menuW + labelW, s_titleH };
	const int tabsX = menuW + (labelW > 0 ? labelW + NcScale(8) : NcScale(4));
	int tabsRight = cx - btnW * 3 - NcScale(4);
	if (tabsRight < tabsX) tabsRight = tabsX;
	s_rcTabs = { tabsX, 0, tabsRight, s_titleH };
	s_rcClose = { cx - btnW, 0, cx, s_titleH };
	s_rcMax = { cx - btnW * 2, 0, cx - btnW, s_titleH };
	s_rcMin = { cx - btnW * 3, 0, cx - btnW * 2, s_titleH };
	s_cx = cx;
}

static void InvalidateStrip(HWND hwnd) noexcept {
	if (hwnd == nullptr) return;
	RECT strip = { 0, 0, s_cx, s_titleH };
	InvalidateRect(hwnd, &strip, FALSE);
}

void UiChrome_Init(HWND hwndMain, HMENU hmenu) noexcept {
	s_hwndMain = hwndMain;
	s_menu = hmenu;
	s_enabled = GetPrivateProfileIntW(INI_SECTION_NAME_SETTINGS, L"UseNativeFrame", 0, szIniFile) == 0;
	if (s_enabled) {
		s_titleH = NcScale(36);
		ApplyFrame(hwndMain);
		// Recalculate the client area now that the custom frame is active.
		SetWindowPos(hwndMain, nullptr, 0, 0, 0, 0,
			SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
	}
}

bool UiChrome_IsEnabled() noexcept {
	return s_enabled;
}

int UiChrome_TitleBarHeight() noexcept {
	return s_enabled ? s_titleH : 0;
}

void UiChrome_Layout(HWND hwndMain, int cx) noexcept {
	UNREFERENCED_PARAMETER(hwndMain);
	if (!s_enabled) return;
	if (cx <= 0) cx = 0;
	ComputeRects(cx);
	HWND tabbar = TabsBarWindow();
	if (tabbar != nullptr) {
		const int w = (s_rcTabs.right > s_rcTabs.left) ? (s_rcTabs.right - s_rcTabs.left) : 0;
		SetWindowPos(tabbar, nullptr, s_rcTabs.left, 0, w, s_titleH,
			SWP_NOZORDER | SWP_NOACTIVATE);
	}
	InvalidateStrip(hwndMain);
}

void UiChrome_RefreshTheme(HWND hwndMain) noexcept {
	if (!s_enabled) return;
	ApplyFrame(hwndMain);
	InvalidateStrip(hwndMain);
}

//----------------------------------------------------------------------
// Painting
//----------------------------------------------------------------------

static const WCHAR *WorkspaceLabel() noexcept {
	LPCWSTR folder = WorkspaceGetFolder();
	if (folder != nullptr && folder[0] != L'\0') {
		LPCWSTR base = RemoteBaseNamePtr(folder);
		if (base != nullptr && base[0] != L'\0' && !(base[1] == L':' && base[2] == L'\0')) {
			return base;
		}
		return folder;
	}
	return L"NotaCode";
}

static RECT CenteredBox(const RECT &r, int box) noexcept {
	RECT out;
	out.left = (r.left + r.right - box) / 2;
	out.top = (r.top + r.bottom - box) / 2;
	out.right = out.left + box;
	out.bottom = out.top + box;
	return out;
}

void UiChrome_Paint(HWND hwnd, HDC hdcTarget, int cx, int cy) noexcept {
	UNREFERENCED_PARAMETER(cy);
	if (!s_enabled || s_titleH <= 0 || cx <= 0) return;
	if (s_cx != cx) {
		ComputeRects(cx);
	}
	const UiColors &c = UiTheme_Colors();
	RECT strip = { 0, 0, cx, s_titleH };
	UiDraw::Surface surf;
	if (!UiDraw::Begin(hdcTarget, strip, c.window, &surf)) return;
	const HDC dc = surf.dc;

	// bottom separator
	RECT line = { 0, s_titleH - 1, cx, s_titleH };
	UiDraw::FillRect(dc, line, c.border);

	// caption/menu hover uses a blend so it stays visible on both themes
	const COLORREF chromeHover = UiTheme_Blend(c.window, c.text, UiTheme_IsDark() ? 12 : 12);

	// app menu button (hamburger)
	if (s_hot == Hot_Menu) {
		RECT r = s_rcMenu;
		InflateRect(&r, -NcScale(4), -NcScale(5));
		UiDraw::FillRoundRect(dc, r, NcScale(5), chromeHover, CLR_INVALID);
	}
	{
		const int midX = (s_rcMenu.left + s_rcMenu.right) / 2;
		const int midY = (s_rcMenu.top + s_rcMenu.bottom) / 2;
		const int half = NcScale(7);
		const int gap = NcScale(4);
		const int lw = std::max(1, NcScale(1));
		const COLORREF ic = (s_hot == Hot_Menu) ? c.text : c.textMuted;
		UiDraw::DrawLine(dc, midX - half, midY - gap, midX + half - 1, midY - gap, ic, lw);
		UiDraw::DrawLine(dc, midX - half, midY, midX + half - 1, midY, ic, lw);
		UiDraw::DrawLine(dc, midX - half, midY + gap, midX + half - 1, midY + gap, ic, lw);
	}

	// workspace name
	if (s_rcLabel.right > s_rcLabel.left) {
		const HGDIOBJ oldFont = SelectObject(dc, UiTheme_Font(UiFont_Small));
		SetBkMode(dc, TRANSPARENT);
		SetTextColor(dc, c.text);
		RECT r = s_rcLabel;
		r.right -= NcScale(6);
		DrawTextW(dc, WorkspaceLabel(), -1, &r,
			DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
		SelectObject(dc, oldFont);
	}

	// caption buttons
	const bool zoomed = IsZoomed(hwnd) != FALSE;
	const int glyphBox = NcScale(16);

	RECT rMin = s_rcMin;
	if (s_hot == Hot_Min) {
		UiDraw::FillRect(dc, rMin, chromeHover);
	}
	UiDraw::DrawIcon(dc, UiDraw::Icon_Minimize, CenteredBox(rMin, glyphBox),
		(s_hot == Hot_Min) ? c.text : c.textMuted);

	RECT rMax = s_rcMax;
	if (s_hot == Hot_Max) {
		UiDraw::FillRect(dc, rMax, chromeHover);
	}
	UiDraw::DrawIcon(dc, zoomed ? UiDraw::Icon_Restore : UiDraw::Icon_Maximize,
		CenteredBox(rMax, glyphBox), (s_hot == Hot_Max) ? c.text : c.textMuted);

	RECT rClose = s_rcClose;
	const bool closeHot = (s_hot == Hot_Close);
	if (closeHot) {
		UiDraw::FillRect(dc, rClose, RGB(232, 17, 35));
	}
	UiDraw::DrawIcon(dc, UiDraw::Icon_Close, CenteredBox(rClose, glyphBox),
		closeHot ? RGB(255, 255, 255) : c.textMuted);

	UiDraw::End(&surf);
}

//----------------------------------------------------------------------
// Hit testing and mouse
//----------------------------------------------------------------------

LRESULT UiChrome_NcCalcSize(HWND hwnd, WPARAM wParam, LPARAM lParam) noexcept {
	if (!s_enabled) {
		return DefWindowProcW(hwnd, WM_NCCALCSIZE, wParam, lParam);
	}
	if (wParam == FALSE) {
		return 0;
	}
	if (IsIconic(hwnd)) {
		return DefWindowProcW(hwnd, WM_NCCALCSIZE, wParam, lParam);
	}
	NCCALCSIZE_PARAMS *params = reinterpret_cast<NCCALCSIZE_PARAMS *>(lParam);
	if (IsZoomed(hwnd)) {
		// A maximized window extends past the monitor by the resize frame;
		// pull the client area back so nothing is clipped off screen.
		const int frameX = GetSystemMetrics(SM_CXFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
		const int frameY = GetSystemMetrics(SM_CYFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
		params->rgrc[0].left += frameX;
		params->rgrc[0].right -= frameX;
		params->rgrc[0].top += frameY;
		params->rgrc[0].bottom -= frameY;
	}
	return 0;
}

LRESULT UiChrome_NcHitTest(HWND hwnd, LPARAM lParam) noexcept {
	if (!s_enabled) {
		return DefWindowProcW(hwnd, WM_NCHITTEST, 0, lParam);
	}
	POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
	const bool zoomed = IsZoomed(hwnd) != FALSE;
	if (!zoomed) {
		RECT wr;
		GetWindowRect(hwnd, &wr);
		const int border = NcScale(6);
		const bool left = pt.x < wr.left + border;
		const bool right = pt.x >= wr.right - border;
		const bool top = pt.y < wr.top + border;
		const bool bottom = pt.y >= wr.bottom - border;
		if (top && left) return HTTOPLEFT;
		if (top && right) return HTTOPRIGHT;
		if (bottom && left) return HTBOTTOMLEFT;
		if (bottom && right) return HTBOTTOMRIGHT;
		if (left) return HTLEFT;
		if (right) return HTRIGHT;
		if (top) return HTTOP;
		if (bottom) return HTBOTTOM;
	}

	POINT client = pt;
	ScreenToClient(hwnd, &client);
	if (client.y >= 0 && client.y < s_titleH) {
		if (PtInRect(&s_rcClose, client)) return HTCLOSE;
		if (PtInRect(&s_rcMax, client)) return HTMAXBUTTON;
		if (PtInRect(&s_rcMin, client)) return HTMINBUTTON;
		if (PtInRect(&s_rcMenu, client)) return HTCLIENT;
		return HTCAPTION;
	}
	return HTCLIENT;
}

static int HitChromeButton(int x, int y) noexcept {
	if (!s_enabled || y < 0 || y >= s_titleH) return Hot_None;
	const POINT pt = { x, y };
	if (PtInRect(&s_rcMenu, pt)) return Hot_Menu;
	if (PtInRect(&s_rcMin, pt)) return Hot_Min;
	if (PtInRect(&s_rcMax, pt)) return Hot_Max;
	if (PtInRect(&s_rcClose, pt)) return Hot_Close;
	return Hot_None;
}

void UiChrome_MouseMove(HWND hwnd, int x, int y) noexcept {
	if (!s_enabled) return;
	const int hot = HitChromeButton(x, y);
	if (hot != s_hot) {
		s_hot = hot;
		InvalidateStrip(hwnd);
	}
	if (hot == Hot_Menu) {
		if (!s_tracking) {
			TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
			if (TrackMouseEvent(&tme)) s_tracking = 1;
		}
	} else {
		if (!s_trackingNc) {
			TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE | TME_NONCLIENT, hwnd, 0 };
			if (TrackMouseEvent(&tme)) s_trackingNc = 1;
		}
	}
}

void UiChrome_MouseLeave(HWND hwnd) noexcept {
	if (!s_enabled) return;
	s_tracking = 0;
	s_trackingNc = 0;
	if (s_hot != Hot_None) {
		s_hot = Hot_None;
		InvalidateStrip(hwnd);
	}
}

static void ShowAppMenu(HWND hwnd) noexcept {
	if (s_menu == nullptr) return;
	// TrackPopupMenu needs a popup menu; wrap the menu bar's submenus into a
	// temporary popup without taking ownership of them.
	HMENU popup = CreatePopupMenu();
	if (popup == nullptr) return;
	const int count = GetMenuItemCount(s_menu);
	for (int i = 0; i < count; ++i) {
		HMENU sub = GetSubMenu(s_menu, i);
		if (sub == nullptr) {
			continue;
		}
		WCHAR label[128];
		label[0] = L'\0';
		GetMenuStringW(s_menu, i, label, COUNTOF(label), MF_BYPOSITION);
		AppendMenuW(popup, MF_POPUP, reinterpret_cast<UINT_PTR>(sub), label);
	}
	SendMessageW(hwnd, WM_INITMENU, AsInteger<WPARAM>(popup), 0);
	POINT pt = { s_rcMenu.left, s_rcMenu.bottom };
	ClientToScreen(hwnd, &pt);
	SetForegroundWindow(hwnd);
	TrackPopupMenu(popup, TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0, hwnd, nullptr);
	PostMessageW(hwnd, WM_NULL, 0, 0);
	// Detach the submenus again so DestroyMenu only frees the wrapper.
	for (int i = GetMenuItemCount(popup) - 1; i >= 0; --i) {
		RemoveMenu(popup, i, MF_BYPOSITION);
	}
	DestroyMenu(popup);
}

bool UiChrome_NcButton(HWND hwnd, WPARAM hit) noexcept {
	if (!s_enabled) return false;
	if (hit == HTCLOSE) {
		PostMessageW(hwnd, WM_CLOSE, 0, 0);
		return true;
	}
	if (hit == HTMINBUTTON) {
		ShowWindow(hwnd, SW_MINIMIZE);
		return true;
	}
	if (hit == HTMAXBUTTON) {
		// DefWindowProc only sends SC_MAXIMIZE for HTMAXBUTTON, which does
		// nothing on an already maximized window; toggle restore explicitly.
		ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
		return true;
	}
	return false;
}

bool UiChrome_LButtonDown(HWND hwnd, int x, int y) noexcept {
	if (!s_enabled) return false;
	if (HitChromeButton(x, y) == Hot_Menu) {
		ShowAppMenu(hwnd);
		return true;
	}
	return false;
}
