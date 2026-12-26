// This file is part of NotaCode.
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
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>
#include "SciCall.h"
#include "config.h"
#include "Helpers.h"
#include "NotaUtil.h"
#include "DarkMode.h"
#include "UiTheme.h"
#include "Panel.h"
#include "Workspace.h"
#include "Remote.h"
#include "Terminal.h"

#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif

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
	bool splitV;	// split right (side by side)
	bool splitH;	// split down (stacked)
};

struct LeafRect {
	PaneNode *node;
	RECT rc;
};

// divider strip between the two children of a split node
struct SplitRect {
	PaneNode *node;
	RECT rc;		// the strip itself (visible handle)
	RECT total;	// the node's whole area, for ratio math while dragging
	bool vertical;	// true: pane divider is vertical (panes side by side)
};

struct TermIoMsg {
	int sessionId;
	int len;
	char data[1];
};

void NotaCodeOpenDocument(LPCWSTR path) noexcept;

static HWND hwndTerm;
static HWND gHwndMain;
static HINSTANCE hTermInst;
static COLORREF gDefaultFg, gDefaultBg;
static HFONT gFont;
static int gFontPt = 11;
static int gCellW, gCellH;
static void TermZoomBy(int delta) noexcept;
static void TermApplyThemeColors() noexcept;
static void TermUpdateFont() noexcept;
static std::vector<TermSession *> gSessions;
static std::vector<TermTab *> gTabs;
static std::vector<LeafRect> gLeaves;
static std::vector<SplitRect> gSplits;
// pane divider drag state
static PaneNode *gSplitDragNode;
static RECT gSplitDragRect;
static bool gSplitDragVertical;
static int gActiveTab;
static int gTermTabScroll = 0;
static int gNextSessionId;
static int gNextTabId;
static WCHAR gShell[512] = L"";

// --------------------------------------------------------- selection & find

struct TermFindMatch {
	int dist;	// distance from the bottom line: total lines - line index
	int col;
	int len;	// in cells
};

// text selection of the active session (anchor .. end are inclusive cells)
static bool gSelActive;
static bool gSelDragging;
static int gSelSessionId;
static int gSelAnchorDist, gSelAnchorCol;
static int gSelEndDist, gSelEndCol;

// find bar in the tab bar (Ctrl+F)
static bool gFindOpen;
static WCHAR gFindQuery[120];
static int gFindLen;
static std::vector<uint32_t> gFindCps;
static std::vector<TermFindMatch> gFindMatches;
static int gFindCur = -1;
static int gFindSessionId;

static void TermSelClear() noexcept {
	gSelActive = false;
	gSelDragging = false;
}

static void TermFindClear() noexcept {
	gFindMatches.clear();
	gFindCur = -1;
}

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

//----------------------------------------------------------------------
// bundled X server for WSL1 / X11 GUI apps
//
// WSL1 has no built-in display server. If vcxsrv.exe / Xming.exe / XWin.exe is
// placed next to NotaCode.exe (or in an xserver / vcxsrv / xming subfolder),
// start it on display :0 and pass DISPLAY=127.0.0.1:0 into WSL1 through WSLENV.
// WSL2 uses its built-in WSLg display server (DISPLAY=:0) and must not be
// overridden with a Windows X server address.
//----------------------------------------------------------------------

struct TermBundledXServer {
	std::wstring path;
	std::wstring dir;
	LPCWSTR args;
};

static bool TermTcpPortListening(unsigned short port) noexcept {
	WSADATA wsa;
	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
	SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == INVALID_SOCKET) {
		WSACleanup();
		return false;
	}
	u_long nonBlocking = 1;
	ioctlsocket(s, FIONBIO, &nonBlocking);
	sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	bool open = (connect(s, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0);
	if (!open) {
		fd_set wfds;
		FD_ZERO(&wfds);
		FD_SET(s, &wfds);
		timeval tv;
		tv.tv_sec = 0;
		tv.tv_usec = 150 * 1000;
		if (select(0, nullptr, &wfds, nullptr, &tv) > 0) {
			int err = 0;
			int len = static_cast<int>(sizeof(err));
			if (getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&err), &len) == 0) {
				open = (err == 0);
			}
		}
	}
	closesocket(s);
	WSACleanup();
	return open;
}

static bool TermFindBundledXServer(TermBundledXServer &out) noexcept {
	WCHAR exeDir[MAX_PATH];
	if (GetModuleFileNameW(nullptr, exeDir, COUNTOF(exeDir)) == 0) return false;
	PathRemoveFileSpecW(exeDir);
	static const struct {
		LPCWSTR name;
		LPCWSTR args;
	} kCandidates[] = {
		{ L"vcxsrv.exe", L"-multiwindow -clipboard -wgl -ac" },
		{ L"xming.exe", L"-multiwindow -clipboard -ac" },
		{ L"xwin.exe", L"-multiwindow -clipboard -ac" },
	};
	static const LPCWSTR kSubdirs[] = { L"", L"xserver", L"vcxsrv", L"xming" };
	for (const auto &cand : kCandidates) {
		for (LPCWSTR sub : kSubdirs) {
			WCHAR path[MAX_PATH];
			lstrcpynW(path, exeDir, COUNTOF(path));
			if (*sub != L'\0') PathAppendW(path, sub);
			PathAppendW(path, cand.name);
			const DWORD attrs = GetFileAttributesW(path);
			if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
			out.path = path;
			WCHAR dir[MAX_PATH];
			lstrcpynW(dir, path, COUNTOF(dir));
			PathRemoveFileSpecW(dir);
			out.dir = dir;
			out.args = cand.args;
			return true;
		}
	}
	return false;
}

static bool TermEnsureBundledXServer() noexcept {
	static HANDLE s_proc = nullptr;
	static TermBundledXServer s_server;
	if (!TermFindBundledXServer(s_server)) return false;
	if (s_proc != nullptr) {
		if (WaitForSingleObject(s_proc, 0) == WAIT_TIMEOUT) return true;
		CloseHandle(s_proc);
		s_proc = nullptr;
	}
	if (TermTcpPortListening(6000)) return true;
	int screenW = GetSystemMetrics(SM_CXVIRTUALSCREEN);
	int screenH = GetSystemMetrics(SM_CYVIRTUALSCREEN);
	if (screenW <= 0) screenW = GetSystemMetrics(SM_CXSCREEN);
	if (screenH <= 0) screenH = GetSystemMetrics(SM_CYSCREEN);
	if (screenW <= 0) screenW = 1024;
	if (screenH <= 0) screenH = 768;
	WCHAR cmd[1024];
	wsprintfW(cmd, L"\"%s\" :0 -screen 0 %dx%dx24 %s", s_server.path.c_str(), screenW, screenH, s_server.args);
	STARTUPINFOW si;
	memset(&si, 0, sizeof(si));
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_SHOWNOACTIVATE;
	PROCESS_INFORMATION pi;
	memset(&pi, 0, sizeof(pi));
	if (CreateProcessW(s_server.path.c_str(), cmd, nullptr, nullptr, FALSE, 0, nullptr, s_server.dir.c_str(), &si, &pi)) {
		CloseHandle(pi.hThread);
		s_proc = pi.hProcess;
		return true;
	}
	return false;
}

static bool TermBuildX11EnvBlock(std::vector<WCHAR> &out) noexcept {
	LPWCH block = GetEnvironmentStringsW();
	if (block == nullptr) return false;
	std::vector<std::wstring> entries;
	std::wstring wslEnv;
	for (const WCHAR *p = block; *p != L'\0'; p += lstrlenW(p) + 1) {
		const WCHAR *eq = wcschr(p, L'=');
		if (eq == nullptr || eq == p) {
			entries.emplace_back(p);
			continue;
		}
		const size_t n = static_cast<size_t>(eq - p);
		if (n == 7 && _wcsnicmp(p, L"DISPLAY", 7) == 0) continue;
		if (n == 6 && _wcsnicmp(p, L"WSLENV", 6) == 0) {
			wslEnv.assign(eq + 1);
			continue;
		}
		entries.emplace_back(p);
	}
	FreeEnvironmentStringsW(block);
	bool hasDisplay = false;
	size_t pos = 0;
	while (pos <= wslEnv.size()) {
		const size_t colon = wslEnv.find(L':', pos);
		const size_t end = (colon == std::wstring::npos) ? wslEnv.size() : colon;
		std::wstring token = wslEnv.substr(pos, end - pos);
		const size_t slash = token.find(L'/');
		if (slash != std::wstring::npos) token.resize(slash);
		if (_wcsicmp(token.c_str(), L"DISPLAY") == 0) {
			hasDisplay = true;
			break;
		}
		if (colon == std::wstring::npos) break;
		pos = colon + 1;
	}
	if (!hasDisplay) {
		if (!wslEnv.empty()) wslEnv += L':';
		wslEnv += L"DISPLAY";
	}
	entries.emplace_back(L"DISPLAY=127.0.0.1:0");
	entries.emplace_back(L"WSLENV=" + wslEnv);
	std::sort(entries.begin(), entries.end(), [](const std::wstring &a, const std::wstring &b) noexcept {
		return _wcsicmp(a.c_str(), b.c_str()) < 0;
	});
	out.clear();
	size_t total = 1;
	for (const std::wstring &e : entries) total += e.size() + 1;
	out.reserve(total);
	for (const std::wstring &e : entries) {
		out.insert(out.end(), e.begin(), e.end());
		out.push_back(L'\0');
	}
	out.push_back(L'\0');
	return true;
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

// Actual WSL version of a distribution (1 or 2); 0 when unknown.
// The registry Version value is not reliable on recent WSL builds, so inspect
// the storage layout first: WSL2 keeps ext4.vhdx, WSL1 keeps a rootfs folder.
static int TermWslDistroVersion(LPCWSTR lpszDistro) noexcept {
	HKEY hRoot = nullptr;
	if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Lxss", 0, KEY_READ, &hRoot) != ERROR_SUCCESS) {
		return 0;
	}
	WCHAR keyName[64] = L"";
	if (lpszDistro == nullptr || *lpszDistro == L'\0') {
		DWORD type = 0;
		DWORD cb = sizeof(keyName) - sizeof(WCHAR);
		if (RegQueryValueExW(hRoot, L"DefaultDistribution", nullptr, &type, reinterpret_cast<BYTE *>(keyName), &cb) == ERROR_SUCCESS && type == REG_SZ) {
			keyName[COUNTOF(keyName) - 1] = L'\0';
		}
	} else {
		for (DWORD idx = 0; ; idx++) {
			WCHAR sub[64];
			DWORD cch = COUNTOF(sub);
			if (RegEnumKeyExW(hRoot, idx, sub, &cch, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
			HKEY hDistro = nullptr;
			if (RegOpenKeyExW(hRoot, sub, 0, KEY_READ, &hDistro) != ERROR_SUCCESS) continue;
			WCHAR name[128] = L"";
			DWORD cb = sizeof(name) - sizeof(WCHAR);
			DWORD type = 0;
			if (RegQueryValueExW(hDistro, L"DistributionName", nullptr, &type, reinterpret_cast<BYTE *>(name), &cb) == ERROR_SUCCESS
				&& type == REG_SZ && _wcsicmp(name, lpszDistro) == 0) {
				lstrcpynW(keyName, sub, COUNTOF(keyName));
				RegCloseKey(hDistro);
				break;
			}
			RegCloseKey(hDistro);
		}
	}
	DWORD regVersion = 0;
	WCHAR basePath[MAX_PATH] = L"";
	WCHAR vhdName[64] = L"ext4.vhdx";
	if (keyName[0] != L'\0') {
		HKEY hDistro = nullptr;
		if (RegOpenKeyExW(hRoot, keyName, 0, KEY_READ, &hDistro) == ERROR_SUCCESS) {
			DWORD type = 0;
			DWORD cb = sizeof(basePath) - sizeof(WCHAR);
			if (RegQueryValueExW(hDistro, L"BasePath", nullptr, &type, reinterpret_cast<BYTE *>(basePath), &cb) == ERROR_SUCCESS && type == REG_SZ) {
				basePath[COUNTOF(basePath) - 1] = L'\0';
			}
			cb = sizeof(vhdName) - sizeof(WCHAR);
			if (RegQueryValueExW(hDistro, L"VhdFileName", nullptr, &type, reinterpret_cast<BYTE *>(vhdName), &cb) != ERROR_SUCCESS || type != REG_SZ || vhdName[0] == L'\0') {
				lstrcpynW(vhdName, L"ext4.vhdx", COUNTOF(vhdName));
			}
			vhdName[COUNTOF(vhdName) - 1] = L'\0';
			cb = sizeof(regVersion);
			if (RegQueryValueExW(hDistro, L"Version", nullptr, &type, reinterpret_cast<BYTE *>(&regVersion), &cb) != ERROR_SUCCESS || type != REG_DWORD) {
				regVersion = 0;
			}
			RegCloseKey(hDistro);
		}
	}
	RegCloseKey(hRoot);
	if (basePath[0] != L'\0') {
		WCHAR path[MAX_PATH * 2];
		lstrcpynW(path, basePath, COUNTOF(path));
		PathAppendW(path, vhdName);
		const DWORD vhdAttrs = GetFileAttributesW(path);
		if (vhdAttrs != INVALID_FILE_ATTRIBUTES && (vhdAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
			return 2;
		}
		lstrcpynW(path, basePath, COUNTOF(path));
		PathAppendW(path, L"rootfs");
		const DWORD rootAttrs = GetFileAttributesW(path);
		if (rootAttrs != INVALID_FILE_ATTRIBUTES && (rootAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
			return 1;
		}
	}
	if (regVersion == 1) return 1;
	if (regVersion == 2) return 2;
	return 0;
}

static int TermWslShellVersion(LPCWSTR lpszCmd) noexcept {
	if (!TermIsWslShell(lpszCmd)) return 0;
	WCHAR distro[128];
	distro[0] = L'\0';
	if (TermWslDistroFromCmd(lpszCmd, distro, COUNTOF(distro)) && distro[0] != L'\0') {
		return TermWslDistroVersion(distro);
	}
	return TermWslDistroVersion(nullptr);
}

// wsl.exe takes a quoted distribution name literally: `wsl -d "Ubuntu"` reports
// WSL_E_DISTRO_NOT_FOUND ("there is no distribution with the supplied name"),
// while `wsl -d Ubuntu` works. Strip the quotes around the -d / --distribution
// value unless the name itself contains white space.
static void TermFixWslDistroQuotes(LPWSTR pszCmd) noexcept {
	if (pszCmd == nullptr || *pszCmd == L'\0') return;
	LPWSTR p = pszCmd;
	while (*p != L'\0' && *p != L' ' && *p != L'\t') p++;	// the program name
	while (*p != L'\0') {
		while (*p == L' ' || *p == L'\t') p++;
		if (*p == L'\0') break;
		LPWSTR tokStart = p;
		if (*p == L'"') {
			p++;
			tokStart = p;
			while (*p != L'\0' && *p != L'"') p++;
			if (*p == L'"') p++;
		} else {
			while (*p != L'\0' && *p != L' ' && *p != L'\t') p++;
		}
		const int tokLen = static_cast<int>(p - tokStart);
		const bool bDistroOpt = (tokLen == 2 && _wcsnicmp(tokStart, L"-d", 2) == 0)
			|| (tokLen == 14 && _wcsnicmp(tokStart, L"--distribution", 14) == 0);
		if (!bDistroOpt) continue;
		while (*p == L' ' || *p == L'\t') p++;
		if (*p != L'"') continue;
		LPWSTR valStart = p + 1;
		LPWSTR q = valStart;
		bool bSpace = false;
		while (*q != L'\0' && *q != L'"') {
			if (*q == L' ' || *q == L'\t') bSpace = true;
			q++;
		}
		if (*q != L'"' || bSpace) {
			p = q;
			continue;
		}
		const size_t len = static_cast<size_t>(q - valStart);
		LPWSTR openQuote = valStart - 1;
		memmove(openQuote, valStart, len * sizeof(WCHAR));	// drop the opening quote
		LPWSTR tail = openQuote + len;
		memmove(tail, q + 1, (wcslen(q + 1) + 1) * sizeof(WCHAR));	// drop the closing quote
		p = tail;
	}
}

// "wsl.exe -d <distro>" for a distribution name, quoting only when needed
void TerminalMakeWslShell(LPCWSTR lpszDistro, LPWSTR pszShell, int cchShell) noexcept {
	if (pszShell == nullptr || cchShell <= 0) return;
	if (lpszDistro == nullptr || *lpszDistro == L'\0') {
		lstrcpynW(pszShell, L"wsl.exe", cchShell);
		return;
	}
	bool bSpace = false;
	for (const WCHAR *p = lpszDistro; *p != L'\0'; p++) {
		if (*p == L' ' || *p == L'\t') {
			bSpace = true;
			break;
		}
	}
	if (bSpace) {
		wsprintfW(pszShell, L"wsl.exe -d \"%s\"", lpszDistro);
	} else {
		wsprintfW(pszShell, L"wsl.exe -d %s", lpszDistro);
	}
	if (static_cast<int>(wcslen(pszShell)) >= cchShell) {
		pszShell[cchShell - 1] = L'\0';
	}
}

// Build the final shell command line: WSL shells get "--cd <folder>" with the
// workspace (or per-tab start) folder translated to a Linux path, unless the
// configured command already has --cd or a command to execute.
static void TermBuildCmdLine(LPCWSTR lpszShell, LPCWSTR lpszDir, LPWSTR pszOut, int cchOut) noexcept {
	lstrcpynW(pszOut, (lpszShell != nullptr && *lpszShell != L'\0') ? lpszShell : L"cmd.exe", cchOut);
	if (!TermIsWslShell(pszOut)) return;
	TermFixWslDistroQuotes(pszOut);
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

static int TermTabBarH() noexcept { return NcScale(kTabBarPx); }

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
static double TermLuminance(COLORREF c) noexcept {
	return (0.2126 * GetRValue(c) + 0.7152 * GetGValue(c) + 0.0722 * GetBValue(c)) / 255.0;
}

// true when the terminal background is light (white)
static bool TermLightBackground() noexcept {
	return TermLuminance(gDefaultBg) > 0.5;
}

// keep a foreground colour readable against the terminal background:
// bright yellow / white / cyan disappear on a white background, black disappears
// on a dark one
static COLORREF TermReadableFg(COLORREF c) noexcept {
	const double lum = TermLuminance(c);
	if (TermLightBackground()) {
		if (lum > 0.45) {
			const double k = 0.45 / lum;
			return RGB(static_cast<int>(GetRValue(c) * k), static_cast<int>(GetGValue(c) * k), static_cast<int>(GetBValue(c) * k));
		}
	} else if (lum < 0.07) {
		const double k = 0.45;
		return RGB(static_cast<int>(GetRValue(c) + (210 - GetRValue(c)) * k),
			static_cast<int>(GetGValue(c) + (210 - GetGValue(c)) * k),
			static_cast<int>(GetBValue(c) + (210 - GetBValue(c)) * k));
	}
	return c;
}

// a foreground drawn on a coloured cell background (e.g. ls "blue on green"
// for other-writable folders) is nudged towards black or white when the
// contrast would be too low
static COLORREF TermContrastFg(COLORREF fg, COLORREF bg) noexcept {
	if (bg == gDefaultBg) return fg;
	const double lf = TermLuminance(fg);
	const double lb = TermLuminance(bg);
	const double ratio = (lf > lb) ? ((lf + 0.05) / (lb + 0.05)) : ((lb + 0.05) / (lf + 0.05));
	if (ratio >= 3.0) return fg;
	const int target = (lb < 0.5) ? 240 : 12;
	const double k = 0.75;
	return RGB(static_cast<int>(GetRValue(fg) + (target - GetRValue(fg)) * k),
		static_cast<int>(GetGValue(fg) + (target - GetGValue(fg)) * k),
		static_cast<int>(GetBValue(fg) + (target - GetBValue(fg)) * k));
}

static COLORREF XtermColor(int idx) noexcept {
	// VS Code-like palettes: the light one keeps every colour readable on white
	static const COLORREF dark16[16] = {
		RGB(0, 0, 0), RGB(205, 49, 49), RGB(13, 188, 121), RGB(229, 229, 16),
		RGB(36, 114, 200), RGB(188, 63, 188), RGB(17, 168, 205), RGB(229, 229, 229),
		RGB(102, 102, 102), RGB(241, 76, 76), RGB(35, 209, 139), RGB(245, 245, 67),
		RGB(59, 142, 234), RGB(214, 112, 214), RGB(41, 184, 219), RGB(255, 255, 255),
	};
	static const COLORREF light16[16] = {
		RGB(0, 0, 0), RGB(205, 49, 49), RGB(0, 188, 0), RGB(148, 152, 0),
		RGB(4, 81, 165), RGB(188, 5, 188), RGB(5, 152, 188), RGB(85, 85, 85),
		RGB(102, 102, 102), RGB(205, 49, 49), RGB(20, 206, 20), RGB(181, 186, 0),
		RGB(4, 81, 165), RGB(188, 5, 188), RGB(5, 152, 188), RGB(165, 165, 165),
	};
	if (idx < 0) idx = 0;
	if (idx < 16) return UiTheme_TerminalColors().ansi[idx];
	(void)dark16;
	(void)light16;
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
	const COLORREF fgUsed = TermContrastFg(s->curFg, s->curBg);
	row[s->curX].ch = cp;
	row[s->curX].fg = static_cast<uint32_t>(fgUsed);
	row[s->curX].bg = static_cast<uint32_t>(s->curBg);
	if (width == 2 && s->curX + 1 < s->cols) {
		row[s->curX + 1].ch = 0;
		row[s->curX + 1].fg = static_cast<uint32_t>(fgUsed);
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
			s->curFg = TermReadableFg(XtermColor(p - 30));
		} else if (p == 39) {
			s->curFg = gDefaultFg;
		} else if (p >= 40 && p <= 47) {
			s->curBg = XtermColor(p - 40);
		} else if (p == 49) {
			s->curBg = gDefaultBg;
		} else if (p >= 90 && p <= 97) {
			s->curFg = TermReadableFg(XtermColor(p - 90 + 8));
		} else if (p >= 100 && p <= 107) {
			s->curBg = XtermColor(p - 100 + 8);
		} else if (p == 38 || p == 48) {
			if (i + 1 < s->csiN && s->csi[i + 1] == 5 && i + 2 < s->csiN) {
				const COLORREF c = XtermColor(s->csi[i + 2]);
				if (p == 38) s->curFg = TermReadableFg(c); else s->curBg = c;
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
			if (RemoteIsPath(startDir)) {
				// remote folder: the shell runs on the server over ssh, in that folder
				if (!RemoteBuildSshCommand(startDir, true, true, cmdLine, COUNTOF(cmdLine))) {
					lstrcpynW(cmdLine, lpszShell, COUNTOF(cmdLine));
				}
				GetModuleFileNameW(nullptr, cwd, COUNTOF(cwd));
				PathRemoveFileSpecW(cwd);
			} else {
				if (cwd[0] == L'\\' && cwd[1] == L'\\') {
					cwd[0] = L'\0';	// UNC paths cannot be a working directory
				}
				if (cwd[0] == L'\0') {
					GetModuleFileNameW(nullptr, cwd, COUNTOF(cwd));
					PathRemoveFileSpecW(cwd);
				}
				TermBuildCmdLine(lpszShell, startDir, cmdLine, COUNTOF(cmdLine));
			}

			const int wslVersion = TermWslShellVersion(lpszShell);
			// WSL2 uses WSLg (DISPLAY=:0); never override it with the Windows X server.
			const bool bX11 = (wslVersion == 1) && TermEnsureBundledXServer();
			std::vector<WCHAR> envBlock;
			LPVOID lpEnvironment = nullptr;
			if (bX11 && TermBuildX11EnvBlock(envBlock)) {
				lpEnvironment = envBlock.data();
			}
			const DWORD createFlags = EXTENDED_STARTUPINFO_PRESENT
				| (lpEnvironment != nullptr ? CREATE_UNICODE_ENVIRONMENT : 0);
			PROCESS_INFORMATION pi;
			memset(&pi, 0, sizeof(pi));
			if (CreateProcessW(nullptr, cmdLine, nullptr, nullptr, FALSE,
					createFlags, lpEnvironment, cwd, &siex.StartupInfo, &pi)) {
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
	if (gSelSessionId == s->id) {
		TermSelClear();
	}
	if (gFindSessionId == s->id) {
		TermFindClear();
	}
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

static void TermLayoutNode(PaneNode *n, RECT r, std::vector<LeafRect> &out, std::vector<SplitRect> &splits) noexcept {
	if (n == nullptr) return;
	if (n->leaf || n->a == nullptr || n->b == nullptr) {
		LeafRect lr;
		lr.node = n;
		lr.rc = r;
		out.push_back(lr);
		return;
	}
	const int sp = NcScale(kSplitPx);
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
		SplitRect sr;
		sr.node = n;
		sr.total = r;
		sr.vertical = true;
		sr.rc.left = r.left + leftW;
		sr.rc.top = r.top;
		sr.rc.right = r.left + leftW + sp;
		sr.rc.bottom = r.bottom;
		splits.push_back(sr);
		TermLayoutNode(n->a, ra, out, splits);
		TermLayoutNode(n->b, rb, out, splits);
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
		SplitRect sr;
		sr.node = n;
		sr.total = r;
		sr.vertical = false;
		sr.rc.left = r.left;
		sr.rc.top = r.top + topH;
		sr.rc.right = r.right;
		sr.rc.bottom = r.top + topH + sp;
		splits.push_back(sr);
		TermLayoutNode(n->a, ra, out, splits);
		TermLayoutNode(n->b, rb, out, splits);
	}
}

// divider under the point (with a small hit slop): index into gSplits, or -1
static int TermSplitHitTest(int x, int y) noexcept {
	const int slop = NcScale(2);
	for (size_t i = 0; i < gSplits.size(); i++) {
		const RECT &rc = gSplits[i].rc;
		if (x >= rc.left - slop && x < rc.right + slop && y >= rc.top - slop && y < rc.bottom + slop) {
			return static_cast<int>(i);
		}
	}
	return -1;
}

static void TermEnsureActiveTabVisible() noexcept;

static void TermRelayout() noexcept {
	if (hwndTerm == nullptr) return;
	RECT rc;
	GetClientRect(hwndTerm, &rc);
	gLeaves.clear();
	gSplits.clear();
	const int barH = TermTabBarH();
	const int contentW = rc.right - rc.left;
	const int contentH = rc.bottom - rc.top - barH;
	if (contentW <= 0 || contentH <= 0 || gCellW <= 0 || gCellH <= 0) return;
	TermTab *tab = TermActiveTab();
	if (tab == nullptr || tab->root == nullptr) return;
	RECT area = { 0, barH, contentW, rc.bottom };
	TermLayoutNode(tab->root, area, gLeaves, gSplits);
	for (const LeafRect &lr : gLeaves) {
		TermSession *s = TermSessionById(lr.node->sessionId);
		if (s == nullptr) continue;
		const int w = lr.rc.right - lr.rc.left;
		const int h = lr.rc.bottom - lr.rc.top;
		if (w <= 0 || h <= 0) continue;
		TermSessionResize(s, w / gCellW, h / gCellH);
	}
	TermEnsureActiveTabVisible();
}

// Build the tab rectangles for the current client width (used by paint and hit test).
static void TermComputeTabWidths(HDC hdc, std::vector<int> &widths, int &total) noexcept {
	widths.clear();
	total = 0;
	const HGDIOBJ hOldFont = SelectObject(hdc, gFont != nullptr ? gFont : GetStockObject(DEFAULT_GUI_FONT));
	const int pad = NcScale(kTabPadPx);
	const int closeW = NcScale(kTabClosePx);
	const int minW = NcScale(kTabMinPx);
	const int maxW = NcScale(kTabMaxPx);
	for (TermTab *tab : gTabs) {
		WCHAR label[128];
		TermTabLabel(tab, label, COUNTOF(label));
		SIZE sz;
		GetTextExtentPoint32W(hdc, label, lstrlenW(label), &sz);
		int w = sz.cx + pad * 2 + closeW;
		if (w < minW) w = minW;
		if (w > maxW) w = maxW;
		widths.push_back(w);
		total += w;
	}
	SelectObject(hdc, hOldFont);
}

static int TermTabControlsWidth() noexcept {
	return NcScale(kTabPlusPx) * 3;
}

static int TermTabViewportWidth(int width) noexcept {
	const int avail = width - TermTabControlsWidth();
	return avail > 0 ? avail : 0;
}

static void TermEnsureActiveTabVisible() noexcept {
	if (hwndTerm == nullptr || gActiveTab < 0 || gActiveTab >= static_cast<int>(gTabs.size())) return;
	RECT rc;
	GetClientRect(hwndTerm, &rc);
	const int viewportW = TermTabViewportWidth(rc.right - rc.left);
	if (viewportW <= 0) {
		gTermTabScroll = 0;
		return;
	}
	HDC hdc = GetDC(hwndTerm);
	if (hdc == nullptr) return;
	std::vector<int> widths;
	int total = 0;
	TermComputeTabWidths(hdc, widths, total);
	ReleaseDC(hwndTerm, hdc);
	const int maxScroll = total > viewportW ? total - viewportW : 0;
	int left = 0;
	for (int i = 0; i < gActiveTab && i < static_cast<int>(widths.size()); ++i) left += widths[i];
	const int right = left + widths[gActiveTab];
	int scroll = gTermTabScroll;
	if (left - scroll < 0) scroll = left;
	else if (right - scroll > viewportW) scroll = right - viewportW;
	if (scroll < 0) scroll = 0;
	if (scroll > maxScroll) scroll = maxScroll;
	if (scroll != gTermTabScroll) {
		gTermTabScroll = scroll;
		InvalidateRect(hwndTerm, nullptr, FALSE);
	}
}

static void TermScrollTabsBy(int dx) noexcept {
	if (hwndTerm == nullptr || gTabs.empty()) return;
	RECT rc;
	GetClientRect(hwndTerm, &rc);
	const int viewportW = TermTabViewportWidth(rc.right - rc.left);
	HDC hdc = GetDC(hwndTerm);
	if (hdc == nullptr) return;
	std::vector<int> widths;
	int total = 0;
	TermComputeTabWidths(hdc, widths, total);
	ReleaseDC(hwndTerm, hdc);
	const int maxScroll = total > viewportW ? total - viewportW : 0;
	int next = gTermTabScroll + dx;
	if (next < 0) next = 0;
	if (next > maxScroll) next = maxScroll;
	if (next != gTermTabScroll) {
		gTermTabScroll = next;
		InvalidateRect(hwndTerm, nullptr, TRUE);
	}
}

static void TermTabLayout(HDC hdc, int width, std::vector<TermTabBox> &out) noexcept {
	out.clear();
	if (hdc == nullptr || width <= 0) return;
	const int barH = TermTabBarH();
	const int plusW = NcScale(kTabPlusPx);
	const int closeW = NcScale(kTabClosePx);
	const int controlsW = TermTabControlsWidth();
	const int viewportW = TermTabViewportWidth(width);
	std::vector<int> widths;
	int total = 0;
	TermComputeTabWidths(hdc, widths, total);
	const int maxScroll = total > viewportW ? total - viewportW : 0;
	if (gTermTabScroll > maxScroll) gTermTabScroll = maxScroll;
	if (gTermTabScroll < 0) gTermTabScroll = 0;
	int x = -gTermTabScroll;
	for (int i = 0; i < static_cast<int>(widths.size()); ++i) {
		const int w = widths[i];
		const int left = x;
		const int right = x + w;
		x = right;
		if (w <= 0 || right <= 0 || left >= viewportW) continue;
		const int clippedRight = right < viewportW ? right : viewportW;
		if (clippedRight <= left) continue;
		TermTabBox b;
		b.tabIndex = i;
		b.plus = false;
		b.splitV = false;
		b.splitH = false;
		b.rc.left = left;
		b.rc.top = 0;
		b.rc.right = clippedRight;
		b.rc.bottom = barH;
		b.rcClose.left = b.rc.right - closeW;
		b.rcClose.top = 0;
		b.rcClose.right = b.rc.right;
		b.rcClose.bottom = barH;
		out.push_back(b);
	}
	int ctrlX = width - controlsW;
	if (ctrlX < 0) ctrlX = 0;
	for (int k = 0; k < 3; ++k) {
		const int left = ctrlX + k * plusW;
		if (left >= width) break;
		TermTabBox pb;
		pb.tabIndex = -1;
		pb.plus = (k == 0);
		pb.splitV = (k == 1);
		pb.splitH = (k == 2);
		pb.rc.left = left;
		pb.rc.top = 0;
		pb.rc.right = (left + plusW < width) ? (left + plusW) : width;
		pb.rc.bottom = barH;
		pb.rcClose = pb.rc;
		out.push_back(pb);
	}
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

// ------------------------------------------------------------------ selection & find helpers
static int TermTotalLines(const TermSession *s) noexcept {
	return s->scrollLines + s->rows;
}

static const TermCell *TermLineCells(const TermSession *s, int line) noexcept {
	if (line < 0) return nullptr;
	if (line < s->scrollLines) {
		return s->scroll.empty() ? nullptr : &s->scroll[static_cast<size_t>(line) * s->cols];
	}
	const int g = line - s->scrollLines;
	if (g >= 0 && g < s->rows) {
		return &s->grid[static_cast<size_t>(g) * s->cols];
	}
	return nullptr;
}

// selected range of session s: [l0, c0] .. [l1, c1] (c1 exclusive)
static bool TermSelBounds(const TermSession *s, int &l0, int &c0, int &l1, int &c1) noexcept {
	if (!gSelActive || s == nullptr || gSelSessionId != s->id) return false;
	const int total = TermTotalLines(s);
	int al = total - gSelAnchorDist;
	int el = total - gSelEndDist;
	int ac = gSelAnchorCol;
	int ec = gSelEndCol;
	if (al > el || (al == el && ac > ec)) {
		const int tl = al; al = el; el = tl;
		const int tc = ac; ac = ec; ec = tc;
	}
	if (al < 0) {
		al = 0;
		ac = 0;
	}
	if (el >= total) {
		el = total - 1;
		ec = s->cols - 1;
	}
	if (el < al || (el == al && ec <= ac)) return false;
	l0 = al;
	c0 = ac;
	l1 = el;
	c1 = ec + 1;
	if (c1 > s->cols) c1 = s->cols;
	return c0 < s->cols;
}

static bool TermSelText(const TermSession *s, std::wstring &out) noexcept {
	out.clear();
	int l0, c0, l1, c1;
	if (!TermSelBounds(s, l0, c0, l1, c1)) return false;
	for (int line = l0; line <= l1; line++) {
		const TermCell *cells = TermLineCells(s, line);
		std::wstring row;
		if (cells != nullptr) {
			const int a = (line == l0) ? c0 : 0;
			const int b = (line == l1) ? c1 : s->cols;
			for (int col = a; col < b; col++) {
				const uint32_t ch = cells[col].ch;
				if (ch == 0) continue;	// trailing half of a wide character
				if (ch <= 0xFFFF) {
					row.push_back(static_cast<wchar_t>(ch));
				} else {
					const uint32_t cp = ch - 0x10000;
					row.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
					row.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
				}
			}
		}
		while (!row.empty() && (row.back() == L' ' || row.back() == L'\t')) {
			row.resize(row.size() - 1);
		}
		if (line > l0) out += L"\r\n";
		out += row;
	}
	return true;
}


// copies the current selection (false when there is none)
static bool TermCopySelection() noexcept {
	TermSession *s = TermActiveSession();
	std::wstring text;
	if (s == nullptr || !TermSelText(s, text) || text.empty()) return false;
	SetClipboardText(hwndTerm, text);
	return true;
}

static void TermSelectAll() noexcept {
	TermSession *s = TermActiveSession();
	if (s == nullptr) return;
	const int total = TermTotalLines(s);
	if (total <= 0 || s->cols <= 0) return;
	gSelActive = true;
	gSelSessionId = s->id;
	gSelAnchorDist = total;		// first line, column 0
	gSelAnchorCol = 0;
	gSelEndDist = 1;			// last line (total - 1)
	gSelEndCol = s->cols - 1;
	if (hwndTerm != nullptr) InvalidateRect(hwndTerm, nullptr, FALSE);
}

static bool TermIsWordChar(uint32_t ch) noexcept {
	if (ch == 0) return false;
	if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')) return true;
	if (ch >= 128) return true;
	return ch == '_' || ch == '-' || ch == '.' || ch == '/' || ch == '\\' || ch == ':' || ch == '~' || ch == '@';
}

static void TermSelectWord(TermSession *s, int line, int col) noexcept {
	const TermCell *cells = TermLineCells(s, line);
	if (cells == nullptr || col < 0 || col >= s->cols) return;
	if (!TermIsWordChar(cells[col].ch)) return;
	int a = col, b = col;
	while (a > 0 && TermIsWordChar(cells[a - 1].ch)) a--;
	while (b + 1 < s->cols && TermIsWordChar(cells[b + 1].ch)) b++;
	const int dist = TermTotalLines(s) - line;
	gSelActive = true;
	gSelSessionId = s->id;
	gSelAnchorDist = dist;
	gSelAnchorCol = a;
	gSelEndDist = dist;
	gSelEndCol = b;
}

// keep the selection and the find matches glued to the same text lines when
// new output scrolls the screen
static void TermShiftLines(TermSession *s, int delta) noexcept {
	if (delta == 0 || s == nullptr) return;
	if (gSelSessionId == s->id) {
		gSelAnchorDist += delta;
		gSelEndDist += delta;
	}
	if (gFindSessionId == s->id) {
		for (TermFindMatch &m : gFindMatches) {
			m.dist += delta;
		}
	}
}

// screen cell (<0, >0) -> session, absolute line and column
static TermSession *TermHitCell(HWND hwnd, int x, int y, int &line, int &col) noexcept {
	for (const LeafRect &lr : gLeaves) {
		if (x >= lr.rc.left && x < lr.rc.right && y >= lr.rc.top && y < lr.rc.bottom) {
			TermSession *s = TermSessionById(lr.node->sessionId);
			if (s == nullptr || s->cols <= 0 || s->rows <= 0) return nullptr;
			int row = (y - lr.rc.top) / gCellH;
			col = (x - lr.rc.left) / gCellW;
			if (row < 0) row = 0;
			if (row >= s->rows) row = s->rows - 1;
			if (col < 0) col = 0;
			if (col >= s->cols) col = s->cols - 1;
			line = TermTotalLines(s) - s->rows - s->viewOffset + row;
			return s;
		}
	}
	(void)hwnd;
	return nullptr;
}

// ------------------------------------------------------------------ clickable links
static bool TermIsLinkChar(uint32_t ch) noexcept {
	if (ch == 0) return true;	// trailing cell of a wide character
	if (ch == L' ' || ch == L'\t') return false;
	if (ch == L'"' || ch == L'\'' || ch == L'<' || ch == L'>' || ch == L'|') return false;
	if (ch == L'(' || ch == L'[' || ch == L'{') return false;
	return true;
}

static void TermAppendCellChar(std::wstring &out, uint32_t ch) noexcept {
	if (ch == 0) return;
	if (ch <= 0xFFFF) {
		out.push_back(static_cast<WCHAR>(ch));
	} else {
		const uint32_t cp = ch - 0x10000;
		out.push_back(static_cast<WCHAR>(0xD800 + (cp >> 10)));
		out.push_back(static_cast<WCHAR>(0xDC00 + (cp & 0x3FF)));
	}
}

static void TermTrimLinkPunct(std::wstring &t) noexcept {
	while (!t.empty()) {
		const WCHAR c = t.back();
		if (c == L'.' || c == L',' || c == L';' || c == L':' || c == L'!' || c == L'?'
			|| c == L')' || c == L']' || c == L'}' || c == L'>' || c == L'"' || c == L'\'') {
			t.pop_back();
		} else {
			break;
		}
	}
}

static size_t TermFindNoCase(const std::wstring &text, const WCHAR *needle) noexcept {
	const size_t nlen = wcslen(needle);
	if (nlen == 0 || text.size() < nlen) return std::wstring::npos;
	for (size_t i = 0; i + nlen <= text.size(); ++i) {
		if (_wcsnicmp(text.c_str() + i, needle, nlen) == 0) return i;
	}
	return std::wstring::npos;
}

// Strip a trailing ":line" / ":line:col" location suffix from compiler-style paths.
static std::wstring TermStripLocation(const std::wstring &path) noexcept {
	std::wstring t = path;
	for (int pass = 0; pass < 2; ++pass) {
		const size_t pos = t.rfind(L':');
		if (pos == std::wstring::npos || pos + 1 >= t.size()) break;
		if (pos == 1 && iswalpha(t[0])) break;
		bool digits = true;
		for (size_t i = pos + 1; i < t.size(); ++i) {
			if (t[i] < L'0' || t[i] > L'9') { digits = false; break; }
		}
		if (!digits) break;
		t.resize(pos);
	}
	return t;
}

static bool TermResolveLocalPath(const TermSession *s, const std::wstring &token, std::wstring &full) noexcept {
	// a session started in a remote folder works on that server: keep the path remote
	std::wstring remoteBase;
	if (s != nullptr && RemoteIsPath(s->startDir)) {
		remoteBase = s->startDir;
	} else if (RemoteIsPath(WorkspaceGetFolder())) {
		remoteBase = WorkspaceGetFolder();
	}
	if (!remoteBase.empty()) {
		const std::wstring stripped = TermStripLocation(token);
		if (stripped.empty()) {
			return false;
		}
		RemoteTarget base, target;
		if (!RemoteParseUri(remoteBase.c_str(), base)) {
			return false;
		}
		target = base;
		if (stripped[0] == L'/') {
			target.path = stripped;
		} else {
			std::wstring rel = stripped;
			for (WCHAR &c : rel) {
				if (c == L'\\') c = L'/';
			}
			target.path = (base.path == L"/") ? (L"/" + rel) : (base.path + L"/" + rel);
		}
		full = RemoteMakeUri(target);
		return true;
	}
	std::wstring cands[2];
	int count = 0;
	cands[count++] = token;
	const std::wstring stripped = TermStripLocation(token);
	if (stripped != token && !stripped.empty()) cands[count++] = stripped;
	std::wstring bases[2];
	int baseCount = 0;
	if (s != nullptr && s->startDir[0] != L'\0') bases[baseCount++] = s->startDir;
	LPCWSTR ws = WorkspaceGetFolder();
	if (ws != nullptr && *ws != L'\0') {
		const std::wstring w = ws;
		if (baseCount == 0 || bases[0] != w) bases[baseCount++] = w;
	}
	for (int ci = 0; ci < count; ++ci) {
		std::wstring c = cands[ci];
		// WSL path seen inside the terminal: /mnt/<drive>/... -> <Drive>:\...
		if (c.size() >= 7 && c.compare(0, 5, L"/mnt/") == 0 && iswalpha(c[5]) && c[6] == L'/') {
			const WCHAR drive = static_cast<WCHAR>(towupper(c[5]));
			c = std::wstring(1, drive) + L":\\" + c.substr(7);
		}
		for (size_t i = 0; i < c.size(); ++i) {
			if (c[i] == L'/') c[i] = L'\\';
		}
		const bool absolute = (c.size() >= 3 && iswalpha(c[0]) && c[1] == L':' && c[2] == L'\\')
			|| (c.size() >= 2 && c[0] == L'\\' && c[1] == L'\\');
		if (absolute) {
			WCHAR buf[MAX_PATH * 2];
			const DWORD n = GetFullPathNameW(c.c_str(), COUNTOF(buf), buf, nullptr);
			if (n > 0 && n < COUNTOF(buf) && GetFileAttributesW(buf) != INVALID_FILE_ATTRIBUTES) {
				full = buf;
				return true;
			}
		} else {
			for (int bi = 0; bi < baseCount; ++bi) {
				const std::wstring combined = bases[bi] + L"\\" + c;
				WCHAR buf[MAX_PATH * 2];
				const DWORD n = GetFullPathNameW(combined.c_str(), COUNTOF(buf), buf, nullptr);
				if (n > 0 && n < COUNTOF(buf) && GetFileAttributesW(buf) != INVALID_FILE_ATTRIBUTES) {
					full = buf;
					return true;
				}
			}
		}
	}
	return false;
}

// Finds the URL or local file path under a terminal cell.
static bool TermFindLinkAt(TermSession *s, int line, int col, std::wstring &target, bool &isUrl) noexcept {
	target.clear();
	isUrl = false;
	if (s == nullptr || s->cols <= 0) return false;
	const TermCell *cells = TermLineCells(s, line);
	if (cells == nullptr || col < 0 || col >= s->cols) return false;
	if (!TermIsLinkChar(cells[col].ch)) return false;

	int a = col, b = col;
	while (a > 0 && TermIsLinkChar(cells[a - 1].ch)) --a;
	while (b + 1 < s->cols && TermIsLinkChar(cells[b + 1].ch)) ++b;

	struct Seg { int line, from, to; };
	std::vector<Seg> segs;
	segs.push_back(Seg{ line, a, b });
	int guard = 0;
	while (segs.front().from == 0 && guard < 4) {
		const TermCell *prev = TermLineCells(s, segs.front().line - 1);
		if (prev == nullptr || !TermIsLinkChar(prev[s->cols - 1].ch)) break;
		int pe = s->cols - 1;
		while (pe > 0 && TermIsLinkChar(prev[pe - 1].ch)) --pe;
		segs.insert(segs.begin(), Seg{ segs.front().line - 1, pe, s->cols - 1 });
		++guard;
	}
	guard = 0;
	while (segs.back().to == s->cols - 1 && guard < 4) {
		const TermCell *next = TermLineCells(s, segs.back().line + 1);
		if (next == nullptr || !TermIsLinkChar(next[0].ch)) break;
		int nb = 0;
		while (nb + 1 < s->cols && TermIsLinkChar(next[nb + 1].ch)) ++nb;
		segs.push_back(Seg{ segs.back().line + 1, 0, nb });
		++guard;
	}
	std::wstring raw;
	for (const Seg &seg : segs) {
		const TermCell *row = TermLineCells(s, seg.line);
		if (row == nullptr) continue;
		for (int i = seg.from; i <= seg.to; ++i) TermAppendCellChar(raw, row[i].ch);
	}

	static const WCHAR *const schemes[] = { L"https://", L"http://", L"mailto:" };
	for (const WCHAR *scheme : schemes) {
		const size_t pos = TermFindNoCase(raw, scheme);
		if (pos != std::wstring::npos) {
			target = raw.substr(pos);
			TermTrimLinkPunct(target);
			if (target.size() > wcslen(scheme)) {
				isUrl = true;
				return true;
			}
			target.clear();
		}
	}

	std::wstring tok = raw;
	TermTrimLinkPunct(tok);
	while (!tok.empty() && (tok.front() == L'(' || tok.front() == L'[' || tok.front() == L'{'
		|| tok.front() == L'"' || tok.front() == L'\'' || tok.front() == L',' || tok.front() == L';')) {
		tok.erase(tok.begin());
	}
	size_t start = 0;
	for (size_t i = 0; i + 2 < tok.size(); ++i) {
		if (iswalpha(tok[i]) && tok[i + 1] == L':' && (tok[i + 2] == L'\\' || tok[i + 2] == L'/')) {
			start = i;
			break;
		}
	}
	if (start == 0) {
		const size_t unc = tok.find(L"\\\\");
		if (unc != std::wstring::npos && unc > 0) start = unc;
	}
	if (start > 0) tok = tok.substr(start);
	if (tok.empty()) return false;
	const bool hasSep = tok.find(L'\\') != std::wstring::npos || tok.find(L'/') != std::wstring::npos;
	const bool hasDot = tok.find(L'.') != std::wstring::npos;
	if (!hasSep && !hasDot) return false;
	std::wstring resolved;
	if (TermResolveLocalPath(s, tok, resolved)) {
		target = resolved;
		isUrl = false;
		return true;
	}
	return false;
}

static void TermOpenLinkTarget(HWND hwnd, const std::wstring &target, bool isUrl) noexcept {
	if (isUrl) {
		ShellExecuteW(hwnd, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
		return;
	}
	if (RemoteIsPath(target.c_str())) {
		NotaCodeOpenDocument(target.c_str());
		return;
	}
	const DWORD attrs = GetFileAttributesW(target.c_str());
	if (attrs == INVALID_FILE_ATTRIBUTES) return;
	if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
		ShellExecuteW(hwnd, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
	} else {
		NotaCodeOpenDocument(target.c_str());
	}
}

static void TermFindClose() noexcept {
	gFindOpen = false;
	TermFindClear();
}

static void TermFindRebuildCps() noexcept {
	gFindCps.clear();
	for (int i = 0; i < gFindLen; i++) {
		const uint32_t c = static_cast<uint32_t>(gFindQuery[i]);
		if (c >= 0xD800 && c <= 0xDBFF && i + 1 < gFindLen) {
			const uint32_t lo = static_cast<uint32_t>(gFindQuery[i + 1]);
			if (lo >= 0xDC00 && lo <= 0xDFFF) {
				gFindCps.push_back(0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00));
				i++;
				continue;
			}
		}
		gFindCps.push_back(c);
	}
}

static void TermFindSearch(TermSession *s) noexcept {
	gFindMatches.clear();
	gFindCur = -1;
	gFindSessionId = (s != nullptr) ? s->id : 0;
	if (s == nullptr || gFindCps.empty()) return;
	const int total = TermTotalLines(s);
	const int qlen = static_cast<int>(gFindCps.size());
	if (qlen <= 0 || qlen > s->cols) return;
	for (int line = 0; line < total; line++) {
		const TermCell *cells = TermLineCells(s, line);
		if (cells == nullptr) continue;
		for (int col = 0; col + qlen <= s->cols; col++) {
			bool bMatch = true;
			for (int k = 0; k < qlen; k++) {
				uint32_t a = cells[col + k].ch;
				if (a == 0) a = L' ';
				const uint32_t b = gFindCps[k];
				if (a != b && static_cast<uint32_t>(towlower(static_cast<wint_t>(a))) != static_cast<uint32_t>(towlower(static_cast<wint_t>(b)))) {
					bMatch = false;
					break;
				}
			}
			if (bMatch) {
				TermFindMatch m;
				m.dist = total - line;
				m.col = col;
				m.len = qlen;
				gFindMatches.push_back(m);
				col += qlen - 1;
			}
		}
	}
}

static void TermFindGoto(TermSession *s, int idx) noexcept {
	if (s == nullptr || gFindMatches.empty()) return;
	const int n = static_cast<int>(gFindMatches.size());
	if (idx < 0) idx = n - 1;
	if (idx >= n) idx = 0;
	gFindCur = idx;
	const TermFindMatch &m = gFindMatches[static_cast<size_t>(idx)];
	const int total = TermTotalLines(s);
	const int line = total - m.dist;
	const int firstVisible = total - s->rows - s->viewOffset;
	const int lastVisible = firstVisible + s->rows - 1;
	if (line < firstVisible || line > lastVisible) {
		int want = line - s->rows / 2;
		if (want < 0) want = 0;
		if (want > total - s->rows) want = total - s->rows;
		int off = total - s->rows - want;
		if (off < 0) off = 0;
		if (off > s->scrollLines) off = s->scrollLines;
		s->viewOffset = off;
	}
	// select the match so it stands out and Ctrl+C copies it
	gSelActive = true;
	gSelSessionId = s->id;
	gSelAnchorDist = m.dist;
	gSelAnchorCol = m.col;
	gSelEndDist = m.dist;
	gSelEndCol = m.col + m.len - 1;
	if (hwndTerm != nullptr) InvalidateRect(hwndTerm, nullptr, FALSE);
}

static void TermFindQueryChanged(TermSession *s) noexcept {
	TermFindRebuildCps();
	TermFindSearch(s);
	if (!gFindMatches.empty()) {
		TermFindGoto(s, 0);
	} else if (hwndTerm != nullptr) {
		InvalidateRect(hwndTerm, nullptr, FALSE);
	}
}

static void TermFindOpen() noexcept {
	if (hwndTerm == nullptr) return;
	gFindOpen = true;
	TermSession *s = TermActiveSession();
	if (gFindLen > 0) {
		TermFindRebuildCps();
		TermFindSearch(s);
	} else {
		TermFindClear();
	}
	InvalidateRect(hwndTerm, nullptr, FALSE);
}

// Ctrl+V inside the find box: append the first line of the clipboard text
static void TermFindPasteClipboard() noexcept {
	if (IsClipboardFormatAvailable(CF_UNICODETEXT) && OpenClipboard(hwndTerm)) {
		HANDLE h = GetClipboardData(CF_UNICODETEXT);
		if (h != nullptr) {
			LPCWSTR pw = static_cast<LPCWSTR>(GlobalLock(h));
			if (pw != nullptr) {
				for (const WCHAR *p = pw; *p != L'\0' && *p != L'\r' && *p != L'\n'; p++) {
					if (gFindLen < static_cast<int>(COUNTOF(gFindQuery)) - 2) {
						gFindQuery[gFindLen++] = *p;
					}
				}
				gFindQuery[gFindLen] = L'\0';
				GlobalUnlock(h);
			}
		}
		CloseClipboard();
	}
	TermFindQueryChanged(TermActiveSession());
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

// icon for the split buttons: an outlined box cut by a vertical / horizontal line
static void TermDrawSplitIcon(HDC hdc, const RECT &rc, bool vertical, COLORREF color) noexcept {
	const int side = NcScale(13);
	const int cx = (rc.left + rc.right) / 2;
	const int cy = (rc.top + rc.bottom) / 2;
	const RECT box = { cx - side / 2, cy - side / 2, cx - side / 2 + side, cy - side / 2 + side };
	const HPEN hPen = CreatePen(PS_SOLID, 1, color);
	const HGDIOBJ hOldPen = SelectObject(hdc, hPen);
	const HGDIOBJ hOldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
	Rectangle(hdc, box.left, box.top, box.right, box.bottom);
	RECT div = box;
	if (vertical) {
		div.left = (box.left + box.right) / 2;
		div.right = div.left + 1;
	} else {
		div.top = (box.top + box.bottom) / 2;
		div.bottom = div.top + 1;
	}
	const HBRUSH hbr = CreateSolidBrush(color);
	FillRect(hdc, &div, hbr);
	DeleteObject(hbr);
	SelectObject(hdc, hOldBrush);
	SelectObject(hdc, hOldPen);
	DeleteObject(hPen);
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
	const UiColors &uiColors = UiTheme_Colors();
	const bool bDark = UiTheme_IsDark();
	(void)bDark;
	const COLORREF crBarBack = uiColors.window;
	const COLORREF crTabBack = uiColors.surface;
	const COLORREF crText = uiColors.text;
	const COLORREF crInactive = uiColors.textMuted;
	const COLORREF crLine = uiColors.border;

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
		if (b.splitV || b.splitH) {
			TermDrawSplitIcon(mem, b.rc, b.splitV, crInactive);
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
		rcText.left += NcScale(kTabPadPx);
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

	// find bar (Ctrl+F) on the right side of the tab bar
	if (gFindOpen) {
		const int boxW = NcScale(330);
		RECT box;
		box.right = w - NcScale(6);
		box.left = box.right - boxW;
		box.top = NcScale(2);
		box.bottom = barH - NcScale(3);
		if (box.left < 0) box.left = 0;
		const HBRUSH hbrBox = CreateSolidBrush(uiColors.elevated);
		FillRect(mem, &box, hbrBox);
		DeleteObject(hbrBox);
		const HBRUSH hbrBorder = CreateSolidBrush(uiColors.accent);
		FrameRect(mem, &box, hbrBorder);
		DeleteObject(hbrBorder);
		WCHAR counter[48];
		counter[0] = L'\0';
		if (gFindLen > 0) {
			if (gFindMatches.empty()) {
				lstrcpynW(counter, L"0/0", COUNTOF(counter));
			} else {
				wsprintfW(counter, L"%d/%d", (gFindCur >= 0) ? (gFindCur + 1) : 0, static_cast<int>(gFindMatches.size()));
			}
		}
		RECT rcCounter = box;
		rcCounter.right -= NcScale(6);
		SetTextColor(mem, crInactive);
		DrawTextW(mem, counter, -1, &rcCounter, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		WCHAR text[220];
		if (gFindLen > 0) {
			wsprintfW(text, UiIsChinese() ? L"查找: %s" : L"Find: %s", gFindQuery);
		} else {
			lstrcpynW(text, UiText(L"Find in terminal", L"在终端中查找"), COUNTOF(text));
		}
		RECT rcFind = box;
		rcFind.left += NcScale(6);
		rcFind.right -= NcScale(50);
		SetTextColor(mem, (gFindLen > 0) ? crText : crInactive);
		DrawTextW(mem, text, -1, &rcFind, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
	}

	// screen cells of the active tab's panes
	TermTab *tab = TermActiveTab();
	if (tab != nullptr) {
		const bool bMultiPane = (TermCountLeaves(tab->root) > 1);
		const COLORREF crActiveBorder = uiColors.accent;
		const COLORREF crSelBg = UiTheme_TerminalColors().selection;
		const COLORREF crFindBg = UiTheme_Blend(uiColors.surface, uiColors.warn, 34);
		const COLORREF crFindCurBg = UiTheme_Blend(uiColors.surface, uiColors.warn, 58);
		for (const LeafRect &lr : gLeaves) {
			TermSession *s = TermSessionById(lr.node->sessionId);
			if (s == nullptr) continue;
			const bool bActiveLeaf = (s->id == tab->activeSessionId);
			const int x0 = lr.rc.left;
			const int y0 = lr.rc.top;
			const int right = lr.rc.right;
			const int bottom = lr.rc.bottom;
			if (right <= x0 || bottom <= y0) continue;
			const int totalLines = TermTotalLines(s);
			const int firstLine = totalLines - s->rows - s->viewOffset;
			int selL0 = 0, selC0 = 0, selL1 = -1, selC1 = 0;
			const bool bHasSel = TermSelBounds(s, selL0, selC0, selL1, selC1);
			const bool bHasFind = gFindOpen && gFindSessionId == s->id && !gFindMatches.empty();
			size_t fi = 0;
			if (bHasFind) {
				while (fi < gFindMatches.size() && (totalLines - gFindMatches[fi].dist) < firstLine) {
					fi++;
				}
			}
			for (int row = 0; row < s->rows; row++) {
				const int y = y0 + row * gCellH;
				if (y + gCellH > bottom) break;
				const TermCell *cells = TermDisplayRow(s, row);
				if (cells == nullptr) continue;
				const int line = firstLine + row;
				size_t rowMi = fi;
				if (bHasFind) {
					while (fi < gFindMatches.size() && (totalLines - gFindMatches[fi].dist) == line) {
						fi++;
					}
				}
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
					bool bInSel = false;
					if (bHasSel) {
						bInSel = (line > selL0 || (line == selL0 && col >= selC0))
							&& (line < selL1 || (line == selL1 && col < selC1));
					}
					bool bMatch = false;
					bool bCurMatch = false;
					for (size_t k = rowMi; k < fi; k++) {
						const TermFindMatch &m = gFindMatches[k];
						if (col >= m.col && col < m.col + m.len) {
							bMatch = true;
							bCurMatch = (static_cast<int>(k) == gFindCur);
							break;
						}
					}
					if (bInSel || bMatch) {
						RECT r;
						r.left = x;
						r.top = y;
						r.right = x + gCellW;
						r.bottom = y + gCellH;
						const HBRUSH hbr = CreateSolidBrush(bInSel ? crSelBg : (bCurMatch ? crFindCurBg : crFindBg));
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
					const HBRUSH hbr = CreateSolidBrush(UiTheme_TerminalColors().cursor);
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

		// dividers between split panes: a clear bar with a handle line (draggable)
		if (!gSplits.empty()) {
			const COLORREF crDiv = uiColors.surface;
			const COLORREF crDivLine = uiColors.border;
			for (const SplitRect &sr : gSplits) {
				HBRUSH hbr = CreateSolidBrush(crDiv);
				FillRect(mem, &sr.rc, hbr);
				DeleteObject(hbr);
				RECT line = sr.rc;
				if (sr.vertical) {
					line.left = (sr.rc.left + sr.rc.right) / 2;
					line.right = line.left + 1;
				} else {
					line.top = (sr.rc.top + sr.rc.bottom) / 2;
					line.bottom = line.top + 1;
				}
				hbr = CreateSolidBrush(crDivLine);
				FillRect(mem, &line, hbr);
				DeleteObject(hbr);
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
	gSplits.clear();
	gSplitDragNode = nullptr;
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
	// every session remembers the shell it was created with, so later changes of
	// the default shell never retag (or re-split) existing tabs
	lstrcpynW(s->shell, (lpszShell != nullptr && *lpszShell != L'\0') ? lpszShell : TerminalGetShell(), COUNTOF(s->shell));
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
	TermSelClear();
	TermFindClear();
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

static void TermShowMenu(HWND hwnd, POINT pt) noexcept {
	if (pt.x == -1 && pt.y == -1) {
		GetCursorPos(&pt);
	}
	TermSession *s = TermActiveSession();
	std::wstring selText;
	const bool bHasSel = (s != nullptr && TermSelText(s, selText) && !selText.empty());
	const bool bCanPaste = IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE;
	HMENU hMenu = CreatePopupMenu();
	if (hMenu == nullptr) return;
	AppendMenuW(hMenu, MF_STRING | (bHasSel ? 0 : MF_GRAYED), 1, UiText(L"Copy\tCtrl+C", L"复制\tCtrl+C"));
	AppendMenuW(hMenu, MF_STRING | (bCanPaste ? 0 : MF_GRAYED), 2, UiText(L"Paste\tCtrl+V", L"粘贴\tCtrl+V"));
	AppendMenuW(hMenu, MF_STRING, 3, UiText(L"Select All", L"全选"));
	AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
	AppendMenuW(hMenu, MF_STRING, 4, UiText(L"Find...\tCtrl+F", L"查找...\tCtrl+F"));
	const UINT cmd = TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0, hwnd, nullptr);
	DestroyMenu(hMenu);
	switch (cmd) {
	case 1:
		TermCopySelection();
		TermSelClear();
		InvalidateRect(hwnd, nullptr, FALSE);
		break;
	case 2:
		if (s != nullptr) TermPaste(s);
		TermSelClear();
		InvalidateRect(hwnd, nullptr, FALSE);
		break;
	case 3:
		TermSelectAll();
		break;
	case 4:
		TermFindOpen();
		break;
	default:
		break;
	}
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
	if (umsg == WM_SETFOCUS || umsg == WM_LBUTTONDOWN) {
		TermSession *s = TermActiveSession();
		LPCWSTR lpszShell = (s != nullptr && s->shell[0] != L'\0') ? s->shell : TerminalGetShell();
		if (TermWslShellVersion(lpszShell) == 1) {
			TermEnsureBundledXServer();
		}
	}
	if (umsg == UiTheme_Message()) {
		TermApplyThemeColors();
		if (gFont != nullptr) {
			TermUpdateFont();
			TermRelayout();
		}
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}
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

	case WM_THEMECHANGED:
	case WM_SYSCOLORCHANGE:
		TermApplyThemeColors();
		return 0;

	case WM_PAINT:
		TermPaint(hwnd);
		return 0;

	case WM_SETFOCUS:
	case WM_KILLFOCUS:
		if (umsg == WM_KILLFOCUS && gFindOpen) {
			TermFindClose();	// typing elsewhere must not go into the find box
		}
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;

	case WM_SETCURSOR:
		if (LOWORD(lParam) == HTCLIENT) {
			POINT pt;
			GetCursorPos(&pt);
			ScreenToClient(hwnd, &pt);
			if (pt.y < TermTabBarH()) {
				SetCursor(LoadCursorW(nullptr, IDC_ARROW));
				return TRUE;
			}
			const int splitIndex = TermSplitHitTest(pt.x, pt.y);
			if (splitIndex >= 0) {
				SetCursor(LoadCursorW(nullptr, gSplits[static_cast<size_t>(splitIndex)].vertical ? IDC_SIZEWE : IDC_SIZENS));
			} else {
				bool hand = false;
				if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
					int line = 0, col = 0;
					TermSession *s = TermHitCell(hwnd, pt.x, pt.y, line, col);
					std::wstring target;
					bool isUrl = false;
					if (s != nullptr && TermFindLinkAt(s, line, col, target, isUrl)) {
						hand = true;
					}
				}
				SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_IBEAM));
			}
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
					} else if (b.splitV) {
						TermSplitActive(true);	// side by side
					} else if (b.splitH) {
						TermSplitActive(false);	// stacked
					} else if (b.tabIndex >= 0 && pt.x >= b.rcClose.left) {
						TermCloseTabIndex(b.tabIndex);
					} else if (b.tabIndex >= 0 && gActiveTab != b.tabIndex) {
						gActiveTab = b.tabIndex;
						TermSelClear();
						TermFindClear();
						TermRelayout();
						InvalidateRect(hwnd, nullptr, FALSE);
					}
					return 0;
				}
			}
			return 0;
		}
		// drag the divider between two panes to resize them
		{
			const int splitIndex = TermSplitHitTest(pt.x, pt.y);
			if (splitIndex >= 0) {
				const SplitRect &sr = gSplits[static_cast<size_t>(splitIndex)];
				gSplitDragNode = sr.node;
				gSplitDragRect = sr.total;
				gSplitDragVertical = sr.vertical;
				SetFocus(hwnd);
				SetCapture(hwnd);
				return 0;
			}
		}
		// click inside a pane -> focus that pane and start a text selection
		SetFocus(hwnd);
		int line = 0, col = 0;
		TermSession *s = TermHitCell(hwnd, pt.x, pt.y, line, col);
		if (s != nullptr) {
			TermTab *tab = TermActiveTab();
			if (tab != nullptr && tab->activeSessionId != s->id) {
				tab->activeSessionId = s->id;
				TermSelClear();
				TermFindClear();
			}
			if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
				std::wstring target;
				bool isUrl = false;
				if (TermFindLinkAt(s, line, col, target, isUrl)) {
					TermOpenLinkTarget(hwnd, target, isUrl);
					return 0;
				}
			}
			const int dist = TermTotalLines(s) - line;
			if ((GetKeyState(VK_SHIFT) & 0x8000) != 0 && gSelActive && gSelSessionId == s->id) {
				gSelEndDist = dist;
				gSelEndCol = col;
			} else {
				gSelActive = true;
				gSelSessionId = s->id;
				gSelAnchorDist = dist;
				gSelAnchorCol = col;
				gSelEndDist = dist;
				gSelEndCol = col;
			}
			gSelDragging = true;
			SetCapture(hwnd);
			InvalidateRect(hwnd, nullptr, FALSE);
		} else {
			TermSelClear();
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		return 0;
	}

	case WM_LBUTTONDBLCLK: {
		POINT pt;
		pt.x = GET_X_LPARAM(lParam);
		pt.y = GET_Y_LPARAM(lParam);
		if (pt.y >= TermTabBarH()) {
			const int splitIndex = TermSplitHitTest(pt.x, pt.y);
			if (splitIndex >= 0) {
				// double-click a divider: back to an even split
				PaneNode *n = gSplits[static_cast<size_t>(splitIndex)].node;
				n->ratio = 0.5f;
				TermRelayout();
				InvalidateRect(hwnd, nullptr, FALSE);
				return 0;
			}
			int line = 0, col = 0;
			TermSession *s = TermHitCell(hwnd, pt.x, pt.y, line, col);
			if (s != nullptr) {
				TermSelectWord(s, line, col);
				gSelDragging = false;
				InvalidateRect(hwnd, nullptr, FALSE);
			}
		}
		return 0;
	}

	case WM_MOUSEMOVE: {
		POINT pt;
		pt.x = GET_X_LPARAM(lParam);
		pt.y = GET_Y_LPARAM(lParam);
		if (gSplitDragNode != nullptr) {
			if ((wParam & MK_LBUTTON) == 0) {
				gSplitDragNode = nullptr;
				return 0;
			}
			const int sp = NcScale(kSplitPx);
			float ratio = gSplitDragNode->ratio;
			if (gSplitDragVertical) {
				const int span = (gSplitDragRect.right - gSplitDragRect.left) - sp;
				if (span > 40) {
					int leftW = pt.x - gSplitDragRect.left;
					if (leftW < 20) leftW = 20;
					if (leftW > span - 20) leftW = span - 20;
					ratio = static_cast<float>(leftW) / static_cast<float>(span);
				}
			} else {
				const int span = (gSplitDragRect.bottom - gSplitDragRect.top) - sp;
				if (span > 40) {
					int topH = pt.y - gSplitDragRect.top;
					if (topH < 20) topH = 20;
					if (topH > span - 20) topH = span - 20;
					ratio = static_cast<float>(topH) / static_cast<float>(span);
				}
			}
			if (ratio != gSplitDragNode->ratio) {
				gSplitDragNode->ratio = ratio;
				TermRelayout();
				InvalidateRect(hwnd, nullptr, FALSE);
			}
			return 0;
		}
		if (gSelDragging && (wParam & MK_LBUTTON) != 0) {
			if (pt.y < TermTabBarH()) return 0;
			int line = 0, col = 0;
			TermSession *s = TermHitCell(hwnd, pt.x, pt.y, line, col);
			if (s != nullptr && gSelActive && gSelSessionId == s->id) {
				const int dist = TermTotalLines(s) - line;
				if (dist != gSelEndDist || col != gSelEndCol) {
					gSelEndDist = dist;
					gSelEndCol = col;
					InvalidateRect(hwnd, nullptr, FALSE);
				}
			}
		}
		return 0;
	}

	case WM_LBUTTONUP: {
		if (gSplitDragNode != nullptr) {
			gSplitDragNode = nullptr;
			if (GetCapture() == hwnd) {
				ReleaseCapture();
			}
			return 0;
		}
		if (gSelDragging) {
			gSelDragging = false;
			if (GetCapture() == hwnd) {
				ReleaseCapture();
			}
		}
		return 0;
	}

	case WM_CAPTURECHANGED: {
		gSelDragging = false;
		gSplitDragNode = nullptr;
		return 0;
	}

	case WM_RBUTTONUP: {
		// Windows Terminal behaviour: right click copies the selection, or pastes
		// when nothing is selected; Shift+right click opens the menu
		POINT pt;
		pt.x = GET_X_LPARAM(lParam);
		pt.y = GET_Y_LPARAM(lParam);
		const bool bBar = (pt.y < TermTabBarH());
		ClientToScreen(hwnd, &pt);
		SetFocus(hwnd);
		if (bBar || (GetKeyState(VK_SHIFT) & 0x8000) != 0) {
			TermShowMenu(hwnd, pt);
			return 0;
		}
		TermSession *s = TermActiveSession();
		if (s == nullptr) return 0;
		std::wstring selText;
		if (TermSelText(s, selText) && !selText.empty()) {
			TermCopySelection();
			TermSelClear();
		} else {
			TermPaste(s);
			TermSelClear();
		}
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}

	case WM_CONTEXTMENU: {
		// keyboard context menu key only (right click is handled in WM_RBUTTONUP)
		if (lParam == -1) {
			TermShowMenu(hwnd, POINT{ -1, -1 });
		}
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
		const int wheelDelta = GET_WHEEL_DELTA_WPARAM(wParam);
		POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		ScreenToClient(hwnd, &pt);
		if (pt.y >= 0 && pt.y < TermTabBarH()) {
			TermScrollTabsBy(-(wheelDelta / WHEEL_DELTA) * NcScale(90));
			return 0;
		}
		if ((GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) != 0) {
			if (wheelDelta != 0) TermZoomBy(wheelDelta > 0 ? 1 : -1);
			return 0;
		}
		TermSession *s = TermActiveSession();
		if (s != nullptr) {
			s->viewOffset += (wheelDelta / WHEEL_DELTA) * 3;
			if (s->viewOffset < 0) s->viewOffset = 0;
			if (s->viewOffset > s->scrollLines) s->viewOffset = s->scrollLines;
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		return 0;
	}

	case WM_MOUSEHWHEEL: {
		POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		ScreenToClient(hwnd, &pt);
		if (pt.y >= 0 && pt.y < TermTabBarH()) {
			TermScrollTabsBy((GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA) * NcScale(90));
		}
		return 0;
	}

	case WM_KEYDOWN: {
		TermSession *s = TermActiveSession();
		if (s == nullptr) return 0;
		const bool bCtrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
		const bool bAlt = (GetKeyState(VK_MENU) & 0x8000) != 0;
		const bool bShift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
		if (bCtrl && !bAlt) {
			if (wParam == VK_ADD || wParam == VK_OEM_PLUS) {
				TermZoomBy(1);
				return 0;
			}
			if (wParam == VK_SUBTRACT || wParam == VK_OEM_MINUS) {
				TermZoomBy(-1);
				return 0;
			}
			if (wParam == VK_OEM_5) {
				TermZoomBy(10 - gFontPt);
				return 0;
			}
		}
		if (gFindOpen) {
			// the find bar in the tab bar owns the keyboard while it is open
			const bool bCtrlF = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
			const bool bShiftF = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
			if (bCtrlF && wParam == 'V') {
				TermFindPasteClipboard();
			} else if (bCtrlF && wParam == 'C') {
				TermCopySelection();
			} else if (wParam == VK_ESCAPE) {
				TermFindClose();
				InvalidateRect(hwnd, nullptr, FALSE);
			} else if (wParam == VK_RETURN || wParam == VK_F3) {
				if (gFindSessionId != s->id || gFindMatches.empty()) {
					TermFindRebuildCps();
					TermFindSearch(s);
				}
				if (!gFindMatches.empty()) {
					TermFindGoto(s, gFindCur + (bShiftF ? -1 : 1));
				}
			} else if (wParam == VK_BACK) {
				if (gFindLen > 0) {
					gFindQuery[--gFindLen] = L'\0';
					TermFindQueryChanged(s);
				}
			}
			return 0;
		}
		if (s->dead) {
			if (wParam == VK_RETURN) {
				TermSessionRestart(s);	// Enter restarts an exited / failed pane
			}
			return 0;
		}
		if (bCtrl && !bAlt) {
			if (wParam == 'F' && !bShift) {
				TermFindOpen();
				return 0;
			}
			if (wParam == 'V') {
				TermPaste(s);
				TermSelClear();
				InvalidateRect(hwnd, nullptr, FALSE);
				return 0;
			}
			if (wParam == 'C') {
				// Ctrl+Shift+C always copies; Ctrl+C copies a selection, otherwise SIGINT
				if (bShift) {
					TermCopySelection();
					TermSelClear();
					InvalidateRect(hwnd, nullptr, FALSE);
				} else if (TermCopySelection()) {
					TermSelClear();
					InvalidateRect(hwnd, nullptr, FALSE);
				} else {
					TermSessionWrite(s, "\x03", 1);
				}
				return 0;
			}
			if (wParam == VK_INSERT) {	// Ctrl+Insert: copy
				if (TermCopySelection()) {
					TermSelClear();
					InvalidateRect(hwnd, nullptr, FALSE);
				}
				return 0;
			}
			if (!bShift && wParam >= 'A' && wParam <= 'Z') {
				const char ch = static_cast<char>(wParam - 'A' + 1);
				TermSessionWrite(s, &ch, 1);
				return 0;
			}
		}
		if (bShift && !bCtrl && !bAlt && wParam == VK_INSERT) {	// Shift+Insert: paste
			TermPaste(s);
			TermSelClear();
			InvalidateRect(hwnd, nullptr, FALSE);
			return 0;
		}
		switch (wParam) {
		case VK_SHIFT:
		case VK_CONTROL:
		case VK_MENU:
			return 0;
		case VK_RETURN:
			TermSelClear();
			TermSessionWrite(s, "\r", 1);
			return 0;
		case VK_BACK:
			TermSelClear();
			TermSessionWrite(s, "\x7f", 1);
			return 0;
		case VK_TAB:
			TermSelClear();
			TermSessionWrite(s, "\t", 1);
			return 0;
		case VK_ESCAPE:
			TermSelClear();
			TermSessionWrite(s, "\x1b", 1);
			return 0;
		case VK_F3:
			if (gFindLen > 0) {
				TermFindRebuildCps();
				TermFindSearch(s);
				if (!gFindMatches.empty()) TermFindGoto(s, 0);
			} else {
				TermFindOpen();
			}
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
		const uint32_t c = static_cast<uint32_t>(wParam);
		if (gFindOpen) {
			if (c >= 0x20 && c != 0x7F) {
				if (gFindLen < static_cast<int>(COUNTOF(gFindQuery)) - 2) {
					gFindQuery[gFindLen++] = static_cast<WCHAR>(c);
					gFindQuery[gFindLen] = L'\0';
					TermFindQueryChanged(s);
				}
			}
			return 0;
		}
		if (s == nullptr || s->dead) return 0;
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
		if (gSelActive) {
			TermSelClear();
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		TermSendUtf8Char(s, c);
		return 0;
	}

	case WM_APP_TERM_OUT: {
		TermIoMsg *m = reinterpret_cast<TermIoMsg *>(lParam);
		if (m != nullptr) {
			TermSession *s = TermSessionById(m->sessionId);
			if (s != nullptr) {
				const int before = TermTotalLines(s);
				TermFeed(s, m->data, m->len);
				TermShiftLines(s, TermTotalLines(s) - before);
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
	lf.lfHeight = -MulDiv(gFontPt, static_cast<int>(dpi), 72);
	lf.lfWeight = FW_NORMAL;
	lf.lfCharSet = DEFAULT_CHARSET;
	lf.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
	LOGFONTW base;
	if (GetObjectW(UiTheme_Font(UiFont_Mono), sizeof(base), &base) != 0 && base.lfFaceName[0] != L'\0') {
		lstrcpynW(lf.lfFaceName, base.lfFaceName, COUNTOF(lf.lfFaceName));
	} else {
		lstrcpynW(lf.lfFaceName, L"Consolas", COUNTOF(lf.lfFaceName));
	}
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

static void TermZoomBy(int delta) noexcept {
	int pt = gFontPt + delta;
	if (pt < 6) pt = 6;
	if (pt > 20) pt = 20;
	if (pt == gFontPt) return;
	gFontPt = pt;
	if (hwndTerm == nullptr) return;
	TermUpdateFont();
	TermRelayout();
	InvalidateRect(hwndTerm, nullptr, TRUE);
}

int TerminalGetFontSize() noexcept {
	return gFontPt;
}

void TerminalSetFontSize(int pt) noexcept {
	if (pt < 6) pt = 6;
	if (pt > 20) pt = 20;
	if (pt == gFontPt) return;
	gFontPt = pt;
	if (hwndTerm != nullptr) {
		TermUpdateFont();
		TermRelayout();
		InvalidateRect(hwndTerm, nullptr, TRUE);
	}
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
	// older builds saved `wsl.exe -d "name"`, which wsl.exe refuses: normalize
	TermFixWslDistroQuotes(gShell);
}

LPCWSTR TerminalGetShell() noexcept {
	if (gShell[0] != L'\0') return gShell;
	// no TerminalShell configured: use WSL when a distribution is installed
	return TermHasWsl() ? L"wsl.exe" : L"cmd.exe";
}

bool TerminalIsCreated() noexcept {
	return hwndTerm != nullptr;
}

static void TermApplyThemeColors() noexcept {
	const UiTerminalColors &termColors = UiTheme_TerminalColors();
	const COLORREF oldFg = gDefaultFg;
	const COLORREF oldBg = gDefaultBg;
	gDefaultFg = termColors.fore;
	gDefaultBg = termColors.back;
	if (oldFg == gDefaultFg && oldBg == gDefaultBg) return;
	for (TermSession *s : gSessions) {
		if (s == nullptr) continue;
		if (s->curFg == oldFg) s->curFg = gDefaultFg;
		if (s->curBg == oldBg) s->curBg = gDefaultBg;
		for (TermCell &cell : s->grid) {
			if (cell.fg == static_cast<uint32_t>(oldFg)) cell.fg = static_cast<uint32_t>(gDefaultFg);
			if (cell.bg == static_cast<uint32_t>(oldBg)) cell.bg = static_cast<uint32_t>(gDefaultBg);
		}
		for (TermCell &cell : s->scroll) {
			if (cell.fg == static_cast<uint32_t>(oldFg)) cell.fg = static_cast<uint32_t>(gDefaultFg);
			if (cell.bg == static_cast<uint32_t>(oldBg)) cell.bg = static_cast<uint32_t>(gDefaultBg);
		}
	}
	if (hwndTerm != nullptr) InvalidateRect(hwndTerm, nullptr, TRUE);
}

void TerminalRefreshTheme() noexcept {
	TermApplyThemeColors();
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

	TermApplyThemeColors();

	TermUpdateFont();

	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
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

void TerminalOnWorkspaceChanged() noexcept {
	if (hwndTerm == nullptr) return;
	TermDestroyAll();
	gSelActive = false;
	gSelDragging = false;
	gSelSessionId = 0;
	TermFindClear();
	TermMakeTab();
	if (hwndTerm != nullptr) InvalidateRect(hwndTerm, nullptr, TRUE);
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
	WCHAR cmd[600];
	TerminalMakeWslShell(lpszDistro, cmd, COUNTOF(cmd));
	TermMakeTabEx(cmd, nullptr);
}

void TerminalNewLocalTab() noexcept {
	if (hwndTerm == nullptr) return;
	const LPCWSTR lpszShell = TerminalGetShell();
	TermMakeTabEx(TermIsWslShell(lpszShell) ? L"cmd.exe" : lpszShell, nullptr);
}

bool TerminalWslDefaultDistroName(LPWSTR pszName, int cchName) noexcept {
	if (pszName == nullptr || cchName <= 0) return false;
	pszName[0] = L'\0';
	const LPCWSTR distro = TermWslDefaultDistro();
	if (distro[0] == L'\0') return false;
	lstrcpynW(pszName, distro, cchName);
	return true;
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

bool TerminalCurrentWslDistroName(LPWSTR pszName, int cchName) noexcept {
	if (pszName == nullptr || cchName <= 0) return false;
	pszName[0] = L'\0';
	const LPCWSTR shell = TerminalGetShell();
	if (!TermIsWslShell(shell)) return false;
	WCHAR distro[128];
	distro[0] = L'\0';
	if (!TermWslDistroFromCmd(shell, distro, COUNTOF(distro)) || distro[0] == L'\0') {
		lstrcpynW(distro, TermWslDefaultDistro(), COUNTOF(distro));
	}
	if (distro[0] == L'\0') return false;
	lstrcpynW(pszName, distro, cchName);
	return true;
}

bool TerminalShellFromEnvLabel(LPCWSTR pszLabel, LPWSTR pszShell, int cchShell) noexcept {
	if (pszLabel == nullptr || *pszLabel == L'\0' || pszShell == nullptr || cchShell <= 0) return false;
	pszShell[0] = L'\0';
	const int distroCount = TerminalWslDistroCount();
	for (int i = 0; i < distroCount; i++) {
		WCHAR name[128];
		if (TerminalWslDistroName(i, name, COUNTOF(name)) && _wcsicmp(name, pszLabel) == 0) {
			TerminalMakeWslShell(name, pszShell, cchShell);
			return true;
		}
	}
	if (_wcsicmp(pszLabel, L"pwsh") == 0) {
		lstrcpynW(pszShell, L"pwsh.exe", cchShell);
		return true;
	}
	if (_wcsicmp(pszLabel, L"powershell") == 0) {
		lstrcpynW(pszShell, L"powershell.exe", cchShell);
		return true;
	}
	if (_wcsicmp(pszLabel, L"cmd") == 0) {
		lstrcpynW(pszShell, L"cmd.exe", cchShell);
		return true;
	}
	return false;
}

void TerminalShortEnvLabel(LPWSTR pszLabel, int cchLabel) noexcept {
	if (pszLabel == nullptr || cchLabel <= 0) return;
	pszLabel[0] = L'\0';
	if (RemoteIsPath(WorkspaceGetFolder())) {
		// "ssh:<name>" like the "wsl:u20" env tags of the recent list
		LPCWSTR env = WorkspaceCurrentSshEnv();
		if (env != nullptr && *env != L'\0') {
			WCHAR tag[128];
			wsprintfW(tag, L"ssh:%.48s", env);
			lstrcpynW(pszLabel, tag, cchLabel);
		} else {
			lstrcpynW(pszLabel, L"ssh", cchLabel);
		}
		return;
	}
	if (TerminalIsWslEnvironment()) {
		WCHAR distro[128];
		if (TerminalCurrentWslDistroName(distro, COUNTOF(distro)) && distro[0] != L'\0') {
			lstrcpynW(pszLabel, distro, cchLabel);
		} else {
			lstrcpynW(pszLabel, L"wsl", cchLabel);
		}
		return;
	}
	const LPCWSTR shell = TerminalGetShell();
	WCHAR base[64];
	TermShellBaseName(shell, base, COUNTOF(base));
	if (base[0] == L'\0') {
		lstrcpynW(pszLabel, L"cmd", cchLabel);
		return;
	}
	if (_wcsicmp(base, L"cmd") == 0) lstrcpynW(pszLabel, L"cmd", cchLabel);
	else if (_wcsicmp(base, L"powershell") == 0) lstrcpynW(pszLabel, L"powershell", cchLabel);
	else if (_wcsicmp(base, L"pwsh") == 0) lstrcpynW(pszLabel, L"pwsh", cchLabel);
	else lstrcpynW(pszLabel, base, cchLabel);
}
void TerminalEnvLabel(LPWSTR pszLabel, int cchLabel) noexcept {
	if (pszLabel == nullptr || cchLabel <= 0) return;
	pszLabel[0] = L'\0';
	if (RemoteIsPath(WorkspaceGetFolder())) {
		LPCWSTR env = WorkspaceCurrentSshEnv();
		if (env != nullptr && *env != L'\0') {
			wsprintfW(pszLabel, L"SSH: %.24s", env);
			return;
		}
		RemoteTarget target;
		if (RemoteParseUri(WorkspaceGetFolder(), target)) {
			const std::wstring name = target.user.empty() ? target.host : (target.user + L"@" + target.host);
			wsprintfW(pszLabel, L"SSH: %.32s", name.c_str());
			return;
		}
	}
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

	return true;
}
