// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Panel.cpp - minimal docked panel host (sidebar / bottom / chat slot)
//
// M0: three empty slots with draggable splitters. Content windows are
// attached later (M2 file tree, M3 terminal, P7 hax chat).
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>
#include "config.h"
#include "Helpers.h"
#include "NotaUtil.h"
#include "DarkMode.h"
#include "Panel.h"
#include "UiTheme.h"
#include "UiDraw.h"

#define PANEL_CLASS_NAME	L"NP4Panel"
#define SPLIT_CLASS_NAME	L"NP4Splitter"

// Child window ID base; child id = kPanelSlotIdBase + slot.
static const int kPanelSlotIdBase = 0x7A00;

static const int kSplitterSize = 6;		// px at 96 DPI (1px visible line)
static const int kMinPanelSize = 80;	// px at 96 DPI
static const int kEditorMinSize = 160;	// keep at least this much for the editor

static HWND hwndMainPanel;
static HWND hwndSlot[PanelSlot_Count] = { nullptr, nullptr, nullptr };
static HWND hwndSplit[PanelSlot_Count] = { nullptr, nullptr, nullptr };
static HWND hwndSlotContent[PanelSlot_Count] = { nullptr, nullptr, nullptr };
static bool bPanelVisible[PanelSlot_Count] = { false, false, false };
static int  iPanelSize[PanelSlot_Count] = { 260, 200, 380 };

static bool bSplitHot[PanelSlot_Count] = { false, false, false };
static bool bSplitTracking[PanelSlot_Count] = { false, false, false };
static int  iDragSlot = -1;
static POINT ptDragStart = { 0, 0 };
static int  iDragStartSize = 0;

static LRESULT CALLBACK PanelWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept;
static LRESULT CALLBACK SplitterWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept;

static int PanelSlotFromWindow(HWND hwnd) noexcept {
	const int id = GetDlgCtrlID(hwnd);
	if (id >= kPanelSlotIdBase && id < kPanelSlotIdBase + PanelSlot_Count) {
		return id - kPanelSlotIdBase;
	}
	return -1;
}

static const WCHAR* PanelPlaceholderText(int slot) noexcept {
	switch (slot) {
	case PanelSlot_Sidebar:	return UiText(L"Explorer  (M2)", L"资源管理器");
	case PanelSlot_Bottom:	return UiText(L"Terminal  (M3)", L"终端");
	case PanelSlot_Chat:	return UiText(L"Chat  (reserved)", L"聊天面板 (预留)");
	}
	return L"";
}

static void PanelFillChildren(HWND hwnd) noexcept {
	RECT rc;
	GetClientRect(hwnd, &rc);
	for (HWND child = GetWindow(hwnd, GW_CHILD); child != nullptr; child = GetWindow(child, GW_HWNDNEXT)) {
		MoveWindow(child, 0, 0, rc.right, rc.bottom, TRUE);
	}
}

static void RegisterPanelClasses(HINSTANCE hInstance) noexcept {
	static bool bRegistered = false;
	if (bRegistered) {
		return;
	}
	WNDCLASSEXW wc;
	ZeroMemory(&wc, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.hInstance = hInstance;
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpfnWndProc = PanelWndProc;
	wc.lpszClassName = PANEL_CLASS_NAME;
	RegisterClassExW(&wc);
	wc.lpfnWndProc = SplitterWndProc;
	wc.lpszClassName = SPLIT_CLASS_NAME;
	RegisterClassExW(&wc);
	bRegistered = true;
}

static int PanelClampSize(int size, int limit) noexcept {
	const int minSize = NcScale(kMinPanelSize);
	int maxSize = limit - NcScale(kEditorMinSize);
	if (maxSize < minSize) {
		maxSize = minSize;
	}
	if (size < minSize) {
		size = minSize;
	}
	if (size > maxSize) {
		size = maxSize;
	}
	return size;
}

static LRESULT CALLBACK PanelWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	if (umsg == UiTheme_Message()) {
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}
	switch (umsg) {
	case WM_SIZE:
		PanelFillChildren(hwnd);
		return 0;

	case WM_ERASEBKGND:
		return 1;

	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC hdc = BeginPaint(hwnd, &ps);
		RECT rc;
		GetClientRect(hwnd, &rc);

		const UiColors &colors = UiTheme_Colors();
		UiDraw::FillRect(hdc, rc, colors.surface);

		const int slot = PanelSlotFromWindow(hwnd);
		const WCHAR* psz = PanelPlaceholderText(slot);
		// Only draw the placeholder while the slot has no content window.
		if (psz != nullptr && *psz && GetWindow(hwnd, GW_CHILD) == nullptr) {
			const HGDIOBJ hOldFont = SelectObject(hdc, UiTheme_Font(UiFont_Small));
			SetBkMode(hdc, TRANSPARENT);
			SetTextColor(hdc, colors.textMuted);
			DrawTextW(hdc, psz, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
			SelectObject(hdc, hOldFont);
		}
		EndPaint(hwnd, &ps);
	}
	return 0;

	default:
		break;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

static LRESULT CALLBACK SplitterWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	const int slot = PanelSlotFromWindow(hwnd);
	if (umsg == UiTheme_Message()) {
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}
	switch (umsg) {
	// The splitter has no class background brush: without painting it keeps
	// whatever pixels were on screen before (stale editor text, half glyphs
	// next to a panel when the layout changed)
	case WM_ERASEBKGND: {
		RECT rc;
		GetClientRect(hwnd, &rc);
		UiDraw::FillRect(reinterpret_cast<HDC>(wParam), rc, UiTheme_Colors().surface);
		return 1;
	}

	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC hdc = BeginPaint(hwnd, &ps);
		RECT rc;
		GetClientRect(hwnd, &rc);
		const UiColors &colors = UiTheme_Colors();
		UiDraw::FillRect(hdc, rc, colors.surface);
		const bool bActive = (slot >= 0 && slot < PanelSlot_Count) && (bSplitHot[slot] || iDragSlot == slot);
		const COLORREF lineColor = bActive ? colors.accent : colors.border;
		RECT r = rc;
		if (slot == PanelSlot_Bottom) {
			r.top = (rc.top + rc.bottom) / 2;
			r.bottom = r.top + 1;
		} else {
			r.left = (rc.left + rc.right) / 2;
			r.right = r.left + 1;
		}
		UiDraw::FillRect(hdc, r, lineColor);
		EndPaint(hwnd, &ps);
		return 0;
	}

	case WM_SIZE:
	case WM_MOVE:
		InvalidateRect(hwnd, nullptr, TRUE);
		return 0;

	case WM_SETCURSOR:
		if (LOWORD(lParam) == HTCLIENT) {
			SetCursor(LoadCursorW(nullptr, (slot == PanelSlot_Bottom) ? IDC_SIZENS : IDC_SIZEWE));
			return TRUE;
		}
		break;

	case WM_MOUSEMOVE: {
		if (slot >= 0 && slot < PanelSlot_Count && !bSplitHot[slot]) {
			bSplitHot[slot] = true;
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		if (slot >= 0 && slot < PanelSlot_Count && !bSplitTracking[slot]) {
			TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
			if (TrackMouseEvent(&tme)) bSplitTracking[slot] = true;
		}
		if (iDragSlot >= 0) {
			POINT pt;
			GetCursorPos(&pt);
			int delta;
			if (iDragSlot == PanelSlot_Bottom) {
				delta = ptDragStart.y - pt.y;		// drag up -> taller
			} else if (iDragSlot == PanelSlot_Chat) {
				delta = ptDragStart.x - pt.x;		// drag left -> wider
			} else {
				delta = pt.x - ptDragStart.x;		// drag right -> wider
			}
			int size = iDragStartSize + delta;

			RECT rc;
			GetClientRect(hwndMainPanel, &rc);
			const int limit = (iDragSlot == PanelSlot_Bottom) ? rc.bottom : rc.right;
			size = PanelClampSize(size, limit);

			if (size != iPanelSize[iDragSlot]) {
				iPanelSize[iDragSlot] = size;
				if (hwndMainPanel != nullptr) {
					SendWMSize(hwndMainPanel);
				}
			}
			return 0;
		}
		break;
	}

	case WM_MOUSELEAVE:
		if (slot >= 0 && slot < PanelSlot_Count) {
			bSplitTracking[slot] = false;
			if (bSplitHot[slot]) {
				bSplitHot[slot] = false;
				InvalidateRect(hwnd, nullptr, FALSE);
			}
		}
		return 0;

	case WM_LBUTTONDOWN:
		if (slot >= 0 && slot < PanelSlot_Count) {
			iDragSlot = slot;
			GetCursorPos(&ptDragStart);
			iDragStartSize = iPanelSize[slot];
			SetCapture(hwnd);
			InvalidateRect(hwnd, nullptr, FALSE);
			return 0;
		}
		break;

	case WM_LBUTTONUP:
		if (iDragSlot >= 0) {
			iDragSlot = -1;
			ReleaseCapture();
			InvalidateRect(hwnd, nullptr, FALSE);
			return 0;
		}
		break;

	default:
		break;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

bool PanelCreate(HWND hwndParent) noexcept {
	if (hwndSlot[PanelSlot_Sidebar] != nullptr) {
		return true;
	}
	hwndMainPanel = hwndParent;
	const HINSTANCE hInstance = GetModuleHandleW(nullptr);
	RegisterPanelClasses(hInstance);

	for (int slot = 0; slot < PanelSlot_Count; ++slot) {
		hwndSlot[slot] = CreateWindowExW(0, PANEL_CLASS_NAME, nullptr,
			WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
			0, 0, 0, 0, hwndParent,
			reinterpret_cast<HMENU>(static_cast<INT_PTR>(kPanelSlotIdBase + slot)), hInstance, nullptr);
		hwndSplit[slot] = CreateWindowExW(0, SPLIT_CLASS_NAME, nullptr,
			WS_CHILD | WS_CLIPSIBLINGS,
			0, 0, 0, 0, hwndParent,
			reinterpret_cast<HMENU>(static_cast<INT_PTR>(kPanelSlotIdBase + slot)), hInstance, nullptr);
	}
	return true;
}

void PanelDestroy() noexcept {
	for (int slot = 0; slot < PanelSlot_Count; ++slot) {
		hwndSlotContent[slot] = nullptr;
		if (hwndSlot[slot] != nullptr) {
			DestroyWindow(hwndSlot[slot]);
			hwndSlot[slot] = nullptr;
		}
		if (hwndSplit[slot] != nullptr) {
			DestroyWindow(hwndSplit[slot]);
			hwndSplit[slot] = nullptr;
		}
	}
	hwndMainPanel = nullptr;
}

bool PanelIsVisible(int slot) noexcept {
	return (slot >= 0 && slot < PanelSlot_Count) ? bPanelVisible[slot] : false;
}

void PanelSetVisible(int slot, bool bVisible) noexcept {
	if (slot >= 0 && slot < PanelSlot_Count) {
		bPanelVisible[slot] = bVisible;
	}
}

int PanelGetSize(int slot) noexcept {
	return (slot >= 0 && slot < PanelSlot_Count) ? iPanelSize[slot] : 0;
}

void PanelSetSize(int slot, int size) noexcept {
	if (slot >= 0 && slot < PanelSlot_Count && size > 0) {
		iPanelSize[slot] = size;
	}
}

void PanelToggle(int slot, HWND hwndMain) noexcept {
	if (slot < 0 || slot >= PanelSlot_Count) {
		return;
	}
	bPanelVisible[slot] = !bPanelVisible[slot];
	if (hwndMain != nullptr) {
		SendWMSize(hwndMain);
	}
}

HWND PanelGetSlotWindow(int slot) noexcept {
	return (slot >= 0 && slot < PanelSlot_Count) ? hwndSlot[slot] : nullptr;
}

void PanelSetSlotContent(int slot, HWND hwndChild) noexcept {
	if (slot < 0 || slot >= PanelSlot_Count) {
		return;
	}
	hwndSlotContent[slot] = hwndChild;
	if (hwndChild != nullptr && hwndSlot[slot] != nullptr) {
		SetParent(hwndChild, hwndSlot[slot]);
		PanelFillChildren(hwndSlot[slot]);
		InvalidateRect(hwndSlot[slot], nullptr, TRUE);
	}
}

void PanelLayout(HWND hwndMain, int* px, int* py, int* pcx, int* pcy) noexcept {
	hwndMainPanel = hwndMain;
	if (hwndSlot[PanelSlot_Sidebar] == nullptr) {
		return;
	}

	const int split = NcScale(kSplitterSize);
	int x = *px;
	int y = *py;
	int cx = *pcx;
	int cy = *pcy;

	// Left sidebar: spans the full height of the editor area.
	if (bPanelVisible[PanelSlot_Sidebar] && cx > NcScale(kEditorMinSize)) {
		const int w = PanelClampSize(iPanelSize[PanelSlot_Sidebar], cx);
		SetWindowPos(hwndSlot[PanelSlot_Sidebar], nullptr, x, y, w, cy, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
		SetWindowPos(hwndSplit[PanelSlot_Sidebar], nullptr, x + w, y, split, cy, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
		x += w + split;
		cx -= w + split;
	} else {
		ShowWindow(hwndSlot[PanelSlot_Sidebar], SW_HIDE);
		ShowWindow(hwndSplit[PanelSlot_Sidebar], SW_HIDE);
	}

	// Right chat slot: spans the full height too (reserved for P7).
	if (bPanelVisible[PanelSlot_Chat] && cx > NcScale(kEditorMinSize)) {
		const int w = PanelClampSize(iPanelSize[PanelSlot_Chat], cx);
		SetWindowPos(hwndSlot[PanelSlot_Chat], nullptr, x + cx - w, y, w, cy, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
		SetWindowPos(hwndSplit[PanelSlot_Chat], nullptr, x + cx - w - split, y, split, cy, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
		cx -= w + split;
	} else {
		ShowWindow(hwndSlot[PanelSlot_Chat], SW_HIDE);
		ShowWindow(hwndSplit[PanelSlot_Chat], SW_HIDE);
	}

	// Bottom panel: below the editor, between sidebar and chat.
	if (bPanelVisible[PanelSlot_Bottom] && cy > NcScale(kEditorMinSize)) {
		const int h = PanelClampSize(iPanelSize[PanelSlot_Bottom], cy);
		SetWindowPos(hwndSlot[PanelSlot_Bottom], nullptr, x, y + cy - h, cx, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
		SetWindowPos(hwndSplit[PanelSlot_Bottom], nullptr, x, y + cy - h - split, cx, split, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
		cy -= h + split;
	} else {
		ShowWindow(hwndSlot[PanelSlot_Bottom], SW_HIDE);
		ShowWindow(hwndSplit[PanelSlot_Bottom], SW_HIDE);
	}

	*px = x;
	*py = y;
	*pcx = cx;
	*pcy = cy;
}
