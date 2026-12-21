// This file is part of Notepad4.
// See License.txt for details about distribution and modification.
//======================================================================
// Terminal.cpp - minimal ConPTY terminal for the bottom panel
//
//  M3: ConPTY (loaded dynamically, Win10 1809+), minimal VT parser,
//      GDI rendering, scrollback, keyboard + paste
//  P5: shell command line configurable via ini "TerminalShell"
//      (e.g. "wsl.exe -d Ubuntu --cd ~", "ssh.exe -tt user@host");
//      when unset, WSL (wsl.exe) is preferred if a distribution is installed.
//      WSL sessions get "--cd <translated workspace/start folder>" appended,
//      show the distribution name in the tab label, and an exited or failed
//      pane prints a notice and restarts on Enter.
//  P6: multiple terminal tabs in a tab bar, click a tab to switch,
//      "+" / Ctrl+Shift+` to open a new tab, x to close a tab;
//      each tab holds a binary split tree (PaneNode) of terminal panes
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>
#include "SciCall.h"
#include "config.h"
#include "Helpers.h"
#include "DarkMode.h"
#include "Panel.h"
#include "Workspace.h"
#include "Terminal.h"

#define TERM_CLASS_NAME		L"NP4Term"
#define WM_APP_TERM_OUT		(WM_APP + 0x11)
#define WM_APP_TERM_EOF		(WM_APP + 0x12)

typedef HRESULT (WINAPI *PFN_CreatePseudoConsole)(COORD, HANDLE, HANDLE, DWORD, void **);
typedef HRESULT (WINAPI *PFN_ResizePseudoConsole)(void *, COORD);
typedef VOID (WINAPI *PFN_ClosePseudoConsole)(void *);

#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE	((DWORD_PTR)0x00020016)
#endif

static PFN_CreatePseudoConsole	pCreatePseudoConsole;
static PFN_ResizePseudoConsole	pResizePseudoConsole;
static PFN_ClosePseudoConsole	pClosePseudoConsole;
static bool gConPtyChecked;
static bool gConPtyAvailable;

// ------------------------------------------------------------------ data
struct TermCell {
	uint32_t ch;
	uint32_t fg;
	uint32_t bg;
};

struct TermSession {
	int id;
	void *hpc;
	HANDLE pipeIn;		// write end (we -> child)
	HANDLE pipeOut;		// read end  (child -> we)
	HANDLE proc;
	HANDLE thread;
	HANDLE waitThread;		// waits for proc, posts WM_APP_TERM_EOF when the shell exits
	volatile LONG stop;
	int gen;				// incremented on every start, tags EOF messages
	bool started;
	bool dead;
	bool failed;				// CreateProcess failed for the shell command
	WCHAR shell[600];			// per-session shell command line (empty = TerminalGetShell())
	WCHAR startDir[MAX_PATH];	// per-session start folder (empty = workspace folder)

	int cols, rows;
	std::vector<TermCell> grid;		// rows * cols
	std::vector<TermCell> scroll;	// scrollLines * cols (flat, oldest first)
	int scrollLines;
	int viewOffset;

	int curX, curY;
	bool wrapNext;
	int scrollTop, scrollBot;
	bool cursorVisible;
	COLORREF curFg, curBg;
	bool bold;
	int savedX, savedY;

	// VT parser state
	int escState;
	int csi[8];
	int csiN;
	int csiCur;
	bool csiHasNum;
	bool csiPrivate;
	char escFinal;
	uint32_t utf8Cp;
	int utf8Need;
};

struct PaneNode {
	bool leaf;
	int sessionId;
	bool vertical;			// true = side-by-side (left/right), false = stacked
	float ratio;
	PaneNode *parent;
	PaneNode *a;
	PaneNode *b;
};

struct TermTab {
	int id;
	PaneNode *root;
	int activeSessionId;	// active pane within this tab
};

struct TermTabBox {
	int tabIndex;
	RECT rc;
	RECT rcClose;
	bool plus;
};

struct LeafRect {
	PaneNode *node;
	RECT rc;
};

struct TermIoMsg {
	int sessionId;
	int len;
	char data[1];
};

static HWND hwndTerm;
static HWND gHwndMain;
static HINSTANCE hTermInst;
static COLORREF gDefaultFg, gDefaultBg;
static HFONT gFont;
static int gCellW, gCellH;
static std::vector<TermSession *> gSessions;
static std::vector<TermTab *> gTabs;
static std::vector<LeafRect> gLeaves;
static int gActiveTab;
static int gNextSessionId;
static int gNextTabId;
static WCHAR gShell[512] = L"";

// ------------------------------------------------------------- shell helpers

// Iterator over the whitespace separated tokens of a command line (double quotes stripped)
static bool TermNextToken(const WCHAR **pp, WCHAR *pszToken, int cchToken) noexcept {
	const WCHAR *p = *pp;
	if (p == nullptr) return false;
	while (*p == L' ' || *p == L'\t') p++;
	if (*p == L'\0') {
		*pp = p;
		return false;
	}
	int len = 0;
	if (*p == L'"') {
		p++;
		while (*p != L'\0' && *p != L'"') {
			if (len < cchToken - 1) pszToken[len++] = *p;
			p++;
		}
		if (*p == L'"') p++;
	} else {
		while (*p != L'\0' && *p != L' ' && *p != L'\t') {
			if (len < cchToken - 1) pszToken[len++] = *p;
			p++;
		}
	}
	pszToken[len] = L'\0';
	*pp = p;
	return true;
}

// Basename of the first token without extension, e.g. "wsl", "cmd", "pwsh"
static void TermShellBaseName(LPCWSTR lpszCmd, WCHAR *pszName, int cchName) noexcept {
	WCHAR token[600];
	pszName[0] = L'\0';
	if (lpszCmd == nullptr) return;
	const WCHAR *p = lpszCmd;
	if (!TermNextToken(&p, token, COUNTOF(token))) return;
	LPCWSTR base = PathFindFileNameW(token);
	if (base == nullptr || *base == L'\0') base = token;
	lstrcpynW(pszName, base, cchName);
	PathRemoveExtensionW(pszName);
}

static bool TermIsWslShell(LPCWSTR lpszCmd) noexcept {
	WCHAR name[64];
	TermShellBaseName(lpszCmd, name, COUNTOF(name));
	return _wcsicmp(name, L"wsl") == 0;
}

// Default WSL distribution name from the registry (empty when WSL has no distribution)
static LPCWSTR TermWslDefaultDistro() noexcept {
	static WCHAR distro[128] = L"";
	static bool bQueried = false;
	if (!bQueried) {
		bQueried = true;
		HKEY hKey = nullptr;
		if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Lxss", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
			WCHAR guid[64] = L"";
			DWORD cb = sizeof(guid) - sizeof(WCHAR);
			DWORD type = 0;
			if (RegQueryValueExW(hKey, L"DefaultDistribution", nullptr, &type, reinterpret_cast<BYTE *>(guid), &cb) == ERROR_SUCCESS && type == REG_SZ && guid[0] != L'\0') {
				HKEY hDistro = nullptr;
				if (RegOpenKeyExW(hKey, guid, 0, KEY_READ, &hDistro) == ERROR_SUCCESS) {
					WCHAR name[128] = L"";
					DWORD cb2 = sizeof(name) - sizeof(WCHAR);
					if (RegQueryValueExW(hDistro, L"DistributionName", nullptr, &type, reinterpret_cast<BYTE *>(name), &cb2) == ERROR_SUCCESS && type == REG_SZ) {
						lstrcpynW(distro, name, COUNTOF(distro));
					}
					RegCloseKey(hDistro);
				}
			}
			RegCloseKey(hKey);
		}
	}
	return distro;
}

static bool TermHasWsl() noexcept {
	static int s_has = -1;
	if (s_has < 0) {
		s_has = 0;
		WCHAR path[MAX_PATH];
		if (TermWslDefaultDistro()[0] != L'\0'
			&& SearchPathW(nullptr, L"wsl.exe", nullptr, COUNTOF(path), path, nullptr) > 0) {
			s_has = 1;
		}
	}
	return s_has == 1;
}

// Installed WSL distribution names (cached; enumerated from the registry)
static const std::vector<std::wstring>& TermWslDistroList() noexcept {
	static std::vector<std::wstring> names;
	static bool bQueried = false;
	if (!bQueried) {
		bQueried = true;
		HKEY hKey = nullptr;
		if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Lxss", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
			for (DWORD idx = 0; ; idx++) {
				WCHAR sub[64];
				DWORD cch = COUNTOF(sub);
				if (RegEnumKeyExW(hKey, idx, sub, &cch, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
				HKEY hDistro = nullptr;
				if (RegOpenKeyExW(hKey, sub, 0, KEY_READ, &hDistro) == ERROR_SUCCESS) {
					WCHAR name[128];
					name[0] = L'\0';
					DWORD cb = sizeof(name) - sizeof(WCHAR);
					DWORD type = 0;
					if (RegQueryValueExW(hDistro, L"DistributionName", nullptr, &type, reinterpret_cast<BYTE *>(name), &cb) == ERROR_SUCCESS && type == REG_SZ && name[0] != L'\0') {
						names.push_back(std::wstring(name));
					}
					RegCloseKey(hDistro);
				}
			}
			RegCloseKey(hKey);
		}
	}
	return names;
}

// Distribution name from "wsl -d X" / "wsl --distribution X", if any
static bool TermWslDistroFromCmd(LPCWSTR lpszCmd, WCHAR *pszDistro, int cchDistro) noexcept {
	if (pszDistro == nullptr || cchDistro <= 0 || lpszCmd == nullptr) return false;
	pszDistro[0] = L'\0';
	const WCHAR *p = lpszCmd;
	WCHAR tok[600];
	if (!TermNextToken(&p, tok, COUNTOF(tok))) return false;	// the shell itself
	while (TermNextToken(&p, tok, COUNTOF(tok))) {
		if (_wcsicmp(tok, L"-d") == 0 || _wcsicmp(tok, L"--distribution") == 0) {
			WCHAR val[256];
			if (TermNextToken(&p, val, COUNTOF(val))) {
				lstrcpynW(pszDistro, val, cchDistro);
				return true;
			}
			return false;
		}
		if (_wcsicmp(tok, L"-e") == 0 || _wcsicmp(tok, L"--exec") == 0 || wcscmp(tok, L"--") == 0) {
			break;
		}
	}
	return false;
}

// Build the final shell command line: WSL shells get "--cd <folder>" with the
// workspace (or per-tab start) folder translated to a Linux path, unless the
// configured command already has --cd or a command to execute.
static void TermBuildCmdLine(LPCWSTR lpszShell, LPCWSTR lpszDir, LPWSTR pszOut, int cchOut) noexcept {
	lstrcpynW(pszOut, (lpszShell != nullptr && *lpszShell != L'\0') ? lpszShell : L"cmd.exe", cchOut);
	if (!TermIsWslShell(pszOut)) return;
	bool bHasCd = false;
	bool bHasCmd = false;
	const WCHAR *p = pszOut;
	WCHAR tok[600];
	if (!TermNextToken(&p, tok, COUNTOF(tok))) return;
	while (TermNextToken(&p, tok, COUNTOF(tok))) {
		if (_wcsicmp(tok, L"--cd") == 0) {
			bHasCd = true;
		} else if (_wcsicmp(tok, L"-e") == 0 || _wcsicmp(tok, L"--exec") == 0 || wcscmp(tok, L"--") == 0) {
			bHasCmd = true;
			break;
		}
	}
	if (bHasCd || bHasCmd) return;
	WCHAR wslDir[MAX_PATH + 32];
	if (lpszDir == nullptr || *lpszDir == L'\0' || !WslPathFromWinPath(lpszDir, wslDir, COUNTOF(wslDir))) {
		lstrcpynW(wslDir, L"~", COUNTOF(wslDir));
	}
	WCHAR suffix[MAX_PATH + 64];
	wsprintfW(suffix, L" --cd \"%s\"", wslDir);
	const int len = lstrlenW(pszOut);
	if (len + lstrlenW(suffix) < cchOut) {
		lstrcpyW(pszOut + len, suffix);
	}
}

static const int kTabBarPx = 26;
static const int kTabMinPx = 64;
static const int kTabMaxPx = 220;
static const int kTabPadPx = 8;
static const int kTabClosePx = 16;
static const int kTabPlusPx = 28;
static const int kSplitPx = 4;
static const int kMaxScrollLines = 500;

static LRESULT CALLBACK TermWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept;

static int TermScale(int v) noexcept {
	int dpi = static_cast<int>(g_uCurrentDPI);
	if (dpi <= 0) dpi = 96;
	return MulDiv(v, dpi, 96);
}

static int TermTabBarH() noexcept { return TermScale(kTabBarPx); }

static void TermTabLabel(const TermTab *tab, WCHAR *buf, int cch) noexcept;

static TermSession *TermSessionById(int id) noexcept {
	for (TermSession *s : gSessions) {
		if (s->id == id) return s;
	}
	return nullptr;
}

static TermTab *TermActiveTab() noexcept {
	return (gActiveTab >= 0 && gActiveTab < static_cast<int>(gTabs.size())) ? gTabs[gActiveTab] : nullptr;
}

static TermSession *TermActiveSession() noexcept {
	TermTab *tab = TermActiveTab();
	return tab != nullptr ? TermSessionById(tab->activeSessionId) : nullptr;
}

// ------------------------------------------------------------------ colour
static COLORREF XtermColor(int idx) noexcept {
	static const COLORREF base16[16] = {
		RGB(0, 0, 0), RGB(205, 0, 0), RGB(0, 205, 0), RGB(205, 205, 0),
		RGB(0, 0, 238), RGB(205, 0, 205), RGB(0, 205, 205), RGB(229, 229, 229),
		RGB(127, 127, 127), RGB(255, 0, 0), RGB(0, 255, 0), RGB(255, 255, 0),
		RGB(92, 92, 255), RGB(255, 0, 255), RGB(0, 255, 255), RGB(255, 255, 255),
	};
	if (idx < 16) return base16[idx];
	if (idx < 232) {
		static const int lut[6] = { 0, 95, 135, 175, 215, 255 };
		const int v = idx - 16;
		return RGB(lut[v / 36], lut[(v / 6) % 6], lut[v % 6]);
	}
	const int gray = 8 + (idx - 232) * 10;
	return RGB(gray, gray, gray);
}

static int CharWidth(uint32_t cp) noexcept {
	if (cp >= 0x1100 && cp <= 0x115F) return 2;
	if (cp >= 0x2E80 && cp <= 0x303E) return 2;
	if (cp >= 0x3041 && cp <= 0x33FF) return 2;
	if (cp >= 0x3400 && cp <= 0x4DBF) return 2;
	if (cp >= 0x4E00 && cp <= 0x9FFF) return 2;
	if (cp >= 0xA000 && cp <= 0xA4CF) return 2;
	if (cp >= 0xAC00 && cp <= 0xD7A3) return 2;
	if (cp >= 0xF900 && cp <= 0xFAFF) return 2;
	if (cp >= 0xFE30 && cp <= 0xFE4F) return 2;
	if (cp >= 0xFF00 && cp <= 0xFF60) return 2;
	if (cp >= 0xFFE0 && cp <= 0xFFE6) return 2;
	if (cp >= 0x20000 && cp <= 0x3FFFD) return 2;
	return 1;
}

// ------------------------------------------------------------------ screen
static TermCell TermBlank(TermSession *s) noexcept {
	TermCell c;
	c.ch = L' ';
	c.fg = static_cast<uint32_t>(s->curFg);
	c.bg = static_cast<uint32_t>(s->curBg);
	return c;
}

static TermCell *TermRowAt(TermSession *s, int y) noexcept {
	return &s->grid[static_cast<size_t>(y) * s->cols];
}

static void TermClearRow(TermSession *s, int y) noexcept {
	if (y < 0 || y >= s->rows) return;
	TermCell *row = TermRowAt(s, y);
	for (int x = 0; x < s->cols; x++) {
		row[x] = TermBlank(s);
	}
}

static void TermScrollUp(TermSession *s, int top, int bot, int n) noexcept {
	if (n <= 0 || top > bot) return;
	const int height = bot - top + 1;
	if (n > height) n = height;
	if (top == 0 && bot == s->rows - 1) {
		// keep full-screen scrolls in the scrollback
		const TermCell *row0 = TermRowAt(s, 0);
		if (s->scrollLines >= kMaxScrollLines) {
			s->scroll.erase(s->scroll.begin(), s->scroll.begin() + s->cols);
			s->scrollLines--;
		}
		s->scroll.insert(s->scroll.end(), row0, row0 + s->cols);
		s->scrollLines++;
	}
	for (int y = top; y <= bot - n; y++) {
		memcpy(TermRowAt(s, y), TermRowAt(s, y + n), static_cast<size_t>(s->cols) * sizeof(TermCell));
	}
	for (int y = bot - n + 1; y <= bot; y++) {
		TermClearRow(s, y);
	}
}

static void TermScrollDown(TermSession *s, int top, int bot, int n) noexcept {
	if (n <= 0 || top > bot) return;
	const int height = bot - top + 1;
	if (n > height) n = height;
	for (int y = bot; y >= top + n; y--) {
		memcpy(TermRowAt(s, y), TermRowAt(s, y - n), static_cast<size_t>(s->cols) * sizeof(TermCell));
	}
	for (int y = top; y < top + n; y++) {
		TermClearRow(s, y);
	}
}

static void TermLineFeed(TermSession *s) noexcept {
	s->wrapNext = false;
	if (s->curY == s->scrollBot) {
		TermScrollUp(s, s->scrollTop, s->scrollBot, 1);
	} else if (s->curY < s->rows - 1) {
		s->curY++;
	}
}

static void TermPut(TermSession *s, uint32_t cp, int width) noexcept {
	if (s->cols <= 0 || s->rows <= 0) return;
	if (s->wrapNext) {
		s->curX = 0;
		TermLineFeed(s);
	}
	if (width <= 0) width = 1;
	if (s->curX + width > s->cols) {
		s->curX = 0;
		TermLineFeed(s);
	}
	TermCell *row = TermRowAt(s, s->curY);
	row[s->curX].ch = cp;
	row[s->curX].fg = static_cast<uint32_t>(s->curFg);
	row[s->curX].bg = static_cast<uint32_t>(s->curBg);
	if (width == 2 && s->curX + 1 < s->cols) {
		row[s->curX + 1].ch = 0;
		row[s->curX + 1].fg = static_cast<uint32_t>(s->curFg);
		row[s->curX + 1].bg = static_cast<uint32_t>(s->curBg);
	}
	s->curX += width;
	if (s->curX >= s->cols) {
		s->curX = s->cols - 1;
		s->wrapNext = true;
	}
}

// ------------------------------------------------------------------ VT parser
static int CsiParam(TermSession *s, int i, int def) noexcept {
	if (i >= s->csiN) return def;
	return s->csi[i];
}

static int CsiParamOr(TermSession *s, int i, int def) noexcept {
	if (i >= s->csiN) return def;
	return s->csi[i] == 0 ? def : s->csi[i];
}

static void VtSgr(TermSession *s) noexcept {
	int i = 0;
	while (i < s->csiN) {
		const int p = s->csi[i];
		if (p == 0) {
			s->curFg = gDefaultFg;
			s->curBg = gDefaultBg;
			s->bold = false;
		} else if (p == 1) {
			s->bold = true;
		} else if (p == 22) {
			s->bold = false;
		} else if (p >= 30 && p <= 37) {
			s->curFg = XtermColor(p - 30);
		} else if (p == 39) {
			s->curFg = gDefaultFg;
		} else if (p >= 40 && p <= 47) {
			s->curBg = XtermColor(p - 40);
		} else if (p == 49) {
			s->curBg = gDefaultBg;
		} else if (p >= 90 && p <= 97) {
			s->curFg = XtermColor(p - 90 + 8);
		} else if (p >= 100 && p <= 107) {
			s->curBg = XtermColor(p - 100 + 8);
		} else if (p == 38 || p == 48) {
			if (i + 1 < s->csiN && s->csi[i + 1] == 5 && i + 2 < s->csiN) {
				const COLORREF c = XtermColor(s->csi[i + 2]);
				if (p == 38) s->curFg = c; else s->curBg = c;
				i += 2;
			} else if (i + 1 < s->csiN && s->csi[i + 1] == 2 && i + 4 < s->csiN) {
				const COLORREF c = RGB(s->csi[i + 2], s->csi[i + 3], s->csi[i + 4]);
				if (p == 38) s->curFg = c; else s->curBg = c;
				i += 4;
			}
		}
		i++;
	}
}

static void VtDispatchCsi(TermSession *s) noexcept {
	switch (s->escFinal) {
	case 'm':
		VtSgr(s);
		return;
	case 'H':
	case 'f': {
		const int row = CsiParamOr(s, 0, 1) - 1;
		const int col = CsiParamOr(s, 1, 1) - 1;
		s->curX = col < 0 ? 0 : (col >= s->cols ? s->cols - 1 : col);
		s->curY = row < 0 ? 0 : (row >= s->rows ? s->rows - 1 : row);
		s->wrapNext = false;
		return;
	}
	case 'A': {
		s->curY -= CsiParamOr(s, 0, 1);
		if (s->curY < s->scrollTop) s->curY = s->scrollTop;
		return;
	}
	case 'B': {
		s->curY += CsiParamOr(s, 0, 1);
		if (s->curY > s->scrollBot) s->curY = s->scrollBot;
		return;
	}
	case 'C': {
		s->curX += CsiParamOr(s, 0, 1);
		if (s->curX > s->cols - 1) s->curX = s->cols - 1;
		return;
	}
	case 'D': {
		s->curX -= CsiParamOr(s, 0, 1);
		if (s->curX < 0) s->curX = 0;
		return;
	}
	case 'G':
	case '`': {
		const int col = CsiParamOr(s, 0, 1) - 1;
		s->curX = col < 0 ? 0 : (col >= s->cols ? s->cols - 1 : col);
		return;
	}
	case 'd': {
		const int row = CsiParamOr(s, 0, 1) - 1;
		s->curY = row < 0 ? 0 : (row >= s->rows ? s->rows - 1 : row);
		return;
	}
	case 'E': {
		s->curY += CsiParamOr(s, 0, 1);
		if (s->curY > s->scrollBot) s->curY = s->scrollBot;
		s->curX = 0;
		return;
	}
	case 'F': {
		s->curY -= CsiParamOr(s, 0, 1);
		if (s->curY < s->scrollTop) s->curY = s->scrollTop;
		s->curX = 0;
		return;
	}
	case 'J': {
		const int mode = CsiParam(s, 0, 0);
		if (mode == 0) {
			for (int x = s->curX; x < s->cols; x++) {
				TermRowAt(s, s->curY)[x] = TermBlank(s);
			}
			for (int y = s->curY + 1; y < s->rows; y++) {
				TermClearRow(s, y);
			}
		} else if (mode == 1) {
			for (int y = 0; y < s->curY; y++) {
				TermClearRow(s, y);
			}
			for (int x = 0; x <= s->curX && x < s->cols; x++) {
				TermRowAt(s, s->curY)[x] = TermBlank(s);
			}
		} else {
			for (int y = 0; y < s->rows; y++) {
				TermClearRow(s, y);
			}
		}
		return;
	}
	case 'K': {
		const int mode = CsiParam(s, 0, 0);
		TermCell *row = TermRowAt(s, s->curY);
		if (mode == 0) {
			for (int x = s->curX; x < s->cols; x++) row[x] = TermBlank(s);
		} else if (mode == 1) {
			for (int x = 0; x <= s->curX && x < s->cols; x++) row[x] = TermBlank(s);
		} else {
			for (int x = 0; x < s->cols; x++) row[x] = TermBlank(s);
		}
		return;
	}
	case 'L':
		TermScrollDown(s, s->curY, s->scrollBot, CsiParamOr(s, 0, 1));
		return;
	case 'M':
		TermScrollUp(s, s->curY, s->scrollBot, CsiParamOr(s, 0, 1));
		return;
	case 'S':
		TermScrollUp(s, s->scrollTop, s->scrollBot, CsiParamOr(s, 0, 1));
		return;
	case 'T':
		TermScrollDown(s, s->scrollTop, s->scrollBot, CsiParamOr(s, 0, 1));
		return;
	case 'P': {
		const int k = CsiParamOr(s, 0, 1);
		TermCell *row = TermRowAt(s, s->curY);
		for (int x = s->curX; x < s->cols; x++) {
			row[x] = (x + k < s->cols) ? row[x + k] : TermBlank(s);
		}
		return;
	}
	case '@': {
		const int k = CsiParamOr(s, 0, 1);
		TermCell *row = TermRowAt(s, s->curY);
		for (int x = s->cols - 1; x >= s->curX; x--) {
			row[x] = (x - k >= s->curX) ? row[x - k] : TermBlank(s);
		}
		return;
	}
	case 'X': {
		const int k = CsiParamOr(s, 0, 1);
		TermCell *row = TermRowAt(s, s->curY);
		for (int x = s->curX; x < s->curX + k && x < s->cols; x++) {
			row[x] = TermBlank(s);
		}
		return;
	}
	case 'r': {
		if (!s->csiPrivate) {
			int top = CsiParamOr(s, 0, 1) - 1;
			int bot = CsiParamOr(s, 1, s->rows) - 1;
			if (top < 0) top = 0;
			if (bot >= s->rows) bot = s->rows - 1;
			if (top < bot) {
				s->scrollTop = top;
				s->scrollBot = bot;
				s->curX = 0;
				s->curY = 0;
				s->wrapNext = false;
			}
		}
		return;
	}
	case 'h':
	case 'l': {
		const bool on = s->escFinal == 'h';
		if (s->csiPrivate) {
			for (int i = 0; i < s->csiN; i++) {
				const int p = s->csi[i];
				if (p == 25) {
					s->cursorVisible = on;
				} else if (p == 1049 || p == 1047 || p == 47) {
					if (on) {
						for (int y = 0; y < s->rows; y++) TermClearRow(s, y);
						s->curX = s->curY = 0;
						s->scrollTop = 0;
						s->scrollBot = s->rows - 1;
						s->wrapNext = false;
					}
				}
			}
		}
		return;
	}
	case 's':
		s->savedX = s->curX;
		s->savedY = s->curY;
		return;
	case 'u':
		s->curX = s->savedX;
		s->curY = s->savedY;
		return;
	default:
		return;
	}
}

static void VtControl(TermSession *s, unsigned char c) noexcept {
	switch (c) {
	case '\r':
		s->curX = 0;
		s->wrapNext = false;
		break;
	case '\n':
	case '\v':
	case '\f':
		TermLineFeed(s);
		break;
	case '\b':
		if (s->curX > 0) s->curX--;
		s->wrapNext = false;
		break;
	case '\t':
		s->curX = (s->curX + 8) & ~7;
		if (s->curX >= s->cols) s->curX = s->cols - 1;
		s->wrapNext = false;
		break;
	default:
		break;
	}
}

static void TermFeed(TermSession *s, const char *data, int len) noexcept {
	for (int i = 0; i < len; i++) {
		const unsigned char c = static_cast<unsigned char>(data[i]);
		if (s->escState == 0) {
			if (c == 0x1B) {
				s->escState = 1;
				continue;
			}
			if (c < 0x20) {
				VtControl(s, c);
				continue;
			}
			if (c < 0x7F) {
				TermPut(s, c, 1);
				continue;
			}
			if (c == 0x7F) continue;
			if ((c & 0xE0) == 0xC0) {
				s->utf8Cp = c & 0x1F;
				s->utf8Need = 1;
				continue;
			}
			if ((c & 0xF0) == 0xE0) {
				s->utf8Cp = c & 0x0F;
				s->utf8Need = 2;
				continue;
			}
			if ((c & 0xF8) == 0xF0) {
				s->utf8Cp = c & 0x07;
				s->utf8Need = 3;
				continue;
			}
			if ((c & 0xC0) == 0x80 && s->utf8Need > 0) {
				s->utf8Cp = (s->utf8Cp << 6) | (c & 0x3F);
				if (--s->utf8Need == 0) {
					TermPut(s, s->utf8Cp, CharWidth(s->utf8Cp));
				}
				continue;
			}
			continue;
		}
		if (s->escState == 1) {		// after ESC
			if (c == '[') {
				s->escState = 2;
				s->csiN = 0;
				s->csiCur = 0;
				s->csiHasNum = false;
				s->csiPrivate = false;
				continue;
			}
			if (c == ']') {
				s->escState = 3;
				continue;
			}
			s->escState = 0;
			switch (c) {
			case '7':
				s->savedX = s->curX;
				s->savedY = s->curY;
				break;
			case '8':
				s->curX = s->savedX;
				s->curY = s->savedY;
				break;
			case 'M':
				if (s->curY == s->scrollTop) {
					TermScrollDown(s, s->scrollTop, s->scrollBot, 1);
				} else if (s->curY > 0) {
					s->curY--;
				}
				break;
			case 'D':
				TermLineFeed(s);
				break;
			case 'E':
				s->curX = 0;
				TermLineFeed(s);
				break;
			case 'c':
				s->curFg = gDefaultFg;
				s->curBg = gDefaultBg;
				break;
			case '(':
			case ')':
			case '*':
			case '+':
			case '#':
				s->escState = 5;
				break;
			default:
				break;
			}
			continue;
		}
		if (s->escState == 2) {		// CSI
			if (c >= '0' && c <= '9') {
				s->csiCur = s->csiCur * 10 + (c - '0');
				s->csiHasNum = true;
				continue;
			}
			if (c == ';') {
				if (s->csiN < 8) s->csi[s->csiN++] = s->csiHasNum ? s->csiCur : 0;
				s->csiCur = 0;
				s->csiHasNum = false;
				continue;
			}
			if (c == '?' && s->csiN == 0 && !s->csiHasNum) {
				s->csiPrivate = true;
				continue;
			}
			if (c >= 0x40 && c <= 0x7E) {
				if (s->csiN < 8) s->csi[s->csiN++] = s->csiHasNum ? s->csiCur : 0;
				s->escFinal = static_cast<char>(c);
				VtDispatchCsi(s);
				s->escState = 0;
				continue;
			}
			if (c == 0x1B) {
				s->escState = 1;
				continue;
			}
			if (c == '>' || c == '=' || c == '<') {
				s->csiPrivate = true;
				continue;
			}
			continue;
		}
		if (s->escState == 3) {		// OSC
			if (c == 0x07) {
				s->escState = 0;
			} else if (c == 0x1B) {
				s->escState = 4;
			}
			continue;
		}
		if (s->escState == 4) {		// OSC ESC
			s->escState = (c == '\\') ? 0 : 3;
			continue;
		}
		if (s->escState == 5) {		// skip one char (charset)
			s->escState = 0;
			continue;
		}
	}
}

// Write a wide string (CR/LF allowed) into the screen grid as output
static void TermFeedText(TermSession *s, LPCWSTR lpszText) noexcept {
	if (s == nullptr || lpszText == nullptr || *lpszText == L'\0') return;
	const int len = WideCharToMultiByte(CP_UTF8, 0, lpszText, -1, nullptr, 0, nullptr, nullptr);
	if (len <= 1) return;
	std::string tmp(static_cast<size_t>(len), '\0');
	const int n = WideCharToMultiByte(CP_UTF8, 0, lpszText, -1, &tmp[0], len, nullptr, nullptr);
	if (n > 1) {
		TermFeed(s, tmp.c_str(), n - 1);
	}
}

// ------------------------------------------------------------------ session
static DWORD WINAPI TermReaderThread(LPVOID param) noexcept {
	TermSession *s = static_cast<TermSession *>(param);
	const int gen = s->gen;
	char buf[4096];
	for (;;) {
		DWORD n = 0;
		const BOOL ok = ReadFile(s->pipeOut, buf, sizeof(buf) - 1, &n, nullptr);
		if (!ok || n == 0) break;
		buf[n] = '\0';
		TermIoMsg *m = static_cast<TermIoMsg *>(malloc(sizeof(TermIoMsg) + n));
		if (m == nullptr) break;
		m->sessionId = s->id;
		m->len = static_cast<int>(n);
		memcpy(m->data, buf, n + 1);
		if (PostMessageW(hwndTerm, WM_APP_TERM_OUT, 0, reinterpret_cast<LPARAM>(m)) == 0) {
			free(m);
			break;
		}
		if (InterlockedCompareExchange(&s->stop, 0, 0) != 0) break;
	}
	PostMessageW(hwndTerm, WM_APP_TERM_EOF, static_cast<WPARAM>(s->id), gen);
	return 0;
}

// The ConPTY output pipe does not report EOF when the child process exits, so
// watch the process handle and notify the window then.
static DWORD WINAPI TermWaitThread(LPVOID param) noexcept {
	TermSession *s = static_cast<TermSession *>(param);
	const int gen = s->gen;
	const HANDLE hProc = s->proc;
	if (WaitForSingleObject(hProc, INFINITE) == WAIT_OBJECT_0) {
		Sleep(120);	// let the last console output arrive before the exit notice
		if (InterlockedCompareExchange(&s->stop, 0, 0) == 0) {
			PostMessageW(hwndTerm, WM_APP_TERM_EOF, static_cast<WPARAM>(s->id), gen);
		}
	}
	return 0;
}

static void TermSessionWrite(TermSession *s, const char *data, int len) noexcept {
	if (s == nullptr || len <= 0 || s->pipeIn == nullptr) return;
	DWORD written = 0;
	WriteFile(s->pipeIn, data, static_cast<DWORD>(len), &written, nullptr);
}

static void TermSessionResize(TermSession *s, int cols, int rows) noexcept {
	if (s == nullptr) return;
	if (cols < 20) cols = 20;
	if (rows < 5) rows = 5;
	if (cols == s->cols && rows == s->rows) return;
	const int oldCols = s->cols;
	const int oldRows = s->rows;
	std::vector<TermCell> oldGrid;
	oldGrid.swap(s->grid);
	s->cols = cols;
	s->rows = rows;
	s->grid.assign(static_cast<size_t>(cols) * rows, TermBlank(s));
	// keep the visible screen; scrollback only survives an unchanged width
	if (oldCols != cols) {
		s->scroll.clear();
		s->scrollLines = 0;
	}
	if (oldCols > 0 && oldRows > 0 && !oldGrid.empty()) {
		const int copyCols = (oldCols < cols) ? oldCols : cols;
		const int copyRows = (oldRows < rows) ? oldRows : rows;
		for (int y = 0; y < copyRows; y++) {
			memcpy(TermRowAt(s, y), &oldGrid[static_cast<size_t>(y) * oldCols],
				static_cast<size_t>(copyCols) * sizeof(TermCell));
		}
	}
	if (s->curX >= cols) s->curX = cols - 1;
	if (s->curY >= rows) s->curY = rows - 1;
	if (s->curX < 0) s->curX = 0;
	if (s->curY < 0) s->curY = 0;
	s->wrapNext = false;
	s->viewOffset = 0;
	s->scrollTop = 0;
	s->scrollBot = rows - 1;
	if (s->hpc != nullptr && pResizePseudoConsole != nullptr) {
		COORD sz;
		sz.X = static_cast<SHORT>(cols);
		sz.Y = static_cast<SHORT>(rows);
		pResizePseudoConsole(s->hpc, sz);
	}
}

static TermSession *TermSessionNew() noexcept {
	TermSession *s = new TermSession();
	s->id = ++gNextSessionId;
	s->hpc = nullptr;
	s->pipeIn = nullptr;
	s->pipeOut = nullptr;
	s->proc = nullptr;
	s->thread = nullptr;
	s->waitThread = nullptr;
	s->stop = 0;
	s->gen = 0;
	s->started = false;
	s->dead = false;
	s->failed = false;
	s->shell[0] = L'\0';
	s->startDir[0] = L'\0';
	s->cols = 0;
	s->rows = 0;
	s->scrollLines = 0;
	s->viewOffset = 0;
	s->curX = s->curY = 0;
	s->wrapNext = false;
	s->scrollTop = 0;
	s->scrollBot = 0;
	s->cursorVisible = true;
	s->curFg = gDefaultFg;
	s->curBg = gDefaultBg;
	s->bold = false;
	s->savedX = s->savedY = 0;
	s->escState = 0;
	s->csiN = 0;
	s->csiCur = 0;
	s->csiHasNum = false;
	s->csiPrivate = false;
	s->escFinal = 0;
	s->utf8Cp = 0;
	s->utf8Need = 0;
	gSessions.push_back(s);
	return s;
}

static void TermSessionStop(TermSession *s) noexcept {
	if (s == nullptr) return;
	InterlockedExchange(&s->stop, 1);
	if (s->hpc != nullptr) {
		if (pClosePseudoConsole != nullptr) pClosePseudoConsole(s->hpc);
		s->hpc = nullptr;
	}
	if (s->thread != nullptr) {
		WaitForSingleObject(s->thread, 1500);
		CloseHandle(s->thread);
		s->thread = nullptr;
	}
	if (s->proc != nullptr) {
		if (WaitForSingleObject(s->proc, 500) == WAIT_TIMEOUT) {
			TerminateProcess(s->proc, 0);
		}
	}
	if (s->waitThread != nullptr) {
		WaitForSingleObject(s->waitThread, 1500);
		CloseHandle(s->waitThread);
		s->waitThread = nullptr;
	}
	if (s->proc != nullptr) {
		CloseHandle(s->proc);
		s->proc = nullptr;
	}
	if (s->pipeIn != nullptr) {
		CloseHandle(s->pipeIn);
		s->pipeIn = nullptr;
	}
	if (s->pipeOut != nullptr) {
		CloseHandle(s->pipeOut);
		s->pipeOut = nullptr;
	}
	s->started = false;
}

static void TermSessionDelete(TermSession *s) noexcept {
	TermSessionStop(s);
	for (size_t i = 0; i < gSessions.size(); i++) {
		if (gSessions[i] == s) {
			gSessions.erase(gSessions.begin() + i);
			break;
		}
	}
	delete s;
}

static bool TermSessionStart(TermSession *s) noexcept {
	if (s == nullptr) return false;

	SECURITY_ATTRIBUTES sa;
	memset(&sa, 0, sizeof(sa));
	sa.nLength = sizeof(sa);
	sa.bInheritHandle = TRUE;

	HANDLE hInR = nullptr, hInW = nullptr, hOutR = nullptr, hOutW = nullptr;
	if (!CreatePipe(&hInR, &hInW, &sa, 0)) return false;
	if (!CreatePipe(&hOutR, &hOutW, &sa, 0)) {
		CloseHandle(hInR);
		CloseHandle(hInW);
		return false;
	}

	COORD sz;
	sz.X = static_cast<SHORT>(s->cols < 20 ? 20 : s->cols);
	sz.Y = static_cast<SHORT>(s->rows < 5 ? 5 : s->rows);
	void *hpc = nullptr;
	const HRESULT hr = pCreatePseudoConsole(sz, hInR, hOutW, 0, &hpc);
	if (FAILED(hr) || hpc == nullptr) {
		CloseHandle(hInR); CloseHandle(hInW); CloseHandle(hOutR); CloseHandle(hOutW);
		s->dead = true;
		return false;
	}
	s->hpc = hpc;

	WCHAR cmdLine[1024];
	cmdLine[0] = L'\0';

	SIZE_T attrSize = 0;
	InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
	LPPROC_THREAD_ATTRIBUTE_LIST attrList = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(HeapAlloc(GetProcessHeap(), 0, attrSize));
	bool bStarted = false;
	if (attrList != nullptr && InitializeProcThreadAttributeList(attrList, 1, 0, &attrSize)) {
		if (UpdateProcThreadAttribute(attrList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, s->hpc, sizeof(void *), nullptr, nullptr)) {
			STARTUPINFOEXW siex;
			memset(&siex, 0, sizeof(siex));
			siex.StartupInfo.cb = sizeof(siex);
			siex.lpAttributeList = attrList;

			const LPCWSTR lpszShell = (s->shell[0] != L'\0') ? s->shell : TerminalGetShell();
			WCHAR startDir[MAX_PATH];
			lstrcpynW(startDir, (s->startDir[0] != L'\0') ? s->startDir : WorkspaceGetFolder(), COUNTOF(startDir));

			WCHAR cwd[MAX_PATH];
			lstrcpynW(cwd, startDir, COUNTOF(cwd));
			if (cwd[0] == L'\\' && cwd[1] == L'\\') {
				cwd[0] = L'\0';	// UNC paths cannot be a working directory
			}
			if (cwd[0] == L'\0') {
				GetModuleFileNameW(nullptr, cwd, COUNTOF(cwd));
				PathRemoveFileSpecW(cwd);
			}
			TermBuildCmdLine(lpszShell, startDir, cmdLine, COUNTOF(cmdLine));

			PROCESS_INFORMATION pi;
			memset(&pi, 0, sizeof(pi));
			if (CreateProcessW(nullptr, cmdLine, nullptr, nullptr, FALSE,
					EXTENDED_STARTUPINFO_PRESENT, nullptr, cwd, &siex.StartupInfo, &pi)) {
				s->proc = pi.hProcess;
				CloseHandle(pi.hThread);
				bStarted = true;
			}
		}
		DeleteProcThreadAttributeList(attrList);
	}
	if (attrList != nullptr) {
		HeapFree(GetProcessHeap(), 0, attrList);
	}

	CloseHandle(hInR);
	CloseHandle(hOutW);

	if (!bStarted) {
		if (pClosePseudoConsole != nullptr) pClosePseudoConsole(s->hpc);
		s->hpc = nullptr;
		CloseHandle(hInW);
		CloseHandle(hOutR);
		s->dead = true;
		s->failed = true;
		WCHAR msg[1200];
		if (UiIsChinese()) {
			wsprintfW(msg, L"\r\n[启动失败: %s]\r\n[按 Enter 重试，Ctrl+Shift+Q 关闭此窗格]\r\n", cmdLine);
		} else {
			wsprintfW(msg, L"\r\n[Failed to start: %s]\r\n[Press Enter to retry, Ctrl+Shift+Q closes this pane]\r\n", cmdLine);
		}
		TermFeedText(s, msg);
		return false;
	}

	s->pipeIn = hInW;
	s->pipeOut = hOutR;
	s->gen++;
	InterlockedExchange(&s->stop, 0);
	s->thread = CreateThread(nullptr, 0, TermReaderThread, s, 0, nullptr);
	s->waitThread = CreateThread(nullptr, 0, TermWaitThread, s, 0, nullptr);
	s->started = true;
	s->dead = false;
	return true;
}

// Restart a dead session in place (Enter on an exited pane): fresh grid + new shell process
static bool TermSessionRestart(TermSession *s) noexcept {
	if (s == nullptr) return false;
	TermSessionStop(s);
	s->dead = false;
	s->failed = false;
	const int cols = (s->cols > 0) ? s->cols : 80;
	const int rows = (s->rows > 0) ? s->rows : 24;
	s->cols = cols;
	s->rows = rows;
	s->grid.assign(static_cast<size_t>(cols) * rows, TermBlank(s));
	s->scroll.clear();
	s->scrollLines = 0;
	s->viewOffset = 0;
	s->curX = 0;
	s->curY = 0;
	s->wrapNext = false;
	s->scrollTop = 0;
	s->scrollBot = rows - 1;
	s->cursorVisible = true;
	s->escState = 0;
	s->utf8Need = 0;
	s->utf8Cp = 0;
	s->csiN = 0;
	s->bold = false;
	s->curFg = gDefaultFg;
	s->curBg = gDefaultBg;
	const bool ok = TermSessionStart(s);
	if (hwndTerm != nullptr) {
		InvalidateRect(hwndTerm, nullptr, FALSE);
	}
	return ok;
}

// ------------------------------------------------------------------ layout
static PaneNode *TermMakeLeaf(int sessionId) noexcept {
	PaneNode *n = new PaneNode();
	n->leaf = true;
	n->sessionId = sessionId;
	n->vertical = false;
	n->ratio = 0.5f;
	n->parent = nullptr;
	n->a = nullptr;
	n->b = nullptr;
	return n;
}

static void TermFreeTree(PaneNode *n) noexcept {
	if (n == nullptr) return;
	TermFreeTree(n->a);
	TermFreeTree(n->b);
	delete n;
}

static PaneNode *TermFirstLeaf(PaneNode *n) noexcept {
	if (n == nullptr) return nullptr;
	if (n->leaf) return n;
	PaneNode *f = TermFirstLeaf(n->a);
	return f != nullptr ? f : TermFirstLeaf(n->b);
}

static int TermCountLeaves(PaneNode *n) noexcept {
	if (n == nullptr) return 0;
	if (n->leaf) return 1;
	return TermCountLeaves(n->a) + TermCountLeaves(n->b);
}

static PaneNode *TermFindLeafBySession(PaneNode *n, int sessionId) noexcept {
	if (n == nullptr) return nullptr;
	if (n->leaf) return (n->sessionId == sessionId) ? n : nullptr;
	PaneNode *f = TermFindLeafBySession(n->a, sessionId);
	return f != nullptr ? f : TermFindLeafBySession(n->b, sessionId);
}

static void TermLayoutNode(PaneNode *n, RECT r, std::vector<LeafRect> &out) noexcept {
	if (n == nullptr) return;
	if (n->leaf || n->a == nullptr || n->b == nullptr) {
		LeafRect lr;
		lr.node = n;
		lr.rc = r;
		out.push_back(lr);
		return;
	}
	const int sp = TermScale(kSplitPx);
	const int w = r.right - r.left;
	const int h = r.bottom - r.top;
	if (n->vertical) {
		int leftW = static_cast<int>((w - sp) * n->ratio);
		if (leftW < 20) leftW = 20;
		if (leftW > w - sp - 20) leftW = w - sp - 20;
		if (leftW < 0) leftW = 0;
		RECT ra;
		ra.left = r.left;
		ra.top = r.top;
		ra.right = r.left + leftW;
		ra.bottom = r.bottom;
		RECT rb;
		rb.left = r.left + leftW + sp;
		rb.top = r.top;
		rb.right = r.right;
		rb.bottom = r.bottom;
		TermLayoutNode(n->a, ra, out);
		TermLayoutNode(n->b, rb, out);
	} else {
		int topH = static_cast<int>((h - sp) * n->ratio);
		if (topH < 20) topH = 20;
		if (topH > h - sp - 20) topH = h - sp - 20;
		if (topH < 0) topH = 0;
		RECT ra;
		ra.left = r.left;
		ra.top = r.top;
		ra.right = r.right;
		ra.bottom = r.top + topH;
		RECT rb;
		rb.left = r.left;
		rb.top = r.top + topH + sp;
		rb.right = r.right;
		rb.bottom = r.bottom;
		TermLayoutNode(n->a, ra, out);
		TermLayoutNode(n->b, rb, out);
	}
}

static void TermRelayout() noexcept {
	if (hwndTerm == nullptr) return;
	RECT rc;
	GetClientRect(hwndTerm, &rc);
	gLeaves.clear();
	const int barH = TermTabBarH();
	const int contentW = rc.right - rc.left;
	const int contentH = rc.bottom - rc.top - barH;
	if (contentW <= 0 || contentH <= 0 || gCellW <= 0 || gCellH <= 0) return;
	TermTab *tab = TermActiveTab();
	if (tab == nullptr || tab->root == nullptr) return;
	RECT area = { 0, barH, contentW, rc.bottom };
	TermLayoutNode(tab->root, area, gLeaves);
	for (const LeafRect &lr : gLeaves) {
		TermSession *s = TermSessionById(lr.node->sessionId);
		if (s == nullptr) continue;
		const int w = lr.rc.right - lr.rc.left;
		const int h = lr.rc.bottom - lr.rc.top;
		if (w <= 0 || h <= 0) continue;
		TermSessionResize(s, w / gCellW, h / gCellH);
	}
}

// Build the tab rectangles for the current client width (used by paint and hit test).
static void TermTabLayout(HDC hdc, int width, std::vector<TermTabBox> &out) noexcept {
	out.clear();
	if (hdc == nullptr || width <= 0) return;
	const int barH = TermTabBarH();
	const int plusW = TermScale(kTabPlusPx);
	const int pad = TermScale(kTabPadPx);
	const int closeW = TermScale(kTabClosePx);
	const int minW = TermScale(kTabMinPx);
	const int maxW = TermScale(kTabMaxPx);
	const HGDIOBJ hOldFont = SelectObject(hdc, gFont != nullptr ? gFont : GetStockObject(DEFAULT_GUI_FONT));

	const int n = static_cast<int>(gTabs.size());
	std::vector<int> widths(static_cast<size_t>(n));
	int total = 0;
	for (int i = 0; i < n; i++) {
		WCHAR label[128];
		TermTabLabel(gTabs[i], label, COUNTOF(label));
		SIZE sz;
		GetTextExtentPoint32W(hdc, label, lstrlenW(label), &sz);
		int w = sz.cx + pad * 2 + closeW;
		if (w < minW) w = minW;
		if (w > maxW) w = maxW;
		widths[i] = w;
		total += w;
	}
	const int avail = (width > plusW) ? (width - plusW) : minW;
	if (n > 0 && total > avail) {
		int per = avail / n;
		if (per < minW) per = TermScale(32);
		for (int i = 0; i < n; i++) {
			if (widths[i] > per) widths[i] = per;
		}
	}
	int x = 0;
	for (int i = 0; i < n; i++) {
		if (x >= width) break;
		int w = widths[i];
		if (x + w > width) w = width - x;
		if (w <= 0) break;
		TermTabBox b;
		b.tabIndex = i;
		b.plus = false;
		b.rc.left = x;
		b.rc.top = 0;
		b.rc.right = x + w;
		b.rc.bottom = barH;
		b.rcClose.left = b.rc.right - closeW;
		b.rcClose.top = 0;
		b.rcClose.right = b.rc.right;
		b.rcClose.bottom = barH;
		out.push_back(b);
		x += w;
	}
	TermTabBox pb;
	pb.tabIndex = -1;
	pb.plus = true;
	pb.rc.left = x;
	pb.rc.top = 0;
	pb.rc.right = (x + plusW < width) ? (x + plusW) : width;
	pb.rc.bottom = barH;
	pb.rcClose = pb.rc;
	out.push_back(pb);

	SelectObject(hdc, hOldFont);
}

// ------------------------------------------------------------------ render
static const TermCell *TermDisplayRow(TermSession *s, int row) noexcept {
	const int total = s->scrollLines + s->rows;
	const int first = total - s->rows - s->viewOffset;
	int idx = first + row;
	if (idx < 0) return nullptr;
	if (idx < s->scrollLines) {
		return &s->scroll[idx * s->cols];
	}
	idx -= s->scrollLines;
	if (idx >= 0 && idx < s->rows) {
		return &s->grid[static_cast<size_t>(idx) * s->cols];
	}
	return nullptr;
}

static void TermTabLabel(const TermTab *tab, WCHAR *buf, int cch) noexcept {
	LPCWSTR lpszShell = TerminalGetShell();
	if (tab != nullptr && tab->root != nullptr) {
		PaneNode *leaf = TermFirstLeaf(tab->root);
		TermSession *sess = (leaf != nullptr) ? TermSessionById(leaf->sessionId) : nullptr;
		if (sess != nullptr && sess->shell[0] != L'\0') {
			lpszShell = sess->shell;
		}
	}
	WCHAR tmp[64];
	TermShellBaseName(lpszShell, tmp, COUNTOF(tmp));
	if (tmp[0] == L'\0') {
		lstrcpynW(tmp, UiText(L"shell", L"终端"), COUNTOF(tmp));
	}
	if (TermIsWslShell(lpszShell)) {
		WCHAR distro[128];
		distro[0] = L'\0';
		if (!TermWslDistroFromCmd(lpszShell, distro, COUNTOF(distro)) || distro[0] == L'\0') {
			lstrcpynW(distro, TermWslDefaultDistro(), COUNTOF(distro));
		}
		lstrcpynW(tmp, (distro[0] != L'\0') ? distro : L"wsl", COUNTOF(tmp));
	}
	const int panes = TermCountLeaves(tab->root);
	if (panes > 1) {
		wsprintfW(buf, L"%s #%d (%d)", tmp, tab->id, panes);
	} else {
		wsprintfW(buf, L"%s #%d", tmp, tab->id);
	}
	(void)cch;
}

static void TermPaint(HWND hwnd) noexcept {
	PAINTSTRUCT ps;
	HDC hdc = BeginPaint(hwnd, &ps);
	RECT rc;
	GetClientRect(hwnd, &rc);
	const int w = rc.right - rc.left;
	const int h = rc.bottom - rc.top;
	if (w <= 0 || h <= 0 || gFont == nullptr) {
		EndPaint(hwnd, &ps);
		return;
	}

	HDC mem = CreateCompatibleDC(hdc);
	HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
	HGDIOBJ hOldBmp = SelectObject(mem, bmp);

	HGDIOBJ hOldFont = SelectObject(mem, gFont);
	SetBkMode(mem, TRANSPARENT);

	const int barH = TermTabBarH();
	const bool bDark = DarkMode_IsActive() != 0;
	const COLORREF crBarBack = bDark ? RGB(45, 45, 48) : RGB(230, 230, 230);
	const COLORREF crTabBack = bDark ? RGB(30, 30, 30) : RGB(255, 255, 255);
	const COLORREF crText = bDark ? RGB(225, 225, 225) : RGB(30, 30, 30);
	const COLORREF crInactive = bDark ? RGB(145, 145, 145) : RGB(100, 100, 100);
	const COLORREF crLine = bDark ? RGB(63, 63, 70) : RGB(200, 200, 200);

	// content area background
	RECT rcContent = { 0, barH, w, h };
	HBRUSH hbrContent = CreateSolidBrush(gDefaultBg);
	FillRect(mem, &rcContent, hbrContent);
	DeleteObject(hbrContent);

	// tab bar background
	RECT rcBar = { 0, 0, w, barH };
	HBRUSH hbrBar = CreateSolidBrush(crBarBack);
	FillRect(mem, &rcBar, hbrBar);
	DeleteObject(hbrBar);

	std::vector<TermTabBox> boxes;
	TermTabLayout(mem, w, boxes);
	for (const TermTabBox &b : boxes) {
		if (b.plus) {
			SetTextColor(mem, crInactive);
			RECT rcPlus = b.rc;
			DrawTextW(mem, L"+", 1, &rcPlus, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
			continue;
		}
		if (b.tabIndex < 0 || b.tabIndex >= static_cast<int>(gTabs.size())) continue;
		TermTab *tabBox = gTabs[b.tabIndex];
		const bool bActiveTab = (b.tabIndex == gActiveTab);
		const HBRUSH hbrTab = CreateSolidBrush(bActiveTab ? crTabBack : crBarBack);
		FillRect(mem, &b.rc, hbrTab);
		DeleteObject(hbrTab);

		WCHAR label[128];
		TermTabLabel(tabBox, label, COUNTOF(label));
		SetTextColor(mem, bActiveTab ? crText : crInactive);
		RECT rcText = b.rc;
		rcText.left += TermScale(kTabPadPx);
		rcText.right = b.rcClose.left;
		DrawTextW(mem, label, -1, &rcText, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
		RECT rcClose = b.rcClose;
		DrawTextW(mem, L"\x00D7", 1, &rcClose, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
	}

	// tab bar bottom border
	RECT rcLine = { 0, barH - 1, w, barH };
	HBRUSH hbrLine = CreateSolidBrush(crLine);
	FillRect(mem, &rcLine, hbrLine);
	DeleteObject(hbrLine);

	// screen cells of the active tab's panes
	TermTab *tab = TermActiveTab();
	if (tab != nullptr) {
		const bool bMultiPane = (TermCountLeaves(tab->root) > 1);
		const COLORREF crActiveBorder = bDark ? RGB(0, 122, 204) : RGB(0, 102, 204);
		for (const LeafRect &lr : gLeaves) {
			TermSession *s = TermSessionById(lr.node->sessionId);
			if (s == nullptr) continue;
			const bool bActiveLeaf = (s->id == tab->activeSessionId);
			const int x0 = lr.rc.left;
			const int y0 = lr.rc.top;
			const int right = lr.rc.right;
			const int bottom = lr.rc.bottom;
			if (right <= x0 || bottom <= y0) continue;
			for (int row = 0; row < s->rows; row++) {
				const int y = y0 + row * gCellH;
				if (y + gCellH > bottom) break;
				const TermCell *cells = TermDisplayRow(s, row);
				if (cells == nullptr) continue;
				for (int col = 0; col < s->cols; col++) {
					const int x = x0 + col * gCellW;
					if (x + gCellW > right) break;
					const TermCell &cell = cells[col];
					if (cell.bg != static_cast<uint32_t>(gDefaultBg)) {
						RECT r;
						r.left = x;
						r.top = y;
						r.right = x + gCellW;
						r.bottom = y + gCellH;
						const HBRUSH hbr = CreateSolidBrush(static_cast<COLORREF>(cell.bg));
						FillRect(mem, &r, hbr);
						DeleteObject(hbr);
					}
					if (cell.ch != 0 && cell.ch != L' ') {
						SetTextColor(mem, static_cast<COLORREF>(cell.fg));
						if (cell.ch <= 0xFFFF) {
							const wchar_t wc = static_cast<wchar_t>(cell.ch);
							TextOutW(mem, x, y, &wc, 1);
						} else {
							const uint32_t cp = cell.ch - 0x10000;
							const wchar_t pair[2] = {
								static_cast<wchar_t>(0xD800 + (cp >> 10)),
								static_cast<wchar_t>(0xDC00 + (cp & 0x3FF))
							};
							TextOutW(mem, x, y, pair, 2);
						}
					}
				}
			}

			if (bActiveLeaf && s->cursorVisible && s->viewOffset == 0
				&& s->curY >= 0 && s->curY < s->rows && s->curX >= 0 && s->curX < s->cols) {
				const int cx = x0 + s->curX * gCellW;
				const int cy = y0 + s->curY * gCellH;
				if (cx + gCellW <= right && cy + gCellH <= bottom) {
					RECT r;
					r.left = cx;
					r.top = cy;
					r.right = cx + gCellW;
					r.bottom = cy + gCellH;
					const HBRUSH hbr = CreateSolidBrush(bDark ? RGB(204, 204, 204) : RGB(30, 30, 30));
					FillRect(mem, &r, hbr);
					DeleteObject(hbr);
					const TermCell &cell = TermRowAt(s, s->curY)[s->curX];
					if (cell.ch != 0 && cell.ch != L' ' && cell.ch <= 0xFFFF) {
						SetTextColor(mem, gDefaultBg);
						const wchar_t wc = static_cast<wchar_t>(cell.ch);
						TextOutW(mem, cx, cy, &wc, 1);
					}
				}
			}

			// highlight the focused pane when the tab is split
			if (bMultiPane && bActiveLeaf) {
				RECT br = lr.rc;
				const HBRUSH hbrBorder = CreateSolidBrush(crActiveBorder);
				FrameRect(mem, &br, hbrBorder);
				DeleteObject(hbrBorder);
			}
		}
	}

	BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
	SelectObject(mem, hOldFont);
	SelectObject(mem, hOldBmp);
	DeleteObject(bmp);
	DeleteDC(mem);
	EndPaint(hwnd, &ps);
}

// ------------------------------------------------------------------ tabs & panes
static void TermHideBottomPanel() noexcept {
	PanelSetVisible(PanelSlot_Bottom, false);
	if (gHwndMain != nullptr) {
		SendWMSize(gHwndMain);
	}
}

static void TermCollectTabSessions(PaneNode *n, std::vector<int> &ids) noexcept {
	if (n == nullptr) return;
	if (n->leaf) {
		if (n->sessionId != 0) ids.push_back(n->sessionId);
		return;
	}
	TermCollectTabSessions(n->a, ids);
	TermCollectTabSessions(n->b, ids);
}

static void TermDestroyAll() noexcept {
	gLeaves.clear();
	gActiveTab = -1;
	for (TermTab *tab : gTabs) {
		std::vector<int> ids;
		TermCollectTabSessions(tab->root, ids);
		for (int id : ids) {
			TermSession *s = TermSessionById(id);
			if (s != nullptr) TermSessionDelete(s);
		}
		TermFreeTree(tab->root);
		delete tab;
	}
	gTabs.clear();
}

static TermTab *TermMakeTabEx(LPCWSTR lpszShell, LPCWSTR lpszDir) noexcept {
	if (hwndTerm == nullptr) return nullptr;
	TermSession *s = TermSessionNew();
	if (lpszShell != nullptr && *lpszShell != L'\0') {
		lstrcpynW(s->shell, lpszShell, COUNTOF(s->shell));
	}
	if (lpszDir != nullptr && *lpszDir != L'\0') {
		lstrcpynW(s->startDir, lpszDir, COUNTOF(s->startDir));
	}
	TermTab *tab = new TermTab();
	tab->id = ++gNextTabId;
	tab->root = TermMakeLeaf(s->id);
	tab->activeSessionId = s->id;
	gTabs.push_back(tab);
	gActiveTab = static_cast<int>(gTabs.size()) - 1;
	TermRelayout();
	TermSessionStart(s);
	InvalidateRect(hwndTerm, nullptr, FALSE);
	return tab;
}

static TermTab *TermMakeTab() noexcept {
	return TermMakeTabEx(nullptr, nullptr);
}

static void TermCloseTabIndex(int index) noexcept {
	if (index < 0 || index >= static_cast<int>(gTabs.size())) return;
	TermTab *tab = gTabs[index];
	std::vector<int> ids;
	TermCollectTabSessions(tab->root, ids);
	for (int id : ids) {
		TermSession *s = TermSessionById(id);
		if (s != nullptr) TermSessionDelete(s);
	}
	TermFreeTree(tab->root);
	delete tab;
	gTabs.erase(gTabs.begin() + index);
	if (gTabs.empty()) {
		// closing the last tab -> destroy terminal, hide the panel
		gActiveTab = -1;
		if (hwndTerm != nullptr) {
			DestroyWindow(hwndTerm);
		}
		TermHideBottomPanel();
		return;
	}
	if (gActiveTab == index) {
		if (gActiveTab >= static_cast<int>(gTabs.size())) {
			gActiveTab = static_cast<int>(gTabs.size()) - 1;
		}
	} else if (gActiveTab > index) {
		gActiveTab--;
	}
	if (hwndTerm != nullptr) {
		TermRelayout();
		InvalidateRect(hwndTerm, nullptr, FALSE);
	}
}

static void TermCloseActivePane() noexcept {
	TermTab *tab = TermActiveTab();
	if (tab == nullptr || hwndTerm == nullptr) return;
	PaneNode *leaf = TermFindLeafBySession(tab->root, tab->activeSessionId);
	if (leaf == nullptr) return;
	if (tab->root == leaf) {
		TermCloseTabIndex(gActiveTab);
		return;
	}
	PaneNode *p = leaf->parent;
	PaneNode *sib = (p->a == leaf) ? p->b : p->a;
	PaneNode *gp = p->parent;
	sib->parent = gp;
	if (gp == nullptr) {
		tab->root = sib;
	} else if (gp->a == p) {
		gp->a = sib;
	} else {
		gp->b = sib;
	}
	TermSession *s = TermSessionById(leaf->sessionId);
	delete p;
	delete leaf;
	if (s != nullptr) {
		TermSessionDelete(s);
	}
	PaneNode *first = TermFirstLeaf(tab->root);
	tab->activeSessionId = (first != nullptr) ? first->sessionId : 0;
	TermRelayout();
	InvalidateRect(hwndTerm, nullptr, FALSE);
}

static void TermSplitActive(bool vertical) noexcept {
	TermTab *tab = TermActiveTab();
	if (tab == nullptr || hwndTerm == nullptr) return;
	PaneNode *leaf = TermFindLeafBySession(tab->root, tab->activeSessionId);
	if (leaf == nullptr || !leaf->leaf) return;

	TermSession *ns = TermSessionNew();
	TermSession *curSess = TermSessionById(tab->activeSessionId);
	if (curSess != nullptr) {
		// the new pane runs the same shell and starts in the same folder
		lstrcpynW(ns->shell, curSess->shell, COUNTOF(ns->shell));
		lstrcpynW(ns->startDir, curSess->startDir, COUNTOF(ns->startDir));
	}
	PaneNode *oldLeaf = TermMakeLeaf(leaf->sessionId);
	oldLeaf->parent = leaf;
	PaneNode *newLeaf = TermMakeLeaf(ns->id);
	newLeaf->parent = leaf;

	leaf->leaf = false;
	leaf->sessionId = 0;
	leaf->vertical = vertical;
	leaf->ratio = 0.5f;
	leaf->a = oldLeaf;
	leaf->b = newLeaf;

	tab->activeSessionId = ns->id;
	TermRelayout();
	TermSessionStart(ns);
	InvalidateRect(hwndTerm, nullptr, FALSE);
}

static void TermNextTab() noexcept {
	if (gTabs.size() < 2) return;
	gActiveTab = (gActiveTab + 1) % static_cast<int>(gTabs.size());
	if (hwndTerm != nullptr) {
		TermRelayout();
		InvalidateRect(hwndTerm, nullptr, FALSE);
	}
}

// ------------------------------------------------------------------ input
static void TermPaste(TermSession *s) noexcept {
	if (s == nullptr) return;
	if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(hwndTerm)) return;
	HANDLE h = GetClipboardData(CF_UNICODETEXT);
	if (h != nullptr) {
		LPCWSTR pw = static_cast<LPCWSTR>(GlobalLock(h));
		if (pw != nullptr) {
			const int len = lstrlenW(pw);
			if (len > 0) {
				const int n = WideCharToMultiByte(CP_UTF8, 0, pw, len, nullptr, 0, nullptr, nullptr);
				if (n > 0) {
					std::string utf8(static_cast<size_t>(n), '\0');
					WideCharToMultiByte(CP_UTF8, 0, pw, len, &utf8[0], n, nullptr, nullptr);
					TermSessionWrite(s, utf8.data(), static_cast<int>(utf8.size()));
				}
			}
			GlobalUnlock(h);
		}
	}
	CloseClipboard();
}

static void TermSendUtf8Char(TermSession *s, uint32_t cp) noexcept {
	char buf[4];
	int n = 0;
	if (cp < 0x80) {
		buf[n++] = static_cast<char>(cp);
	} else if (cp < 0x800) {
		buf[n++] = static_cast<char>(0xC0 | (cp >> 6));
		buf[n++] = static_cast<char>(0x80 | (cp & 0x3F));
	} else if (cp < 0x10000) {
		buf[n++] = static_cast<char>(0xE0 | (cp >> 12));
		buf[n++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
		buf[n++] = static_cast<char>(0x80 | (cp & 0x3F));
	} else {
		buf[n++] = static_cast<char>(0xF0 | (cp >> 18));
		buf[n++] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
		buf[n++] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
		buf[n++] = static_cast<char>(0x80 | (cp & 0x3F));
	}
	TermSessionWrite(s, buf, n);
}

// ------------------------------------------------------------------ window proc
static LRESULT CALLBACK TermWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	switch (umsg) {
	case WM_SIZE:
		if (wParam != SIZE_MINIMIZED && gCellW > 0 && gCellH > 0) {
			const int w = LOWORD(lParam);
			const int h = HIWORD(lParam);
			if (w > 0 && h > 0) {
				TermRelayout();
				InvalidateRect(hwnd, nullptr, FALSE);
			}
		}
		return 0;

	case WM_ERASEBKGND:
		return 1;

	case WM_PAINT:
		TermPaint(hwnd);
		return 0;

	case WM_SETFOCUS:
	case WM_KILLFOCUS:
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;

	case WM_SETCURSOR:
		if (LOWORD(lParam) == HTCLIENT) {
			POINT pt;
			GetCursorPos(&pt);
			ScreenToClient(hwnd, &pt);
			SetCursor(LoadCursorW(nullptr, (pt.y < TermTabBarH()) ? IDC_ARROW : IDC_IBEAM));
			return TRUE;
		}
		break;

	case WM_LBUTTONDOWN: {
		POINT pt;
		pt.x = GET_X_LPARAM(lParam);
		pt.y = GET_Y_LPARAM(lParam);
		if (pt.y < TermTabBarH()) {
			RECT rcClient;
			GetClientRect(hwnd, &rcClient);
			HDC hdc = GetDC(hwnd);
			std::vector<TermTabBox> boxes;
			TermTabLayout(hdc, rcClient.right - rcClient.left, boxes);
			ReleaseDC(hwnd, hdc);
			SetFocus(hwnd);
			for (const TermTabBox &b : boxes) {
				if (pt.x >= b.rc.left && pt.x < b.rc.right) {
					if (b.plus) {
						TermMakeTab();
					} else if (pt.x >= b.rcClose.left) {
						TermCloseTabIndex(b.tabIndex);
					} else if (gActiveTab != b.tabIndex) {
						gActiveTab = b.tabIndex;
						TermRelayout();
						InvalidateRect(hwnd, nullptr, FALSE);
					}
					return 0;
				}
			}
			return 0;
		}
		// click inside a pane -> focus that pane
		for (const LeafRect &lr : gLeaves) {
			if (pt.x >= lr.rc.left && pt.x < lr.rc.right && pt.y >= lr.rc.top && pt.y < lr.rc.bottom) {
				TermTab *tab = TermActiveTab();
				if (tab != nullptr && tab->activeSessionId != lr.node->sessionId) {
					tab->activeSessionId = lr.node->sessionId;
					InvalidateRect(hwnd, nullptr, FALSE);
				}
				break;
			}
		}
		SetFocus(hwnd);
		return 0;
	}

	case WM_MBUTTONDOWN: {
		POINT pt;
		pt.x = GET_X_LPARAM(lParam);
		pt.y = GET_Y_LPARAM(lParam);
		if (pt.y < TermTabBarH()) {
			RECT rcClient;
			GetClientRect(hwnd, &rcClient);
			HDC hdc = GetDC(hwnd);
			std::vector<TermTabBox> boxes;
			TermTabLayout(hdc, rcClient.right - rcClient.left, boxes);
			ReleaseDC(hwnd, hdc);
			for (const TermTabBox &b : boxes) {
				if (!b.plus && pt.x >= b.rc.left && pt.x < b.rc.right) {
					TermCloseTabIndex(b.tabIndex);
					return 0;
				}
			}
		}
		return 0;
	}

	case WM_MOUSEWHEEL: {
		TermSession *s = TermActiveSession();
		if (s != nullptr) {
			const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
			s->viewOffset += (delta / WHEEL_DELTA) * 3;
			if (s->viewOffset < 0) s->viewOffset = 0;
			if (s->viewOffset > s->scrollLines) s->viewOffset = s->scrollLines;
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		return 0;
	}

	case WM_KEYDOWN: {
		TermSession *s = TermActiveSession();
		if (s == nullptr) return 0;
		if (s->dead) {
			if (wParam == VK_RETURN) {
				TermSessionRestart(s);	// Enter restarts an exited / failed pane
			}
			return 0;
		}
		const bool bCtrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
		const bool bAlt = (GetKeyState(VK_MENU) & 0x8000) != 0;
		if (bCtrl && !bAlt) {
			if (wParam == 'V') {
				TermPaste(s);
				return 0;
			}
			if (wParam == 'C') {
				TermSessionWrite(s, "\x03", 1);
				return 0;
			}
			if (wParam >= 'A' && wParam <= 'Z') {
				const char ch = static_cast<char>(wParam - 'A' + 1);
				TermSessionWrite(s, &ch, 1);
				return 0;
			}
		}
		switch (wParam) {
		case VK_SHIFT:
		case VK_CONTROL:
		case VK_MENU:
			return 0;
		case VK_RETURN:
			TermSessionWrite(s, "\r", 1);
			return 0;
		case VK_BACK:
			TermSessionWrite(s, "\x7f", 1);
			return 0;
		case VK_TAB:
			TermSessionWrite(s, "\t", 1);
			return 0;
		case VK_ESCAPE:
			TermSessionWrite(s, "\x1b", 1);
			return 0;
		case VK_UP:
			TermSessionWrite(s, "\x1b[A", 3);
			return 0;
		case VK_DOWN:
			TermSessionWrite(s, "\x1b[B", 3);
			return 0;
		case VK_RIGHT:
			TermSessionWrite(s, "\x1b[C", 3);
			return 0;
		case VK_LEFT:
			TermSessionWrite(s, "\x1b[D", 3);
			return 0;
		case VK_HOME:
			TermSessionWrite(s, "\x1b[H", 3);
			return 0;
		case VK_END:
			TermSessionWrite(s, "\x1b[F", 3);
			return 0;
		case VK_DELETE:
			TermSessionWrite(s, "\x1b[3~", 4);
			return 0;
		case VK_PRIOR:
			s->viewOffset += (s->rows > 2) ? (s->rows - 2) : 1;
			if (s->viewOffset > s->scrollLines) s->viewOffset = s->scrollLines;
			InvalidateRect(hwnd, nullptr, FALSE);
			return 0;
		case VK_NEXT:
			s->viewOffset -= (s->rows > 2) ? (s->rows - 2) : 1;
			if (s->viewOffset < 0) s->viewOffset = 0;
			InvalidateRect(hwnd, nullptr, FALSE);
			return 0;
		default:
			break;
		}
		return 0;
	}

	case WM_CHAR: {
		static uint32_t pendingHigh = 0;
		TermSession *s = TermActiveSession();
		if (s == nullptr || s->dead) return 0;
		const uint32_t c = static_cast<uint32_t>(wParam);
		if (c < 0x20) {
			return 0;	// control characters are sent by WM_KEYDOWN
		}
		if (c >= 0xD800 && c <= 0xDBFF) {
			pendingHigh = c;
			return 0;
		}
		if (c >= 0xDC00 && c <= 0xDFFF) {
			if (pendingHigh != 0) {
				const uint32_t cp = 0x10000 + ((pendingHigh - 0xD800) << 10) + (c - 0xDC00);
				pendingHigh = 0;
				TermSendUtf8Char(s, cp);
			}
			return 0;
		}
		pendingHigh = 0;
		TermSendUtf8Char(s, c);
		return 0;
	}

	case WM_APP_TERM_OUT: {
		TermIoMsg *m = reinterpret_cast<TermIoMsg *>(lParam);
		if (m != nullptr) {
			TermSession *s = TermSessionById(m->sessionId);
			if (s != nullptr) {
				TermFeed(s, m->data, m->len);
				if (s->viewOffset != 0) s->viewOffset = 0;
			}
			free(m);
		}
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}

	case WM_APP_TERM_EOF: {
		TermSession *s = TermSessionById(static_cast<int>(wParam));
		if (s != nullptr && static_cast<int>(lParam) == s->gen && !s->dead) {
			s->dead = true;
			TermFeedText(s, UiText(
				L"\r\n[Process exited. Press Enter to restart]\r\n",
				L"\r\n[进程已退出，按 Enter 重新启动]\r\n"));
		}
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}

	case WM_DESTROY:
		TermDestroyAll();
		if (gFont != nullptr) {
			DeleteObject(gFont);
			gFont = nullptr;
		}
		hwndTerm = nullptr;
		return 0;

	default:
		break;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

// ------------------------------------------------------------------ font
static void TermUpdateFont() noexcept {
	if (gFont != nullptr) {
		DeleteObject(gFont);
		gFont = nullptr;
	}
	UINT dpi = g_uCurrentDPI;
	if (dpi == 0) dpi = 96;
	LOGFONTW lf;
	memset(&lf, 0, sizeof(lf));
	lf.lfHeight = -MulDiv(10, static_cast<int>(dpi), 72);
	lf.lfWeight = FW_NORMAL;
	lf.lfCharSet = DEFAULT_CHARSET;
	lf.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
	lstrcpynW(lf.lfFaceName, L"Consolas", COUNTOF(lf.lfFaceName));
	gFont = CreateFontIndirectW(&lf);

	HDC hdc = GetDC(nullptr);
	HGDIOBJ hOld = SelectObject(hdc, gFont);
	TEXTMETRICW tm;
	GetTextMetricsW(hdc, &tm);
	gCellH = tm.tmHeight;
	SIZE sz;
	GetTextExtentPoint32W(hdc, L"M", 1, &sz);
	gCellW = sz.cx;
	if (gCellW <= 0) gCellW = 8;
	if (gCellH <= 0) gCellH = 16;
	SelectObject(hdc, hOld);
	ReleaseDC(nullptr, hdc);
}

// ------------------------------------------------------------------ public API
void TerminalSetShell(LPCWSTR lpszShell) noexcept {
	if (lpszShell == nullptr) {
		gShell[0] = L'\0';
		return;
	}
	lstrcpynW(gShell, lpszShell, COUNTOF(gShell));
	// trim leading/trailing spaces
	WCHAR *p = gShell;
	while (*p == L' ' || *p == L'\t') p++;
	if (p != gShell) {
		lstrcpyW(gShell, p);
	}
	int len = lstrlenW(gShell);
	while (len > 0 && (gShell[len - 1] == L' ' || gShell[len - 1] == L'\t')) {
		gShell[--len] = L'\0';
	}
}

LPCWSTR TerminalGetShell() noexcept {
	if (gShell[0] != L'\0') return gShell;
	// no TerminalShell configured: use WSL when a distribution is installed
	return TermHasWsl() ? L"wsl.exe" : L"cmd.exe";
}

bool TerminalIsCreated() noexcept {
	return hwndTerm != nullptr;
}

bool TerminalCreate(HWND hwndMain) noexcept {
	gHwndMain = hwndMain;
	if (hwndTerm != nullptr) {
		return true;
	}

	if (!gConPtyChecked) {
		gConPtyChecked = true;
		HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
		pCreatePseudoConsole = reinterpret_cast<PFN_CreatePseudoConsole>(reinterpret_cast<void *>(GetProcAddress(k32, "CreatePseudoConsole")));
		pResizePseudoConsole = reinterpret_cast<PFN_ResizePseudoConsole>(reinterpret_cast<void *>(GetProcAddress(k32, "ResizePseudoConsole")));
		pClosePseudoConsole = reinterpret_cast<PFN_ClosePseudoConsole>(reinterpret_cast<void *>(GetProcAddress(k32, "ClosePseudoConsole")));
		gConPtyAvailable = (pCreatePseudoConsole != nullptr && pResizePseudoConsole != nullptr && pClosePseudoConsole != nullptr);
	}
	if (!gConPtyAvailable) {
		return false;
	}

	const bool bDark = DarkMode_IsActive() != 0;
	gDefaultFg = bDark ? RGB(204, 204, 204) : RGB(16, 16, 16);
	gDefaultBg = bDark ? RGB(30, 30, 30) : RGB(255, 255, 255);

	TermUpdateFont();

	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = TermWndProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
	wc.lpszClassName = TERM_CLASS_NAME;
	if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
		return false;
	}
	hTermInst = GetModuleHandleW(nullptr);

	HWND hSlot = PanelGetSlotWindow(PanelSlot_Bottom);
	if (hSlot == nullptr) {
		return false;
	}
	hwndTerm = CreateWindowExW(0, TERM_CLASS_NAME, nullptr, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
		0, 0, 0, 0, hSlot, nullptr, hTermInst, nullptr);
	if (hwndTerm == nullptr) {
		return false;
	}

	PanelSetSlotContent(PanelSlot_Bottom, hwndTerm);

	TermMakeTab();
	return true;
}

void TerminalFocus() noexcept {
	if (hwndTerm != nullptr) {
		SetFocus(hwndTerm);
	}
}

void TerminalNewTab() noexcept {
	if (hwndTerm == nullptr) return;
	TermMakeTab();
}

void TerminalNewTabAt(LPCWSTR lpszDir) noexcept {
	if (hwndTerm == nullptr) return;
	TermMakeTabEx(nullptr, lpszDir);
}

void TerminalNewWslTab() noexcept {
	if (hwndTerm == nullptr) return;
	TermMakeTabEx(L"wsl.exe", nullptr);
}

void TerminalNewWslTabDistro(LPCWSTR lpszDistro) noexcept {
	if (hwndTerm == nullptr) return;
	if (lpszDistro == nullptr || *lpszDistro == L'\0') {
		TermMakeTabEx(L"wsl.exe", nullptr);
		return;
	}
	WCHAR cmd[600];
	wsprintfW(cmd, L"wsl.exe -d \"%s\"", lpszDistro);
	TermMakeTabEx(cmd, nullptr);
}

void TerminalNewLocalTab() noexcept {
	if (hwndTerm == nullptr) return;
	const LPCWSTR lpszShell = TerminalGetShell();
	TermMakeTabEx(TermIsWslShell(lpszShell) ? L"cmd.exe" : lpszShell, nullptr);
}

int TerminalWslDistroCount() noexcept {
	return static_cast<int>(TermWslDistroList().size());
}

bool TerminalWslDistroName(int index, LPWSTR lpszName, int cchName) noexcept {
	const std::vector<std::wstring> &names = TermWslDistroList();
	if (index < 0 || index >= static_cast<int>(names.size()) || lpszName == nullptr || cchName <= 0) {
		return false;
	}
	lstrcpynW(lpszName, names[static_cast<size_t>(index)].c_str(), cchName);
	return true;
}

bool TerminalIsWslEnvironment() noexcept {
	return TermIsWslShell(TerminalGetShell());
}

int TerminalCurrentWslDistroIndex() noexcept {
	const LPCWSTR shell = TerminalGetShell();
	if (!TermIsWslShell(shell)) return -1;
	WCHAR distro[128];
	distro[0] = L'\0';
	if (!TermWslDistroFromCmd(shell, distro, COUNTOF(distro)) || distro[0] == L'\0') {
		lstrcpynW(distro, TermWslDefaultDistro(), COUNTOF(distro));
	}
	const std::vector<std::wstring> &names = TermWslDistroList();
	for (size_t i = 0; i < names.size(); i++) {
		if (_wcsicmp(names[i].c_str(), distro) == 0) {
			return static_cast<int>(i);
		}
	}
	return -1;
}

void TerminalEnvLabel(LPWSTR pszLabel, int cchLabel) noexcept {
	if (pszLabel == nullptr || cchLabel <= 0) return;
	pszLabel[0] = L'\0';
	const LPCWSTR shell = TerminalGetShell();
	if (TermIsWslShell(shell)) {
		WCHAR distro[128];
		distro[0] = L'\0';
		if (!TermWslDistroFromCmd(shell, distro, COUNTOF(distro)) || distro[0] == L'\0') {
			lstrcpynW(distro, TermWslDefaultDistro(), COUNTOF(distro));
		}
		if (distro[0] != L'\0') {
			wsprintfW(pszLabel, L"WSL: %.24s", distro);
		} else {
			lstrcpynW(pszLabel, L"WSL", cchLabel);
		}
	} else {
		WCHAR base[64];
		TermShellBaseName(shell, base, COUNTOF(base));
		if (base[0] == L'\0') {
			lstrcpynW(base, L"cmd", COUNTOF(base));
		}
		if (UiIsChinese()) {
			wsprintfW(pszLabel, L"本地: %.24s", base);
		} else {
			wsprintfW(pszLabel, L"Local: %.24s", base);
		}
	}
}

void TerminalSplit(bool vertical) noexcept {
	if (hwndTerm == nullptr) return;
	TermSplitActive(vertical);
}

void TerminalCloseActive() noexcept {
	if (hwndTerm == nullptr) return;
	TermCloseActivePane();
}

void TerminalNext() noexcept {
	TermNextTab();
}

bool TerminalEatsKey(const MSG *msg) noexcept {
	if (hwndTerm == nullptr || msg == nullptr) return false;
	if (msg->hwnd != hwndTerm) return false;
	if (msg->message != WM_KEYDOWN && msg->message != WM_SYSKEYDOWN && msg->message != WM_CHAR) {
		return false;
	}
	const bool bCtrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
	const bool bAlt = (GetKeyState(VK_MENU) & 0x8000) != 0;
	const bool bShift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
	const UINT vk = static_cast<UINT>(msg->wParam);

	const bool bCtrlOnly = bCtrl && !bAlt && !bShift;
	const bool bCtrlShift = bCtrl && bShift && !bAlt;
	const bool bCtrlAlt = bCtrl && bAlt && !bShift;
	const bool bAltShift = bAlt && bShift && !bCtrl;

	// let the main-window accelerators through where they are panel/terminal commands
	if (bCtrlOnly && vk == VK_OEM_3) return false;						// Ctrl+`
	if (bCtrlShift && vk == VK_OEM_3) return false;					// Ctrl+Shift+` new tab
	if (bCtrlShift && vk == '5') return false;						// Ctrl+Shift+5 split right
	if (bAltShift && (vk == VK_ADD || vk == VK_OEM_PLUS)) return false;	// Alt+Shift+Plus split down
	if (bAltShift && (vk == VK_SUBTRACT || vk == VK_OEM_MINUS)) return false;	// Alt+Shift+Minus split right
	if (bCtrlShift && vk == 'Q') return false;						// Ctrl+Shift+Q close pane/tab
	if (bCtrlAlt && (vk == 'A' || vk == 'L' || vk == 'P')) return false;	// Ctrl+Alt+A chat / L next tab / P quick open
	if (bCtrlOnly && vk == 'F') return false;						// Ctrl+F editor find
	if (!bCtrl && !bAlt && vk == VK_F3) return false;			// F3 / Shift+F3 find next

	return true;
}
