// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// UiDialog.cpp - flat token-based skin for custom Win32 dialogs
//
// Applies to the standard controls of the application's own dialogs
// (buttons, check/radio/group boxes, static/edit/list text colors).
// System common dialogs and message boxes are left to the OS.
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
#include "config.h"
#include "Helpers.h"
#include "NotaUtil.h"
#include "UiDraw.h"
#include "UiTheme.h"
#include "UiDialog.h"

namespace {

const UINT_PTR kDialogSkinId = 0x5549444C;	// 'UIDL'
const DWORD_PTR kButtonHotFlag = 1;

HBRUSH BrushFor(COLORREF color) noexcept {
	static COLORREF keys[8] = {};
	static HBRUSH brushes[8] = {};
	static int nextSlot = 0;
	for (int i = 0; i < 8; ++i) {
		if (brushes[i] != nullptr && keys[i] == color) return brushes[i];
	}
	int slot = -1;
	for (int i = 0; i < 8; ++i) {
		if (brushes[i] == nullptr) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		slot = nextSlot;
		nextSlot = (nextSlot + 1) % 8;
		if (brushes[slot] != nullptr) DeleteObject(brushes[slot]);
	}
	keys[slot] = color;
	brushes[slot] = CreateSolidBrush(color);
	return brushes[slot];
}

bool ButtonPaintsNative(HWND hwnd, UINT type) noexcept {
	if (type == BS_OWNERDRAW || type == BS_BITMAP || type == BS_ICON) return true;
	if (type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON) {
		BUTTON_IMAGELIST bi;
		memset(&bi, 0, sizeof(bi));
		if (Button_GetImageList(hwnd, &bi) && bi.himl != nullptr) return true;
	}
	return false;
}

void PaintCheckMark(HDC dc, const RECT &box, COLORREF color, int thickness) noexcept {
	const int w = box.right - box.left;
	const int h = box.bottom - box.top;
	const int x0 = box.left + w / 5;
	const int y0 = box.top + h / 2;
	const int x1 = box.left + w * 2 / 5;
	const int y1 = box.top + h * 3 / 4;
	const int x2 = box.right - w / 5;
	const int y2 = box.top + h / 4;
	UiDraw::DrawLine(dc, x0, y0, x1, y1, color, thickness);
	UiDraw::DrawLine(dc, x1, y1, x2, y2, color, thickness);
}

void PaintButtonSkin(HWND hwnd, HDC target, bool hot) noexcept {
	RECT rc;
	GetClientRect(hwnd, &rc);
	if (rc.right <= rc.left || rc.bottom <= rc.top) return;
	const DWORD style = GetWindowStyle(hwnd);
	const UINT type = style & BS_TYPEMASK;
	const bool enabled = IsWindowEnabled(hwnd) != FALSE;
	const bool focused = GetFocus() == hwnd;
	const bool pushed = (SendMessageW(hwnd, BM_GETSTATE, 0, 0) & BST_PUSHED) != 0;
	const UiColors &c = UiTheme_Colors();
	UiDraw::Surface surf;
	if (!UiDraw::Begin(target, rc, c.window, &surf)) return;
	const HDC dc = surf.dc;
	SetBkMode(dc, TRANSPARENT);
	const HFONT font = GetWindowFont(hwnd);
	const HGDIOBJ oldFont = SelectObject(dc, font != nullptr ? font : UiTheme_Font(UiFont_Small));
	const DWORD uiState = static_cast<DWORD>(SendMessageW(hwnd, WM_QUERYUISTATE, 0, 0));
	const DWORD textBase = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS;
	const DWORD dtFlags = textBase | ((uiState & UISF_HIDEACCEL) ? DT_HIDEPREFIX : 0);
	const int inset = NcScale(1);
	RECT body = { rc.left + inset, rc.top + inset, rc.right - inset, rc.bottom - inset };
	const int radius = std::max(1, NcScale(UiTheme_Metric(UiMetric_RadiusSmall)) - 1);

	if (type == BS_GROUPBOX) {
		WCHAR label[128];
		label[0] = L'\0';
		const int len = GetWindowTextW(hwnd, label, static_cast<int>(COUNTOF(label)));
		const int textH = len > 0 ? [&]() {
			SIZE sz = { 0, 0 };
			GetTextExtentPoint32W(dc, L"Ag", 2, &sz);
			return static_cast<int>(sz.cy);
		}() : 0;
		const int lineY = len > 0 ? textH / 2 : 0;
		RECT border = { rc.left + inset, rc.top + lineY, rc.right - inset, rc.bottom - inset };
		UiDraw::StrokeRoundRect(dc, border, NcScale(6), enabled ? c.borderSubtle : c.border, 1);
		if (len > 0) {
			SIZE sz = { 0, 0 };
			GetTextExtentPoint32W(dc, label, len, &sz);
			const int left = rc.left + NcScale(10);
			RECT textRect = { left, rc.top, left + sz.cx + NcScale(2), rc.top + textH };
			RECT gap = { textRect.left - NcScale(4), rc.top + 1, textRect.right + NcScale(4), rc.top + lineY };
			UiDraw::FillRect(dc, gap, c.window);
			SetTextColor(dc, enabled ? c.textMuted : c.textDim);
			DrawTextW(dc, label, len, &textRect, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
		}
		SelectObject(dc, oldFont);
		UiDraw::End(&surf);
		return;
	}

	const bool pushLike = (type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON || type == BS_PUSHBOX
		|| (style & BS_PUSHLIKE) != 0);
	if (pushLike) {
		WCHAR text[256];
		text[0] = L'\0';
		const int len = GetWindowTextW(hwnd, text, static_cast<int>(COUNTOF(text)));
		const bool checked = (SendMessageW(hwnd, BM_GETCHECK, 0, 0) == BST_CHECKED);
		const bool defBtn = type == BS_DEFPUSHBUTTON || GetDlgCtrlID(hwnd) == IDOK;
		COLORREF bg, border, fg;
		const bool accent = (defBtn && type != BS_GROUPBOX) || ((style & BS_PUSHLIKE) != 0 && checked);
		if (!enabled) {
			bg = c.window;
			border = c.borderSubtle;
			fg = c.textDim;
		} else if (accent) {
			fg = c.accentFg;
			bg = pushed ? UiTheme_Blend(c.accent, c.window, 25)
				: (hot ? UiTheme_Blend(c.accent, c.text, 12) : c.accent);
			border = bg;
		} else {
			fg = c.text;
			bg = pushed ? c.active
				: (hot ? UiTheme_Blend(c.elevated, c.text, 8) : c.elevated);
			border = pushed ? c.border
				: (hot ? UiTheme_Blend(c.border, c.text, 18) : c.border);
		}
		UiDraw::FillRoundRect(dc, body, radius, bg, border);
		RECT tr = body;
		tr.left += NcScale(6);
		tr.right -= NcScale(6);
		SetTextColor(dc, fg);
		DrawTextW(dc, text, len, &tr, dtFlags | DT_CENTER);
		if (focused && enabled) {
			RECT fr = body;
			fr.left += NcScale(2);
			fr.top += NcScale(2);
			fr.right -= NcScale(2);
			fr.bottom -= NcScale(2);
			UiDraw::StrokeRoundRect(dc, fr, std::max(1, radius - 1), fg, 1);
		}
		SelectObject(dc, oldFont);
		UiDraw::End(&surf);
		return;
	}

	if (type == BS_CHECKBOX || type == BS_AUTOCHECKBOX || type == BS_3STATE || type == BS_AUTO3STATE
		|| type == BS_RADIOBUTTON || type == BS_AUTORADIOBUTTON) {
		const bool radio = (type == BS_RADIOBUTTON || type == BS_AUTORADIOBUTTON);
		const int state = static_cast<int>(SendMessageW(hwnd, BM_GETCHECK, 0, 0));
		const bool checked = state == BST_CHECKED;
		const bool indeterminate = state == BST_INDETERMINATE;
		const int h = rc.bottom - rc.top;
		int d = std::min<int>(NcScale(16), h - NcScale(2));
		if (d < NcScale(8)) d = NcScale(8);
		RECT box = { rc.left + NcScale(1), rc.top + (h - d) / 2, rc.left + NcScale(1) + d, rc.top + (h - d) / 2 + d };
		const int boxRadius = radio ? d / 2 : std::max(1, NcScale(3));
		COLORREF fill, border, dot;
		if (!enabled) {
			fill = c.window;
			border = c.borderSubtle;
			dot = c.textDim;
		} else if (checked) {
			fill = c.accent;
			border = c.accent;
			dot = c.accentFg;
		} else {
			fill = c.elevated;
			border = hot ? c.accent : c.border;
			dot = c.accent;
		}
		UiDraw::FillRoundRect(dc, box, boxRadius, fill, border);
		if (radio) {
			if (checked || indeterminate) {
				const int inner = d / 2;
				const int ix = box.left + (d - inner) / 2;
				const int iy = box.top + (d - inner) / 2;
				RECT dotRc = { ix, iy, ix + inner, iy + inner };
				UiDraw::FillRoundRect(dc, dotRc, inner / 2, dot, CLR_INVALID);
			}
		} else if (checked) {
			PaintCheckMark(dc, box, dot, std::max(1, NcScale(2)));
		} else if (indeterminate) {
			const int lineH = std::max(1, NcScale(2));
			RECT dash = { box.left + d / 4, box.top + (d - lineH) / 2, box.right - d / 4, box.top + (d - lineH) / 2 + lineH };
			UiDraw::FillRect(dc, dash, dot);
		}
		WCHAR text[512];
		text[0] = L'\0';
		const int len = GetWindowTextW(hwnd, text, static_cast<int>(COUNTOF(text)));
		RECT tr = { box.right + NcScale(6), rc.top, rc.right, rc.bottom };
		SetTextColor(dc, enabled ? c.text : c.textDim);
		DrawTextW(dc, text, len, &tr, dtFlags | DT_LEFT);
		if (focused && enabled) {
			RECT fr = tr;
			DrawTextW(dc, text, len, &fr, dtFlags | DT_LEFT | DT_CALCRECT);
			fr.top = rc.top + (h - (fr.bottom - fr.top)) / 2;
			fr.bottom = fr.top + (fr.bottom - fr.top);
			DrawFocusRect(dc, &fr);
		}
		SelectObject(dc, oldFont);
		UiDraw::End(&surf);
		return;
	}

	SelectObject(dc, oldFont);
	UiDraw::End(&surf);
}

LRESULT CALLBACK ButtonSkinProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam,
		UINT_PTR uIdSubclass, DWORD_PTR dwRefData) noexcept {
	if (umsg == WM_NCDESTROY) {
		RemoveWindowSubclass(hwnd, ButtonSkinProc, uIdSubclass);
	} else {
		const UINT type = GetWindowStyle(hwnd) & BS_TYPEMASK;
		switch (umsg) {
		case WM_ERASEBKGND:
			if (!ButtonPaintsNative(hwnd, type)) return TRUE;
			break;

		case WM_PAINT:
			if (!ButtonPaintsNative(hwnd, type)) {
				PAINTSTRUCT ps;
				HDC hdc = BeginPaint(hwnd, &ps);
				if (hdc != nullptr) PaintButtonSkin(hwnd, hdc, (dwRefData & kButtonHotFlag) != 0);
				EndPaint(hwnd, &ps);
				return 0;
			}
			break;

		case WM_PRINTCLIENT:
			if (!ButtonPaintsNative(hwnd, type)) {
				if (wParam != 0) PaintButtonSkin(hwnd, reinterpret_cast<HDC>(wParam), (dwRefData & kButtonHotFlag) != 0);
				return 0;
			}
			break;

		case WM_MOUSEMOVE:
			if ((dwRefData & kButtonHotFlag) == 0) {
				TRACKMOUSEEVENT tme;
				memset(&tme, 0, sizeof(tme));
				tme.cbSize = sizeof(tme);
				tme.dwFlags = TME_LEAVE;
				tme.hwndTrack = hwnd;
				TrackMouseEvent(&tme);
				SetWindowSubclass(hwnd, ButtonSkinProc, uIdSubclass, dwRefData | kButtonHotFlag);
				InvalidateRect(hwnd, nullptr, FALSE);
			}
			break;

		case WM_MOUSELEAVE:
			if ((dwRefData & kButtonHotFlag) != 0) {
				SetWindowSubclass(hwnd, ButtonSkinProc, uIdSubclass, dwRefData & ~kButtonHotFlag);
				InvalidateRect(hwnd, nullptr, FALSE);
			}
			break;

		case WM_LBUTTONDOWN:
		case WM_LBUTTONUP:
		case WM_ENABLE:
		case WM_SETTEXT:
		case WM_SETFONT:
		case WM_UPDATEUISTATE: {
			const LRESULT result = DefSubclassProc(hwnd, umsg, wParam, lParam);
			InvalidateRect(hwnd, nullptr, FALSE);
			return result;
		}

		default:
			break;
		}
	}
	return DefSubclassProc(hwnd, umsg, wParam, lParam);
}

void SkinChildWindow(HWND child) noexcept {
	WCHAR cls[16];
	if (GetClassNameW(child, cls, static_cast<int>(COUNTOF(cls))) == 0) return;
	if (lstrcmpiW(cls, WC_BUTTON) == 0) {
		DWORD_PTR ref = 0;
		if (GetWindowSubclass(child, ButtonSkinProc, kDialogSkinId, &ref)) return;
		SetWindowSubclass(child, ButtonSkinProc, kDialogSkinId, 0);
		InvalidateRect(child, nullptr, FALSE);
	}
}

BOOL CALLBACK SkinChildProc(HWND child, LPARAM) noexcept {
	SkinChildWindow(child);
	return TRUE;
}

LRESULT CALLBACK DialogSkinProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam,
		UINT_PTR uIdSubclass, DWORD_PTR dwRefData) noexcept {
	UNREFERENCED_PARAMETER(dwRefData);
	if (umsg == WM_NCDESTROY) {
		RemoveWindowSubclass(hwnd, DialogSkinProc, uIdSubclass);
	} else {
		const UiColors &c = UiTheme_Colors();
		switch (umsg) {
		case WM_CTLCOLORDLG: {
			HDC dc = reinterpret_cast<HDC>(wParam);
			SetTextColor(dc, c.text);
			SetBkColor(dc, c.window);
			return reinterpret_cast<LRESULT>(BrushFor(c.window));
		}

		case WM_CTLCOLORSTATIC: {
			HWND ctrl = reinterpret_cast<HWND>(lParam);
			WCHAR cls[16];
			const int len = GetClassNameW(ctrl, cls, static_cast<int>(COUNTOF(cls)));
			if (len > 0 && lstrcmpiW(cls, WC_LINK) == 0) {
				break;
			}
			const bool isEdit = len > 0 && lstrcmpiW(cls, WC_EDIT) == 0;
			const COLORREF back = isEdit ? c.elevated : c.window;
			const COLORREF text = !IsWindowEnabled(ctrl) ? c.textDim : c.text;
			HDC dc = reinterpret_cast<HDC>(wParam);
			SetTextColor(dc, text);
			SetBkColor(dc, back);
			return reinterpret_cast<LRESULT>(BrushFor(back));
		}

		case WM_CTLCOLOREDIT:
		case WM_CTLCOLORLISTBOX: {
			HDC dc = reinterpret_cast<HDC>(wParam);
			SetTextColor(dc, IsWindowEnabled(reinterpret_cast<HWND>(lParam)) ? c.text : c.textDim);
			SetBkColor(dc, c.elevated);
			return reinterpret_cast<LRESULT>(BrushFor(c.elevated));
		}

		case WM_CTLCOLORBTN:
			return reinterpret_cast<LRESULT>(BrushFor(c.window));

		case WM_PARENTNOTIFY:
			if (LOWORD(wParam) == WM_CREATE && lParam != 0) {
				SkinChildWindow(reinterpret_cast<HWND>(lParam));
			}
			break;

		default:
			break;
		}
	}
	return DefSubclassProc(hwnd, umsg, wParam, lParam);
}

} // namespace

void UiDialog_Init(HWND hwnd) noexcept {
	if (hwnd == nullptr || !IsWindow(hwnd)) return;
	DWORD_PTR ref = 0;
	if (!GetWindowSubclass(hwnd, DialogSkinProc, kDialogSkinId, &ref)) {
		SetWindowSubclass(hwnd, DialogSkinProc, kDialogSkinId, 0);
	}
	EnumChildWindows(hwnd, SkinChildProc, 0);
}
