// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Search.cpp - search text in the current file, open tabs or a folder
//
//  Alt+Shift+F opens a quick-pick style popup searching the current file
//  and all open tabs. "Search in Folder" from the file tree scopes the same
//  popup to a folder and recursively scans text files inside it (UTF-8,
//  ANSI and UTF-16; binary files, .git and node_modules are skipped).
//
//  Typing filters live; the Aa / ab toggles next to the field switch to
//  case-sensitive and whole-word matching (Alt+C / Alt+W), like VS Code; click a row or press
//  Enter to jump to the match, activating the owning tab or opening the
//  file from disk. Up/Down, PgUp/PgDn, mouse wheel and Esc are supported.
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>
#include <cstring>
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
#include "Workspace.h"
#include "Remote.h"
#include "NotaCode.h"
#include "Tabs.h"
#include "Search.h"

#define SEARCH_CLASS_NAME		L"NP4Search"
#define SEARCH_EDIT_ID			1
#define SEARCH_MAX_RESULTS		500
#define SEARCH_MAX_DOC_BYTES	(4 * 1024 * 1024)
#define SEARCH_MAX_LINE_CHARS	160
#define SEARCH_MAX_TABS			128
#define SEARCH_MAX_FOLDER_FILES	8000

// Logical layout metrics (scaled through NcScale at paint/layout time).
static const int kSearchInputH = 54;
static const int kSearchRowH = 46;
static const int kSearchFooterH = 34;
static const int kSearchEmptyListH = 92;
static const int kSearchMaxRows = 7;

extern HWND hwndEdit;

struct SearchHit {
	HANDLE doc;
	Sci_Position pos;		// byte offset inside the document
	int matchLen;			// byte length of the match
	int line;				// 1-based line number
	bool bFile;				// true when the hit comes from a file on disk
	int colBytes;			// file hits: match offset inside line bytes (UTF-8)
	int lenBytes;			// file hits: match length in bytes
	int occ;				// file hits: 0-based occurrence of the query on the line
	std::wstring file;		// file hits: full path
	std::wstring displayPath;	// path shown in the result row
	std::wstring snippet;	// trimmed line preview
	int hlStart;			// match start inside snippet (wide chars)
	int hlLen;				// match length inside snippet (wide chars)
};

static HWND hwndSearch;
static HWND hwndSearchEdit;
static HWND g_searchOwner;
static WNDPROC g_searchEditOldProc;
static HWND g_searchPrevFocus;
static std::vector<SearchHit> g_hits;
static std::wstring g_status;
static bool g_searchFresh = true;
static HBRUSH g_editBrush;
static COLORREF g_editBrushColor = CLR_INVALID;
static int g_sel = -1;
static int g_scroll = 0;
static int g_hover = -1;
static bool g_trackingMouse = false;
static int g_winW = 0;
static int g_winH = 0;
static RECT g_editRect = {};
static RECT g_pillRect = {};
static RECT g_caseRect = {};
static RECT g_wordRect = {};
static bool g_matchCase = false;			// "Aa": case-sensitive plain text match
static bool g_wholeWord = false;			// "ab": whole-word match only
static std::wstring g_scopeFolder;			// empty = current file + open tabs
static std::vector<std::wstring> g_folderFiles;
static bool g_folderFilesReady = false;
static bool g_folderScanTruncated = false;

static LRESULT CALLBACK SearchWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept;
static LRESULT CALLBACK SearchEditProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept;

static bool SearchSkipDir(LPCWSTR name) noexcept {
	static const WCHAR *const kSkip[] = {
		L".git", L".svn", L".hg", L"node_modules", L".vs", L"__pycache__"
	};
	for (const WCHAR *skip : kSkip) {
		if (_wcsicmp(name, skip) == 0) {
			return true;
		}
	}
	return false;
}

static void SearchCollectFolderFiles() noexcept {
	g_folderFiles.clear();
	g_folderFilesReady = true;
	g_folderScanTruncated = false;
	if (g_scopeFolder.empty()) {
		return;
	}
	std::vector<std::wstring> stack;
	stack.push_back(g_scopeFolder);
	while (!stack.empty() && g_folderFiles.size() < SEARCH_MAX_FOLDER_FILES) {
		std::wstring dir = std::move(stack.back());
		stack.pop_back();
		std::wstring pattern = dir;
		if (!pattern.empty() && pattern.back() != L'\\' && pattern.back() != L'/') {
			pattern += L'\\';
		}
		pattern += L'*';
		WIN32_FIND_DATAW fd;
		HANDLE hFind = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
		if (hFind == INVALID_HANDLE_VALUE) {
			continue;
		}
		do {
			if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
				continue;
			}
			std::wstring full = dir;
			if (!full.empty() && full.back() != L'\\' && full.back() != L'/') {
				full += L'\\';
			}
			full += fd.cFileName;
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
				if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
					continue;
				}
				if (SearchSkipDir(fd.cFileName)) {
					continue;
				}
				stack.push_back(std::move(full));
			} else {
				g_folderFiles.push_back(std::move(full));
				if (g_folderFiles.size() >= SEARCH_MAX_FOLDER_FILES) {
					g_folderScanTruncated = true;
					break;
				}
			}
		} while (FindNextFileW(hFind, &fd));
		FindClose(hFind);
	}
	std::sort(g_folderFiles.begin(), g_folderFiles.end());
}

static bool SearchReadTextFile(LPCWSTR path, std::string &outUtf8) noexcept {
	outUtf8.clear();
	HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
	if (h == INVALID_HANDLE_VALUE) {
		return false;
	}
	LARGE_INTEGER size;
	if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0 || size.QuadPart > SEARCH_MAX_DOC_BYTES) {
		CloseHandle(h);
		return false;
	}
	std::vector<unsigned char> raw(static_cast<size_t>(size.QuadPart));
	DWORD total = 0;
	while (total < raw.size()) {
		DWORD got = 0;
		const DWORD want = static_cast<DWORD>(raw.size() - total);
		if (!ReadFile(h, raw.data() + total, want, &got, nullptr) || got == 0) {
			break;
		}
		total += got;
	}
	CloseHandle(h);
	raw.resize(total);
	if (raw.empty()) {
		return false;
	}

	// UTF-16 BOM: convert to UTF-8
	if (raw.size() >= 2 && ((raw[0] == 0xFF && raw[1] == 0xFE) || (raw[0] == 0xFE && raw[1] == 0xFF))) {
		const bool bLe = (raw[0] == 0xFF);
		size_t bytes = raw.size() - 2;
		bytes &= ~static_cast<size_t>(1);
		if (bytes == 0) {
			return false;
		}
		std::wstring wide(bytes / 2, L'\0');
		memcpy(&wide[0], raw.data() + 2, bytes);
		if (!bLe) {
			for (WCHAR &c : wide) {
				c = static_cast<WCHAR>((c >> 8) | (c << 8));
			}
		}
		const int wn = static_cast<int>(wide.size());
		const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wn, nullptr, 0, nullptr, nullptr);
		if (n <= 0) {
			return false;
		}
		outUtf8.resize(static_cast<size_t>(n));
		WideCharToMultiByte(CP_UTF8, 0, wide.data(), wn, &outUtf8[0], n, nullptr, nullptr);
		return true;
	}

	// binary sniff: NUL byte in the first 8 KiB
	const size_t probe = (raw.size() < 8192) ? raw.size() : 8192;
	for (size_t i = 0; i < probe; i++) {
		if (raw[i] == 0) {
			return false;
		}
	}
	size_t off = 0;
	if (raw.size() >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) {
		off = 3;
	}
	const char *data = reinterpret_cast<const char *>(raw.data() + off);
	const int len = static_cast<int>(raw.size() - off);
	if (len <= 0) {
		return false;
	}
	// valid UTF-8: keep bytes as-is
	if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, len, nullptr, 0) > 0) {
		outUtf8.assign(data, static_cast<size_t>(len));
		return true;
	}
	// fall back to system ANSI code page (e.g. GBK) and convert to UTF-8
	const int wn = MultiByteToWideChar(CP_ACP, 0, data, len, nullptr, 0);
	if (wn <= 0) {
		return false;
	}
	std::wstring wide(static_cast<size_t>(wn), L'\0');
	MultiByteToWideChar(CP_ACP, 0, data, len, &wide[0], wn);
	const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wn, nullptr, 0, nullptr, nullptr);
	if (n <= 0) {
		return false;
	}
	outUtf8.resize(static_cast<size_t>(n));
	WideCharToMultiByte(CP_UTF8, 0, wide.data(), wn, &outUtf8[0], n, nullptr, nullptr);
	return true;
}

static HBRUSH SearchEditBrush() noexcept {
	const COLORREF color = UiTheme_Colors().elevated;
	if (g_editBrush == nullptr || g_editBrushColor != color) {
		if (g_editBrush != nullptr) {
			DeleteObject(g_editBrush);
		}
		g_editBrush = CreateSolidBrush(color);
		g_editBrushColor = color;
	}
	return g_editBrush;
}

static int SearchMeasureText(HDC dc, LPCWSTR text, int len) noexcept {
	if (dc == nullptr || text == nullptr || len == 0) {
		return 0;
	}
	if (len < 0) {
		len = lstrlenW(text);
	}
	SIZE sz;
	if (!GetTextExtentPoint32W(dc, text, len, &sz)) {
		return 0;
	}
	return sz.cx;
}

static int SearchInputHeight() noexcept {
	return NcScale(kSearchInputH);
}

static int SearchRowHeight() noexcept {
	return NcScale(kSearchRowH);
}

static int SearchFooterHeight() noexcept {
	return NcScale(kSearchFooterH);
}

static int SearchVisibleRows() noexcept {
	int n = static_cast<int>(g_hits.size());
	if (n < 1) {
		n = 1;
	}
	if (n > kSearchMaxRows) {
		n = kSearchMaxRows;
	}
	return n;
}

static void SearchEnsureVisible(int index) noexcept {
	const int n = static_cast<int>(g_hits.size());
	const int vis = SearchVisibleRows();
	if (index < 0 || n <= 0) {
		g_scroll = 0;
		return;
	}
	if (index < g_scroll) {
		g_scroll = index;
	}
	if (index >= g_scroll + vis) {
		g_scroll = index - vis + 1;
	}
	int maxScroll = n - vis;
	if (maxScroll < 0) {
		maxScroll = 0;
	}
	if (g_scroll > maxScroll) {
		g_scroll = maxScroll;
	}
	if (g_scroll < 0) {
		g_scroll = 0;
	}
}

static void SearchMoveSelection(int delta) noexcept {
	const int n = static_cast<int>(g_hits.size());
	if (n <= 0) {
		return;
	}
	int next;
	if (g_sel < 0) {
		next = (delta >= 0) ? 0 : (n - 1);
	} else {
		next = g_sel + delta;
	}
	if (next < 0) {
		next = 0;
	}
	if (next >= n) {
		next = n - 1;
	}
	if (next != g_sel) {
		g_sel = next;
		SearchEnsureVisible(g_sel);
		if (hwndSearch != nullptr) {
			InvalidateRect(hwndSearch, nullptr, FALSE);
		}
	}
}

static int SearchRowFromPoint(int y) noexcept {
	if (g_hits.empty()) {
		return -1;
	}
	const int listTop = SearchInputHeight() + NcScale(4);
	if (y < listTop) {
		return -1;
	}
	const int idx = (y - listTop) / SearchRowHeight() + g_scroll;
	if (idx < 0 || idx >= static_cast<int>(g_hits.size())) {
		return -1;
	}
	if (idx >= g_scroll + SearchVisibleRows()) {
		return -1;
	}
	return idx;
}

static std::wstring SearchScopePillText() noexcept {
	const WCHAR *name = RemoteBaseNamePtr(g_scopeFolder.c_str());
	if (name == nullptr || *name == L'\0') {
		return g_scopeFolder;
	}
	return name;
}

static void SearchUpdateGeometry(bool reposition) noexcept {
	if (hwndSearch == nullptr) {
		return;
	}
	RECT rcOwner;
	if (g_searchOwner != nullptr && IsWindow(g_searchOwner)) {
		GetWindowRect(g_searchOwner, &rcOwner);
	} else {
		GetWindowRect(hwndSearch, &rcOwner);
	}
	const int ownerW = rcOwner.right - rcOwner.left;
	int newW = NcScale(760);
	if (ownerW > 0) {
		const int maxW = ownerW - NcScale(80);
		if (maxW > NcScale(360) && newW > maxW) {
			newW = maxW;
		}
	}
	const int inputH = SearchInputHeight();
	const int footerH = SearchFooterHeight();
	const int listH = g_hits.empty()
		? NcScale(kSearchEmptyListH)
		: (SearchVisibleRows() * SearchRowHeight() + NcScale(6));
	const int newH = inputH + listH + footerH;

	// Scope pill on the right of the search field.
	const int pillPad = NcScale(9);
	const int pillIcon = NcScale(14);
	const int pillGap = NcScale(5);
	int editLeft = NcScale(48);
	int editRight = newW - NcScale(18);
	g_pillRect = { 0, 0, 0, 0 };
	if (!g_scopeFolder.empty()) {
		const std::wstring label = SearchScopePillText();
		HDC dc = GetDC(hwndSearch);
		const HGDIOBJ oldFont = SelectObject(dc, UiTheme_Font(UiFont_Small));
		const int textW = SearchMeasureText(dc, label.c_str(), static_cast<int>(label.size()));
		SelectObject(dc, oldFont);
		ReleaseDC(hwndSearch, dc);
		int pillW = pillPad + pillIcon + pillGap + textW + pillPad;
		const int maxPill = NcScale(220);
		if (pillW > maxPill) {
			pillW = maxPill;
		}
		const int pillH = NcScale(26);
		g_pillRect = { newW - NcScale(14) - pillW, (inputH - pillH) / 2,
			newW - NcScale(14), (inputH + pillH) / 2 };
		editRight = g_pillRect.left - NcScale(10);
	}

	// Aa (match case) and ab (whole word) toggles, VS Code style.
	const int toggleH = NcScale(26);
	const int toggleW = NcScale(30);
	const int toggleGap = NcScale(4);
	const int toggleTop = (inputH - toggleH) / 2;
	const int toggleRight = (!g_scopeFolder.empty() && g_pillRect.right > g_pillRect.left)
		? (g_pillRect.left - NcScale(8))
		: (newW - NcScale(14));
	g_wordRect = { toggleRight - toggleW, toggleTop, toggleRight, toggleTop + toggleH };
	g_caseRect = { g_wordRect.left - toggleGap - toggleW, toggleTop, g_wordRect.left - toggleGap, toggleTop + toggleH };
	editRight = g_caseRect.left - NcScale(8);

	int editH = NcScale(28);
	HDC hdc = GetDC(hwndSearch);
	const HGDIOBJ oldFont = SelectObject(hdc, UiTheme_Font(UiFont_Body));
	TEXTMETRICW tm;
	if (GetTextMetricsW(hdc, &tm)) {
		editH = tm.tmHeight + NcScale(8);
		if (editH < NcScale(28)) {
			editH = NcScale(28);
		}
	}
	SelectObject(hdc, oldFont);
	ReleaseDC(hwndSearch, hdc);
	const int editTop = (inputH - editH) / 2;
	if (editRight < editLeft + NcScale(80)) {
		editRight = editLeft + NcScale(80);
	}
	g_editRect = { editLeft, editTop, editRight, editTop + editH };

	const bool bSizeChanged = (newW != g_winW || newH != g_winH);
	if (reposition || bSizeChanged) {
		int x, y;
		if (reposition) {
			x = rcOwner.left + (ownerW - newW) / 2;
			y = rcOwner.top + NcScale(84);
			if (y < rcOwner.top) {
				y = rcOwner.top;
			}
		} else {
			RECT cur;
			GetWindowRect(hwndSearch, &cur);
			x = cur.left;
			y = cur.top;
		}
		g_winW = newW;
		g_winH = newH;
		if (reposition) {
			SetWindowPos(hwndSearch, HWND_TOPMOST, x, y, newW, newH, SWP_SHOWWINDOW);
		} else {
			SetWindowPos(hwndSearch, nullptr, x, y, newW, newH, SWP_NOZORDER | SWP_NOACTIVATE);
		}
		const int radius = NcScale(12);
		HRGN rgn = CreateRoundRectRgn(0, 0, newW + 1, newH + 1, radius * 2, radius * 2);
		SetWindowRgn(hwndSearch, rgn, TRUE);
	}
	if (hwndSearchEdit != nullptr) {
		MoveWindow(hwndSearchEdit, g_editRect.left, g_editRect.top,
			g_editRect.right - g_editRect.left, g_editRect.bottom - g_editRect.top, TRUE);
	}
	InvalidateRect(hwndSearch, nullptr, FALSE);
}

static void SearchHide() noexcept {
	if (hwndSearch != nullptr && IsWindowVisible(hwndSearch)) {
		ShowWindow(hwndSearch, SW_HIDE);
	}
	if (g_searchPrevFocus != nullptr && IsWindow(g_searchPrevFocus)) {
		SetFocus(g_searchPrevFocus);
		g_searchPrevFocus = nullptr;
	}
}

static bool SearchIsWholeWord(const std::string &hay, int codepage, size_t pos, size_t len) noexcept;

static void SearchJumpCurrentDoc(int line, LPCWSTR query, int occ) noexcept {
	Sci_Line targetLine = (line > 0) ? static_cast<Sci_Line>(line - 1) : 0;
	const Sci_Line lineCount = SciCall_GetLineCount();
	if (targetLine >= lineCount) {
		targetLine = (lineCount > 0) ? (lineCount - 1) : 0;
	}
	bool selected = false;
	if (query != nullptr && *query != L'\0') {
		const UINT cp = SciCall_GetCodePage();
		const int codepage = (cp != 0) ? static_cast<int>(cp) : CP_ACP;
		const int qlen = lstrlenW(query);
		const int nq = WideCharToMultiByte(codepage, 0, query, qlen, nullptr, 0, nullptr, nullptr);
		if (nq > 0) {
			std::string needle(static_cast<size_t>(nq), '\0');
			WideCharToMultiByte(codepage, 0, query, qlen, &needle[0], nq, nullptr, nullptr);
			const Sci_Position lineStart = SciCall_PositionFromLine(targetLine);
			const Sci_Position lineEnd = SciCall_GetLineEndPosition(targetLine);
			std::string lineText;
			if (g_wholeWord && lineEnd > lineStart) {
				lineText.resize(static_cast<size_t>(lineEnd - lineStart));
				const Sci_TextRangeFull tr = { { lineStart, lineEnd }, &lineText[0] };
				SciCall_GetTextRangeFull(&tr);
			}
			const UINT findFlags = g_matchCase ? SCFIND_MATCHCASE : 0;
			Sci_Position from = lineStart;
			const int wanted = (occ > 0) ? occ : 0;
			int seen = 0;
			while (from <= lineEnd && nq > 0) {
				Sci_TextToFindFull ttf = { { from, lineEnd }, needle.c_str(), static_cast<Sci_PositionU>(needle.size()), { 0, 0 } };
				const Sci_Position pos = SciCall_FindTextFull(findFlags, &ttf);
				if (pos < 0) {
					break;
				}
				if (g_wholeWord
					&& !SearchIsWholeWord(lineText, codepage, static_cast<size_t>(pos - lineStart), needle.size())) {
					from = pos + 1;
					continue;
				}
				if (seen >= wanted) {
					SciCall_SetSel(pos + static_cast<Sci_Position>(needle.size()), pos);
					SciCall_EnsureVisibleEnforcePolicy(targetLine);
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
		SciCall_EnsureVisibleEnforcePolicy(targetLine);
	}
}

static void SearchOpenSelected() noexcept {
	if (g_hits.empty()) {
		return;
	}
	int sel = g_sel;
	if (sel < 0 || sel >= static_cast<int>(g_hits.size())) {
		sel = 0;
	}
	const SearchHit hit = g_hits[static_cast<size_t>(sel)];
	WCHAR query[256];
	query[0] = L'\0';
	if (hwndSearchEdit != nullptr) {
		GetWindowTextW(hwndSearchEdit, query, COUNTOF(query));
	}
	SearchHide();

	if (hit.bFile) {
		if (FileLoad(FileLoadFlag_Default, hit.file.c_str())) {
			SearchJumpCurrentDoc(hit.line, query, hit.occ);
			if (hwndEdit != nullptr && IsWindow(hwndEdit)) {
				SetFocus(hwndEdit);
			}
		}
		return;
	}

	// activate the tab that owns the document
	if (!TabsActivateDoc(hit.doc)) {
		HANDLE curDoc = reinterpret_cast<HANDLE>(static_cast<INT_PTR>(SciCall(SCI_GETDOCPOINTER, 0, 0)));
		if (curDoc != hit.doc) {
			SciCall_SetDocPointer(hit.doc);
		}
	}
	if (hit.pos >= 0) {
		SciCall_SetSel(hit.pos + hit.matchLen, hit.pos);
		const Sci_Line line = SciCall_LineFromPosition(hit.pos);
		SciCall_EnsureVisibleEnforcePolicy(line);
	}
	if (hwndEdit != nullptr && IsWindow(hwndEdit)) {
		SetFocus(hwndEdit);
	}
}

static void SearchFillHitDisplay(SearchHit &hit, const std::string &hay, int codepage,
	size_t ls, size_t le, size_t matchPos, size_t matchBytes, const std::wstring &displayPath) noexcept {
	std::wstring wide;
	const int lineBytes = static_cast<int>(le - ls);
	if (lineBytes > 0) {
		const int wlen = MultiByteToWideChar(codepage, 0, hay.data() + ls, lineBytes, nullptr, 0);
		if (wlen > 0) {
			wide.resize(static_cast<size_t>(wlen));
			MultiByteToWideChar(codepage, 0, hay.data() + ls, lineBytes, &wide[0], wlen);
		}
	}
	int wPrefix = 0;
	const int before = static_cast<int>(matchPos - ls);
	if (before > 0) {
		wPrefix = MultiByteToWideChar(codepage, 0, hay.data() + ls, before, nullptr, 0);
	}
	int wMatch = 0;
	const int mBytes = static_cast<int>(matchBytes);
	if (mBytes > 0) {
		wMatch = MultiByteToWideChar(codepage, 0, hay.data() + matchPos, mBytes, nullptr, 0);
	}
	for (WCHAR &ch : wide) {
		if (ch == L'\t') {
			ch = L' ';
		}
	}
	size_t lead = 0;
	while (lead < wide.size() && (wide[lead] == L' ' || wide[lead] == L'\r')) {
		lead++;
	}
	size_t end = wide.size();
	while (end > lead && (wide[end - 1] == L' ' || wide[end - 1] == L'\r')) {
		end--;
	}
	std::wstring clean = wide.substr(lead, end - lead);
	int hs = wPrefix - static_cast<int>(lead);
	if (hs < 0) {
		hs = 0;
	}
	int hl = (wMatch > 0) ? wMatch : 0;
	const int maxChars = SEARCH_MAX_LINE_CHARS;
	if (static_cast<int>(clean.size()) > maxChars) {
		if (hs + hl > maxChars - 4) {
			int start = hs - 24;
			if (start < 0) {
				start = 0;
			}
			const int maxStart = static_cast<int>(clean.size()) - maxChars;
			if (start > maxStart) {
				start = maxStart;
			}
			clean = L"..." + clean.substr(static_cast<size_t>(start), maxChars);
			hs = hs - start + 3;
		} else {
			clean.resize(maxChars);
			clean += L"...";
		}
	}
	if (hs > static_cast<int>(clean.size())) {
		hs = static_cast<int>(clean.size());
	}
	if (hl > static_cast<int>(clean.size()) - hs) {
		hl = static_cast<int>(clean.size()) - hs;
	}
	if (hs < 0) {
		hs = 0;
	}
	if (hl < 0) {
		hl = 0;
	}
	hit.displayPath = displayPath;
	hit.snippet = std::move(clean);
	hit.hlStart = hs;
	hit.hlLen = hl;
}

static std::wstring SearchOpenDisplayPath(const WCHAR *file) noexcept {
	if (file == nullptr || *file == L'\0') {
		return UiText(L"Untitled", L"未命名");
	}
	LPCWSTR ws = WorkspaceGetFolder();
	if (ws != nullptr && *ws != L'\0') {
		const size_t rootLen = lstrlenW(ws);
		if (_wcsnicmp(ws, file, rootLen) == 0 && (file[rootLen] == L'\\' || file[rootLen] == L'/')) {
			return file + rootLen + 1;
		}
	}
	return PathFindFileNameW(file);
}

static std::wstring SearchRelativePath(const std::wstring &full) noexcept {
	if (!g_scopeFolder.empty() && full.size() > g_scopeFolder.size()
		&& _wcsnicmp(full.c_str(), g_scopeFolder.c_str(), g_scopeFolder.size()) == 0
		&& (full[g_scopeFolder.size()] == L'\\' || full[g_scopeFolder.size()] == L'/')) {
		return full.substr(g_scopeFolder.size() + 1);
	}
	return full;
}

static void SearchDrawPathLine(HDC dc, const std::wstring &path, int x, int y, int clipRight,
	COLORREF dirColor, COLORREF baseColor) noexcept {
	if (path.empty()) {
		return;
	}
	size_t sep = path.find_last_of(L"\\/");
	const std::wstring dir = (sep == std::wstring::npos) ? L"" : path.substr(0, sep + 1);
	const std::wstring base = (sep == std::wstring::npos) ? path : path.substr(sep + 1);
	const int saved = SaveDC(dc);
	IntersectClipRect(dc, x - NcScale(2), y - NcScale(2), clipRight, y + NcScale(28));
	int cx = x;
	SelectObject(dc, UiTheme_Font(UiFont_Small));
	if (!dir.empty()) {
		SetTextColor(dc, dirColor);
		TextOutW(dc, cx, y, dir.c_str(), static_cast<int>(dir.size()));
		cx += SearchMeasureText(dc, dir.c_str(), static_cast<int>(dir.size()));
	}
	SelectObject(dc, UiTheme_Font(UiFont_SmallBold));
	if (!base.empty()) {
		SetTextColor(dc, baseColor);
		TextOutW(dc, cx, y, base.c_str(), static_cast<int>(base.size()));
	}
	RestoreDC(dc, saved);
}

static void SearchDrawSnippet(HDC dc, const SearchHit &hit, int x, int y, int clipRight, bool selected) noexcept {
	const UiColors &c = UiTheme_Colors();
	const std::wstring &s = hit.snippet;
	const int total = static_cast<int>(s.size());
	int hs = hit.hlStart;
	int hl = hit.hlLen;
	if (hs < 0) hs = 0;
	if (hs > total) hs = total;
	if (hl < 0) hl = 0;
	if (hs + hl > total) hl = total - hs;
	const COLORREF textColor = selected ? c.text : c.textMuted;
	const int saved = SaveDC(dc);
	IntersectClipRect(dc, x - NcScale(2), y - NcScale(2), clipRight, y + NcScale(28));
	int cx = x;
	SelectObject(dc, UiTheme_Font(UiFont_Body));
	SetTextColor(dc, textColor);
	if (hs > 0) {
		TextOutW(dc, cx, y, s.c_str(), hs);
		cx += SearchMeasureText(dc, s.c_str(), hs);
	}
	if (hl > 0) {
		SelectObject(dc, UiTheme_Font(UiFont_BodyBold));
		SetTextColor(dc, c.accent);
		TextOutW(dc, cx, y, s.c_str() + hs, hl);
		cx += SearchMeasureText(dc, s.c_str() + hs, hl);
		SelectObject(dc, UiTheme_Font(UiFont_Body));
		SetTextColor(dc, textColor);
	}
	if (hs + hl < total) {
		TextOutW(dc, cx, y, s.c_str() + hs + hl, total - hs - hl);
	}
	RestoreDC(dc, saved);
}

static void SearchDrawRow(HDC dc, int width, int rowTop, int index) noexcept {
	if (index < 0 || index >= static_cast<int>(g_hits.size())) {
		return;
	}
	const UiColors &c = UiTheme_Colors();
	const SearchHit &hit = g_hits[static_cast<size_t>(index)];
	const bool selected = (index == g_sel);
	const bool hover = (!selected && index == g_hover);
	const int rowH = SearchRowHeight();
	const int margin = NcScale(6);
	RECT rowRect = { margin, rowTop, width - margin, rowTop + rowH - NcScale(2) };
	if (selected || hover) {
		const COLORREF bg = selected
			? UiTheme_Blend(c.elevated, c.accent, 18)
			: UiTheme_Blend(c.elevated, c.text, 6);
		UiDraw::FillRoundRect(dc, rowRect, NcScale(7), bg, CLR_INVALID);
	}
	if (selected) {
		RECT bar = { rowRect.left + NcScale(2), rowTop + NcScale(10),
			rowRect.left + NcScale(5), rowTop + rowH - NcScale(12) };
		UiDraw::FillRoundRect(dc, bar, NcScale(2), c.accent, CLR_INVALID);
	}

	TEXTMETRICW tmSmall;
	TEXTMETRICW tmBody;
	SelectObject(dc, UiTheme_Font(UiFont_Small));
	GetTextMetricsW(dc, &tmSmall);
	SelectObject(dc, UiTheme_Font(UiFont_Body));
	GetTextMetricsW(dc, &tmBody);
	const int blockH = tmSmall.tmHeight + NcScale(4) + tmBody.tmHeight;
	const int line1Y = rowTop + (rowH - NcScale(2) - blockH) / 2;
	const int line2Y = line1Y + tmSmall.tmHeight + NcScale(4);

	const int contentLeft = NcScale(22);
	const int rightEdge = width - NcScale(22);
	WCHAR lineNo[32];
	if (UiIsChinese()) {
		wsprintfW(lineNo, L"行 %d", hit.line);
	} else {
		wsprintfW(lineNo, L"Ln %d", hit.line);
	}
	SelectObject(dc, UiTheme_Font(UiFont_Small));
	const int lineNoW = SearchMeasureText(dc, lineNo, -1);
	SetTextColor(dc, c.textDim);
	TextOutW(dc, rightEdge - lineNoW, line1Y, lineNo, static_cast<int>(wcslen(lineNo)));

	const int pathRight = rightEdge - lineNoW - NcScale(10);
	SearchDrawPathLine(dc, hit.displayPath, contentLeft, line1Y, pathRight, c.textMuted, c.text);
	SearchDrawSnippet(dc, hit, contentLeft, line2Y, rightEdge, selected);
}

static void SearchDrawEmptyList(HDC dc, int width, int listTop, int listH) noexcept {
	const UiColors &c = UiTheme_Colors();
	WCHAR query[256];
	query[0] = L'\0';
	if (hwndSearchEdit != nullptr) {
		GetWindowTextW(hwndSearchEdit, query, COUNTOF(query));
	}
	const bool bHasQuery = (query[0] != L'\0');
	const WCHAR *title;
	std::wstring subtitle;
	if (!bHasQuery) {
		if (!g_scopeFolder.empty()) {
			title = UiText(L"Search in Folder", L"在文件夹中搜索");
			subtitle = g_scopeFolder;
		} else {
			title = UiText(L"Search", L"搜索");
			subtitle = UiText(L"Current file and open tabs", L"当前文件和打开的标签页");
		}
	} else {
		title = UiText(L"No matches found", L"没有找到匹配项");
		subtitle = UiText(L"Try a different query", L"换个关键词试试");
	}
	const int centerY = listTop + listH / 2;
	RECT rcTitle = { NcScale(24), centerY - NcScale(24), width - NcScale(24), centerY };
	SelectObject(dc, UiTheme_Font(UiFont_BodyBold));
	SetTextColor(dc, c.textMuted);
	DrawTextW(dc, title, -1, &rcTitle, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
	RECT rcSub = { NcScale(24), centerY, width - NcScale(24), centerY + NcScale(22) };
	SelectObject(dc, UiTheme_Font(UiFont_Small));
	SetTextColor(dc, c.textDim);
	DrawTextW(dc, subtitle.c_str(), -1, &rcSub, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
}

static void SearchPaintWindow(HWND hwnd) noexcept {
	PAINTSTRUCT ps;
	HDC hdcWin = BeginPaint(hwnd, &ps);
	RECT rc;
	GetClientRect(hwnd, &rc);
	const int w = rc.right;
	const int h = rc.bottom;
	if (w <= 0 || h <= 0) {
		EndPaint(hwnd, &ps);
		return;
	}
	const UiColors &c = UiTheme_Colors();
	UiDraw::Surface surf;
	if (!UiDraw::Begin(hdcWin, rc, c.elevated, &surf)) {
		EndPaint(hwnd, &ps);
		return;
	}
	HDC dc = surf.dc;
	SetBkMode(dc, TRANSPARENT);
	SelectObject(dc, UiTheme_Font(UiFont_Body));

	const int radius = NcScale(12);
	UiDraw::FillRoundRect(dc, rc, radius, c.elevated, c.border);

	const int inputH = SearchInputHeight();
	const int footerH = SearchFooterHeight();
	const int listTop = inputH;
	const int listH = h - inputH - footerH;
	RECT sep = { 0, inputH - 1, w, inputH };
	UiDraw::FillRect(dc, sep, c.borderSubtle);

	// Search glyph on the left of the input.
	const int iconBox = NcScale(18);
	RECT iconRc = { NcScale(16), (inputH - iconBox) / 2, NcScale(16) + iconBox, (inputH + iconBox) / 2 };
	UiDraw::DrawIcon(dc, UiDraw::Icon_Search, iconRc, c.textMuted);

	// Subtle accent underline while the input owns focus.
	if (hwndSearchEdit != nullptr && GetFocus() == hwndSearchEdit && g_editRect.right > g_editRect.left) {
		RECT focusLine = { g_editRect.left, inputH - NcScale(3), g_editRect.right, inputH - NcScale(1) };
		UiDraw::FillRoundRect(dc, focusLine, NcScale(1),
			UiTheme_Blend(c.elevated, c.accent, 55), CLR_INVALID);
	}

	// Folder scope pill on the right.
	if (!g_scopeFolder.empty() && g_pillRect.right > g_pillRect.left) {
		UiDraw::FillRoundRect(dc, g_pillRect, NcScale(7),
			UiTheme_Blend(c.elevated, c.accent, 10), c.borderSubtle);
		const int smallIcon = NcScale(14);
		RECT ic = { g_pillRect.left + NcScale(8),
			(g_pillRect.top + g_pillRect.bottom - smallIcon) / 2,
			g_pillRect.left + NcScale(8) + smallIcon,
			(g_pillRect.top + g_pillRect.bottom + smallIcon) / 2 };
		UiDraw::DrawIcon(dc, UiDraw::Icon_Folder, ic, c.textMuted);
		const std::wstring label = SearchScopePillText();
		RECT tr = { ic.right + NcScale(5), g_pillRect.top, g_pillRect.right - NcScale(8), g_pillRect.bottom };
		SelectObject(dc, UiTheme_Font(UiFont_Small));
		SetTextColor(dc, c.textMuted);
		DrawTextW(dc, label.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
		SelectObject(dc, UiTheme_Font(UiFont_Body));
	}

	// Match case ("Aa") / whole word ("ab") toggles.
	{
		SelectObject(dc, UiTheme_Font(UiFont_Small));
		const RECT toggleRects[2] = { g_caseRect, g_wordRect };
		const WCHAR *const toggleLabels[2] = { L"Aa", L"ab" };
		const bool toggleOn[2] = { g_matchCase, g_wholeWord };
		for (int t = 0; t < 2; t++) {
			if (toggleRects[t].right <= toggleRects[t].left) {
				continue;
			}
			UiDraw::FillRoundRect(dc, toggleRects[t], NcScale(6),
				toggleOn[t] ? UiTheme_Blend(c.elevated, c.accent, 26) : c.elevated,
				toggleOn[t] ? c.accent : c.borderSubtle);
			SetTextColor(dc, toggleOn[t] ? c.text : c.textMuted);
			RECT textRc = toggleRects[t];
			DrawTextW(dc, toggleLabels[t], -1, &textRc,
				DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		}
		SelectObject(dc, UiTheme_Font(UiFont_Body));
	}

	if (g_hits.empty()) {
		SearchDrawEmptyList(dc, w, listTop, listH);
	} else {
		const int n = static_cast<int>(g_hits.size());
		const int vis = SearchVisibleRows();
		if (g_scroll > n - vis) {
			g_scroll = n - vis;
		}
		if (g_scroll < 0) {
			g_scroll = 0;
		}
		const int rowH = SearchRowHeight();
		const int rowsTop = listTop + NcScale(4);
		for (int i = g_scroll; i < g_scroll + vis && i < n; i++) {
			SearchDrawRow(dc, w, rowsTop + (i - g_scroll) * rowH, i);
		}
		if (n > vis) {
			const int trackTop = listTop + NcScale(6);
			const int trackBottom = listTop + listH - NcScale(6);
			const int trackH = trackBottom - trackTop;
			if (trackH > NcScale(16)) {
				int thumbH = trackH * vis / n;
				if (thumbH < NcScale(22)) {
					thumbH = NcScale(22);
				}
				const int maxScroll = n - vis;
				const int thumbTop = trackTop + ((maxScroll > 0) ? (trackH - thumbH) * g_scroll / maxScroll : 0);
				RECT track = { w - NcScale(8), trackTop, w - NcScale(5), trackBottom };
				UiDraw::FillRoundRect(dc, track, NcScale(2),
					UiTheme_Blend(c.elevated, c.text, 8), CLR_INVALID);
				RECT thumb = { w - NcScale(8), thumbTop, w - NcScale(5), thumbTop + thumbH };
				UiDraw::FillRoundRect(dc, thumb, NcScale(2),
					UiTheme_Blend(c.elevated, c.text, 30), CLR_INVALID);
			}
		}
	}

	// Footer: compact status on the left, key hints on the right.
	const int footerTop = h - footerH;
	RECT fsep = { NcScale(10), footerTop, w - NcScale(10), footerTop + 1 };
	UiDraw::FillRect(dc, fsep, c.borderSubtle);
	const std::wstring hints = UiText(L"\u2191\u2193 Select   Enter Open   Esc Close",
		L"\u2191\u2193 选择   Enter 打开   Esc 关闭");
	SelectObject(dc, UiTheme_Font(UiFont_Small));
	const int hintW = SearchMeasureText(dc, hints.c_str(), static_cast<int>(hints.size()));
	RECT rcHint = { w - NcScale(14) - hintW, footerTop + 1, w - NcScale(14), h };
	SetTextColor(dc, c.textDim);
	DrawTextW(dc, hints.c_str(), -1, &rcHint, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
	RECT rcStatus = { NcScale(16), footerTop + 1, w - NcScale(14) - hintW - NcScale(14), h };
	if (rcStatus.right > rcStatus.left) {
		SetTextColor(dc, c.textMuted);
		DrawTextW(dc, g_status.c_str(), -1, &rcStatus,
			DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
	}
	UiDraw::End(&surf);
	EndPaint(hwnd, &ps);
}

// Byte length of the character starting at `at` in document codepage text.
static size_t SearchCharLenAt(const std::string &hay, int codepage, size_t at) noexcept {
	if (at >= hay.size()) {
		return 0;
	}
	const unsigned char b = static_cast<unsigned char>(hay[at]);
	const size_t avail = hay.size() - at;
	if (codepage == CP_UTF8) {
		size_t len = 1;
		if ((b & 0xE0) == 0xC0) {
			len = 2;
		} else if ((b & 0xF0) == 0xE0) {
			len = 3;
		} else if ((b & 0xF8) == 0xF0) {
			len = 4;
		}
		return (len <= avail) ? len : 1;
	}
	if (IsDBCSLeadByteEx(static_cast<UINT>(codepage), b) && avail >= 2) {
		return 2;
	}
	return 1;
}

// Start offset of the character that ends right before `at`.
static size_t SearchCharStartBefore(const std::string &hay, int codepage, size_t at) noexcept {
	if (at == 0) {
		return 0;
	}
	if (at > hay.size()) {
		at = hay.size();
	}
	if (codepage == CP_UTF8) {
		size_t back = 1;
		while (back < 4 && at > back
			&& (static_cast<unsigned char>(hay[at - back]) & 0xC0) == 0x80) {
			back++;
		}
		return at - back;
	}
	if (at >= 2 && IsDBCSLeadByteEx(static_cast<UINT>(codepage), static_cast<unsigned char>(hay[at - 2]))) {
		return at - 2;
	}
	return at - 1;
}

// True when the character at `at` is a word character: ASCII letters, digits
// and underscore, plus any Unicode letter or digit (CJK ideographs, kana,
// hangul, accented Latin, ...). Punctuation and whitespace are not.
static bool SearchIsWordCharAt(const std::string &hay, int codepage, size_t at) noexcept {
	if (at >= hay.size()) {
		return false;
	}
	const size_t len = SearchCharLenAt(hay, codepage, at);
	WCHAR wch[4] = {};
	const int count = MultiByteToWideChar(static_cast<UINT>(codepage), 0, hay.data() + at,
		static_cast<int>(len), wch, COUNTOF(wch));
	if (count <= 0) {
		return false;
	}
	for (int i = 0; i < count; i++) {
		if (wch[i] == L'_') {
			return true;
		}
		if (wch[i] >= 0xD800 && wch[i] <= 0xDFFF) {
			return true;	// surrogate pair, e.g. CJK ext. B ideographs
		}
		WORD type = 0;
		if (GetStringTypeW(CT_CTYPE1, &wch[i], 1, &type) && (type & (C1_ALPHA | C1_DIGIT)) != 0) {
			return true;
		}
	}
	return false;
}

// Whole-word check for a match at [pos, pos + len); neighbours are compared as
// whole characters so CJK text splits on punctuation instead of byte values.
static bool SearchIsWholeWord(const std::string &hay, int codepage, size_t pos, size_t len) noexcept {
	if (!g_wholeWord) {
		return true;
	}
	if (pos > 0 && SearchIsWordCharAt(hay, codepage, SearchCharStartBefore(hay, codepage, pos))) {
		return false;
	}
	const size_t next = pos + len;
	if (next < hay.size() && SearchIsWordCharAt(hay, codepage, next)) {
		return false;
	}
	return true;
}

// Search in a remote folder: the grep runs on the server, so the results come
// from the ssh file system instead of the local disk.
static std::wstring SearchFromUtf8(const char *p, size_t len) noexcept {
	if (p == nullptr || len == 0) {
		return std::wstring();
	}
	const int n = MultiByteToWideChar(CP_UTF8, 0, p, static_cast<int>(len), nullptr, 0);
	std::wstring w(static_cast<size_t>(n), L'\0');
	if (n > 0) {
		MultiByteToWideChar(CP_UTF8, 0, p, static_cast<int>(len), w.data(), n);
	}
	return w;
}

static void SearchRunFolderRemote(const WCHAR *query, int qlen, const std::string &needle) noexcept {
	(void)qlen;
	g_hits.clear();
	g_sel = -1;
	g_scroll = 0;
	g_hover = -1;
	g_searchFresh = false;

	RemoteTarget scope;
	if (!RemoteParseUri(g_scopeFolder.c_str(), scope)) {
		g_status = UiText(L"No matches", L"没有匹配");
		SearchUpdateGeometry(false);
		InvalidateRect(hwndSearch, nullptr, FALSE);
		return;
	}
	std::wstring cmd = L"grep -rIn -I -F";
	if (!g_matchCase) {
		cmd += L" -i";
	}
	if (g_wholeWord) {
		cmd += L" -w";
	}
	cmd += L" --exclude-dir=.git --exclude-dir=.svn --exclude-dir=.hg --exclude-dir=node_modules";
	cmd += L" --exclude-dir=.vs --exclude-dir=__pycache__";
	cmd += L" -e " + RemoteQuoteWord(query);
	cmd += L" -- " + RemoteQuoteWord(scope.path.c_str());
	cmd += L" 2>/dev/null | head -n 501";

	std::string out;
	DWORD rc = 0;
	std::wstring err;
	bool bLimitHit = false;
	int filesMatched = 0;
	if (RemoteRunCommand(g_scopeFolder.c_str(), cmd.c_str(), out, rc, 60000, err)) {
		std::wstring lastFile;
		size_t pos = 0;
		while (pos < out.size()) {
			size_t nl = out.find('\n', pos);
			if (nl == std::string::npos) {
				nl = out.size();
			}
			const std::string lineBytes = out.substr(pos, nl - pos);
			pos = nl + 1;
			if (lineBytes.empty()) {
				continue;
			}
			if (static_cast<int>(g_hits.size()) >= SEARCH_MAX_RESULTS) {
				bLimitHit = true;
				break;
			}
			// "<path>:<line>:<text>"
			const size_t c1 = lineBytes.find(':');
			if (c1 == std::string::npos) {
				continue;
			}
			const size_t c2 = lineBytes.find(':', c1 + 1);
			if (c2 == std::string::npos) {
				continue;
			}
			const int wlen = MultiByteToWideChar(CP_UTF8, 0, lineBytes.data(), static_cast<int>(c1), nullptr, 0);
			std::wstring remotePath(static_cast<size_t>(wlen), L'\0');
			if (wlen > 0) {
				MultiByteToWideChar(CP_UTF8, 0, lineBytes.data(), static_cast<int>(c1), remotePath.data(), wlen);
			}
			const std::wstring lineNoText = SearchFromUtf8(lineBytes.data() + c1 + 1, c2 - c1 - 1);
			const int lineNo = _wtoi(lineNoText.c_str());
			const std::string textBytes = lineBytes.substr(c2 + 1);

			RemoteTarget fileTarget = scope;
			fileTarget.path = remotePath;
			SearchHit hit;
			memset(&hit, 0, sizeof(hit));
			hit.bFile = true;
			hit.file = RemoteMakeUri(fileTarget);
			hit.line = (lineNo > 0) ? lineNo : 1;
			hit.matchLen = static_cast<int>(needle.size());
			hit.lenBytes = static_cast<int>(needle.size());
			hit.occ = 0;
			if (remotePath == lastFile) {
				// same file as the previous hit
			} else {
				lastFile = remotePath;
				filesMatched++;
			}
			std::wstring display = remotePath;
			if (remotePath.size() > scope.path.size() && remotePath.compare(0, scope.path.size(), scope.path) == 0) {
				size_t cut = scope.path.size();
				if (remotePath[cut] == L'/') {
					cut++;
				}
				display = remotePath.substr(cut);
			}
			hit.displayPath = display;
			const int tw = MultiByteToWideChar(CP_UTF8, 0, textBytes.data(), static_cast<int>(textBytes.size()), nullptr, 0);
			std::wstring wide(static_cast<size_t>(tw), L'\0');
			if (tw > 0) {
				MultiByteToWideChar(CP_UTF8, 0, textBytes.data(), static_cast<int>(textBytes.size()), wide.data(), tw);
			}
			// match position inside the preview line
			const std::wstring wideQuery(query);
			size_t at = std::wstring::npos;
			if (g_matchCase) {
				at = wide.find(wideQuery);
			} else {
				std::wstring lowerWide(wide);
				std::wstring lowerQuery(wideQuery);
				for (WCHAR &c : lowerWide) c = static_cast<WCHAR>(towlower(c));
				for (WCHAR &c : lowerQuery) c = static_cast<WCHAR>(towlower(c));
				at = lowerWide.find(lowerQuery);
			}
			if (at != std::wstring::npos) {
				hit.colBytes = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(at), nullptr, 0, nullptr, nullptr);
			}
			hit.snippet = wide;
			hit.hlStart = (at == std::wstring::npos) ? 0 : static_cast<int>(at);
			hit.hlLen = static_cast<int>(wideQuery.size());
			// trim the preview line like the local search does
			while (!hit.snippet.empty() && (hit.snippet.front() == L' ' || hit.snippet.front() == L'\t')) {
				hit.snippet.erase(hit.snippet.begin());
				if (hit.hlStart > 0) hit.hlStart--;
			}
			g_hits.push_back(std::move(hit));
		}
	}

	WCHAR status[300];
	const int nHits = static_cast<int>(g_hits.size());
	const bool bChinese = UiIsChinese();
	const WCHAR *limitSuffix = bLimitHit
		? UiText(L" (first 500 shown)", L"（仅显示前 500 条）") : L"";
	if (bChinese) {
		if (nHits == 0) {
			wsprintfW(status, L"没有匹配%s", limitSuffix);
		} else {
			wsprintfW(status, L"%d 个文件 · %d 处匹配%s", filesMatched, nHits, limitSuffix);
		}
	} else {
		if (nHits == 0) {
			wsprintfW(status, L"No matches%s", limitSuffix);
		} else {
			wsprintfW(status, L"%d file%s · %d match%s%s",
				filesMatched, filesMatched == 1 ? L"" : L"s",
				nHits, nHits == 1 ? L"" : L"es", limitSuffix);
		}
	}
	g_status = status;
	g_sel = (nHits > 0) ? 0 : -1;
	g_scroll = 0;
	g_hover = -1;
	SearchUpdateGeometry(false);
	InvalidateRect(hwndSearch, nullptr, FALSE);
}

static void SearchRunFolder(const WCHAR *query, int qlen) noexcept {
	g_hits.clear();
	g_sel = -1;
	g_scroll = 0;
	g_hover = -1;

	g_searchFresh = false;

	int nq = WideCharToMultiByte(CP_UTF8, 0, query, qlen, nullptr, 0, nullptr, nullptr);
	if (nq <= 0) {
		g_status = UiText(L"No matches", L"没有匹配");
		SearchUpdateGeometry(false);
		InvalidateRect(hwndSearch, nullptr, FALSE);
		return;
	}
	std::string needle(static_cast<size_t>(nq), '\0');
	WideCharToMultiByte(CP_UTF8, 0, query, qlen, &needle[0], nq, nullptr, nullptr);
	if (!g_matchCase) {
		for (char &c : needle) {
			if (c >= 'A' && c <= 'Z') {
				c = static_cast<char>(c - 'A' + 'a');
			}
		}
	}

	if (RemoteIsPath(g_scopeFolder.c_str())) {
		SearchRunFolderRemote(query, qlen, needle);
		return;
	}
	if (!g_folderFilesReady) {
		SearchCollectFolderFiles();
	}
	const int totalFiles = static_cast<int>(g_folderFiles.size());
	int filesScanned = 0;
	int filesMatched = 0;
	bool bLimitHit = false;
	std::string hay;
	for (size_t fi = 0; fi < g_folderFiles.size() && !bLimitHit; fi++) {
		const std::wstring &fullPath = g_folderFiles[fi];
		if (!SearchReadTextFile(fullPath.c_str(), hay)) {
			continue;
		}
		filesScanned++;
		std::string hayLower = hay;
		if (!g_matchCase) {
			for (char &c : hayLower) {
				if (c >= 'A' && c <= 'Z') {
					c = static_cast<char>(c - 'A' + 'a');
				}
			}
		}
		const std::wstring rel = SearchRelativePath(fullPath);
		size_t from = 0;
		int curLine = 1;
		size_t lineScan = 0;
		int prevMatchLine = -1;
		int occ = 0;
		bool bFileHit = false;
		for (;;) {
			const size_t pos = hayLower.find(needle, from);
			if (pos == std::string::npos) {
				break;
			}
			if (!SearchIsWholeWord(hayLower, CP_UTF8, pos, needle.size())) {
				from = pos + 1;
				continue;
			}
			for (size_t k = lineScan; k < pos; k++) {
				if (hay[k] == '\n') {
					curLine++;
				}
			}
			lineScan = pos;
			size_t ls = hay.rfind('\n', pos);
			ls = (ls == std::string::npos) ? 0 : (ls + 1);
			size_t le = hay.find('\n', pos);
			if (le == std::string::npos) {
				le = hay.size();
			}
			while (le > ls && (hay[le - 1] == '\r' || hay[le - 1] == '\n')) {
				le--;
			}
			if (curLine == prevMatchLine) {
				occ++;
			} else {
				occ = 0;
				prevMatchLine = curLine;
			}
			SearchHit hit;
			hit.doc = nullptr;
			hit.pos = 0;
			hit.matchLen = static_cast<int>(needle.size());
			hit.line = curLine;
			hit.bFile = true;
			hit.colBytes = static_cast<int>(pos - ls);
			hit.lenBytes = static_cast<int>(needle.size());
			hit.occ = occ;
			hit.file = fullPath;
			SearchFillHitDisplay(hit, hay, CP_UTF8, ls, le, pos, needle.size(), rel);
			g_hits.push_back(hit);

			bFileHit = true;
			if (static_cast<int>(g_hits.size()) >= SEARCH_MAX_RESULTS) {
				bLimitHit = true;
				break;
			}
			from = pos + 1;
		}
		if (bFileHit) {
			filesMatched++;
		}
	}

	WCHAR status[300];
	const int nHits = static_cast<int>(g_hits.size());
	const bool bChinese = UiIsChinese();
	const WCHAR *limitSuffix = bLimitHit
		? UiText(L" (first 500 shown)", L"（仅显示前 500 条）") : L"";
	const WCHAR *scanSuffix = g_folderScanTruncated
		? UiText(L" (first 8000 files scanned)", L"（仅扫描前 8000 个文件）") : L"";
	if (bChinese) {
		if (nHits == 0) {
			wsprintfW(status, L"没有匹配 · 已扫描 %d 个文件%s%s", filesScanned, limitSuffix, scanSuffix);
		} else {
			wsprintfW(status, L"%d 个文件 · %d 处匹配 · 已扫描 %d 个文件%s%s",
				filesMatched, nHits, filesScanned, limitSuffix, scanSuffix);
		}
	} else {
		if (nHits == 0) {
			wsprintfW(status, L"No matches · %d files scanned%s%s", filesScanned, limitSuffix, scanSuffix);
		} else {
			wsprintfW(status, L"%d file%s · %d match%s · %d scanned%s%s",
				filesMatched, filesMatched == 1 ? L"" : L"s",
				nHits, nHits == 1 ? L"" : L"es",
				filesScanned, limitSuffix, scanSuffix);
		}
	}
	g_status = status;
	g_sel = (nHits > 0) ? 0 : -1;
	g_scroll = 0;
	g_hover = -1;
	(void)totalFiles;
	SearchUpdateGeometry(false);
	InvalidateRect(hwndSearch, nullptr, FALSE);
}

static void SearchRun() noexcept {
	if (hwndSearchEdit == nullptr) {
		return;
	}
	g_hits.clear();
	g_sel = -1;
	g_scroll = 0;
	g_hover = -1;

	WCHAR query[256];
	GetWindowTextW(hwndSearchEdit, query, COUNTOF(query));
	const int qlen = lstrlenW(query);
	if (qlen == 0) {
		g_status = UiText(L"Type to start searching", L"输入关键词开始搜索");
		SearchUpdateGeometry(false);
		InvalidateRect(hwndSearch, nullptr, FALSE);
		return;
	}
	if (!g_scopeFolder.empty()) {
		SearchRunFolder(query, qlen);
		return;
	}

	TabOpenDoc tabs[SEARCH_MAX_TABS];
	const int nTabs = TabsGetOpenDocs(tabs, SEARCH_MAX_TABS);
	if (nTabs <= 0) {
		g_status = UiText(L"No open document", L"没有打开的文档");
		SearchUpdateGeometry(false);
		InvalidateRect(hwndSearch, nullptr, FALSE);
		return;
	}

	HANDLE curDoc = reinterpret_cast<HANDLE>(static_cast<INT_PTR>(SciCall(SCI_GETDOCPOINTER, 0, 0)));
	const Sci_Position savePos = SciCall_GetCurrentPos();
	const Sci_Position saveAnchor = SciCall_GetAnchor();
	const Sci_Line saveVis = SciCall_GetFirstVisibleLine();
	bool bSwitched = false;

	g_searchFresh = false;

	int filesMatched = 0;
	bool bLimitHit = false;

	for (int t = 0; t < nTabs && !bLimitHit; t++) {
		HANDLE doc = tabs[t].doc;
		if (doc == nullptr) {
			continue;
		}
		if (doc != curDoc) {
			SciCall_SetDocPointer(doc);
			bSwitched = true;
		}

		const UINT cp = SciCall_GetCodePage();
		const int codepage = (cp != 0) ? static_cast<int>(cp) : CP_ACP;
		Sci_Position len = SciCall_GetLength();
		if (len <= 0) {
			continue;
		}
		if (len > SEARCH_MAX_DOC_BYTES) {
			len = SEARCH_MAX_DOC_BYTES;
		}
		std::vector<char> buf(static_cast<size_t>(len) + 1);
		Sci_Position got = SciCall_GetText(len + 1, buf.data());
		if (got < 0) {
			got = 0;
		}
		buf[static_cast<size_t>(got)] = '\0';

		// encode query into the document code page
		int nq = WideCharToMultiByte(codepage, 0, query, qlen, nullptr, 0, nullptr, nullptr);
		if (nq <= 0) {
			continue;
		}
		std::string needle(static_cast<size_t>(nq), '\0');
		WideCharToMultiByte(codepage, 0, query, qlen, &needle[0], nq, nullptr, nullptr);
		if (needle.empty()) {
			continue;
		}
		if (!g_matchCase) {
			for (char &c : needle) {
				if (c >= 'A' && c <= 'Z') {
					c = static_cast<char>(c - 'A' + 'a');
				}
			}
		}
		std::string hay(buf.data(), static_cast<size_t>(got));
		std::string hayLower = hay;
		if (!g_matchCase) {
			for (char &c : hayLower) {
				if (c >= 'A' && c <= 'Z') {
					c = static_cast<char>(c - 'A' + 'a');
				}
			}
		}

		const std::wstring displayPath = SearchOpenDisplayPath(tabs[t].file);
		size_t from = 0;
		int curLine = 1;
		size_t lineScan = 0;
		bool bFileHit = false;
		for (;;) {
			const size_t pos = hayLower.find(needle, from);
			if (pos == std::string::npos) {
				break;
			}
			if (!SearchIsWholeWord(hayLower, codepage, pos, needle.size())) {
				from = pos + 1;
				continue;
			}
			for (size_t k = lineScan; k < pos; k++) {
				if (hay[k] == '\n') {
					curLine++;
				}
			}
			lineScan = pos;

			// line bounds
			size_t ls = hay.rfind('\n', pos);
			ls = (ls == std::string::npos) ? 0 : (ls + 1);
			size_t le = hay.find('\n', pos);
			if (le == std::string::npos) {
				le = hay.size();
			}
			while (le > ls && (hay[le - 1] == '\r' || hay[le - 1] == '\n')) {
				le--;
			}

			SearchHit hit;
			hit.doc = doc;
			hit.pos = static_cast<Sci_Position>(pos);
			hit.matchLen = static_cast<int>(needle.size());
			hit.line = curLine;
			hit.bFile = false;
			hit.colBytes = 0;
			hit.lenBytes = 0;
			hit.occ = 0;
			SearchFillHitDisplay(hit, hay, codepage, ls, le, pos, needle.size(), displayPath);
			g_hits.push_back(hit);

			bFileHit = true;
			if (static_cast<int>(g_hits.size()) >= SEARCH_MAX_RESULTS) {
				bLimitHit = true;
				break;
			}
			from = pos + 1;
		}
		if (bFileHit) {
			filesMatched++;
		}
	}

	if (bSwitched) {
		SciCall_SetDocPointer(curDoc);
		SciCall_SetSel(saveAnchor, savePos);
		SciCall_SetFirstVisibleLine(saveVis);
	}

	WCHAR status[160];
	const int nHits = static_cast<int>(g_hits.size());
	const bool bChinese = UiIsChinese();
	if (nHits == 0) {
		if (bChinese) {
			wsprintfW(status, L"没有匹配 · 已检查 %d 个打开的文件", nTabs);
		} else {
			wsprintfW(status, L"No matches · %d open file%s checked", nTabs, nTabs == 1 ? L"" : L"s");
		}
		g_status = status;
	} else {
		if (bChinese) {
			wsprintfW(status, L"%d 个文件 · %d 处匹配%s", filesMatched, nHits,
				bLimitHit ? L"（仅显示前 500 条）" : L"");
		} else {
			wsprintfW(status, L"%d file%s · %d match%s%s",
				filesMatched, filesMatched == 1 ? L"" : L"s",
				nHits, nHits == 1 ? L"" : L"es",
				bLimitHit ? L" (first 500 shown)" : L"");
		}
		g_status = status;
	}
	g_sel = (nHits > 0) ? 0 : -1;
	g_scroll = 0;
	g_hover = -1;
	SearchUpdateGeometry(false);
	InvalidateRect(hwndSearch, nullptr, FALSE);
}

static LRESULT CALLBACK SearchEditProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	if (umsg == WM_KEYDOWN || umsg == WM_SYSKEYDOWN) {
		const UINT vk = static_cast<UINT>(wParam);
		if ((GetKeyState(VK_MENU) & 0x8000) != 0 && (vk == 'C' || vk == 'W')) {
			if (vk == 'C') {
				g_matchCase = !g_matchCase;
			} else {
				g_wholeWord = !g_wholeWord;
			}
			SearchRun();
			if (hwndSearch != nullptr) {
				InvalidateRect(hwndSearch, nullptr, FALSE);
			}
			return 0;
		}
	}
	if (umsg == WM_KEYDOWN) {
		switch (wParam) {
		case VK_ESCAPE:
			SearchHide();
			return 0;
		case VK_RETURN:
			SearchOpenSelected();
			return 0;
		case VK_DOWN:
			SearchMoveSelection(1);
			return 0;
		case VK_UP:
			SearchMoveSelection(-1);
			return 0;
		case VK_PRIOR:
			SearchMoveSelection(-kSearchMaxRows + 1);
			return 0;
		case VK_NEXT:
			SearchMoveSelection(kSearchMaxRows - 1);
			return 0;
		case VK_TAB:
			return 0;
		default:
			break;
		}
	}
	if (umsg == WM_MOUSEWHEEL) {
		const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
		if (delta > 0) {
			SearchMoveSelection(-3);
		} else if (delta < 0) {
			SearchMoveSelection(3);
		}
		return 0;
	}
	return CallWindowProcW(g_searchEditOldProc, hwnd, umsg, wParam, lParam);
}

static LRESULT CALLBACK SearchWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	if (umsg == UiTheme_Message()) {
		if (hwndSearchEdit != nullptr) {
			SendMessageW(hwndSearchEdit, WM_SETFONT, reinterpret_cast<WPARAM>(UiTheme_Font(UiFont_Body)), TRUE);
		}
		SearchUpdateGeometry(false);
		InvalidateRect(hwnd, nullptr, TRUE);
		return 0;
	}
	switch (umsg) {
	case WM_SIZE:
		return 0;

	case WM_ERASEBKGND:
		return 1;

	case WM_PAINT:
		SearchPaintWindow(hwnd);
		return 0;

	case WM_CTLCOLOREDIT: {
		HDC hdc = reinterpret_cast<HDC>(wParam);
		const UiColors &c = UiTheme_Colors();
		SetTextColor(hdc, c.text);
		SetBkColor(hdc, c.elevated);
		return reinterpret_cast<LRESULT>(SearchEditBrush());
	}

	case WM_COMMAND: {
		const int id = LOWORD(wParam);
		const int code = HIWORD(wParam);
		if (id == SEARCH_EDIT_ID && code == EN_CHANGE) {
			SearchRun();
			return 0;
		}
		break;
	}

	case WM_MOUSEMOVE: {
		const int row = SearchRowFromPoint(GET_Y_LPARAM(lParam));
		if (row != g_hover) {
			g_hover = row;
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		if (!g_trackingMouse) {
			TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
			if (TrackMouseEvent(&tme)) {
				g_trackingMouse = true;
			}
		}
		return 0;
	}

	case WM_MOUSELEAVE:
		g_trackingMouse = false;
		if (g_hover != -1) {
			g_hover = -1;
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		return 0;

	case WM_LBUTTONDOWN: {
		{
			const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			if (PtInRect(&g_caseRect, pt) || PtInRect(&g_wordRect, pt)) {
				if (PtInRect(&g_caseRect, pt)) {
					g_matchCase = !g_matchCase;
				} else {
					g_wholeWord = !g_wholeWord;
				}
				SearchRun();
				InvalidateRect(hwnd, nullptr, FALSE);
				if (hwndSearchEdit != nullptr) {
					SetFocus(hwndSearchEdit);
				}
				return 0;
			}
		}
		const int row = SearchRowFromPoint(GET_Y_LPARAM(lParam));
		if (row >= 0) {
			g_sel = row;
			InvalidateRect(hwnd, nullptr, FALSE);
			SearchOpenSelected();
		} else if (hwndSearchEdit != nullptr) {
			SetFocus(hwndSearchEdit);
		}
		return 0;
	}

	case WM_MOUSEWHEEL: {
		const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
		if (delta > 0) {
			SearchMoveSelection(-3);
		} else if (delta < 0) {
			SearchMoveSelection(3);
		}
		return 0;
	}

	case WM_ACTIVATE:
		if (LOWORD(wParam) == WA_INACTIVE) {
			SearchHide();
			return 0;
		}
		break;

	case WM_DESTROY:
		hwndSearch = nullptr;
		hwndSearchEdit = nullptr;
		if (g_editBrush != nullptr) {
			DeleteObject(g_editBrush);
			g_editBrush = nullptr;
			g_editBrushColor = CLR_INVALID;
		}
		return 0;

	default:
		break;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

static void SearchUpdateCue() noexcept {
	if (hwndSearchEdit == nullptr) {
		return;
	}
	WCHAR cue[600];
	if (!g_scopeFolder.empty()) {
		std::wstring name = SearchScopePillText();
		if (UiIsChinese()) {
			wsprintfW(cue, L"在“%s”中搜索...", name.c_str());
		} else {
			wsprintfW(cue, L"Search in \"%s\"...", name.c_str());
		}
	} else {
		lstrcpynW(cue, UiText(L"Search current file and open tabs...",
			L"搜索当前文件和打开的标签页..."), COUNTOF(cue));
	}
	SendMessageW(hwndSearchEdit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cue));
}

static void SearchCreate(HWND hwndMain) noexcept {
	HINSTANCE hInst = GetModuleHandleW(nullptr);
	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.style = CS_DROPSHADOW | CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = SearchWndProc;
	wc.hInstance = hInst;
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpszClassName = SEARCH_CLASS_NAME;
	RegisterClassExW(&wc);

	hwndSearch = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, SEARCH_CLASS_NAME, UiText(L"Search", L"搜索"),
		WS_POPUP | WS_CLIPSIBLINGS, 0, 0, 10, 10, hwndMain, nullptr, hInst, nullptr);

	hwndSearchEdit = CreateWindowExW(0, WC_EDITW, nullptr,
		WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT,
		0, 0, 10, 10, hwndSearch, reinterpret_cast<HMENU>(static_cast<INT_PTR>(SEARCH_EDIT_ID)), hInst, nullptr);
	SendMessageW(hwndSearchEdit, WM_SETFONT, reinterpret_cast<WPARAM>(UiTheme_Font(UiFont_Body)), TRUE);
	SearchUpdateCue();
	g_searchEditOldProc = reinterpret_cast<WNDPROC>(
		SetWindowLongPtrW(hwndSearchEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(SearchEditProc)));
	g_searchOwner = hwndMain;
}

bool SearchIsOpen() noexcept {
	return hwndSearch != nullptr && IsWindowVisible(hwndSearch) != 0;
}

static void SearchPlaceAndFocus(HWND hwndMain) noexcept {
	g_searchOwner = hwndMain;
	SearchUpdateGeometry(true);
	SetForegroundWindow(hwndSearch);
	SetFocus(hwndSearchEdit);
}

void SearchShow(HWND hwndMain, LPCWSTR initialText) noexcept {
	if (SearchIsOpen()) {
		SearchHide();
		return;
	}
	if (hwndSearch == nullptr) {
		SearchCreate(hwndMain);
	}
	g_scopeFolder.clear();
	g_folderFiles.clear();
	g_folderFilesReady = false;
	g_folderScanTruncated = false;
	SearchUpdateCue();
	g_searchPrevFocus = GetFocus();
	if (initialText != nullptr && *initialText != L'\0') {
		SetWindowTextW(hwndSearchEdit, initialText);
	}
	SearchPlaceAndFocus(hwndMain);
	SendMessageW(hwndSearchEdit, EM_SETSEL, 0, -1);
	g_searchFresh = true;
	SearchRun();
}

void SearchShowInFolder(HWND hwndMain, LPCWSTR folderPath) noexcept {
	if (folderPath == nullptr || *folderPath == L'\0') {
		return;
	}
	if (hwndSearch == nullptr) {
		SearchCreate(hwndMain);
	}
	g_scopeFolder = folderPath;
	while (g_scopeFolder.size() > 3 && (g_scopeFolder.back() == L'\\' || g_scopeFolder.back() == L'/')) {
		g_scopeFolder.pop_back();
	}
	g_folderFiles.clear();
	g_folderFilesReady = false;
	g_folderScanTruncated = false;
	SearchUpdateCue();
	if (!SearchIsOpen()) {
		g_searchPrevFocus = GetFocus();
		SearchPlaceAndFocus(hwndMain);
	} else {
		SetForegroundWindow(hwndSearch);
		SetFocus(hwndSearchEdit);
	}
	SendMessageW(hwndSearchEdit, EM_SETSEL, 0, -1);
	g_searchFresh = true;
	SearchRun();
}

bool SearchEatsKey(const MSG *msg) noexcept {
	if (hwndSearch == nullptr || !IsWindowVisible(hwndSearch) || msg == nullptr) {
		return false;
	}
	if (msg->hwnd == hwndSearch || msg->hwnd == hwndSearchEdit) {
		// Ctrl+F / F3 close the popup and reach the main-window find accelerators
		if (msg->message == WM_KEYDOWN) {
			const UINT vk = static_cast<UINT>(msg->wParam);
			const bool bCtrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
			const bool bAlt = (GetKeyState(VK_MENU) & 0x8000) != 0;
			if (!bAlt && ((bCtrl && vk == 'F') || vk == VK_F3)) {
				SearchHide();
				return false;
			}
		}
		return true;
	}
	return false;
}
