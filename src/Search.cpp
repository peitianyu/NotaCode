// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Search.cpp - search text in the current file, open tabs or a folder
//
//  Alt+Shift+F opens a borderless popup searching the current file and
//  all open tabs. "Search in Folder" from the file tree scopes the same
//  popup to a folder and recursively scans text files inside it (UTF-8,
//  ANSI and UTF-16; binary files, .git and node_modules are skipped):
//      [ type to search ........................ ]
//      [ file:line  matched text                ]
//      [ file:line  matched text                ]
//      N matches in M files                     (status strip)
//
//  Typing filters live (case-insensitive ASCII); Enter or double-click
//  jumps to the match, activating the owning tab or opening the file.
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
#include "NotaCode.h"
#include "Tabs.h"
#include "Results.h"
#include "Search.h"

#define SEARCH_CLASS_NAME		L"NP4Search"
#define SEARCH_EDIT_ID			1
#define SEARCH_LIST_ID			2
#define SEARCH_MAX_RESULTS		500
#define SEARCH_MAX_DOC_BYTES	(4 * 1024 * 1024)
#define SEARCH_MAX_LINE_CHARS	160
#define SEARCH_MAX_TABS			128
#define SEARCH_MAX_FOLDER_FILES	8000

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
};

static HWND hwndSearch;
static HWND hwndSearchEdit;
static HWND hwndSearchList;
static WNDPROC g_searchEditOldProc;
static HWND g_searchPrevFocus;
static std::vector<SearchHit> g_hits;
static std::wstring g_status;
static bool g_searchFresh = true;
static HBRUSH g_brushDark;
static COLORREF g_brushDarkColor = CLR_INVALID;
static int g_statusHeight;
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

static HBRUSH SearchDarkBrush() noexcept {
	const COLORREF color = UiTheme_IsDark() ? UiTheme_Colors().surface : GetSysColor(COLOR_WINDOW);
	if (g_brushDark == nullptr || g_brushDarkColor != color) {
		if (g_brushDark != nullptr) {
			DeleteObject(g_brushDark);
		}
		g_brushDark = CreateSolidBrush(color);
		g_brushDarkColor = color;
	}
	return g_brushDark;
}

static void SearchLayout(int w, int h) noexcept {
	if (hwndSearchEdit == nullptr || hwndSearchList == nullptr) {
		return;
	}
	const int editH = NcScale(32);
	g_statusHeight = NcScale(24);
	int listH = h - editH - g_statusHeight;
	if (listH < 0) {
		listH = 0;
	}
	MoveWindow(hwndSearchEdit, 0, 0, w, editH, TRUE);
	MoveWindow(hwndSearchList, 0, editH, w, listH, TRUE);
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
			Sci_Position from = lineStart;
			const int wanted = (occ > 0) ? occ : 0;
			int seen = 0;
			while (from <= lineEnd && nq > 0) {
				Sci_TextToFindFull ttf = { { from, lineEnd }, needle.c_str(), static_cast<Sci_PositionU>(needle.size()), { 0, 0 } };
				const Sci_Position pos = SciCall_FindTextFull(0, &ttf);
				if (pos < 0) {
					break;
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
	if (hwndSearchList == nullptr) {
		return;
	}
	int sel = static_cast<int>(SendMessageW(hwndSearchList, LB_GETCURSEL, 0, 0));
	if (sel < 0 || sel >= static_cast<int>(g_hits.size())) {
		if (g_hits.empty()) {
			return;
		}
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

static std::wstring SearchMakeSnippet(const std::string &hay, int codepage, size_t ls, size_t le) noexcept {
	std::wstring snippet;
	const int lineBytes = static_cast<int>(le - ls);
	if (lineBytes > 0) {
		const int wlen = MultiByteToWideChar(codepage, 0, hay.data() + ls, lineBytes, nullptr, 0);
		if (wlen > 0) {
			snippet.resize(static_cast<size_t>(wlen));
			MultiByteToWideChar(codepage, 0, hay.data() + ls, lineBytes, &snippet[0], wlen);
		}
	}
	for (WCHAR &c : snippet) {
		if (c == L'\t') {
			c = L' ';
		}
	}
	size_t first = 0;
	while (first < snippet.size() && (snippet[first] == L' ' || snippet[first] == L'\r')) {
		first++;
	}
	if (first > 0) {
		snippet.erase(0, first);
	}
	if (static_cast<int>(snippet.size()) > SEARCH_MAX_LINE_CHARS) {
		snippet.resize(SEARCH_MAX_LINE_CHARS);
		snippet += L"...";
	}
	return snippet;
}

static std::wstring SearchRelativePath(const std::wstring &full) noexcept {
	if (!g_scopeFolder.empty() && full.size() > g_scopeFolder.size()
		&& _wcsnicmp(full.c_str(), g_scopeFolder.c_str(), g_scopeFolder.size()) == 0
		&& (full[g_scopeFolder.size()] == L'\\' || full[g_scopeFolder.size()] == L'/')) {
		return full.substr(g_scopeFolder.size() + 1);
	}
	return full;
}

static void SearchRunFolder(const WCHAR *query, int qlen) noexcept {
	g_hits.clear();
	SendMessageW(hwndSearchList, LB_RESETCONTENT, 0, 0);

	const bool bNewSearch = g_searchFresh;
	g_searchFresh = false;
	ResultsBegin(query, bNewSearch);

	int nq = WideCharToMultiByte(CP_UTF8, 0, query, qlen, nullptr, 0, nullptr, nullptr);
	if (nq <= 0) {
		g_status = UiText(L"No matches", L"没有匹配");
		ResultsFinish();
		InvalidateRect(hwndSearch, nullptr, FALSE);
		return;
	}
	std::string needle(static_cast<size_t>(nq), '\0');
	WideCharToMultiByte(CP_UTF8, 0, query, qlen, &needle[0], nq, nullptr, nullptr);
	for (char &c : needle) {
		if (c >= 'A' && c <= 'Z') {
			c = static_cast<char>(c - 'A' + 'a');
		}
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
		for (char &c : hayLower) {
			if (c >= 'A' && c <= 'Z') {
				c = static_cast<char>(c - 'A' + 'a');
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
			const std::wstring snippet = SearchMakeSnippet(hay, CP_UTF8, ls, le);
			const int lineBytes = static_cast<int>(le - ls);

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
			g_hits.push_back(hit);

			WCHAR label[600];
			wsprintfW(label, L"%s:%d  ", rel.c_str(), curLine);
			std::wstring disp(label);
			disp += snippet;
			SendMessageW(hwndSearchList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(disp.c_str()));
			ResultsAddFileMatch(fullPath.c_str(), curLine, occ, hit.colBytes, hit.lenBytes,
				hay.data() + ls, lineBytes, CP_UTF8);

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
			wsprintfW(status, L"在 %d 个扫描文件中没有匹配%s%s", filesScanned, limitSuffix, scanSuffix);
		} else {
			wsprintfW(status, L"在 %d 个文件中找到 %d 处匹配（扫描 %d 个文件）%s%s",
				filesMatched, nHits, filesScanned, limitSuffix, scanSuffix);
		}
	} else {
		if (nHits == 0) {
			wsprintfW(status, L"No matches in %d scanned files%s%s", filesScanned, limitSuffix, scanSuffix);
		} else {
			wsprintfW(status, L"%d match%s in %d file%s (scanned %d files)%s%s",
				nHits, nHits == 1 ? L"" : L"es", filesMatched, filesMatched == 1 ? L"" : L"s",
				filesScanned, limitSuffix, scanSuffix);
		}
	}
	g_status = status;
	if (nHits > 0) {
		SendMessageW(hwndSearchList, LB_SETCURSEL, 0, 0);
	}
	(void)totalFiles;
	ResultsFinish();
	InvalidateRect(hwndSearch, nullptr, FALSE);
}

static void SearchRun() noexcept {
	if (hwndSearchList == nullptr || hwndSearchEdit == nullptr) {
		return;
	}
	g_hits.clear();
	SendMessageW(hwndSearchList, LB_RESETCONTENT, 0, 0);

	WCHAR query[256];
	GetWindowTextW(hwndSearchEdit, query, COUNTOF(query));
	const int qlen = lstrlenW(query);
	if (qlen == 0) {
		if (!g_scopeFolder.empty()) {
			WCHAR msg[600];
			if (UiIsChinese()) {
				wsprintfW(msg, L"在文件夹中搜索：%s", g_scopeFolder.c_str());
			} else {
				wsprintfW(msg, L"Search in folder: %s", g_scopeFolder.c_str());
			}
			g_status = msg;
		} else {
			g_status = UiText(L"Search text in the current file and all open tabs", L"在当前文件和所有打开的标签页中搜索文本");
		}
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
		InvalidateRect(hwndSearch, nullptr, FALSE);
		return;
	}

	HANDLE curDoc = reinterpret_cast<HANDLE>(static_cast<INT_PTR>(SciCall(SCI_GETDOCPOINTER, 0, 0)));
	const Sci_Position savePos = SciCall_GetCurrentPos();
	const Sci_Position saveAnchor = SciCall_GetAnchor();
	const Sci_Line saveVis = SciCall_GetFirstVisibleLine();
	bool bSwitched = false;

	// the docked results panel mirrors this search
	const bool bNewSearch = g_searchFresh;
	g_searchFresh = false;
	ResultsBegin(query, bNewSearch);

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
		for (char &c : needle) {
			if (c >= 'A' && c <= 'Z') {
				c = static_cast<char>(c - 'A' + 'a');
			}
		}
		std::string hay(buf.data(), static_cast<size_t>(got));
		std::string hayLower = hay;
		for (char &c : hayLower) {
			if (c >= 'A' && c <= 'Z') {
				c = static_cast<char>(c - 'A' + 'a');
			}
		}

		const WCHAR *base = (tabs[t].file[0] != L'\0') ? PathFindFileNameW(tabs[t].file) : UiText(L"Untitled", L"未命名");
		size_t from = 0;
		int curLine = 1;
		size_t lineScan = 0;
		bool bFileHit = false;
		for (;;) {
			const size_t pos = hayLower.find(needle, from);
			if (pos == std::string::npos) {
				break;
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

			// convert the line to wide char, collapse tabs, trim and clip
			std::wstring snippet;
			const int lineBytes = static_cast<int>(le - ls);
			if (lineBytes > 0) {
				const int wlen = MultiByteToWideChar(codepage, 0, hay.data() + ls, lineBytes, nullptr, 0);
				if (wlen > 0) {
					snippet.resize(static_cast<size_t>(wlen));
					MultiByteToWideChar(codepage, 0, hay.data() + ls, lineBytes, &snippet[0], wlen);
				}
			}
			for (WCHAR &c : snippet) {
				if (c == L'\t') {
					c = L' ';
				}
			}
			size_t first = 0;
			while (first < snippet.size() && (snippet[first] == L' ' || snippet[first] == L'\r')) {
				first++;
			}
			if (first > 0) {
				snippet.erase(0, first);
			}
			if (static_cast<int>(snippet.size()) > SEARCH_MAX_LINE_CHARS) {
				snippet.resize(SEARCH_MAX_LINE_CHARS);
				snippet += L"...";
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
			g_hits.push_back(hit);

			WCHAR label[400];
			wsprintfW(label, L"%s:%d  ", base, curLine);
			std::wstring disp(label);
			disp += snippet;
			SendMessageW(hwndSearchList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(disp.c_str()));
			ResultsAddMatch(doc, tabs[t].file, curLine, static_cast<intptr_t>(pos),
				static_cast<int>(pos - ls), static_cast<int>(needle.size()),
				hay.data() + ls, lineBytes, static_cast<UINT>(codepage));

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
			wsprintfW(status, L"在 %d 个打开的文件中没有匹配", nTabs);
		} else {
			wsprintfW(status, L"No matches in %d open file%s", nTabs, nTabs == 1 ? L"" : L"s");
		}
		g_status = status;
	} else {
		if (bChinese) {
			wsprintfW(status, L"在 %d 个文件中找到 %d 处匹配%s", filesMatched, nHits,
				bLimitHit ? L"（仅显示前 500 条）" : L"");
		} else {
			wsprintfW(status, L"%d match%s in %d file%s%s", nHits, nHits == 1 ? L"" : L"es",
				filesMatched, filesMatched == 1 ? L"" : L"s",
				bLimitHit ? L" (first 500 shown)" : L"");
		}
		g_status = status;
		SendMessageW(hwndSearchList, LB_SETCURSEL, 0, 0);
	}
	ResultsFinish();
	InvalidateRect(hwndSearch, nullptr, FALSE);
}

static LRESULT CALLBACK SearchEditProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	if (umsg == WM_KEYDOWN) {
		switch (wParam) {
		case VK_ESCAPE:
			SearchHide();
			return 0;
		case VK_RETURN:
			SearchOpenSelected();
			return 0;
		case VK_DOWN: {
			const int sel = static_cast<int>(SendMessageW(hwndSearchList, LB_GETCURSEL, 0, 0));
			const int n = static_cast<int>(SendMessageW(hwndSearchList, LB_GETCOUNT, 0, 0));
			if (sel + 1 < n) {
				SendMessageW(hwndSearchList, LB_SETCURSEL, sel + 1, 0);
			}
			return 0;
		}
		case VK_UP: {
			const int sel = static_cast<int>(SendMessageW(hwndSearchList, LB_GETCURSEL, 0, 0));
			if (sel > 0) {
				SendMessageW(hwndSearchList, LB_SETCURSEL, sel - 1, 0);
			}
			return 0;
		}
		default:
			break;
		}
	}
	return CallWindowProcW(g_searchEditOldProc, hwnd, umsg, wParam, lParam);
}

static LRESULT CALLBACK SearchWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	if (umsg == UiTheme_Message()) {
		InvalidateRect(hwnd, nullptr, TRUE);
		return 0;
	}
	switch (umsg) {
	case WM_SIZE:
		SearchLayout(LOWORD(lParam), HIWORD(lParam));
		return 0;

	case WM_ERASEBKGND:
		return 1;

	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC hdc = BeginPaint(hwnd, &ps);
		RECT rc;
		GetClientRect(hwnd, &rc);
		const UiColors &uiColors = UiTheme_Colors();
		const COLORREF crBack = uiColors.window;
		const COLORREF crText = uiColors.textMuted;
		const HBRUSH hbr = CreateSolidBrush(crBack);
		FillRect(hdc, &rc, hbr);
		DeleteObject(hbr);

		RECT rcS = rc;
		rcS.top = rc.bottom - g_statusHeight;
		if (rcS.top < 0) {
			rcS.top = 0;
		}
		const HBRUSH hbrLine = CreateSolidBrush(uiColors.border);
		RECT rcLine = { rcS.left, rcS.top, rcS.right, rcS.top + 1 };
		FillRect(hdc, &rcLine, hbrLine);
		DeleteObject(hbrLine);

		const HGDIOBJ hOldFont = SelectObject(hdc, UiTheme_Font(UiFont_Small));
		SetBkMode(hdc, TRANSPARENT);
		SetTextColor(hdc, crText);
		RECT rcText = rcS;
		rcText.left += NcScale(8);
		rcText.right -= NcScale(8);
		DrawTextW(hdc, g_status.c_str(), -1, &rcText, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
		SelectObject(hdc, hOldFont);
		EndPaint(hwnd, &ps);
		return 0;
	}

	case WM_CTLCOLOREDIT:
	case WM_CTLCOLORLISTBOX: {
		HDC hdc = reinterpret_cast<HDC>(wParam);
		if (DarkMode_IsActive()) {
			SetTextColor(hdc, UiTheme_Colors().text);
			SetBkColor(hdc, UiTheme_Colors().surface);
			return reinterpret_cast<LRESULT>(SearchDarkBrush());
		}
		SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
		SetBkColor(hdc, GetSysColor(COLOR_WINDOW));
		return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
	}

	case WM_COMMAND: {
		const int id = LOWORD(wParam);
		const int code = HIWORD(wParam);
		if (id == SEARCH_EDIT_ID && code == EN_CHANGE) {
			SearchRun();
			return 0;
		}
		if (id == SEARCH_LIST_ID && code == LBN_DBLCLK) {
			SearchOpenSelected();
			return 0;
		}
		break;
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
		hwndSearchList = nullptr;
		if (g_brushDark != nullptr) {
			DeleteObject(g_brushDark);
			g_brushDark = nullptr;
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
		const WCHAR *name = PathFindFileNameW(g_scopeFolder.c_str());
		if (name == nullptr || *name == L'\0') {
			name = g_scopeFolder.c_str();
		}
		if (UiIsChinese()) {
			wsprintfW(cue, L"在文件夹“%s”中搜索（回车跳转）", name);
		} else {
			wsprintfW(cue, L"Search in folder \"%s\" (Enter jumps)", name);
		}
	} else {
		lstrcpynW(cue, UiText(L"Search text in current file and open tabs (Enter jumps)",
			L"在当前文件和所有标签页中搜索（回车跳转）"), COUNTOF(cue));
	}
	SendMessageW(hwndSearchEdit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cue));
}

static void SearchCreate(HWND hwndMain) noexcept {
	HINSTANCE hInst = GetModuleHandleW(nullptr);
	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = SearchWndProc;
	wc.hInstance = hInst;
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpszClassName = SEARCH_CLASS_NAME;
	RegisterClassExW(&wc);

	hwndSearch = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, SEARCH_CLASS_NAME, UiText(L"Search", L"搜索"),
		WS_POPUP | WS_BORDER, 0, 0, 0, 0, hwndMain, nullptr, hInst, nullptr);

	hwndSearchEdit = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, nullptr,
		WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
		0, 0, 0, 0, hwndSearch, reinterpret_cast<HMENU>(static_cast<INT_PTR>(SEARCH_EDIT_ID)), hInst, nullptr);
	hwndSearchList = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTBOXW, nullptr,
		WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
		0, 0, 0, 0, hwndSearch, reinterpret_cast<HMENU>(static_cast<INT_PTR>(SEARCH_LIST_ID)), hInst, nullptr);

	HFONT hFont = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
	SendMessageW(hwndSearchEdit, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);
	SendMessageW(hwndSearchList, WM_SETFONT, reinterpret_cast<WPARAM>(hFont), TRUE);
	SearchUpdateCue();
	g_searchEditOldProc = reinterpret_cast<WNDPROC>(
		SetWindowLongPtrW(hwndSearchEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(SearchEditProc)));
}

bool SearchIsOpen() noexcept {
	return hwndSearch != nullptr && IsWindowVisible(hwndSearch) != 0;
}

static void SearchPlaceAndFocus(HWND hwndMain) noexcept {
	RECT rcMain;
	GetWindowRect(hwndMain, &rcMain);
	const int w = NcScale(820);
	const int h = NcScale(430);
	const int x = rcMain.left + ((rcMain.right - rcMain.left) - w) / 2;
	int y = rcMain.top + NcScale(90);
	if (y < rcMain.top) {
		y = rcMain.top;
	}
	SetWindowPos(hwndSearch, HWND_TOPMOST, x, y, w, h, SWP_SHOWWINDOW);
	SetForegroundWindow(hwndSearch);
	SetFocus(hwndSearchEdit);
}

void SearchShow(HWND hwndMain) noexcept {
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
	if (msg->hwnd == hwndSearch || msg->hwnd == hwndSearchEdit || msg->hwnd == hwndSearchList) {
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
