// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// CommandPalette.cpp - centered command palette (files + menu commands)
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
#include <vector>
#include "SciCall.h"
#include "config.h"
#include "Helpers.h"
#include "NotaUtil.h"
#include "DarkMode.h"
#include "UiTheme.h"
#include "UiDraw.h"
#include "UiAnim.h"
#include "NotaCode.h"
#include "Workspace.h"
#include "Remote.h"
#include "CommandPalette.h"

#define PALETTE_CLASS_NAME	L"NP4CommandPalette"
#define IDC_PALETTE_EDIT	0x7C00

static HWND s_hwnd = nullptr;
static HWND s_edit = nullptr;
static HWND s_owner = nullptr;
static WNDPROC s_editOldProc = nullptr;
static HWND s_prevFocus = nullptr;
static HMENU s_menu = nullptr;
static bool s_trackingMouse = false;
static HBRUSH s_editBrush = nullptr;
static COLORREF s_editBrushColor = CLR_INVALID;

static const int kMaxFiles = 20000;
static const int kMaxResults = 200;
static const int kMaxRows = 9;

struct CommandEntry {
	std::wstring label;
	std::wstring category;
	std::wstring shortcut;
	UINT id;
};

struct PaletteResult {
	int index;
	int score;
	std::vector<int> match;
};

static std::wstring s_workspace;
static std::vector<std::wstring> s_files;
static std::vector<CommandEntry> s_commands;
static bool s_commandsBuilt = false;
static std::vector<PaletteResult> s_results;
static bool s_commandMode = false;
static int s_selected = 0;
static int s_scroll = 0;
static int s_hover = -1;
static int s_rowH = 0;
static int s_inputH = 0;
static int s_paletteW = 0;
static int s_paletteH = 0;

// appear animation: 130ms ease-out fade + 6px slide-up
static const UINT_PTR kPaletteAnimTimer = 1;
static const int kPaletteAnimDurationMs = 130;
static const int kPaletteAnimSlidePx = 6;
static bool s_animating = false;
static bool s_layered = false;
static DWORD s_animStart = 0;
static float s_animEase = 1.0f;

//----------------------------------------------------------------------
// Data: workspace files
//----------------------------------------------------------------------

static bool IsIgnoredDir(const WCHAR *name) noexcept {
	static const WCHAR *const kIgnore[] = {
		L".git", L".vs", L".svn", L".idea", L".cache",
		L"node_modules", L"obj", L"bin", L"__pycache__",
	};
	for (const WCHAR *p : kIgnore) {
		if (_wcsicmp(name, p) == 0) return true;
	}
	return false;
}

static void ScanDir(const std::wstring &abs, const std::wstring &rel, int depth) noexcept {
	if (depth > 16 || s_files.size() >= static_cast<size_t>(kMaxFiles)) return;
	std::wstring pattern = abs + L"\\*";
	WIN32_FIND_DATAW fd;
	HANDLE hFind = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch,
		nullptr, FIND_FIRST_EX_LARGE_FETCH);
	if (hFind == INVALID_HANDLE_VALUE) return;
	do {
		if (s_files.size() >= static_cast<size_t>(kMaxFiles)) break;
		const std::wstring name(fd.cFileName);
		if (name == L"." || name == L"..") continue;
		const bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
		if (isDir) {
			if (IsIgnoredDir(name.c_str())) continue;
			ScanDir(abs + L"\\" + name, rel.empty() ? name : rel + L"\\" + name, depth + 1);
		} else {
			s_files.push_back(rel.empty() ? name : rel + L"\\" + name);
		}
	} while (FindNextFileW(hFind, &fd));
	FindClose(hFind);
}

// Remote workspace: the file list comes from the ssh session
static void ScanDirRemote(const std::wstring &abs, const std::wstring &rel, int depth) noexcept {
	if (depth > 16 || s_files.size() >= static_cast<size_t>(kMaxFiles)) return;
	std::vector<RemoteEntry> dirs, files;
	std::wstring err;
	if (!RemoteListDir(abs.c_str(), dirs, files, err)) return;
	for (const RemoteEntry &d : dirs) {
		if (IsIgnoredDir(d.name.c_str())) continue;
		if (s_files.size() >= static_cast<size_t>(kMaxFiles)) break;
		const std::wstring full = RemoteJoin(abs.c_str(), d.name.c_str());
		ScanDirRemote(full, rel.empty() ? d.name : rel + L"/" + d.name, depth + 1);
	}
	for (const RemoteEntry &f : files) {
		if (s_files.size() >= static_cast<size_t>(kMaxFiles)) break;
		s_files.push_back(rel.empty() ? f.name : rel + L"/" + f.name);
	}
}

//----------------------------------------------------------------------
// Data: menu commands
//----------------------------------------------------------------------

static void CollectCommands(HMENU menu, const std::wstring &category) noexcept {
	if (menu == nullptr || s_commands.size() > 2000) return;
	const int count = GetMenuItemCount(menu);
	for (int i = 0; i < count; ++i) {
		MENUITEMINFOW mii = {};
		mii.cbSize = sizeof(mii);
		mii.fMask = MIIM_ID | MIIM_SUBMENU | MIIM_FTYPE | MIIM_STRING;
		WCHAR raw[256];
		raw[0] = L'\0';
		mii.dwTypeData = raw;
		mii.cch = COUNTOF(raw) - 1;
		if (!GetMenuItemInfoW(menu, i, TRUE, &mii)) continue;
		if (mii.fType & MFT_SEPARATOR) continue;
		std::wstring label;
		for (const WCHAR *p = raw; *p != L'\0'; ++p) {
			if (*p != L'&') label += *p;
		}
		if (mii.hSubMenu != nullptr) {
			const std::wstring next = category.empty() ? label : category + L"  \u203A  " + label;
			CollectCommands(mii.hSubMenu, next);
		} else if (mii.wID != 0 && !label.empty()) {
			CommandEntry e;
			const size_t tab = label.find(L'\t');
			if (tab != std::wstring::npos) {
				e.shortcut = label.substr(tab + 1);
				e.label = label.substr(0, tab);
			} else {
				e.label = label;
			}
			e.category = category;
			e.id = mii.wID;
			s_commands.push_back(e);
		}
	}
}

static void EnsureCommandsBuilt() noexcept {
	if (s_commandsBuilt) return;
	s_commands.clear();
	CollectCommands(s_menu, L"");
	s_commandsBuilt = true;
}

//----------------------------------------------------------------------
// Fuzzy matching
//----------------------------------------------------------------------

static bool SubsequenceMatch(const std::wstring &text, const std::wstring &needle, std::vector<int> *match, int *score) noexcept {
	match->clear();
	if (needle.empty()) {
		*score = 0;
		return true;
	}
	size_t j = 0;
	int sc = 0;
	int streak = 0;
	for (size_t i = 0; i < text.size() && j < needle.size(); ++i) {
		WCHAR a = text[i];
		WCHAR b = needle[j];
		if (a >= L'A' && a <= L'Z') a = static_cast<WCHAR>(a - L'A' + L'a');
		if (b >= L'A' && b <= L'Z') b = static_cast<WCHAR>(b - L'A' + L'a');
		if (a == b) {
			match->push_back(static_cast<int>(i));
			streak++;
			sc += 10 + streak * 4;
			j++;
		} else {
			streak = 0;
		}
	}
	if (j != needle.size()) return false;
	// bonus for matches inside the file name part (after the last separator)
	int lastSep = -1;
	for (size_t i = 0; i < text.size(); ++i) {
		if (text[i] == L'\\' || text[i] == L'/') lastSep = static_cast<int>(i);
	}
	for (int p : *match) {
		if (p > lastSep) sc += 8;
	}
	sc -= static_cast<int>(text.size()) / 4;
	*score = sc;
	return true;
}

//----------------------------------------------------------------------
// Filtering
//----------------------------------------------------------------------

static void EnsureSelectedVisible() noexcept {
	const int rows = static_cast<int>(s_results.size());
	if (rows <= 0) {
		s_scroll = 0;
		return;
	}
	if (s_selected < s_scroll) s_scroll = s_selected;
	if (s_selected >= s_scroll + kMaxRows) s_scroll = s_selected - kMaxRows + 1;
	if (s_scroll < 0) s_scroll = 0;
	if (s_scroll + kMaxRows > rows) s_scroll = std::max(0, rows - kMaxRows);
}

static void Refilter() noexcept;
static void UpdateGeometry() noexcept;

static void Refilter() noexcept {
	if (s_edit == nullptr) return;
	WCHAR buf[512];
	buf[0] = L'\0';
	GetWindowTextW(s_edit, buf, COUNTOF(buf));
	std::wstring query(buf);
	const bool cmdMode = !query.empty() && query[0] == L'>';
	std::wstring needle = query;
	size_t skip = 0;
	if (cmdMode) {
		needle = query.substr(1);
	} else {
		// command palette opened via Ctrl+Shift+P and the user deleted '>'
		skip = 0;
	}
	while (!needle.empty() && (needle.front() == L' ' || needle.front() == L'\t')) needle.erase(needle.begin());
	while (!needle.empty() && (needle.back() == L' ' || needle.back() == L'\t')) needle.pop_back();
	(void)skip;

	s_commandMode = cmdMode;
	s_results.clear();

	if (cmdMode) {
		EnsureCommandsBuilt();
		if (needle.empty()) {
			const int n = static_cast<int>(std::min<size_t>(s_commands.size(), kMaxResults));
			for (int i = 0; i < n; ++i) {
				s_results.push_back({ i, 0, {} });
			}
		} else {
			std::vector<PaletteResult> scored;
			scored.reserve(128);
			for (int i = 0; i < static_cast<int>(s_commands.size()); ++i) {
				const CommandEntry &e = s_commands[static_cast<size_t>(i)];
				const std::wstring text = e.category.empty() ? e.label : (e.label + L"  \u00B7  " + e.category);
				std::vector<int> match;
				int sc = 0;
				if (SubsequenceMatch(text, needle, &match, &sc)) {
					scored.push_back({ i, sc, std::move(match) });
				}
			}
			std::stable_sort(scored.begin(), scored.end(), [](const PaletteResult &a, const PaletteResult &b) {
				return a.score > b.score;
			});
			const size_t n = std::min<size_t>(scored.size(), kMaxResults);
			s_results.assign(scored.begin(), scored.begin() + static_cast<ptrdiff_t>(n));
		}
	} else {
		if (needle.empty()) {
			const int n = static_cast<int>(std::min<size_t>(s_files.size(), kMaxResults));
			for (int i = 0; i < n; ++i) {
				s_results.push_back({ i, 0, {} });
			}
		} else {
			std::vector<PaletteResult> scored;
			scored.reserve(128);
			for (int i = 0; i < static_cast<int>(s_files.size()); ++i) {
				const std::wstring &path = s_files[static_cast<size_t>(i)];
				std::vector<int> match;
				int sc = 0;
				if (SubsequenceMatch(path, needle, &match, &sc)) {
					scored.push_back({ i, sc, std::move(match) });
				}
			}
			std::stable_sort(scored.begin(), scored.end(), [](const PaletteResult &a, const PaletteResult &b) {
				return a.score > b.score;
			});
			const size_t n = std::min<size_t>(scored.size(), kMaxResults);
			s_results.assign(scored.begin(), scored.begin() + static_cast<ptrdiff_t>(n));
		}
	}

	s_selected = 0;
	s_scroll = 0;
	s_hover = -1;
	UpdateGeometry();
	if (s_hwnd != nullptr) {
		InvalidateRect(s_hwnd, nullptr, FALSE);
	}
}

//----------------------------------------------------------------------
// Geometry / focus
//----------------------------------------------------------------------

static void UpdateGeometry() noexcept {
	if (s_hwnd == nullptr) return;
	s_rowH = NcScale(34);
	s_inputH = NcScale(46);
	int rows = static_cast<int>(s_results.size());
	if (rows < 1) rows = 1;
	if (rows > kMaxRows) rows = kMaxRows;
	const int newH = s_inputH + rows * s_rowH + NcScale(8);

	RECT rcOwner;
	GetWindowRect(s_owner, &rcOwner);
	int newW = NcScale(660);
	const int maxW = (rcOwner.right - rcOwner.left) - NcScale(80);
	if (newW > maxW && maxW > NcScale(320)) newW = maxW;
	const int x = rcOwner.left + ((rcOwner.right - rcOwner.left) - newW) / 2;
	const int y = rcOwner.top + NcScale(88);
	const int slide = s_animating
		? static_cast<int>((1.0f - s_animEase) * NcScale(kPaletteAnimSlidePx) + 0.5f)
		: 0;
	const int drawY = y + slide;

	if (newW != s_paletteW || newH != s_paletteH) {
		s_paletteW = newW;
		s_paletteH = newH;
		SetWindowPos(s_hwnd, HWND_TOPMOST, x, drawY, newW, newH, SWP_NOACTIVATE);
		const int radius = NcScale(10);
		HRGN rgn = CreateRoundRectRgn(0, 0, newW + 1, newH + 1, radius * 2, radius * 2);
		SetWindowRgn(s_hwnd, rgn, TRUE);
		const int editH = NcScale(26);
		MoveWindow(s_edit, NcScale(14), (s_inputH - editH) / 2, newW - NcScale(28), editH, TRUE);
	} else {
		RECT cur;
		GetWindowRect(s_hwnd, &cur);
		if (cur.left != x || cur.top != drawY) {
			SetWindowPos(s_hwnd, HWND_TOPMOST, x, drawY, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
		}
	}
}

static void RefreshFonts() noexcept {
	if (s_edit != nullptr) {
		SendMessageW(s_edit, WM_SETFONT, reinterpret_cast<WPARAM>(UiTheme_Font(UiFont_Body)), TRUE);
	}
}

static void StopPaletteAnim() noexcept {
	if (s_animating && s_hwnd != nullptr) {
		KillTimer(s_hwnd, kPaletteAnimTimer);
	}
	s_animating = false;
	s_animEase = 1.0f;
	if (s_hwnd != nullptr && s_layered) {
		SetLayeredWindowAttributes(s_hwnd, 0, 255, LWA_ALPHA);
	}
}

static void TickPaletteAnim() noexcept {
	if (!s_animating || s_hwnd == nullptr) return;
	const DWORD elapsed = GetTickCount() - s_animStart;
	const float t = static_cast<float>(elapsed) / static_cast<float>(kPaletteAnimDurationMs);
	if (t >= 1.0f) {
		s_animEase = 1.0f;
		s_animating = false;
		KillTimer(s_hwnd, kPaletteAnimTimer);
		if (s_layered) {
			SetLayeredWindowAttributes(s_hwnd, 0, 255, LWA_ALPHA);
		}
		UpdateGeometry();
		InvalidateRect(s_hwnd, nullptr, FALSE);
		return;
	}
	const float inv = 1.0f - t;
	s_animEase = 1.0f - inv * inv * inv;
	int alpha = static_cast<int>(255.0f * s_animEase + 0.5f);
	if (alpha < 1) alpha = 1;
	if (alpha > 255) alpha = 255;
	if (s_layered) {
		SetLayeredWindowAttributes(s_hwnd, 0, static_cast<BYTE>(alpha), LWA_ALPHA);
	}
	UpdateGeometry();
}

static void StartPaletteAnim() noexcept {
	s_animating = true;
	s_animEase = 0.0f;
	s_animStart = GetTickCount();
	LONG_PTR exStyle = GetWindowLongPtrW(s_hwnd, GWL_EXSTYLE);
	if ((exStyle & WS_EX_LAYERED) == 0) {
		SetWindowLongPtrW(s_hwnd, GWL_EXSTYLE, exStyle | WS_EX_LAYERED);
	}
	s_layered = true;
	SetLayeredWindowAttributes(s_hwnd, 0, 1, LWA_ALPHA);
	UpdateGeometry();
	SetTimer(s_hwnd, kPaletteAnimTimer, 15, nullptr);
}

void CommandPaletteHide() noexcept {
	StopPaletteAnim();
	if (s_hwnd != nullptr && IsWindowVisible(s_hwnd)) {
		ShowWindow(s_hwnd, SW_HIDE);
	}
	if (s_prevFocus != nullptr && IsWindow(s_prevFocus) && s_prevFocus != s_edit) {
		SetFocus(s_prevFocus);
	}
	s_prevFocus = nullptr;
}

bool CommandPaletteIsOpen() noexcept {
	return s_hwnd != nullptr && IsWindowVisible(s_hwnd) != 0;
}

static void MoveSelection(int delta) noexcept {
	if (s_results.empty()) return;
	int next = s_selected + delta;
	const int n = static_cast<int>(s_results.size());
	if (next < 0) next = 0;
	if (next >= n) next = n - 1;
	if (next != s_selected) {
		s_selected = next;
		EnsureSelectedVisible();
		if (s_hwnd != nullptr) InvalidateRect(s_hwnd, nullptr, FALSE);
	}
}

static void ActivateSelected() noexcept {
	if (s_results.empty()) {
		CommandPaletteHide();
		return;
	}
	const PaletteResult selected = s_results[static_cast<size_t>(s_selected)];
	const HWND owner = s_owner;
	if (s_commandMode) {
		if (selected.index < 0 || selected.index >= static_cast<int>(s_commands.size())) {
			CommandPaletteHide();
			return;
		}
		const UINT id = s_commands[static_cast<size_t>(selected.index)].id;
		CommandPaletteHide();
		if (owner != nullptr && IsWindow(owner)) {
			SendMessageW(owner, WM_COMMAND, MAKEWPARAM(id, 0), 0);
		}
	} else {
		if (selected.index < 0 || selected.index >= static_cast<int>(s_files.size())) {
			CommandPaletteHide();
			return;
		}
		std::wstring full = s_workspace;
		if (!full.empty() && full.back() != L'\\' && full.back() != L'/') {
			full += RemoteIsPath(full.c_str()) ? L'/' : L'\\';
		}
		full += s_files[static_cast<size_t>(selected.index)];
		CommandPaletteHide();
		FileLoad(FileLoadFlag_Default, full.c_str());
	}
}

//----------------------------------------------------------------------
// Painting
//----------------------------------------------------------------------

// Per-character styles: 0 = text, 1 = muted, 2 = accent
static void DrawStyledText(HDC dc, const std::wstring &text, const std::vector<unsigned char> &styles,
		const COLORREF colors[3], int x, int y) noexcept {
	if (text.empty()) return;
	size_t i = 0;
	while (i < text.size()) {
		const unsigned char st = (i < styles.size()) ? styles[i] : 0;
		size_t j = i + 1;
		while (j < text.size() && ((j < styles.size() ? styles[j] : 0) == st)) ++j;
		SetTextColor(dc, colors[st < 3 ? st : 0]);
		TextOutW(dc, x, y, text.c_str() + i, static_cast<int>(j - i));
		SIZE sz;
		GetTextExtentPoint32W(dc, text.c_str() + i, static_cast<int>(j - i), &sz);
		x += sz.cx;
		i = j;
	}
}

static void DrawRow(HDC dc, int width, int rowTop, const PaletteResult &result, bool selected, bool hot) noexcept {
	const UiColors &c = UiTheme_Colors();
	RECT rowRect = { NcScale(6), rowTop, width - NcScale(6), rowTop + s_rowH };
	if (selected || hot) {
		const COLORREF bg = selected
			? UiTheme_Blend(c.elevated, c.text, 14)
			: UiTheme_Blend(c.elevated, c.text, 6);
		UiDraw::FillRoundRect(dc, rowRect, NcScale(5), bg, CLR_INVALID);
	}
	const int padX = NcScale(12);
	const int maxRight = width - NcScale(14);
	int textY = rowTop + (s_rowH - NcScale(17)) / 2;

	if (s_commandMode) {
		if (result.index < 0 || result.index >= static_cast<int>(s_commands.size())) return;
		const CommandEntry &e = s_commands[static_cast<size_t>(result.index)];
		// label with highlighted matches, then muted category
		std::wstring label = e.label;
		std::wstring extra = e.category;
		const std::wstring combined = extra.empty() ? label : (label + L"  \u00B7  " + extra);
		const int labelLen = static_cast<int>(label.size());
		std::vector<unsigned char> styles(combined.size(), 0);
		for (size_t i = static_cast<size_t>(labelLen); i < combined.size(); ++i) styles[i] = 1;
		for (int p : result.match) {
			if (p >= 0 && p < static_cast<int>(combined.size())) styles[static_cast<size_t>(p)] = 2;
		}
		// shortcut on the right
		RECT rcShortcut = { NcScale(6), rowTop, width - NcScale(14), rowTop + s_rowH };
		if (!e.shortcut.empty()) {
			RECT rcText = rcShortcut;
			rcText.right -= NcScale(6);
			const HGDIOBJ oldFont = SelectObject(dc, UiTheme_Font(UiFont_Small));
			SetTextColor(dc, c.textMuted);
			DrawTextW(dc, e.shortcut.c_str(), -1, &rcText, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
			SelectObject(dc, oldFont);
		}
		const int saved = SaveDC(dc);
		RECT clip = { NcScale(6), rowTop, width - NcScale(110), rowTop + s_rowH };
		IntersectClipRect(dc, clip.left, clip.top, clip.right, clip.bottom);
		const COLORREF paletteColors[3] = { c.text, c.textMuted, c.accent };
		DrawStyledText(dc, combined, styles, paletteColors, NcScale(6) + padX, textY);
		RestoreDC(dc, saved);
	} else {
		if (result.index < 0 || result.index >= static_cast<int>(s_files.size())) return;
		const std::wstring &rel = s_files[static_cast<size_t>(result.index)];
		int lastSep = -1;
		for (size_t i = 0; i < rel.size(); ++i) {
			if (rel[i] == L'\\' || rel[i] == L'/') lastSep = static_cast<int>(i);
		}
		std::vector<unsigned char> styles(rel.size(), 0);
		for (size_t i = 0; i < static_cast<size_t>(lastSep + 1) && i < styles.size(); ++i) styles[i] = 1;
		for (int p : result.match) {
			if (p >= 0 && p < static_cast<int>(rel.size())) styles[static_cast<size_t>(p)] = 2;
		}
		const int saved = SaveDC(dc);
		RECT clip = { NcScale(6), rowTop, maxRight, rowTop + s_rowH };
		IntersectClipRect(dc, clip.left, clip.top, clip.right, clip.bottom);
		const COLORREF paletteColors[3] = { c.text, c.textMuted, c.accent };
		DrawStyledText(dc, rel, styles, paletteColors, NcScale(6) + padX, textY);
		RestoreDC(dc, saved);
	}
}

static void PaintPalette(HWND hwnd) noexcept {
	PAINTSTRUCT ps;
	HDC hdcWin = BeginPaint(hwnd, &ps);
	RECT rcClient;
	GetClientRect(hwnd, &rcClient);
	const UiColors &c = UiTheme_Colors();
	UiDraw::Surface surf;
	if (!UiDraw::Begin(hdcWin, rcClient, c.elevated, &surf)) {
		EndPaint(hwnd, &ps);
		return;
	}
	const HDC dc = surf.dc;
	const int w = rcClient.right;
	const HGDIOBJ oldFont = SelectObject(dc, UiTheme_Font(UiFont_Body));
	SetBkMode(dc, TRANSPARENT);

	// border
	const int radius = NcScale(10);
	UiDraw::FillRoundRect(dc, rcClient, radius, c.elevated, c.border);

	// separator below the input line
	RECT sep = { 0, s_inputH - 1, w, s_inputH };
	UiDraw::FillRect(dc, sep, c.border);

	// rows
	const int listTop = s_inputH + NcScale(4);
	if (s_results.empty()) {
		RECT r = { 0, listTop, w, listTop + s_rowH };
		SetTextColor(dc, c.textMuted);
		DrawTextW(dc, UiText(L"No matching items", L"没有匹配项"), -1, &r,
			DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
	} else {
		const int rows = static_cast<int>(s_results.size());
		const int end = std::min(rows, s_scroll + kMaxRows);
		for (int i = s_scroll; i < end; ++i) {
			const int rowTop = listTop + (i - s_scroll) * s_rowH;
			DrawRow(dc, w, rowTop, s_results[static_cast<size_t>(i)], i == s_selected, i == s_hover);
		}
	}

	SelectObject(dc, oldFont);
	UiDraw::End(&surf);
	EndPaint(hwnd, &ps);
}

//----------------------------------------------------------------------
// Window procedures
//----------------------------------------------------------------------

static int RowFromPoint(int x, int y) noexcept {
	if (y < s_inputH + NcScale(4)) return -1;
	const int listTop = s_inputH + NcScale(4);
	const int idx = (y - listTop) / s_rowH + s_scroll;
	if (idx < 0 || idx >= static_cast<int>(s_results.size())) return -1;
	const int end = std::min(static_cast<int>(s_results.size()), s_scroll + kMaxRows);
	if (idx >= end) return -1;
	(void)x;
	return idx;
}

static LRESULT CALLBACK PaletteEditProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	if (umsg == WM_KEYDOWN) {
		switch (wParam) {
		case VK_ESCAPE:
			CommandPaletteHide();
			return 0;
		case VK_RETURN:
			ActivateSelected();
			return 0;
		case VK_DOWN:
			MoveSelection(1);
			return 0;
		case VK_UP:
			MoveSelection(-1);
			return 0;
		case VK_PRIOR:
			MoveSelection(-kMaxRows);
			return 0;
		case VK_NEXT:
			MoveSelection(kMaxRows);
			return 0;
		case VK_TAB:
			return 0;
		default:
			break;
		}
	}
	if (s_editOldProc != nullptr) {
		return CallWindowProcW(s_editOldProc, hwnd, umsg, wParam, lParam);
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

static HBRUSH EditBrush() noexcept {
	const COLORREF color = UiTheme_Colors().elevated;
	if (s_editBrush == nullptr || s_editBrushColor != color) {
		if (s_editBrush != nullptr) DeleteObject(s_editBrush);
		s_editBrush = CreateSolidBrush(color);
		s_editBrushColor = color;
	}
	return s_editBrush;
}

static LRESULT CALLBACK PaletteWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	if (umsg == UiTheme_Message()) {
		RefreshFonts();
		InvalidateRect(hwnd, nullptr, FALSE);
		InvalidateRect(s_edit, nullptr, TRUE);
		return 0;
	}
	switch (umsg) {
	case WM_ERASEBKGND:
		return 1;

	case WM_TIMER:
		if (wParam == kPaletteAnimTimer) {
			TickPaletteAnim();
			return 0;
		}
		break;

	case WM_PAINT:
		PaintPalette(hwnd);
		return 0;

	case WM_CTLCOLOREDIT:
	case WM_CTLCOLORSTATIC: {
		HDC hdc = reinterpret_cast<HDC>(wParam);
		const UiColors &c = UiTheme_Colors();
		SetTextColor(hdc, c.text);
		SetBkColor(hdc, c.elevated);
		return reinterpret_cast<LRESULT>(EditBrush());
	}

	case WM_COMMAND: {
		if (LOWORD(wParam) == IDC_PALETTE_EDIT && HIWORD(wParam) == EN_CHANGE) {
			Refilter();
			return 0;
		}
		break;
	}

	case WM_MOUSEMOVE: {
		const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		const int row = RowFromPoint(pt.x, pt.y);
		if (row != s_hover) {
			s_hover = row;
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		if (!s_trackingMouse) {
			TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
			if (TrackMouseEvent(&tme)) s_trackingMouse = true;
		}
		return 0;
	}

	case WM_MOUSELEAVE:
		s_trackingMouse = false;
		if (s_hover != -1) {
			s_hover = -1;
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		return 0;

	case WM_LBUTTONDOWN: {
		const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		const int row = RowFromPoint(pt.x, pt.y);
		if (row >= 0) {
			s_selected = row;
			InvalidateRect(hwnd, nullptr, FALSE);
			ActivateSelected();
		}
		return 0;
	}

	case WM_MOUSEWHEEL: {
		const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
		if (delta > 0) MoveSelection(-3);
		else if (delta < 0) MoveSelection(3);
		return 0;
	}

	case WM_ACTIVATE:
		if (LOWORD(wParam) == WA_INACTIVE) {
			CommandPaletteHide();
			return 0;
		}
		break;

	default:
		break;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

static void EnsureWindow() noexcept {
	if (s_hwnd != nullptr) return;
	HINSTANCE hInst = GetModuleHandleW(nullptr);
	WNDCLASSEXW wc = {};
	wc.cbSize = sizeof(wc);
	wc.style = CS_DROPSHADOW;
	wc.lpfnWndProc = PaletteWndProc;
	wc.hInstance = hInst;
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpszClassName = PALETTE_CLASS_NAME;
	RegisterClassExW(&wc);

	s_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, PALETTE_CLASS_NAME,
		UiText(L"Command Palette", L"命令面板"), WS_POPUP | WS_CLIPSIBLINGS,
		0, 0, 10, 10, s_owner, nullptr, hInst, nullptr);
	if (s_hwnd == nullptr) return;

	s_edit = CreateWindowExW(0, WC_EDITW, nullptr,
		WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT,
		0, 0, 10, 10, s_hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_PALETTE_EDIT)), hInst, nullptr);
	if (s_edit != nullptr) {
		s_editOldProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(s_edit, GWLP_WNDPROC,
			reinterpret_cast<LONG_PTR>(PaletteEditProc)));
		SendMessageW(s_edit, EM_SETCUEBANNER, TRUE,
			reinterpret_cast<LPARAM>(UiText(L"Type a file name, or > for commands", L"输入文件名，或输入 > 执行命令")));
	}
	RefreshFonts();
}

void CommandPaletteShow(HWND hwndMain, HMENU hmenuMain, bool commandsMode) noexcept {
	if (CommandPaletteIsOpen()) {
		CommandPaletteHide();
		return;
	}
	s_owner = hwndMain;
	s_menu = hmenuMain;
	EnsureWindow();
	if (s_hwnd == nullptr) return;

	s_prevFocus = GetFocus();
	RefreshFonts();

	// Rescan the workspace when it changed (or on first open).
	LPCWSTR ws = WorkspaceGetFolder();
	const std::wstring workspace = (ws != nullptr) ? ws : L"";
	if (workspace != s_workspace) {
		s_workspace = workspace;
		s_files.clear();
		if (RemoteIsPath(s_workspace.c_str())) {
			ScanDirRemote(s_workspace, L"", 0);
		} else if (!s_workspace.empty()) {
			ScanDir(s_workspace, L"", 0);
		}
	}
	s_commandsBuilt = false;
	s_selected = 0;
	s_scroll = 0;
	s_hover = -1;

	const WCHAR *initial = commandsMode ? L">" : L"";
	SetWindowTextW(s_edit, initial);
	const int len = static_cast<int>(lstrlenW(initial));
	SendMessageW(s_edit, EM_SETSEL, len, len);
	Refilter();

	ShowWindow(s_hwnd, SW_SHOW);
	if (UiAnim_Enabled()) {
		StartPaletteAnim();
	} else {
		s_animating = false;
		s_animEase = 1.0f;
		if (s_layered) {
			SetLayeredWindowAttributes(s_hwnd, 0, 255, LWA_ALPHA);
		}
	}
	UpdateWindow(s_hwnd);
	SetForegroundWindow(s_hwnd);
	SetFocus(s_edit);
}

bool CommandPaletteEatsKey(const MSG *msg) noexcept {
	if (s_hwnd == nullptr || !IsWindowVisible(s_hwnd) || msg == nullptr) return false;
	if (msg->hwnd != s_hwnd && msg->hwnd != s_edit) return false;
	if (msg->message == WM_KEYDOWN || msg->message == WM_SYSKEYDOWN) {
		const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
		const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
		if (ctrl || alt) {
			return false;	// let main-window accelerators run (e.g. Ctrl+P toggles)
		}
	}
	return true;
}

void CommandPaletteDestroy() noexcept {
	StopPaletteAnim();
	if (s_hwnd != nullptr) {
		DestroyWindow(s_hwnd);
		s_hwnd = nullptr;
	}
	s_edit = nullptr;
	s_editOldProc = nullptr;
	s_owner = nullptr;
	s_menu = nullptr;
	s_commandsBuilt = false;
	s_commands.clear();
	s_files.clear();
	s_results.clear();
	if (s_editBrush != nullptr) {
		DeleteObject(s_editBrush);
		s_editBrush = nullptr;
		s_editBrushColor = CLR_INVALID;
	}
}
