// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Results.cpp - docked "search results" panel
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include "SciCall.h"
#include "config.h"
#include "Helpers.h"
#include "NotaUtil.h"
#include "DarkMode.h"
#include "UiTheme.h"
#include "NotaCode.h"
#include "Tabs.h"
#include "Results.h"

#define RESULTS_CLASS_NAME	L"NP4Results"

extern HWND hwndMain;
extern HWND hwndEdit;

// sizes in px at 96 DPI
static const int kTitleH = 30;
static const int kSummaryH = 24;
static const int kGroupH = 26;
static const int kMatchH = 24;
static const int kPadX = 10;
static const int kPanelH = 250;
static const int kMaxMatches = 5000;	// rows stored in the panel
static const int kMaxLineChars = 200;	// line text kept for a match

enum {
	ResultItem_Group = 1,
	ResultItem_Match = 2,
};

struct ResultItem {
	int kind;
	HANDLE doc;			// document owning the match (may be closed later); null for on-disk matches
	intptr_t pos;		// match start, byte offset in the document
	int lenBytes;		// match length in bytes
	int line;			// 1-based line number
	int count;			// group only: number of matches
	int hlStart;		// match offset inside text, in wide chars
	int hlLen;			// match length inside text, in wide chars
	int occ;			// file matches: 0-based occurrence of the query on the line
	std::wstring file;	// file matches: path to open on jump
	std::wstring text;	// group: file path; match: line text
};

static HWND hwndResults;
static std::vector<ResultItem> g_items;
static std::wstring g_query;
static int g_totalMatches;
static int g_fileCount;
static int g_searchCount;
static int g_scroll;
static int g_sel = -1;
static int g_lastGroup = -1;
static bool g_bVisible;

static HFONT ResultsBoldFont() noexcept {
	return UiTheme_Font(UiFont_BodyBold);
}

// ---------------------------------------------------------------- geometry

static int ResultsRowHeight(int kind) noexcept {
	return NcScale(kind == ResultItem_Group ? kGroupH : kMatchH);
}

static int ResultsHeaderHeight() noexcept {
	return NcScale(kTitleH) + NcScale(kSummaryH);
}

static int ResultsContentHeight() noexcept {
	int total = 0;
	for (size_t i = 0; i < g_items.size(); i++) {
		total += ResultsRowHeight(g_items[i].kind);
	}
	return total;
}

static int ResultsPageHeight() noexcept {
	if (hwndResults == nullptr) {
		return 0;
	}
	RECT rc;
	GetClientRect(hwndResults, &rc);
	const int h = (rc.bottom - rc.top) - ResultsHeaderHeight();
	return (h > 0) ? h : 0;
}

static int ResultsMaxScroll() noexcept {
	const int content = ResultsContentHeight();
	const int page = ResultsPageHeight();
	return (content > page) ? (content - page) : 0;
}

static void ResultsClampScroll() noexcept {
	if (g_scroll < 0) {
		g_scroll = 0;
	}
	const int maxScroll = ResultsMaxScroll();
	if (g_scroll > maxScroll) {
		g_scroll = maxScroll;
	}
}

static void ResultsUpdateScroll() noexcept {
	if (hwndResults == nullptr) {
		return;
	}
	ResultsClampScroll();
	const int content = ResultsContentHeight();
	const int page = ResultsPageHeight();
	SCROLLINFO si;
	si.cbSize = sizeof(si);
	si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
	si.nMin = 0;
	si.nMax = (content > 0) ? (content - 1) : 0;
	si.nPage = (page > 0) ? static_cast<UINT>(page) : 1U;
	si.nPos = g_scroll;
	SetScrollInfo(hwndResults, SB_VERT, &si, TRUE);
}

static void ResultsEnsureVisible(int index) noexcept {
	if (index < 0 || index >= static_cast<int>(g_items.size())) {
		return;
	}
	int top = 0;
	for (int i = 0; i < index; i++) {
		top += ResultsRowHeight(g_items[static_cast<size_t>(i)].kind);
	}
	const int bottom = top + ResultsRowHeight(g_items[static_cast<size_t>(index)].kind);
	const int page = ResultsPageHeight();
	if (top < g_scroll) {
		g_scroll = top;
	} else if (bottom > g_scroll + page) {
		g_scroll = bottom - page;
	}
	ResultsClampScroll();
	ResultsUpdateScroll();
}

// ------------------------------------------------------------------ jump

static void ResultsJumpFile(const ResultItem &it) noexcept {
	if (it.file.empty()) {
		return;
	}
	if (!FileLoad(FileLoadFlag_Default, it.file.c_str())) {
		return;
	}
	Sci_Line line = (it.line > 0) ? static_cast<Sci_Line>(it.line - 1) : 0;
	const Sci_Line lineCount = SciCall_GetLineCount();
	if (line >= lineCount) {
		line = (lineCount > 0) ? (lineCount - 1) : 0;
	}
	bool selected = false;
	if (!g_query.empty()) {
		const UINT cp = SciCall_GetCodePage();
		const int codepage = (cp != 0) ? static_cast<int>(cp) : CP_ACP;
		const int qlen = static_cast<int>(g_query.size());
		const int nq = WideCharToMultiByte(codepage, 0, g_query.c_str(), qlen, nullptr, 0, nullptr, nullptr);
		if (nq > 0) {
			std::string needle(static_cast<size_t>(nq), '\0');
			WideCharToMultiByte(codepage, 0, g_query.c_str(), qlen, &needle[0], nq, nullptr, nullptr);
			const Sci_Position lineStart = SciCall_PositionFromLine(line);
			const Sci_Position lineEnd = SciCall_GetLineEndPosition(line);
			Sci_Position from = lineStart;
			const int wanted = (it.occ > 0) ? it.occ : 0;
			int seen = 0;
			while (from <= lineEnd && nq > 0) {
				Sci_TextToFindFull ttf = { { from, lineEnd }, needle.c_str(), static_cast<Sci_PositionU>(needle.size()), { 0, 0 } };
				const Sci_Position pos = SciCall_FindTextFull(0, &ttf);
				if (pos < 0) {
					break;
				}
				if (seen >= wanted) {
					SciCall_SetSel(pos + static_cast<Sci_Position>(needle.size()), pos);
					SciCall_EnsureVisibleEnforcePolicy(line);
					selected = true;
					break;
				}
				seen++;
				from = pos + static_cast<Sci_Position>(needle.size());
				if (from <= pos) {
					from = pos + 1;
				}
			}
		}
	}
	if (!selected) {
		SciCall_EnsureVisibleEnforcePolicy(line);
	}
}

static void ResultsJump(int index) noexcept {
	if (index < 0 || index >= static_cast<int>(g_items.size())) {
		return;
	}
	const ResultItem &it = g_items[static_cast<size_t>(index)];
	if (it.kind != ResultItem_Match) {
		return;
	}
	if (it.doc != nullptr) {
		if (TabsIsEnabled()) {
			if (!TabsActivateDoc(it.doc)) {
				return;	// the tab that owned this result was closed
			}
		} else {
			const HANDLE curDoc = reinterpret_cast<HANDLE>(static_cast<INT_PTR>(SciCall(SCI_GETDOCPOINTER, 0, 0)));
			if (curDoc != it.doc) {
				SciCall_SetDocPointer(it.doc);
			}
		}
		if (it.pos >= 0) {
			const Sci_Position pos = static_cast<Sci_Position>(it.pos);
			SciCall_SetSel(pos + it.lenBytes, pos);
			SciCall_EnsureVisibleEnforcePolicy(SciCall_LineFromPosition(pos));
		} else if (it.line > 0) {
			SciCall_EnsureVisibleEnforcePolicy(it.line - 1);
		}
	} else if (!it.file.empty()) {
		ResultsJumpFile(it);
	}
	if (hwndEdit != nullptr && IsWindow(hwndEdit)) {
		SetFocus(hwndEdit);
	}
}

// ----------------------------------------------------------------- paint

static int ResultsDrawRun(HDC hdc, int x, int y, LPCWSTR text, int len, COLORREF color, HFONT font) noexcept {
	if (len < 0) {
		len = lstrlenW(text);
	}
	if (len <= 0) {
		return 0;
	}
	const HGDIOBJ hOld = SelectObject(hdc, font);
	SetTextColor(hdc, color);
	SIZE sz;
	GetTextExtentPoint32W(hdc, text, len, &sz);
	TextOutW(hdc, x, y, text, len);
	SelectObject(hdc, hOld);
	return sz.cx;
}

static void ResultsDraw(HDC hdc, int w, int h) noexcept {
	if (w <= 0 || h <= 0) {
		return;
	}

	HDC mem = CreateCompatibleDC(hdc);
	HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
	const HGDIOBJ hOldBmp = SelectObject(mem, bmp);

	const UiColors &uiColors = UiTheme_Colors();
	const COLORREF crBack = uiColors.surface;
	const COLORREF crTitleBack = uiColors.window;
	const COLORREF crText = uiColors.text;
	const COLORREF crDim = uiColors.textMuted;
	const COLORREF crLine = uiColors.border;
	const COLORREF crLineNo = uiColors.warn;
	const COLORREF crMatch = uiColors.danger;
	const COLORREF crSelBack = UiTheme_Blend(uiColors.surface, uiColors.accent, 24);

	HBRUSH hbr = CreateSolidBrush(crBack);
	RECT rcClient = { 0, 0, w, h };
	FillRect(mem, &rcClient, hbr);
	DeleteObject(hbr);

	const HFONT hFont = UiTheme_Font(UiFont_Body);
	HFONT hFontBold = ResultsBoldFont();
	if (hFontBold == nullptr) {
		hFontBold = hFont;
	}
	SelectObject(mem, hFont);
	SetBkMode(mem, TRANSPARENT);
	TEXTMETRIC tm;
	GetTextMetrics(mem, &tm);
	const int textH = tm.tmHeight;

	const int titleH = NcScale(kTitleH);
	const int summaryH = NcScale(kSummaryH);
	const int padX = NcScale(kPadX);

	// title strip
	RECT rcTitle = { 0, 0, w, titleH };
	hbr = CreateSolidBrush(crTitleBack);
	FillRect(mem, &rcTitle, hbr);
	DeleteObject(hbr);
	hbr = CreateSolidBrush(crLine);
	RECT rcLineTop = { 0, 0, w, 1 };
	FillRect(mem, &rcLineTop, hbr);
	RECT rcLineTitle = { 0, titleH - 1, w, titleH };
	FillRect(mem, &rcLineTitle, hbr);
	RECT rcLineSum = { 0, titleH + summaryH - 1, w, titleH + summaryH };
	FillRect(mem, &rcLineSum, hbr);
	DeleteObject(hbr);

	WCHAR szTitle[96];
	if (UiIsChinese()) {
		wsprintfW(szTitle, L"搜索结果 - (匹配%d次)", g_totalMatches);
	} else {
		wsprintfW(szTitle, L"Search Results - (%d matches)", g_totalMatches);
	}
	SetTextColor(mem, crDim);
	RECT rcTitleText = { padX, 0, w - titleH, titleH };
	DrawTextW(mem, szTitle, -1, &rcTitleText, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
	RECT rcClose = { w - titleH, 0, w, titleH };
	DrawTextW(mem, L"\x00D7", 1, &rcClose, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

	// summary line
	WCHAR szSummary[420];
	if (UiIsChinese()) {
		if (g_totalMatches > 0) {
			wsprintfW(szSummary, L"搜索 \"%.200s\"（%d 个文件中匹配到%d次，总计查找%d次）",
				g_query.c_str(), g_fileCount, g_totalMatches, g_searchCount);
		} else {
			wsprintfW(szSummary, L"搜索 \"%.200s\"（没有匹配，总计查找%d次）", g_query.c_str(), g_searchCount);
		}
	} else if (g_totalMatches > 0) {
		wsprintfW(szSummary, L"Search \"%.200s\" (%d matches in %d files, %d searches)",
			g_query.c_str(), g_totalMatches, g_fileCount, g_searchCount);
	} else {
		wsprintfW(szSummary, L"Search \"%.200s\" (no matches, %d searches)", g_query.c_str(), g_searchCount);
	}
	SetTextColor(mem, crText);
	RECT rcSummary = { padX, titleH, w - padX, titleH + summaryH };
	DrawTextW(mem, szSummary, -1, &rcSummary, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);

	// rows
	const int itemsTop = titleH + summaryH;
	const int saved = SaveDC(mem);
	IntersectClipRect(mem, 0, itemsTop, w, h);
	int y = itemsTop - g_scroll;
	for (size_t i = 0; i < g_items.size(); i++) {
		const ResultItem &it = g_items[i];
		const int rowH = ResultsRowHeight(it.kind);
		const int top = y;
		y += rowH;
		if (y <= itemsTop) {
			continue;
		}
		if (top >= h) {
			break;
		}
		const int textY = top + (rowH - textH) / 2;
		if (it.kind == ResultItem_Group) {
			WCHAR buf[MAX_PATH + 64];
			if (UiIsChinese()) {
				wsprintfW(buf, L"%s （匹配%d次）", it.text.c_str(), it.count);
			} else {
				wsprintfW(buf, L"%s  (%d matches)", it.text.c_str(), it.count);
			}
			ResultsDrawRun(mem, padX, textY, buf, -1, crText, hFontBold);
		} else {
			if (static_cast<int>(i) == g_sel) {
				RECT rcRow = { 0, top, w, top + rowH };
				hbr = CreateSolidBrush(crSelBack);
				FillRect(mem, &rcRow, hbr);
				DeleteObject(hbr);
			}
			WCHAR num[32];
			if (UiIsChinese()) {
				wsprintfW(num, L"行 %d: ", it.line);
			} else {
				wsprintfW(num, L"Line %d: ", it.line);
			}
			int x = padX + ResultsDrawRun(mem, padX, textY, num, -1, crLineNo, hFont);
			const std::wstring &t = it.text;
			const int total = static_cast<int>(t.size());
			int hs = it.hlStart;
			int hl = it.hlLen;
			if (hs < 0) hs = 0;
			if (hs > total) hs = total;
			if (hl < 0) hl = 0;
			if (hs + hl > total) hl = total - hs;
			if (hs > 0) {
				x += ResultsDrawRun(mem, x, textY, t.c_str(), hs, crText, hFont);
			}
			if (hl > 0) {
				x += ResultsDrawRun(mem, x, textY, t.c_str() + hs, hl, crMatch, hFontBold);
			}
			if (total > hs + hl) {
				ResultsDrawRun(mem, x, textY, t.c_str() + hs + hl, total - hs - hl, crText, hFont);
			}
		}
	}
	RestoreDC(mem, saved);

	BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
	SelectObject(mem, hOldBmp);
	DeleteObject(bmp);
	DeleteDC(mem);
}

static void ResultsPaint(HWND hwnd) noexcept {
	PAINTSTRUCT ps;
	HDC hdc = BeginPaint(hwnd, &ps);
	RECT rc;
	GetClientRect(hwnd, &rc);
	ResultsDraw(hdc, rc.right - rc.left, rc.bottom - rc.top);
	EndPaint(hwnd, &ps);
}

// ---------------------------------------------------------------- wndproc

static LRESULT CALLBACK ResultsWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	switch (umsg) {
	case WM_ERASEBKGND:
		return 1;

	case WM_PAINT:
		ResultsPaint(hwnd);
		return 0;

	case WM_PRINTCLIENT: {
		RECT rc;
		GetClientRect(hwnd, &rc);
		ResultsDraw(reinterpret_cast<HDC>(wParam), rc.right - rc.left, rc.bottom - rc.top);
		return 0;
	}

	case WM_SIZE:
		ResultsClampScroll();
		ResultsUpdateScroll();
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;

	case WM_GETDLGCODE:
		return DLGC_WANTARROWS | DLGC_WANTCHARS;

	case WM_LBUTTONDOWN: {
		const int x = GET_X_LPARAM(lParam);
		const int y = GET_Y_LPARAM(lParam);
		RECT rc;
		GetClientRect(hwnd, &rc);
		const int titleH = NcScale(kTitleH);
		if (y < titleH && x >= rc.right - titleH) {
			ResultsHide();
			return 0;
		}
		SetFocus(hwnd);
		const int headerH = ResultsHeaderHeight();
		if (y >= headerH) {
			int top = headerH - g_scroll;
			for (size_t i = 0; i < g_items.size(); i++) {
				const int rowH = ResultsRowHeight(g_items[i].kind);
				if (y >= top && y < top + rowH) {
					if (g_items[i].kind == ResultItem_Match) {
						g_sel = static_cast<int>(i);
						InvalidateRect(hwnd, nullptr, FALSE);
						ResultsJump(g_sel);
					}
					break;
				}
				if (top > y) {
					break;
				}
				top += rowH;
			}
		}
		return 0;
	}

	case WM_MOUSEWHEEL: {
		const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
		if (delta != 0) {
			g_scroll -= (delta / WHEEL_DELTA) * NcScale(kMatchH) * 3;
			ResultsClampScroll();
			ResultsUpdateScroll();
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		return 0;
	}

	case WM_VSCROLL: {
		SCROLLINFO si;
		si.cbSize = sizeof(si);
		si.fMask = SIF_ALL;
		GetScrollInfo(hwnd, SB_VERT, &si);
		const int lineH = NcScale(kMatchH);
		const int page = static_cast<int>(si.nPage);
		int pos = g_scroll;
		switch (LOWORD(wParam)) {
		case SB_LINEUP: pos -= lineH; break;
		case SB_LINEDOWN: pos += lineH; break;
		case SB_PAGEUP: pos -= (page > lineH) ? (page - lineH) : lineH; break;
		case SB_PAGEDOWN: pos += (page > lineH) ? (page - lineH) : lineH; break;
		case SB_THUMBTRACK:
		case SB_THUMBPOSITION: pos = static_cast<int>(si.nTrackPos); break;
		case SB_TOP: pos = 0; break;
		case SB_BOTTOM: pos = ResultsMaxScroll(); break;
		default: break;
		}
		g_scroll = pos;
		ResultsClampScroll();
		ResultsUpdateScroll();
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}

	case WM_KEYDOWN: {
		const int n = static_cast<int>(g_items.size());
		switch (wParam) {
		case VK_ESCAPE:
			ResultsHide();
			return 0;
		case VK_RETURN:
			if (g_sel >= 0) {
				ResultsJump(g_sel);
			}
			return 0;
		case VK_DOWN:
		case VK_UP: {
			const int step = (wParam == VK_DOWN) ? 1 : -1;
			int i = (g_sel < 0) ? ((step > 0) ? 0 : n - 1) : (g_sel + step);
			while (i >= 0 && i < n && g_items[static_cast<size_t>(i)].kind != ResultItem_Match) {
				i += step;
			}
			if (i >= 0 && i < n) {
				g_sel = i;
				ResultsEnsureVisible(g_sel);
				InvalidateRect(hwnd, nullptr, FALSE);
			}
			return 0;
		}
		case VK_NEXT:
			g_scroll += NcScale(kMatchH) * 6;
			break;
		case VK_PRIOR:
			g_scroll -= NcScale(kMatchH) * 6;
			break;
		case VK_HOME:
			g_scroll = 0;
			break;
		case VK_END:
			g_scroll = ResultsMaxScroll();
			break;
		default:
			return 0;
		}
		ResultsClampScroll();
		ResultsUpdateScroll();
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}

	case WM_DESTROY:
		hwndResults = nullptr;
		g_bVisible = false;
		return 0;

	default:
		break;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

// -------------------------------------------------------------------- API

void ResultsInit(HWND hwndParent) noexcept {
	if (hwndResults != nullptr) {
		return;
	}
	WNDCLASSEXW wc;
	ZeroMemory(&wc, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpfnWndProc = ResultsWndProc;
	wc.lpszClassName = RESULTS_CLASS_NAME;
	RegisterClassExW(&wc);
	hwndResults = CreateWindowExW(0, RESULTS_CLASS_NAME, nullptr,
		WS_CHILD | WS_CLIPSIBLINGS | WS_VSCROLL,
		0, 0, 0, 0, hwndParent,
		reinterpret_cast<HMENU>(static_cast<INT_PTR>(0x7A30)), GetModuleHandleW(nullptr), nullptr);
}

bool ResultsIsVisible() noexcept {
	return hwndResults != nullptr && g_bVisible;
}

int ResultsHeight() noexcept {
	return ResultsIsVisible() ? NcScale(kPanelH) : 0;
}

void ResultsShow() noexcept {
	if (hwndResults == nullptr) {
		return;
	}
	if (!g_bVisible) {
		g_bVisible = true;
		ShowWindow(hwndResults, SW_SHOWNA);
		if (hwndMain != nullptr) {
			SendWMSize(hwndMain);
		}
	}
	ResultsUpdateScroll();
}

void ResultsHide() noexcept {
	if (hwndResults == nullptr) {
		return;
	}
	const bool wasVisible = g_bVisible;
	g_bVisible = false;
	ShowWindow(hwndResults, SW_HIDE);
	if (wasVisible && hwndMain != nullptr) {
		SendWMSize(hwndMain);
	}
	if (hwndEdit != nullptr && GetFocus() == hwndResults) {
		SetFocus(hwndEdit);
	}
}

void ResultsToggle() noexcept {
	if (hwndResults == nullptr) {
		return;
	}
	if (g_bVisible) {
		ResultsHide();
	} else {
		ResultsShow();
	}
}

void ResultsLayout(int x, int y, int cx, int cy) noexcept {
	if (hwndResults != nullptr) {
		SetWindowPos(hwndResults, nullptr, x, y, (cx > 0) ? cx : 0, (cy > 0) ? cy : 0, SWP_NOZORDER | SWP_NOACTIVATE);
	}
}

void ResultsBegin(const WCHAR *query, bool bNewSearch) noexcept {
	g_items.clear();
	g_query = (query != nullptr) ? query : L"";
	g_totalMatches = 0;
	g_fileCount = 0;
	g_lastGroup = -1;
	g_sel = -1;
	g_scroll = 0;
	if (!g_bVisible) {
		g_searchCount = 0;	// a fresh panel session starts counting again
	}
	if (bNewSearch) {
		g_searchCount++;
	}
	if (hwndResults != nullptr) {
		ResultsShow();
		ResultsUpdateScroll();
		InvalidateRect(hwndResults, nullptr, TRUE);
	}
}

static void ResultsAddMatchInternal(HANDLE doc, const WCHAR *file, int line, intptr_t pos, int colBytes,
	int lenBytes, const char *lineText, int lineLen, UINT codepage, int occ) noexcept {
	if (g_totalMatches >= kMaxMatches) {
		return;
	}

	const std::wstring fileStr = (file != nullptr && *file != L'\0') ? file : UiText(L"Untitled", L"未命名");
	const bool bDiskMatch = (doc == nullptr);
	bool bNewGroup = (g_lastGroup < 0);
	if (!bNewGroup) {
		const ResultItem &last = g_items[static_cast<size_t>(g_lastGroup)];
		if (last.kind != ResultItem_Group) {
			bNewGroup = true;
		} else if (bDiskMatch) {
			bNewGroup = (last.doc != nullptr || last.text != fileStr);
		} else {
			bNewGroup = (last.doc != doc);
		}
	}
	if (bNewGroup) {
		ResultItem grp;
		grp.kind = ResultItem_Group;
		grp.doc = doc;
		grp.pos = 0;
		grp.lenBytes = 0;
		grp.line = 0;
		grp.count = 0;
		grp.hlStart = 0;
		grp.hlLen = 0;
		grp.occ = 0;
		grp.text = fileStr;
		g_items.push_back(std::move(grp));
		g_lastGroup = static_cast<int>(g_items.size()) - 1;
		g_fileCount++;
	}
	g_items[static_cast<size_t>(g_lastGroup)].count++;

	ResultItem it;
	it.kind = ResultItem_Match;
	it.doc = doc;
	it.pos = pos;
	it.lenBytes = (lenBytes > 0) ? lenBytes : 0;
	it.line = line;
	it.count = 0;
	it.hlStart = 0;
	it.hlLen = 0;
	it.occ = (occ >= 0) ? occ : 0;
	if (bDiskMatch) {
		it.file = fileStr;
	}

	const UINT cp = (codepage != 0) ? codepage : CP_ACP;
	if (lineText != nullptr && lineLen > 0) {
		const int wn = MultiByteToWideChar(cp, 0, lineText, lineLen, nullptr, 0);
		if (wn > 0) {
			it.text.resize(static_cast<size_t>(wn));
			MultiByteToWideChar(cp, 0, lineText, lineLen, &it.text[0], wn);
		}
	}
	for (WCHAR &c : it.text) {
		if (c == L'\t' || c == L'\r' || c == L'\n') {
			c = L' ';
		}
	}
	while (!it.text.empty() && it.text.back() == L' ') {
		it.text.pop_back();
	}
	if (static_cast<int>(it.text.size()) > kMaxLineChars) {
		it.text.resize(kMaxLineChars);
		it.text += L"...";
	}

	if (lineText != nullptr && lineLen > 0 && colBytes >= 0) {
		const int matchStart = (colBytes < lineLen) ? colBytes : lineLen;
		if (matchStart > 0) {
			const int wPrefix = MultiByteToWideChar(cp, 0, lineText, matchStart, nullptr, 0);
			if (wPrefix > 0) {
				it.hlStart = wPrefix;
			}
		}
		const int matchBytes = ((matchStart + lenBytes) <= lineLen) ? lenBytes : (lineLen - matchStart);
		if (matchBytes > 0) {
			const int wMatch = MultiByteToWideChar(cp, 0, lineText + matchStart, matchBytes, nullptr, 0);
			if (wMatch > 0) {
				it.hlLen = wMatch;
			}
		}
	}

	g_items.push_back(std::move(it));
	g_totalMatches++;
	if (hwndResults != nullptr) {
		InvalidateRect(hwndResults, nullptr, FALSE);
	}
}

void ResultsAddMatch(HANDLE doc, const WCHAR *file, int line, intptr_t pos, int colBytes, int lenBytes,
	const char *lineText, int lineLen, UINT codepage) noexcept {
	ResultsAddMatchInternal(doc, file, line, pos, colBytes, lenBytes, lineText, lineLen, codepage, -1);
}

void ResultsAddFileMatch(const WCHAR *file, int line, int occ, int colBytes, int lenBytes,
	const char *lineText, int lineLen, UINT codepage) noexcept {
	ResultsAddMatchInternal(nullptr, file, line, 0, colBytes, lenBytes, lineText, lineLen, codepage, occ);
}

void ResultsFinish() noexcept {
	if (hwndResults == nullptr) {
		return;
	}
	ResultsClampScroll();
	ResultsUpdateScroll();
	InvalidateRect(hwndResults, nullptr, TRUE);
}
