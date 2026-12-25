// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Results.h - docked "search results" panel
//
//  A custom drawn child window docked at the bottom of the editor area
//  (above the bottom terminal panel, when visible):
//
//      搜索结果 - (匹配59次)                                  x
//      搜索 "STATE_INFO"（1 个文件中匹配到59次，总计查找1次）
//      D:\path\to\slam.log （匹配59次）
//        行 9: [2026-12-16 ...] [STATE_INFO] LOCATE STATE CHANGE ...
//        行 11: ...
//
//  The native Find All (Ctrl+F -> Find All), the search across open files
//  (Alt+Shift+F) and folder search all feed this panel. Clicking a match
//  activates the owning tab or opens the file from disk and jumps to it.
//======================================================================
#pragma once

#include <windows.h>
#include <cstdint>

void ResultsInit(HWND hwndParent) noexcept;
bool ResultsIsVisible() noexcept;
void ResultsShow() noexcept;
void ResultsHide() noexcept;
void ResultsToggle() noexcept;
int  ResultsHeight() noexcept;			// desired height in px (0 when hidden)
void ResultsLayout(int x, int y, int cx, int cy) noexcept;

// Start a new result set: clears the panel, shows it. bNewSearch counts
// this as one more search in the "总计查找N次" summary.
void ResultsBegin(const WCHAR *query, bool bNewSearch) noexcept;

// Append one match. line is 1-based, pos is the match byte offset in the
// document, colBytes/lenBytes locate the match inside lineText (lineLen
// bytes, in the given codepage).
void ResultsAddMatch(HANDLE doc, const WCHAR *file, int line, intptr_t pos, int colBytes, int lenBytes,
	const char *lineText, int lineLen, UINT codepage) noexcept;

// Append one match from a file on disk (not necessarily open yet). Clicking
// opens the file and jumps to line/occurrence. occ is the 0-based occurrence
// of the query on that line.
void ResultsAddFileMatch(const WCHAR *file, int line, int occ, int colBytes, int lenBytes,
	const char *lineText, int lineLen, UINT codepage) noexcept;

// All matches appended: refresh scrollbar and repaint.
void ResultsFinish() noexcept;
