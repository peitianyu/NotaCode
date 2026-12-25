// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// UiStatusBar.cpp - custom-drawn status bar (Zed style)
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
#include <string>
#include "config.h"
#include "Helpers.h"
#include "NotaUtil.h"
#include "UiDraw.h"
#include "UiTheme.h"
#include "UiStatusBar.h"

namespace {

const WCHAR *const kStatusBarClass = L"NP4UiStatusBar";
const int kMaxParts = 256;

struct StatusBarState {
	HFONT font = nullptr;
	UINT fontGen = 0;
	int partCount = 0;
	int edges[kMaxParts] = {};
	std::wstring texts[kMaxParts];
	DWORD styles[kMaxParts] = {};
	std::wstring tips[kMaxParts];
	bool simple = false;
	std::wstring simpleText;
	int hoverPart = -1;
	bool tracking = false;
	HWND tooltip = nullptr;
	std::wstring tooltipText;
	bool inRelayout = false;
};

StatusBarState *StateOf(HWND hwnd) noexcept {
	return reinterpret_cast<StatusBarState *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

void RefreshFont(HWND hwnd, StatusBarState *st) noexcept {
	UNREFERENCED_PARAMETER(hwnd);
	const UINT gen = UiTheme_FontRevision();
	if (st->font == nullptr || st->fontGen != gen) {
		st->font = UiTheme_Font(UiFont_Small);
		st->fontGen = gen;
	}
}

int TextHeight(HDC dc, HFONT font) noexcept {
	HGDIOBJ old = SelectObject(dc, font);
	TEXTMETRICW tm;
	memset(&tm, 0, sizeof(tm));
	GetTextMetricsW(dc, &tm);
	SelectObject(dc, old);
	return tm.tmHeight + tm.tmExternalLeading;
}

int BarHeight(HWND hwnd, HFONT font) noexcept {
	HDC dc = GetDC(hwnd);
	int textH = 16;
	if (dc != nullptr) {
		textH = TextHeight(dc, font);
		ReleaseDC(hwnd, dc);
	}
	const int h = textH + NcScale(10);
	return std::max(NcScale(26), h);
}

bool PartRect(HWND hwnd, const StatusBarState *st, int part, RECT *out) noexcept {
	if (st->simple || part < 0 || part >= st->partCount || out == nullptr) return false;
	RECT rc;
	GetClientRect(hwnd, &rc);
	const int left = (part == 0) ? 0 : st->edges[part - 1];
	const int rawRight = st->edges[part];
	int right = (rawRight < 0) ? rc.right : rawRight;
	if (left < rc.left) {
		// keep left aligned with the client area
	}
	out->left = std::max<int>(left, rc.left);
	out->top = rc.top;
	out->right = std::min<int>(right, rc.right);
	out->bottom = rc.bottom;
	if (out->right < out->left) out->right = out->left;
	return true;
}

bool IsInteractivePart(int part) noexcept {
	switch (part) {
	case 0:		// line
	case 1:		// column
	case 4:		// selected line
	case 5:		// find
	case 7:		// lexer
	case 8:		// encoding
	case 9:		// eol
	case 11:	// zoom
	case 12:	// doc size
	case 13:	// terminal label
	case 14:	// terminal button
	case 15:	// agent button
	case 16:	// git button
	case 17:	// remote button
		return true;
	default:
		return false;
	}
}

void Relayout(HWND hwnd, StatusBarState *st) noexcept {
	HWND parent = GetParent(hwnd);
	if (parent == nullptr) return;
	RefreshFont(hwnd, st);
	RECT prc;
	GetClientRect(parent, &prc);
	const int w = prc.right - prc.left;
	const int h = BarHeight(hwnd, st->font);
	const int x = prc.left;
	const int y = prc.bottom - h;
	RECT cur;
	GetWindowRect(hwnd, &cur);
	MapWindowPoints(HWND_DESKTOP, parent, reinterpret_cast<LPPOINT>(&cur), 2);
	if (cur.left != x || cur.top != y || cur.right - cur.left != w || cur.bottom - cur.top != h) {
		st->inRelayout = true;
		SetWindowPos(hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
		st->inRelayout = false;
	}
}

int PartAtPoint(HWND hwnd, const StatusBarState *st, POINT pt) noexcept {
	if (st->simple) return -1;
	for (int i = 0; i < st->partCount; ++i) {
		RECT rc;
		if (!PartRect(hwnd, st, i, &rc)) continue;
		if (pt.x >= rc.left && pt.x < rc.right) return i;
	}
	return -1;
}

void SendNotify(HWND hwnd, UINT code, int part, POINT screenPt) noexcept {
	HWND parent = GetParent(hwnd);
	if (parent == nullptr || part < 0) return;
	NMMOUSE nm;
	memset(&nm, 0, sizeof(nm));
	nm.hdr.hwndFrom = hwnd;
	nm.hdr.idFrom = static_cast<UINT_PTR>(GetDlgCtrlID(hwnd));
	nm.hdr.code = code;
	nm.dwItemSpec = static_cast<DWORD_PTR>(part);
	nm.dwItemData = 0;
	nm.pt = screenPt;
	nm.dwHitInfo = 0;
	SendMessageW(parent, WM_NOTIFY, nm.hdr.idFrom, reinterpret_cast<LPARAM>(&nm));
}

void UpdateTooltip(HWND hwnd, StatusBarState *st, int part) noexcept {
	if (st->tooltip == nullptr) return;
	std::wstring tip;
	if (part >= 0 && part < kMaxParts && !st->simple) {
		RECT rc;
		if (PartRect(hwnd, st, part, &rc)) {
			const std::wstring &text = st->texts[part];
			if (!text.empty()) {
				const int inner = (rc.right - rc.left) - NcScale(5);
				HDC dc = GetDC(hwnd);
				int textW = 0;
				if (dc != nullptr) {
					HGDIOBJ old = SelectObject(dc, st->font);
					SIZE sz = { 0, 0 };
					GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &sz);
					textW = sz.cx;
					SelectObject(dc, old);
					ReleaseDC(hwnd, dc);
				}
				if (textW > inner) {
					tip = !st->tips[part].empty() ? st->tips[part] : text;
				}
			}
		}
	}
	if (tip == st->tooltipText) {
		if (tip.empty()) SendMessageW(st->tooltip, TTM_POP, 0, 0);
		return;
	}
	st->tooltipText = tip;
	TOOLINFOW ti;
	memset(&ti, 0, sizeof(ti));
	ti.cbSize = sizeof(ti);
	ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
	ti.hwnd = hwnd;
	ti.uId = reinterpret_cast<UINT_PTR>(hwnd);
	ti.lpszText = const_cast<LPWSTR>(st->tooltipText.c_str());
	SendMessageW(st->tooltip, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&ti));
	if (st->tooltipText.empty()) {
		SendMessageW(st->tooltip, TTM_POP, 0, 0);
	}
}

void PaintStatusBar(HWND hwnd, StatusBarState *st, HDC target) noexcept {
	RECT rc;
	GetClientRect(hwnd, &rc);
	if (rc.right <= rc.left || rc.bottom <= rc.top) return;
	const UiColors &colors = UiTheme_Colors();
	UiDraw::Surface surface;
	if (!UiDraw::Begin(target, rc, colors.window, &surface)) {
		return;
	}
	HDC dc = surface.dc;
	// top border
	UiDraw::FillRect(dc, RECT{ 0, 0, rc.right, 1 }, colors.border);
	HGDIOBJ oldFont = SelectObject(dc, st->font);
	SetBkMode(dc, TRANSPARENT);

	if (st->simple) {
		RECT tr = { NcScale(4), 1, rc.right - NcScale(4), rc.bottom };
		SetTextColor(dc, colors.textMuted);
		DrawTextW(dc, st->simpleText.c_str(), -1, &tr,
			DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
	} else {
		for (int i = 0; i < st->partCount; ++i) {
			RECT pr;
			if (!PartRect(hwnd, st, i, &pr)) continue;
			if (pr.right <= pr.left) continue;
			const bool hover = (i == st->hoverPart) && IsInteractivePart(i);
			RECT bgRect = pr;
			bgRect.left += NcScale(2);
			bgRect.right -= NcScale(2);
			bgRect.top += NcScale(2);
			bgRect.bottom -= NcScale(2);
			if (hover && bgRect.right > bgRect.left) {
				UiDraw::FillRoundRect(dc, bgRect, NcScale(UiTheme_Metric(UiMetric_RadiusSmall)),
					colors.hover, CLR_INVALID);
			}
			RECT tr = pr;
			tr.left += NcScale(3);
			tr.right -= NcScale(2);
			if (tr.right <= tr.left) continue;
			SetTextColor(dc, hover ? colors.text : colors.textMuted);
			DrawTextW(dc, st->texts[i].c_str(), -1, &tr,
				DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
		}
	}
	SelectObject(dc, oldFont);
	UiDraw::End(&surface);
}

LRESULT CALLBACK StatusBarWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	StatusBarState *st = StateOf(hwnd);
	if (umsg == WM_NCCREATE) {
		st = new StatusBarState();
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
		return DefWindowProcW(hwnd, umsg, wParam, lParam);
	}
	if (st == nullptr) {
		return DefWindowProcW(hwnd, umsg, wParam, lParam);
	}

	if (umsg == UiTheme_Message()) {
		RefreshFont(hwnd, st);
		Relayout(hwnd, st);
		InvalidateRect(hwnd, nullptr, FALSE);
		HWND parent = GetParent(hwnd);
		if (parent != nullptr) {
			RECT prc;
			GetClientRect(parent, &prc);
			PostMessageW(parent, WM_SIZE, SIZE_RESTORED, MAKELPARAM(prc.right, prc.bottom));
		}
		return 0;
	}

	switch (umsg) {
	case WM_CREATE:
		RefreshFont(hwnd, st);
		st->tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
			WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, CW_USEDEFAULT, CW_USEDEFAULT,
			CW_USEDEFAULT, CW_USEDEFAULT, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
		if (st->tooltip != nullptr) {
			TOOLINFOW ti;
			memset(&ti, 0, sizeof(ti));
			ti.cbSize = sizeof(ti);
			ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
			ti.hwnd = hwnd;
			ti.uId = reinterpret_cast<UINT_PTR>(hwnd);
			ti.lpszText = const_cast<LPWSTR>(L"");
			GetClientRect(hwnd, &ti.rect);
			SendMessageW(st->tooltip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
			SendMessageW(st->tooltip, TTM_SETMAXTIPWIDTH, 0, NcScale(600));
			SendMessageW(st->tooltip, TTM_SETDELAYTIME, TTDT_INITIAL, MAKELPARAM(500, 0));
		}
		Relayout(hwnd, st);
		return 0;

	case WM_NCDESTROY:
		if (st->tooltip != nullptr) {
			DestroyWindow(st->tooltip);
			st->tooltip = nullptr;
		}
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
		delete st;
		return DefWindowProcW(hwnd, umsg, wParam, lParam);

	case WM_ERASEBKGND:
		return TRUE;

	case WM_GETFONT:
		RefreshFont(hwnd, st);
		return reinterpret_cast<LRESULT>(st->font);

	case WM_SETFONT:
		if (wParam != 0) {
			st->font = reinterpret_cast<HFONT>(wParam);
			st->fontGen = UiTheme_FontRevision();
		}
		if (LOWORD(lParam)) InvalidateRect(hwnd, nullptr, FALSE);
		return 0;

	case WM_SIZE:
		if (!st->inRelayout) {
			Relayout(hwnd, st);
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		return 0;

	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC hdc = BeginPaint(hwnd, &ps);
		if (hdc != nullptr) PaintStatusBar(hwnd, st, hdc);
		EndPaint(hwnd, &ps);
		return 0;
	}

	case WM_PRINTCLIENT:
		if (wParam != 0) PaintStatusBar(hwnd, st, reinterpret_cast<HDC>(wParam));
		return 0;

	case WM_THEMECHANGED:
	case WM_SYSCOLORCHANGE:
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;

	case SB_SETPARTS: {
		int count = static_cast<int>(wParam);
		if (count < 0) count = 0;
		if (count > kMaxParts) count = kMaxParts;
		const int *edges = reinterpret_cast<const int *>(lParam);
		st->partCount = count;
		for (int i = 0; i < count; ++i) {
			st->edges[i] = edges != nullptr ? edges[i] : -1;
		}
		if (edges == nullptr) st->partCount = 0;
		InvalidateRect(hwnd, nullptr, FALSE);
		return TRUE;
	}

	case SB_GETPARTS: {
		const int count = static_cast<int>(wParam);
		int *edges = reinterpret_cast<int *>(lParam);
		if (edges != nullptr) {
			const int n = std::min(count, st->partCount);
			for (int i = 0; i < n; ++i) edges[i] = st->edges[i];
		}
		return st->partCount;
	}

	case SB_SETTEXT: {
		const int part = static_cast<int>(wParam & 0xFF);
		const int style = static_cast<int>((wParam >> 8) & 0xFF);
		LPCWSTR text = reinterpret_cast<LPCWSTR>(lParam);
		if (text == nullptr) text = L"";
		if (st->simple) {
			st->simpleText = text;
		} else if (part < st->partCount) {
			st->texts[part] = text;
			st->styles[part] = static_cast<DWORD>(style);
		} else {
			// STATUS_HELP / simple-mode text
			st->simpleText = text;
		}
		InvalidateRect(hwnd, nullptr, FALSE);
		return TRUE;
	}

	case SB_GETTEXT: {
		const int part = static_cast<int>(wParam);
		LPCWSTR src = L"";
		DWORD style = 0;
		if (st->simple) {
			if (part == 0) src = st->simpleText.c_str();
		} else if (part >= 0 && part < st->partCount) {
			src = st->texts[part].c_str();
			style = st->styles[part];
		}
		const int len = lstrlenW(src);
		LPWSTR dst = reinterpret_cast<LPWSTR>(lParam);
		if (dst != nullptr) {
			lstrcpynW(dst, src, len + 1);
		}
		return MAKELONG(static_cast<WORD>(len), static_cast<WORD>(style));
	}

	case SB_GETTEXTLENGTH: {
		const int part = static_cast<int>(wParam);
		LPCWSTR src = L"";
		DWORD style = 0;
		if (st->simple) {
			if (part == 0) src = st->simpleText.c_str();
		} else if (part >= 0 && part < st->partCount) {
			src = st->texts[part].c_str();
			style = st->styles[part];
		}
		return MAKELONG(static_cast<WORD>(lstrlenW(src)), static_cast<WORD>(style));
	}

	case SB_GETRECT: {
		const int part = static_cast<int>(wParam);
		RECT *out = reinterpret_cast<RECT *>(lParam);
		return PartRect(hwnd, st, part, out) ? TRUE : FALSE;
	}

	case SB_GETBORDERS: {
		int *borders = reinterpret_cast<int *>(lParam);
		if (borders != nullptr) {
			borders[0] = 0;
			borders[1] = 0;
			borders[2] = 0;
		}
		return TRUE;
	}

	case SB_SIMPLE: {
		const bool simple = wParam != FALSE;
		if (st->simple != simple) {
			st->simple = simple;
			st->hoverPart = -1;
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		return TRUE;
	}

	case SB_ISSIMPLE:
		return st->simple ? TRUE : FALSE;

	case SB_SETTIPTEXT: {
		const int part = static_cast<int>(wParam & 0xFF);
		LPCWSTR tip = reinterpret_cast<LPCWSTR>(lParam);
		if (part >= 0 && part < kMaxParts) {
			st->tips[part] = (tip != nullptr) ? tip : L"";
		}
		return TRUE;
	}

	case SB_GETTIPTEXT: {
		const int part = static_cast<int>(wParam & 0xFF);
		LPCWSTR src = (part >= 0 && part < kMaxParts) ? st->tips[part].c_str() : L"";
		if (lParam != 0) {
			lstrcpynW(reinterpret_cast<LPWSTR>(lParam), src, static_cast<int>(HIWORD(wParam)) + 1);
		}
		return TRUE;
	}

	case WM_MOUSEMOVE: {
		POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (!st->tracking) {
			TRACKMOUSEEVENT tme;
			memset(&tme, 0, sizeof(tme));
			tme.cbSize = sizeof(tme);
			tme.dwFlags = TME_LEAVE;
			tme.hwndTrack = hwnd;
			TrackMouseEvent(&tme);
			st->tracking = true;
		}
		const int hit = PartAtPoint(hwnd, st, pt);
		const int hover = (hit >= 0 && IsInteractivePart(hit)) ? hit : -1;
		if (hover != st->hoverPart) {
			st->hoverPart = hover;
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		UpdateTooltip(hwnd, st, hit);
		return 0;
	}

	case WM_MOUSELEAVE:
		st->tracking = false;
		if (st->hoverPart != -1) {
			st->hoverPart = -1;
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		st->tooltipText.clear();
		if (st->tooltip != nullptr) SendMessageW(st->tooltip, TTM_POP, 0, 0);
		return 0;

	case WM_SETCURSOR:
		if (LOWORD(lParam) == HTCLIENT) {
			SetCursor(LoadCursorW(nullptr, st->hoverPart >= 0 ? IDC_HAND : IDC_ARROW));
			return TRUE;
		}
		break;

	case WM_LBUTTONDOWN:
	case WM_LBUTTONDBLCLK: {
		if (st->simple) return 0;
		POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		const int part = PartAtPoint(hwnd, st, pt);
		if (part >= 0) {
			POINT screenPt = pt;
			ClientToScreen(hwnd, &screenPt);
			SendNotify(hwnd, umsg == WM_LBUTTONDBLCLK ? NM_DBLCLK : NM_CLICK, part, screenPt);
		}
		return 0;
	}

	default:
		break;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

} // namespace

void UiStatusBar_Init(HINSTANCE hInstance) noexcept {
	static bool registered = false;
	if (registered) return;
	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
	wc.lpfnWndProc = StatusBarWndProc;
	wc.hInstance = hInstance != nullptr ? hInstance : GetModuleHandleW(nullptr);
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpszClassName = kStatusBarClass;
	if (RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
		registered = true;
	}
}

HWND UiStatusBar_Create(HWND hwndParent, int id, bool visible) noexcept {
	UiStatusBar_Init(GetModuleHandleW(nullptr));
	DWORD style = WS_CHILD | WS_CLIPSIBLINGS;
	if (visible) style |= WS_VISIBLE;
	return CreateWindowExW(0, kStatusBarClass, nullptr, style, 0, 0, 0, 0,
		hwndParent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
		GetModuleHandleW(nullptr), nullptr);
}

bool UiStatusBar_IsCustom(HWND hwnd) noexcept {
	if (hwnd == nullptr || !IsWindow(hwnd)) return false;
	WCHAR cls[64];
	if (GetClassNameW(hwnd, cls, static_cast<int>(COUNTOF(cls))) == 0) return false;
	return lstrcmpW(cls, kStatusBarClass) == 0;
}
