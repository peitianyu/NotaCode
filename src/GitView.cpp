// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// GitView.cpp - Git graph + working-tree diff review window
//
//  - runs git.exe (CreateProcessW + pipe, no console window) against the
//    workspace repository: rev-parse / log / status / show / diff
//  - left pane: commit graph (colored lanes, refs badges, subject, date);
//    row 0 is the working tree entry (uncommitted changes)
//  - right pane: selected commit details (or changed-file status for the
//    working tree) on top, colorized unified diff below
//  - doubles as the agent-edit review view: agent file changes show up as
//    working-tree changes; the window refreshes on agent edits
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include "config.h"
#include "Helpers.h"
#include "UiDraw.h"
#include "NotaUtil.h"
#include "DarkMode.h"
#include "UiTheme.h"
#include "Workspace.h"
#include "GitView.h"

extern HWND hwndMain;
// Tabs.h -> Edit.h pulls in Scintilla; only this one query is needed here.
LPCWSTR TabBridgeCurrentFile() noexcept;

namespace {

//----------------------------------------------------------------------
// small helpers
//----------------------------------------------------------------------

const WCHAR *const kGitClass = L"NP4GitView";



std::vector<std::wstring> Split(const std::wstring &s, WCHAR sep) noexcept {
	std::vector<std::wstring> out;
	size_t start = 0;
	for (;;) {
		const size_t pos = s.find(sep, start);
		if (pos == std::wstring::npos) {
			out.push_back(s.substr(start));
			break;
		}
		out.push_back(s.substr(start, pos - start));
		start = pos + 1;
	}
	return out;
}

//----------------------------------------------------------------------
// git.exe runner
//----------------------------------------------------------------------

std::wstring g_gitExe;
bool g_gitLookedUp = false;

const std::wstring &FindGitExe() noexcept {
	if (g_gitLookedUp) return g_gitExe;
	g_gitLookedUp = true;
	WCHAR buf[MAX_PATH];
	if (SearchPathW(nullptr, L"git.exe", nullptr, COUNTOF(buf), buf, nullptr) == 0) {
		WCHAR pf[MAX_PATH];
		if (GetEnvironmentVariableW(L"ProgramFiles", pf, COUNTOF(pf)) != 0) {
			PathCombineW(buf, pf, L"Git\\cmd\\git.exe");
			if (GetFileAttributesW(buf) == INVALID_FILE_ATTRIBUTES) {
				PathCombineW(buf, pf, L"Git\\bin\\git.exe");
			}
			if (GetFileAttributesW(buf) != INVALID_FILE_ATTRIBUTES) {
				g_gitExe = buf;
				return g_gitExe;
			}
		}
		WCHAR local[MAX_PATH];
		if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, COUNTOF(local)) != 0) {
			PathCombineW(buf, local, L"Programs\\Git\\cmd\\git.exe");
			if (GetFileAttributesW(buf) != INVALID_FILE_ATTRIBUTES) {
				g_gitExe = buf;
				return g_gitExe;
			}
		}
		return g_gitExe;
	}
	g_gitExe = buf;
	return g_gitExe;
}

// A WSL workspace is a \\\\wsl.localhost\\<distro>\\... UNC path on the Windows side,
// but git runs inside the distribution with the Linux path as working directory.
// g_repoRoot comes back from git as /home/..., so an absolute Linux path also
// counts as WSL when the workspace is a WSL UNC path.
bool GitWslContext(const std::wstring &cwd, std::wstring &distro, std::wstring &linuxCwd) noexcept {
	if (cwd.empty()) return false;
	WCHAR d[128] = L"", l[1024] = L"";
	if (WslUncSplitPath(cwd.c_str(), d, COUNTOF(d), l, COUNTOF(l))) {
		distro = d;
		linuxCwd = l;
		return true;
	}
	if (cwd[0] != L'/') return false;
	LPCWSTR ws = WorkspaceGetFolder();
	if (ws == nullptr || !WslUncSplitPath(ws, d, COUNTOF(d), nullptr, 0)) return false;
	distro = d;
	linuxCwd = cwd;
	return true;
}

// Runs `git <args>` in `cwd`, returning stdout+stderr as UTF-8 text.
std::string RunGit(const std::wstring &args, const std::wstring &cwd, bool *okOut = nullptr) noexcept {
	if (okOut != nullptr) *okOut = false;
	std::wstring distro, linuxCwd;
	const bool bWsl = GitWslContext(cwd, distro, linuxCwd);
	std::wstring cmdline;
	if (bWsl) {
		const std::wstring &wslExe = FindWslExe();
		if (wslExe.empty()) return std::string();
		cmdline = L"\"" + wslExe + L"\" -d " + QuoteProcessArg(distro)
			+ L" --cd " + QuoteProcessArg(linuxCwd)
			+ L" -- git -c core.quotepath=false -c i18n.logOutputEncoding=UTF-8 --no-pager " + args;
	} else {
		const std::wstring &exe = FindGitExe();
		if (exe.empty()) return std::string();
		cmdline = L"\"" + exe + L"\" -c core.quotepath=false -c i18n.logOutputEncoding=UTF-8 --no-pager " + args;
	}
	std::string output;
	DWORD exitCode = 1;
	const LPCWSTR lpCwd = (!bWsl && !cwd.empty()) ? cwd.c_str() : nullptr;
	if (!RunProcessCapture(cmdline.c_str(), lpCwd, true, 30000, 16u << 20, output, exitCode)) {
		return std::string();
	}
	if (okOut != nullptr) *okOut = (exitCode == 0);
	return output;
}

std::wstring RunGitW(const std::wstring &args, const std::wstring &cwd, bool *okOut = nullptr) noexcept {
	return Utf8ToWide(RunGit(args, cwd, okOut));
}

//----------------------------------------------------------------------
// repository data
//----------------------------------------------------------------------

struct GitCommit {
	std::wstring hash;
	std::vector<std::wstring> parents;
	std::wstring author;
	std::wstring committer;
	long long time = 0;
	std::wstring refs;
	std::wstring subject;
	int lane = 0;
	int color = 0;
	std::vector<int> passLanes;		// lanes continuing vertically through this row
	std::vector<int> parentLanes;	// target lane of each parent edge
	std::vector<int> parentColors;
};

struct StatusEntry {
	WCHAR x = L' ';
	WCHAR y = L' ';
	std::wstring path;
};

// One changed file of the selected commit / working tree (right pane list).
struct GitFile {
	std::wstring path;
	std::wstring status;	// "M", "A", "D", "R", "C", "??"
	int adds = -1;
	int dels = -1;
};

enum RLineStyle {
	RL_TITLE = 0,
	RL_SUBJECT,
	RL_META,
	RL_BODY,
	RL_STATUS_MOD,
	RL_STATUS_ADD,
	RL_STATUS_DEL,
	RL_STATUS_OTHER,
};

struct RLine {
	std::wstring text;
	int style = RL_BODY;
};

enum DiffLineStyle {
	DL_CTX = 0,
	DL_ADD,
	DL_DEL,
	DL_HUNK,
	DL_META,
	DL_FILEHDR,
};

struct DiffLine {
	std::wstring text;
	int style = DL_CTX;
};

HWND g_hwnd = nullptr;
HWND g_sbLeft = nullptr;
HWND g_sbHead = nullptr;
HWND g_sbRight = nullptr;
bool g_visible = false;

std::wstring g_repoRoot;

// Windows path of a repository-relative file; WSL repositories live under a
// \\wsl.localhost\ UNC path while git reports their POSIX root.
std::wstring GitFilePath(const std::wstring &rel) noexcept {
	if (!g_repoRoot.empty() && g_repoRoot[0] == L'/') {
		std::wstring posix = g_repoRoot;
		if (posix.back() != L'/') posix += L'/';
		for (WCHAR ch : rel) {
			posix += (ch == L'\\') ? L'/' : ch;
		}
		WCHAR d[128] = L"", l[1024] = L"";
		LPCWSTR ws = WorkspaceGetFolder();
		if (ws != nullptr && WslUncSplitPath(ws, d, COUNTOF(d), l, COUNTOF(l))) {
			WCHAR win[2 * MAX_PATH];
			if (WinPathFromWslPath(posix.c_str(), d, win, COUNTOF(win))) {
				return win;
			}
		}
	}
	std::wstring full = g_repoRoot + L"\\";
	full += rel;
	for (WCHAR &ch : full) {
		if (ch == L'/') ch = L'\\';
	}
	return full;
}

// History scope: when g_filterPath is non-empty the graph only lists commits
// touching that repository-relative path (file history). g_repoDir replaces
// the workspace folder as the repository to inspect, and g_requiredHash is a
// commit the loaded graph must contain (line history).
std::wstring g_filterPath;
std::wstring g_repoDir;
std::wstring g_requiredHash;

std::wstring g_branch;
std::wstring g_error;		// non-empty: show centered message
std::vector<GitCommit> g_commits;
std::vector<StatusEntry> g_status;
int g_maxLane = 0;
int g_leftW = 0;

// selection: row 0 = working tree, row i+1 = commits[i]
int g_selRow = 0;
std::wstring g_selHash;		// commit hash when a commit row is selected

std::vector<RLine> g_headLines;		// wrapped details lines (UI font)
std::vector<DiffLine> g_diffLines;	// diff lines of the selected file (mono font)
std::vector<GitFile> g_files;		// changed files of the selection
int g_selFile = -1;					// selected file index (-1 = none, diff hidden)
int g_lineFocus = 0;				// new-side line to jump to in the diff (0 = none)

int g_leftScroll = 0;
int g_headScroll = 0;
int g_rightScroll = 0;
int g_splitX = 0;
int g_listTop = 0;
int g_headH = 0;
int g_diffTop = 0;
int g_diffH = 0;
bool g_draggingSplit = false;
int g_dragOffset = 0;

// layout rects (client coords)
RECT g_rcRefresh = { 0, 0, 0, 0 };
RECT g_rcClearFilter = { 0, 0, 0, 0 };
RECT g_rcLeftList = { 0, 0, 0, 0 };
RECT g_rcRightHead = { 0, 0, 0, 0 };
RECT g_rcRightDiff = { 0, 0, 0, 0 };

//----------------------------------------------------------------------
// fonts / palette
//----------------------------------------------------------------------

struct GitFonts {
	UINT dpi = 0;
	UINT gen = 0;
	HFONT ui = nullptr;
	HFONT bold = nullptr;
	HFONT smallFont = nullptr;
	HFONT mono = nullptr;
	HFONT monoBold = nullptr;
	int hUI = 14, hSmall = 12, hMono = 13;
};

GitFonts g_fonts;
HDC g_measureDC = nullptr;


void DestroyFonts() noexcept {
	g_fonts = GitFonts();
}

void EnsureFonts() noexcept {
	const UINT gen = UiTheme_FontRevision();
	if (g_fonts.ui != nullptr && g_fonts.dpi == g_uCurrentDPI && g_fonts.gen == gen) return;
	DestroyFonts();
	if (g_measureDC == nullptr) g_measureDC = CreateCompatibleDC(nullptr);
	g_fonts.ui = UiTheme_Font(UiFont_Body);
	g_fonts.bold = UiTheme_Font(UiFont_BodyBold);
	g_fonts.smallFont = UiTheme_Font(UiFont_Small);
	g_fonts.mono = UiTheme_Font(UiFont_Mono);
	g_fonts.monoBold = UiTheme_Font(UiFont_MonoBold);
	g_fonts.dpi = g_uCurrentDPI;
	g_fonts.gen = gen;
	g_fonts.hUI = MeasureFontHeight(g_measureDC, g_fonts.ui);
	g_fonts.hSmall = MeasureFontHeight(g_measureDC, g_fonts.smallFont);
	g_fonts.hMono = MeasureFontHeight(g_measureDC, g_fonts.mono);
}

struct Palette {
	COLORREF bg, panel, head, border, text, muted, accent, accentText, selection, hover;
	COLORREF add, del, hunk, addBg, delBg, badgeBg, badgeText;
	COLORREF lanes[10];
};

Palette GetPalette() noexcept {
	const UiColors &c = UiTheme_Colors();
	const UiGitColors &g = UiTheme_GitColors();
	Palette p = {};
	p.bg = c.surface;
	p.panel = c.window;
	p.head = c.elevated;
	p.border = c.border;
	p.text = c.text;
	p.muted = c.textMuted;
	p.accent = c.accent;
	p.accentText = c.accentFg;
	p.selection = UiTheme_Blend(c.surface, c.accent, 26);
	p.hover = c.hover;
	p.add = g.added;
	p.del = g.deleted;
	p.hunk = g.header;
	p.addBg = UiTheme_Blend(c.surface, g.added, 20);
	p.delBg = UiTheme_Blend(c.surface, g.deleted, 20);
	p.badgeBg = UiTheme_Blend(c.surface, c.accent, 24);
	p.badgeText = c.accent;
	for (int i = 0; i < 10; ++i) p.lanes[i] = g.lane[i % 8];
	return p;
}

//----------------------------------------------------------------------
// data loading
//----------------------------------------------------------------------

std::wstring FindStartDir() noexcept {
	LPCWSTR ws = WorkspaceGetFolder();
	if (ws != nullptr && *ws != L'\0' && GetFileAttributesW(ws) != INVALID_FILE_ATTRIBUTES) {
		return ws;
	}
	LPCWSTR cur = TabBridgeCurrentFile();
	if (cur != nullptr && *cur != L'\0') {
		const std::wstring dir = DirNameOf(std::wstring(cur));
		if (!dir.empty()) return dir;
	}
	WCHAR cwd[MAX_PATH];
	if (GetCurrentDirectoryW(COUNTOF(cwd), cwd) != 0) return cwd;
	return std::wstring();
}

void BuildGraph() noexcept {
	const size_t n = g_commits.size();
	if (n == 0) {
		g_maxLane = 0;
		return;
	}
	// hash set of commits present in the list (parents outside are ignored)
	std::vector<const std::wstring *> known;
	known.reserve(n);
	for (const GitCommit &c : g_commits) known.push_back(&c.hash);
	auto isKnown = [&](const std::wstring &h) {
		for (const std::wstring *k : known) {
			if (*k == h) return true;
		}
		return false;
	};

	std::vector<std::wstring> laneHead;
	std::vector<int> laneColor;
	int nextColor = 0;
	auto allocColor = [&]() {
		const int c = nextColor % 10;
		++nextColor;
		return c;
	};

	int maxLane = 0;
	for (size_t i = 0; i < n; ++i) {
		GitCommit &c = g_commits[i];
		std::vector<std::wstring> parents;
		for (const std::wstring &p : c.parents) {
			if (isKnown(p)) parents.push_back(p);
		}

		int lane = -1;
		for (size_t l = 0; l < laneHead.size(); ++l) {
			if (laneHead[l] == c.hash) {
				lane = static_cast<int>(l);
				break;
			}
		}
		if (lane < 0) {
			for (size_t l = 0; l < laneHead.size(); ++l) {
				if (laneHead[l].empty()) {
					lane = static_cast<int>(l);
					break;
				}
			}
			if (lane < 0) {
				lane = static_cast<int>(laneHead.size());
				laneHead.emplace_back();
				laneColor.push_back(allocColor());
			} else {
				laneColor[static_cast<size_t>(lane)] = allocColor();
			}
		}
		if (laneColor.size() < laneHead.size()) laneColor.resize(laneHead.size(), 0);
		c.lane = lane;
		c.color = laneColor[static_cast<size_t>(lane)];

		// lanes that continue through this row
		c.passLanes.clear();
		for (size_t l = 0; l < laneHead.size(); ++l) {
			if (static_cast<int>(l) != lane && !laneHead[l].empty()) {
				c.passLanes.push_back(static_cast<int>(l));
			}
		}

		// place parents: first parent reuses own lane unless another lane already awaits it
		laneHead[static_cast<size_t>(lane)].clear();
		c.parentLanes.clear();
		c.parentColors.clear();
		for (size_t k = 0; k < parents.size(); ++k) {
			const std::wstring &p = parents[k];
			int target = -1;
			for (size_t l = 0; l < laneHead.size(); ++l) {
				if (laneHead[l] == p) {
					target = static_cast<int>(l);
					break;
				}
			}
			if (target < 0) {
				if (k == 0) {
					target = lane;
					laneHead[static_cast<size_t>(target)] = p;
				} else {
					for (size_t l = 0; l < laneHead.size(); ++l) {
						if (laneHead[l].empty()) {
							target = static_cast<int>(l);
							break;
						}
					}
					if (target < 0) {
						target = static_cast<int>(laneHead.size());
						laneHead.emplace_back();
						laneColor.push_back(allocColor());
					} else {
						laneColor[static_cast<size_t>(target)] = allocColor();
					}
					laneHead[static_cast<size_t>(target)] = p;
				}
			}
			c.parentLanes.push_back(target);
			c.parentColors.push_back(laneColor[static_cast<size_t>(target)]);
			maxLane = std::max(maxLane, target);
		}
		maxLane = std::max(maxLane, lane);
	}
	g_maxLane = std::min(maxLane + 1, 14);
}

void ClassifyDiffLine(const std::wstring &line, int &style) noexcept {
	if (line.rfind(L"diff --git", 0) == 0 || line.rfind(L"index ", 0) == 0
		|| line.rfind(L"new file", 0) == 0 || line.rfind(L"deleted file", 0) == 0
		|| line.rfind(L"old mode", 0) == 0 || line.rfind(L"new mode", 0) == 0
		|| line.rfind(L"similarity index", 0) == 0 || line.rfind(L"rename ", 0) == 0
		|| line.rfind(L"Binary files", 0) == 0) {
		style = DL_META;
	} else if (line.rfind(L"@@", 0) == 0) {
		style = DL_HUNK;
	} else if (line.rfind(L"+++", 0) == 0 || line.rfind(L"---", 0) == 0) {
		style = DL_FILEHDR;
	} else if (!line.empty() && line[0] == L'+') {
		style = DL_ADD;
	} else if (!line.empty() && line[0] == L'-') {
		style = DL_DEL;
	} else {
		style = DL_CTX;
	}
}

void AppendDiffLines(const std::wstring &diffText) noexcept {
	static const size_t kMaxLines = 20000;
	size_t start = 0;
	while (start <= diffText.size()) {
		size_t end = diffText.find(L'\n', start);
		if (end == std::wstring::npos) end = diffText.size();
		std::wstring line = diffText.substr(start, end - start);
		if (!line.empty() && line.back() == L'\r') line.pop_back();
		if (!line.empty() || end < diffText.size()) {
			DiffLine dl;
			dl.text = std::move(line);
			ClassifyDiffLine(dl.text, dl.style);
			g_diffLines.push_back(std::move(dl));
		}
		if (g_diffLines.size() >= kMaxLines) {
			DiffLine more;
			more.text = U(L"[... diff truncated ...]", L"[... 差异过长，已截断 ...]");
			more.style = DL_META;
			g_diffLines.push_back(std::move(more));
			break;
		}
		if (end == diffText.size()) break;
		start = end + 1;
	}
}

void AppendUntrackedDiff(const std::wstring &rel) noexcept {
	// only synthesize for small text files
	const std::wstring full = GitFilePath(rel);
	HANDLE h = CreateFileW(full.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) return;
	LARGE_INTEGER size;
	size.QuadPart = 0;
	GetFileSizeEx(h, &size);
	if (size.QuadPart <= 0 || size.QuadPart > (256 * 1024)) {
		CloseHandle(h);
		return;
	}
	std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
	DWORD got = 0;
	const BOOL ok = ReadFile(h, &bytes[0], static_cast<DWORD>(bytes.size()), &got, nullptr);
	CloseHandle(h);
	if (!ok || got == 0) return;
	bytes.resize(got);
	if (memchr(bytes.data(), '\0', bytes.size()) != nullptr) return;	// binary
	std::wstring text = Utf8ToWide(bytes);

	auto addLine = [&](const std::wstring &t, int style) {
		DiffLine dl;
		dl.text = t;
		dl.style = style;
		g_diffLines.push_back(std::move(dl));
	};
	std::wstring quoted = rel;
	for (WCHAR &ch : quoted) {
		if (ch == L'\\') ch = L'/';
	}
	addLine(L"diff --git a/" + quoted + L" b/" + quoted, DL_META);
	addLine(L"new file mode 100644", DL_META);
	addLine(L"--- /dev/null", DL_FILEHDR);
	addLine(L"+++ b/" + quoted, DL_FILEHDR);
	const size_t lineCount = static_cast<size_t>(std::count(text.begin(), text.end(), L'\n'))
		+ ((!text.empty() && text.back() != L'\n') ? 1 : 0);
	WCHAR hunk[64];
	swprintf_s(hunk, COUNTOF(hunk), L"@@ -0,0 +1,%zu @@", lineCount);
	addLine(hunk, DL_HUNK);
	for (const std::wstring &line : Split(text, L'\n')) {
		std::wstring t = line;
		if (!t.empty() && t.back() == L'\r') t.pop_back();
		addLine(L"+" + t, DL_ADD);
	}
}

int WrapHeadText(const std::wstring &text, int style, int maxW, std::vector<RLine> &out) noexcept {
	if (text.empty()) return 0;
	HFONT font = (style == RL_TITLE || style == RL_SUBJECT) ? g_fonts.bold : g_fonts.ui;
	const HGDIOBJ old = SelectObject(g_measureDC, font);
	int added = 0;

	std::wstring line;
	for (size_t i = 0; i < text.size(); ++i) {
		const WCHAR ch = text[i] == L'\t' ? L' ' : text[i];
		if (ch == L'\n') {
			RLine rl;
			rl.text = line;
			rl.style = style;
			out.push_back(std::move(rl));
			line.clear();
			++added;
			continue;
		}
		std::wstring cand = line;
		cand.push_back(ch);
		SIZE sz;
		GetTextExtentPoint32W(g_measureDC, cand.c_str(), static_cast<int>(cand.size()), &sz);
		if (sz.cx > maxW && !line.empty()) {
			// wrap at last space when possible
			const size_t sp = line.rfind(L' ');
			if (sp != std::wstring::npos && sp > 0) {
				RLine rl;
				rl.text = line.substr(0, sp);
				rl.style = style;
				out.push_back(std::move(rl));
				line = line.substr(sp + 1);
				line.push_back(ch);
				++added;
				continue;
			}
			RLine rl;
			rl.text = line;
			rl.style = style;
			out.push_back(std::move(rl));
			line.clear();
			line.push_back(ch);
			++added;
			continue;
		}
		line.push_back(ch);
	}
	if (!line.empty()) {
		RLine rl;
		rl.text = line;
		rl.style = style;
		out.push_back(std::move(rl));
		++added;
	}
	SelectObject(g_measureDC, old);
	return added;
}

int HeadTextWidth() noexcept {
	EnsureFonts();
	RECT rc;
	GetClientRect(g_hwnd, &rc);
	const int rightW = rc.right - g_splitX;
	return std::max(rightW - NcScale(28), NcScale(80));
}

// raw (unwrapped) head text is kept here between layout passes
std::vector<RLine> g_headRaw;

void RewrapHead() noexcept {
	if (g_hwnd == nullptr) return;
	EnsureFonts();
	const int maxW = HeadTextWidth();
	g_headLines.clear();
	for (const RLine &rl : g_headRaw) {
		if (rl.text.empty()) {
			g_headLines.push_back(rl);
			continue;
		}
		WrapHeadText(rl.text, rl.style, maxW, g_headLines);
	}
}

std::wstring NormalizeGitPath(const std::wstring &path) noexcept {
	std::wstring p;
	p.reserve(path.size());
	for (WCHAR ch : path) p.push_back(ch == L'\\' ? L'/' : ch);
	return p;
}

std::wstring QuoteGitPath(const std::wstring &path) noexcept {
	std::wstring q = L"\"";
	for (WCHAR ch : path) {
		if (ch == L'"') q.push_back(L'\\');
		q.push_back(ch);
	}
	q.push_back(L'"');
	return q;
}

// Repository-relative path of `file` given the repository root reported by git.
// WSL repositories report a POSIX root while the file is a \\wsl.localhost UNC
// path; elsewhere both sides are normalized to forward slashes before the root
// prefix is stripped. Falls back to the normalized absolute path, which git
// accepts as long as the file lies inside the repository.
std::wstring RepoRelativePath(const std::wstring &file, const std::wstring &root) noexcept {
	if (!root.empty() && root[0] == L'/') {
		WCHAR fd[128] = L"", fl[1024] = L"";
		if (WslUncSplitPath(file.c_str(), fd, COUNTOF(fd), fl, COUNTOF(fl))) {
			std::wstring prefix = root;
			while (prefix.size() > 1 && prefix.back() == L'/') prefix.pop_back();
			const size_t flLen = wcslen(fl);
			if (flLen > prefix.size() && wcsncmp(fl, prefix.c_str(), prefix.size()) == 0 && fl[prefix.size()] == L'/') {
				return fl + prefix.size() + 1;
			}
			return fl;
		}
	}
	const std::wstring f = NormalizeGitPath(file);
	std::wstring r = NormalizeGitPath(root);
	while (r.size() > 1 && r.back() == L'/') r.pop_back();
	if (f.size() > r.size() + 1 && _wcsnicmp(f.c_str(), r.c_str(), r.size()) == 0 && f[r.size()] == L'/') {
		return f.substr(r.size() + 1);
	}
	return f;
}

// Resolves the repository containing `file` and the file's path inside it.
bool ResolveFileRepo(const std::wstring &file, std::wstring &root, std::wstring &rel) noexcept {
	const std::wstring fileDir = DirNameOf(file);
	bool ok = false;
	if (!fileDir.empty() && GetFileAttributesW(fileDir.c_str()) != INVALID_FILE_ATTRIBUTES) {
		root = Trim(RunGitW(L"rev-parse --show-toplevel", fileDir, &ok));
	}
	if (!ok || root.empty()) {
		root = Trim(RunGitW(L"rev-parse --show-toplevel", FindStartDir(), &ok));
	}
	if (!ok || root.empty()) return false;
	rel = RepoRelativePath(file, root);
	return !rel.empty();
}

int FileIndexByPath(const std::wstring &path) noexcept {
	for (size_t i = 0; i < g_files.size(); ++i) {
		if (g_files[i].path == path) return static_cast<int>(i);
	}
	return -1;
}

// numstat prints renames as "old => new" or "dir/{old => new}/file".
std::wstring NumstatPath(const std::wstring &raw) noexcept {
	const size_t arrow = raw.find(L" => ");
	if (arrow == std::wstring::npos) return raw;
	const size_t brace = raw.find(L'{');
	if (brace != std::wstring::npos && brace < arrow) {
		const size_t close = raw.find(L'}', arrow);
		if (close != std::wstring::npos) {
			std::wstring inner = raw.substr(arrow + 4, close - arrow - 4);
			std::wstring left = Trim(raw.substr(0, brace));
			std::wstring right = raw.substr(close + 1);
			return left + inner + right;
		}
	}
	return raw.substr(arrow + 4);
}

void FillNumstat(const std::wstring &text) noexcept {
	for (const std::wstring &raw : Split(text, L'\n')) {
		std::wstring line = raw;
		if (!line.empty() && line.back() == L'\r') line.pop_back();
		if (line.empty()) continue;
		const std::vector<std::wstring> f = Split(line, L'\t');
		if (f.size() < 3) continue;
		const std::wstring path = NormalizeGitPath(NumstatPath(f.back()));
		const int idx = FileIndexByPath(path);
		if (idx < 0) continue;
		GitFile &g = g_files[static_cast<size_t>(idx)];
		g.adds = (f[0] == L"-") ? -1 : _wtoi(f[0].c_str());
		g.dels = (f[1] == L"-") ? -1 : _wtoi(f[1].c_str());
	}
}

void LoadHeadRawForWorktree() noexcept {
	g_headRaw.clear();
	RLine title;
	title.text = U(L"Working tree changes", L"工作区改动");
	title.style = RL_TITLE;
	g_headRaw.push_back(title);
	RLine branch;
	branch.text = U(L"branch: ", L"分支：")
		+ (g_branch.empty() ? U(L"(detached HEAD)", L"（游离 HEAD）") : g_branch);
	branch.style = RL_META;
	g_headRaw.push_back(branch);
}

void BuildWorktreeFiles() noexcept {
	g_files.clear();
	for (const StatusEntry &s : g_status) {
		GitFile f;
		if (s.x == L'?' && s.y == L'?') {
			f.status = L"??";
		} else {
			const WCHAR code = (s.x != L' ' && s.x != L'?') ? s.x : (s.y != L' ' ? s.y : L'M');
			f.status = std::wstring(1, code);
		}
		f.path = NormalizeGitPath(s.path);
		g_files.push_back(std::move(f));
	}
	bool ok = false;
	std::wstring num = RunGitW(L"diff --numstat HEAD -M --", g_repoRoot, &ok);
	if (!ok) {
		num = RunGitW(L"diff --numstat --cached -M --", g_repoRoot);
		num += RunGitW(L"diff --numstat -M --", g_repoRoot);
	}
	FillNumstat(num);
	// untracked files: approximate additions by counting lines
	for (GitFile &f : g_files) {
		if (f.status != L"??" || f.adds >= 0) continue;
		const std::wstring full = GitFilePath(f.path);
		HANDLE h = CreateFileW(full.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
			OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (h == INVALID_HANDLE_VALUE) continue;
		LARGE_INTEGER sz;
		sz.QuadPart = 0;
		GetFileSizeEx(h, &sz);
		if (sz.QuadPart > 0 && sz.QuadPart <= (512 * 1024)) {
			std::string buf(static_cast<size_t>(sz.QuadPart), '\0');
			DWORD got = 0;
			if (ReadFile(h, &buf[0], static_cast<DWORD>(buf.size()), &got, nullptr) && got > 0
				&& memchr(buf.data(), '\0', got) == nullptr) {
				int lines = 1;
				for (DWORD i = 0; i < got; ++i) {
					if (buf[i] == '\n') ++lines;
				}
				f.adds = lines;
				f.dels = 0;
			}
		}
		CloseHandle(h);
	}
}

void BuildCommitFiles(const GitCommit &c) noexcept {
	g_files.clear();
	// file history: let git follow the file across renames so only its own change is listed
	const bool bFileHistory = !g_filterPath.empty();
	const std::wstring scope = L" " + c.hash
		+ (bFileHistory ? (L" -- " + QuoteGitPath(g_filterPath)) : std::wstring());
	const std::wstring ns = RunGitW(
		(bFileHistory ? L"log -1 --follow --name-status --format= -M" : L"show --name-status --format= -M")
		+ scope, g_repoRoot);
	for (const std::wstring &raw : Split(ns, L'\n')) {
		std::wstring line = raw;
		if (!line.empty() && line.back() == L'\r') line.pop_back();
		if (line.empty()) continue;
		const std::vector<std::wstring> f = Split(line, L'\t');
		if (f.size() < 2 || f[0].empty()) continue;
		GitFile file;
		file.status = f[0].substr(0, 1);
		file.path = NormalizeGitPath(f.back());
		g_files.push_back(std::move(file));
		if (g_files.size() >= 500) break;
	}
	FillNumstat(RunGitW(
		(bFileHistory ? L"log -1 --follow --numstat --format= -M" : L"show --numstat --format= -M")
		+ scope, g_repoRoot));
}

// Loads the diff of the selected file (g_selFile); nothing when no file is selected.
void LoadFileDiff() noexcept {
	g_diffLines.clear();
	g_rightScroll = 0;
	if (!g_error.empty() || g_selFile < 0 || g_selFile >= static_cast<int>(g_files.size())) return;
	const GitFile &f = g_files[static_cast<size_t>(g_selFile)];
	bool ok = false;
	if (g_selRow <= 0 || g_selRow > static_cast<int>(g_commits.size())) {
		if (f.status == L"??") {
			AppendUntrackedDiff(f.path);
		} else {
			std::wstring diff = RunGitW(L"diff --no-color HEAD -M -- " + QuoteGitPath(f.path), g_repoRoot, &ok);
			if (!ok) {
				diff = RunGitW(L"diff --no-color --cached -M -- " + QuoteGitPath(f.path), g_repoRoot);
				diff += RunGitW(L"diff --no-color -M -- " + QuoteGitPath(f.path), g_repoRoot);
			}
			AppendDiffLines(diff);
		}
	} else {
		const GitCommit &c = g_commits[static_cast<size_t>(g_selRow - 1)];
		const std::wstring diff = RunGitW(
			L"show --no-color --patch --find-renames --format= -U3 " + c.hash + L" -- "
			+ QuoteGitPath(f.path), g_repoRoot);
		AppendDiffLines(diff);
	}
	if (g_diffLines.empty()) {
		DiffLine none;
		none.text = U(L"(no text difference)", L"（没有文本差异）");
		none.style = DL_META;
		g_diffLines.push_back(std::move(none));
	}
}

// Index in g_diffLines of the diff line whose new-side line number is
// `newLine` (-1 when the diff does not show that line).
int DiffIndexForNewLine(int newLine) noexcept {
	if (newLine <= 0) return -1;
	int cur = 0;
	bool inHunk = false;
	for (size_t i = 0; i < g_diffLines.size(); ++i) {
		const DiffLine &dl = g_diffLines[i];
		if (dl.style == DL_HUNK) {
			// "@@ -old,count +new,count @@": only the new-side start matters
			const size_t plus = dl.text.find(L'+');
			if (plus == std::wstring::npos) continue;
			cur = _wtoi(dl.text.c_str() + plus + 1);
			inHunk = true;
			continue;
		}
		if (!inHunk) continue;
		if (dl.style == DL_ADD || dl.style == DL_CTX) {
			if (cur == newLine) return static_cast<int>(i);
			++cur;
		}
		// DL_DEL and file headers do not advance the new-side line number
	}
	return -1;
}

// Scrolls the diff so the line `newLine` sits about a third from the top.
void FocusDiffLine(int newLine) noexcept {
	g_rightScroll = 0;
	const int idx = DiffIndexForNewLine(newLine);
	if (idx < 0) return;
	const int lineH = std::max(1, g_fonts.hMono);
	const int visible = std::max(1, g_diffH / lineH);
	g_rightScroll = std::max(0, idx * lineH - (visible / 3) * lineH);
}

void LoadDetailsForSelection() noexcept {
	g_headRaw.clear();
	g_files.clear();
	g_diffLines.clear();
	g_selFile = -1;
	g_headScroll = 0;
	g_rightScroll = 0;
	if (!g_error.empty()) {
		RewrapHead();
		return;
	}
	if (g_selRow <= 0 || g_selRow > static_cast<int>(g_commits.size())) {
		// working tree
		LoadHeadRawForWorktree();
		BuildWorktreeFiles();
		if (!g_filterPath.empty()) {
			// file history: keep only the tracked file's working-tree change
			const std::wstring target = NormalizeGitPath(g_filterPath);
			std::vector<GitFile> keep;
			for (GitFile &f : g_files) {
				if (f.path == target) keep.push_back(std::move(f));
			}
			g_files = std::move(keep);
		}
		if (g_files.empty()) {
			DiffLine none;
			none.text = U(L"(no uncommitted changes)", L"（没有未提交的改动）");
			none.style = DL_META;
			g_diffLines.push_back(std::move(none));
		}
		RewrapHead();
		return;
	}
	const GitCommit &c = g_commits[static_cast<size_t>(g_selRow - 1)];
	RLine title;
	title.text = c.subject;
	title.style = RL_TITLE;
	g_headRaw.push_back(title);
	RLine meta;
	meta.text = c.author + L"  ·  " + c.hash.substr(0, 8);
	meta.style = RL_META;
	g_headRaw.push_back(meta);
	if (!c.refs.empty()) {
		RLine refs;
		refs.text = c.refs;
		refs.style = RL_META;
		g_headRaw.push_back(refs);
	}
	bool ok = false;
	const std::wstring details = RunGitW(
		L"show -s --no-color --format=%ct%x1f%b --date=unix " + c.hash, g_repoRoot, &ok);
	if (ok && !details.empty()) {
		const std::vector<std::wstring> fields = Split(details, L'\x1f');
		if (fields.size() >= 2) {
			WCHAR dateBuf[64] = L"";
			const long long t = _wtoi64(Trim(fields[0]).c_str());
			time_t tt = static_cast<time_t>(t);
			struct tm lt;
			if (localtime_s(&lt, &tt) == 0) {
				swprintf_s(dateBuf, COUNTOF(dateBuf), L"%04d-%02d-%02d %02d:%02d",
					lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min);
			}
			RLine dateLine;
			dateLine.text = dateBuf;
			dateLine.style = RL_META;
			g_headRaw.insert(g_headRaw.begin() + 2, std::move(dateLine));
			std::wstring body = fields[1];
			while (!body.empty() && (body.back() == L'\n' || body.back() == L'\r')) body.pop_back();
			if (!Trim(body).empty()) {
				for (const std::wstring &line : Split(body, L'\n')) {
					RLine rl;
					rl.text = line;
					rl.style = RL_BODY;
					g_headRaw.push_back(std::move(rl));
				}
			}
		}
	}
	BuildCommitFiles(c);
	if (g_files.empty()) {
		DiffLine none;
		none.text = U(L"(empty commit)", L"（空提交）");
		none.style = DL_META;
		g_diffLines.push_back(std::move(none));
	}
	RewrapHead();
}

void RefreshRepo(bool keepSelection) noexcept {
	EnsureFonts();
	if (!keepSelection) {
		g_selRow = 0;
		g_selHash.clear();
	}
	g_leftScroll = 0;
	g_rightScroll = 0;
	g_commits.clear();
	g_status.clear();
	g_branch.clear();
	g_repoRoot.clear();
	g_error.clear();

	const std::wstring startDir = g_repoDir.empty() ? FindStartDir() : g_repoDir;
	std::wstring wslDistro, wslCwd;
	const bool bWsl = GitWslContext(startDir, wslDistro, wslCwd);
	if (bWsl ? FindWslExe().empty() : FindGitExe().empty()) {
		g_error = bWsl ? U(L"wsl.exe was not found on PATH.", L"未在 PATH 中找到 wsl.exe。")
			: U(L"git.exe was not found on PATH.", L"未在 PATH 中找到 git.exe。");
		LoadDetailsForSelection();
		return;
	}
	bool ok = false;
	std::wstring root = RunGitW(L"rev-parse --show-toplevel", startDir, &ok);
	root = Trim(root);
	if (!ok || root.empty()) {
		g_error = U(L"The workspace is not a Git repository.", L"当前工作区不是 Git 仓库。");
		LoadDetailsForSelection();
		return;
	}
	g_repoRoot = root;

	std::wstring branch = Trim(RunGitW(L"symbolic-ref --short HEAD", g_repoRoot));
	if (branch.empty()) {
		branch = Trim(RunGitW(L"rev-parse --abbrev-ref HEAD", g_repoRoot));
	}
	if (branch == L"HEAD") branch.clear();
	g_branch = branch;

	// commits
	auto loadLog = [&](const std::wstring &revArgs) {
		bool logOk = false;
		const std::wstring log = RunGitW(
			L"log --date-order --max-count=400 --pretty=format:%x1e%H%x1f%P%x1f%an%x1f%at%x1f%D%x1f%s%x1f%cn "
			+ revArgs, g_repoRoot, &logOk);
		if (!logOk || log.empty()) return;
		// records are separated by 0x1e; fields by 0x1f
		std::vector<GitCommit> parsed;
		for (const std::wstring &rec : Split(log, L'\x1e')) {
			std::wstring r = rec;
			while (!r.empty() && (r.front() == L'\n' || r.front() == L'\r')) r.erase(0, 1);
			if (r.empty()) continue;
			const std::vector<std::wstring> f = Split(r, L'\x1f');
			if (f.size() < 6) continue;
			GitCommit c;
			c.hash = f[0];
			for (const std::wstring &p : Split(f[1], L' ')) {
				if (!p.empty()) c.parents.push_back(p);
			}
			c.author = f[2];
			c.time = _wtoi64(f[3].c_str());
			c.refs = f[4];
			c.subject = f[5];
			if (f.size() >= 7) c.committer = f[6];
			while (!c.subject.empty() && (c.subject.back() == L'\n' || c.subject.back() == L'\r')) c.subject.pop_back();
			parsed.push_back(std::move(c));
		}
		if (!parsed.empty()) g_commits = std::move(parsed);
	};
	// file history follows renames and lists only the commits touching the path
	loadLog(g_filterPath.empty() ? L"--all" : L"--follow -- " + QuoteGitPath(g_filterPath));
	if (!g_requiredHash.empty()) {
		bool present = false;
		for (const GitCommit &c : g_commits) {
			if (c.hash == g_requiredHash) {
				present = true;
				break;
			}
		}
		if (!present) {
			// the commit predates the 400-commit window: show the history ending at it
			std::wstring rev = g_requiredHash;
			if (!g_filterPath.empty()) rev += L" --follow -- " + QuoteGitPath(g_filterPath);
			loadLog(rev);
		}
	}
	BuildGraph();

	// working tree status
	std::wstring st = RunGitW(L"status --porcelain=v1 -uall", g_repoRoot, &ok);
	if (ok && !st.empty()) {
		for (const std::wstring &raw : Split(st, L'\n')) {
			std::wstring line = raw;
			if (!line.empty() && line.back() == L'\r') line.pop_back();
			if (line.size() < 4) continue;
			StatusEntry e;
			e.x = line[0];
			e.y = line[1];
			std::wstring path = line.substr(3);
			const size_t arrow = path.rfind(L" -> ");
			if (arrow != std::wstring::npos) path = path.substr(arrow + 4);
			if (path.size() >= 2 && path.front() == L'"' && path.back() == L'"') {
				path = path.substr(1, path.size() - 2);
			}
			e.path = path;
			if (g_status.size() < 500) g_status.push_back(std::move(e));
		}
	}

	// keep the selected commit when it still exists
	g_selRow = 0;
	if (keepSelection && !g_selHash.empty()) {
		for (size_t i = 0; i < g_commits.size(); ++i) {
			if (g_commits[i].hash == g_selHash) {
				g_selRow = static_cast<int>(i) + 1;
				break;
			}
		}
	}
	LoadDetailsForSelection();
}

//----------------------------------------------------------------------
// geometry
//----------------------------------------------------------------------

int TopBarHeight() noexcept {
	return NcScale(36);
}

int RowHeight() noexcept {
	return NcScale(28);
}

int LaneWidth() noexcept {
	return NcScale(11);
}

int LeftContentHeight() noexcept {
	const int rows = 1 + static_cast<int>(g_commits.size());
	return rows * RowHeight() + NcScale(8);
}

int GraphWidth() noexcept {
	return (std::max(g_maxLane, 1) + 1) * LaneWidth();
}

int FileRowHeight() noexcept {
	return NcScale(22);
}

int DetailsBlockHeight() noexcept {
	int h = 0;
	for (const RLine &rl : g_headLines) {
		if (rl.style == RL_TITLE) h += g_fonts.hUI + NcScale(4);
		else if (rl.style == RL_META) h += g_fonts.hSmall + NcScale(1);
		else h += g_fonts.hUI;
	}
	return h;
}

int HeadHeaderHeight() noexcept {
	return g_fonts.hSmall + NcScale(8);
}

// Top of the "Changed files" header line (relative to the file-list area).
int FilesTopOffset() noexcept {
	return NcScale(8) + DetailsBlockHeight();
}

// Top of the first changed-file row: header line + its height.
int FilesRowsTop() noexcept {
	return FilesTopOffset() + HeadHeaderHeight();
}

int HeadContentHeight() noexcept {
	return FilesRowsTop() + static_cast<int>(g_files.size()) * FileRowHeight() + NcScale(8);
}

void UpdateScrollbars() noexcept;

void Layout() noexcept {
	if (g_hwnd == nullptr) return;
	RECT rc;
	GetClientRect(g_hwnd, &rc);
	const int w = rc.right;
	const int h = rc.bottom;
	const int top = TopBarHeight();
	if (g_leftW <= 0) g_leftW = std::max(NcScale(260), std::min(NcScale(560), w * 46 / 100));
	g_leftW = std::max(NcScale(180), std::min(g_leftW, std::max(NcScale(180), w - NcScale(240))));
	const int sbW = GetSystemMetrics(SM_CXVSCROLL);
	g_splitX = g_leftW;
	g_listTop = top;
	g_rcLeftList = { 0, top, g_splitX - sbW, h };
	g_rcRefresh = { w - NcScale(84), (top - NcScale(26)) / 2, w - NcScale(10), (top - NcScale(26)) / 2 + NcScale(26) };
	if (g_filterPath.empty() && g_requiredHash.empty()) {
		g_rcClearFilter = { 0, 0, 0, 0 };
	} else {
		g_rcClearFilter = { g_rcRefresh.left - NcScale(6) - NcScale(104), g_rcRefresh.top,
			g_rcRefresh.left - NcScale(6), g_rcRefresh.bottom };
	}

	const int rightX = g_splitX;
	const int rightH = std::max(0, h - top);
	g_headH = std::max(NcScale(120), std::min(rightH * 42 / 100, NcScale(340)));
	g_rcRightHead = { rightX, top, w - sbW, top + g_headH };
	g_diffTop = g_rcRightHead.bottom + 1;
	g_diffH = std::max(0, h - g_diffTop);
	g_rcRightDiff = { rightX, g_diffTop, w - sbW, h };

	SetWindowPos(g_sbLeft, nullptr, g_splitX - sbW, top, sbW, std::max(0, h - top),
		SWP_NOZORDER | SWP_NOACTIVATE);
	SetWindowPos(g_sbHead, nullptr, w - sbW, top, sbW, g_headH,
		SWP_NOZORDER | SWP_NOACTIVATE);
	SetWindowPos(g_sbRight, nullptr, w - sbW, g_diffTop, sbW, g_diffH,
		SWP_NOZORDER | SWP_NOACTIVATE);
	RewrapHead();
	UpdateScrollbars();
}

void UpdateScrollbars() noexcept {
	if (g_hwnd == nullptr) return;
	const int rowH = RowHeight();
	const int leftPage = std::max(1, static_cast<int>(g_rcLeftList.bottom - g_rcLeftList.top));
	const int leftMax = std::max(0, LeftContentHeight() - leftPage);
	g_leftScroll = std::max(0, std::min(g_leftScroll, leftMax));
	SCROLLINFO si;
	memset(&si, 0, sizeof(si));
	si.cbSize = sizeof(si);
	si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
	si.nMin = 0;
	si.nMax = LeftContentHeight();
	si.nPage = static_cast<UINT>(leftPage);
	si.nPos = g_leftScroll / std::max(1, rowH) * rowH;
	SetScrollInfo(g_sbLeft, SB_CTL, &si, TRUE);

	const int headPage = std::max(1, g_headH);
	const int headMax = std::max(0, HeadContentHeight() - headPage);
	g_headScroll = std::max(0, std::min(g_headScroll, headMax));
	si.nMin = 0;
	si.nMax = HeadContentHeight();
	si.nPage = static_cast<UINT>(headPage);
	si.nPos = g_headScroll;
	SetScrollInfo(g_sbHead, SB_CTL, &si, TRUE);

	const int lineH = g_fonts.hMono;
	const int rightPage = std::max(1, g_diffH);
	const int rightMax = std::max(0, static_cast<int>(g_diffLines.size()) * lineH - rightPage);
	g_rightScroll = std::max(0, std::min(g_rightScroll, rightMax));
	si.nMin = 0;
	si.nMax = static_cast<int>(g_diffLines.size()) * lineH;
	si.nPage = static_cast<UINT>(rightPage);
	si.nPos = g_rightScroll;
	SetScrollInfo(g_sbRight, SB_CTL, &si, TRUE);
}

void EnsureSelectionVisible() noexcept {
	if (g_selRow < 0) return;
	const int rowH = RowHeight();
	const int y = g_selRow * rowH;
	const int viewH = g_rcLeftList.bottom - g_rcLeftList.top;
	if (y < g_leftScroll) g_leftScroll = y;
	else if (y + rowH > g_leftScroll + viewH) g_leftScroll = y + rowH - viewH;
	if (g_leftScroll < 0) g_leftScroll = 0;
}

//----------------------------------------------------------------------
// painting
//----------------------------------------------------------------------


void DrawTextAt(HDC dc, HFONT font, COLORREF color, const RECT &clip, int x, int y,
	const std::wstring &text, UINT flags = 0) noexcept {
	if (text.empty()) return;
	const HGDIOBJ oldFont = SelectObject(dc, font);
	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, color);
	RECT r = clip;
	UINT f = flags | DT_TOP | DT_SINGLELINE | DT_NOPREFIX;
	if ((f & (DT_CENTER | DT_RIGHT)) == 0) {
		r.left = x;
		f |= DT_LEFT;
	}
	r.top = y;
	DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &r, f);
	SelectObject(dc, oldFont);
}

void DrawCommitGraphRow(HDC dc, const GitCommit &c, int rowTop, int rowH, int graphX, const Palette &pal) noexcept {
	const int laneW = LaneWidth();
	const int yc = rowTop + rowH / 2;
	const int yTop = rowTop;
	const int yBot = rowTop + rowH;
	auto lx = [&](int lane) { return graphX + lane * laneW + laneW / 2; };

	// pass-through lanes
	for (int lane : c.passLanes) {
		if (lane >= 14) continue;
		const HPEN pen = CreatePen(PS_SOLID, NcScale(2), pal.lanes[lane % 10]);
		const HGDIOBJ oldPen = SelectObject(dc, pen);
		MoveToEx(dc, lx(lane), yTop, nullptr);
		LineTo(dc, lx(lane), yBot);
		SelectObject(dc, oldPen);
		DeleteObject(pen);
	}
	// edges to parents
	for (size_t i = 0; i < c.parentLanes.size(); ++i) {
		const int target = c.parentLanes[i];
		if (target >= 14) continue;
		const COLORREF col = pal.lanes[c.parentColors[i] % 10];
		const HPEN pen = CreatePen(PS_SOLID, NcScale(2), col);
		const HGDIOBJ oldPen = SelectObject(dc, pen);
		const int x0 = lx(c.lane), x1 = lx(target);
		if (x1 == x0) {
			MoveToEx(dc, x0, yc, nullptr);
			LineTo(dc, x0, yBot);
		} else {
			// smooth S-curve from (x0, yc) to (x1, yBot)
			POINT pts[9];
			for (int k = 0; k <= 8; ++k) {
				const double t = k / 8.0;
				const double u = 1.0 - t;
				const double p0 = u * u * u, p1 = 3 * u * u * t, p2 = 3 * u * t * t, p3 = t * t * t;
				const double cx0 = x0, cy0 = yc;
				const double cx1 = x0, cy1 = yc + (yBot - yc) / 2.0;
				const double cx2 = x1, cy2 = yBot - (yBot - yc) / 2.0;
				const double cx3 = x1, cy3 = yBot;
				pts[k].x = static_cast<LONG>(p0 * cx0 + p1 * cx1 + p2 * cx2 + p3 * cx3);
				pts[k].y = static_cast<LONG>(p0 * cy0 + p1 * cy1 + p2 * cy2 + p3 * cy3);
			}
			Polyline(dc, pts, 9);
		}
		SelectObject(dc, oldPen);
		DeleteObject(pen);
	}
	// node
	const int r = NcScale(4);
	const COLORREF col = pal.lanes[c.color % 10];
	const HPEN pen = CreatePen(PS_SOLID, NcScale(2), col);
	const HBRUSH br = CreateSolidBrush(pal.bg);
	const HGDIOBJ oldPen = SelectObject(dc, pen);
	const HGDIOBJ oldBr = SelectObject(dc, br);
	Ellipse(dc, lx(c.lane) - r, yc - r, lx(c.lane) + r, yc + r);
	SelectObject(dc, oldBr);
	SelectObject(dc, oldPen);
	DeleteObject(br);
	DeleteObject(pen);
}

void DrawRefBadges(HDC dc, const std::wstring &refs, const RECT &clip, int &x, int y, int rowH, const Palette &pal) noexcept {
	if (refs.empty()) return;
	const HGDIOBJ oldFont = SelectObject(dc, g_fonts.smallFont);
	SetBkMode(dc, TRANSPARENT);
	for (const std::wstring &raw : Split(refs, L',')) {
		std::wstring name = Trim(raw);
		if (name.empty()) continue;
		bool isHead = false;
		if (name.rfind(L"HEAD -> ", 0) == 0) {
			name = name.substr(8);
			isHead = true;
		} else if (name == L"HEAD") {
			isHead = true;
		}
		bool isTag = false;
		if (name.rfind(L"tag: ", 0) == 0) {
			name = name.substr(5);
			isTag = true;
		}
		SIZE sz;
		GetTextExtentPoint32W(dc, name.c_str(), static_cast<int>(name.size()), &sz);
		const int pad = NcScale(5);
		const int badgeW = sz.cx + pad * 2;
		const int badgeH = g_fonts.hSmall + NcScale(2);
		if (x + badgeW > clip.right - NcScale(6)) break;
		RECT brc = { x, y + (rowH - badgeH) / 2, x + badgeW, y + (rowH + badgeH) / 2 };
		const COLORREF bg = isHead ? pal.accent : (isTag ? RGB(180, 130, 40) : pal.badgeBg);
		const COLORREF fg = isHead ? pal.accentText : (isTag ? RGB(255, 255, 255) : pal.badgeText);
		const HBRUSH br = CreateSolidBrush(bg);
		FillRect(dc, &brc, br);
		DeleteObject(br);
		SetTextColor(dc, fg);
		RECT tr = brc;
		DrawTextW(dc, name.c_str(), static_cast<int>(name.size()), &tr,
			DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
		x += badgeW + NcScale(4);
	}
	SelectObject(dc, oldFont);
}

std::wstring FormatShortDate(long long t) noexcept {
	time_t tt = static_cast<time_t>(t);
	struct tm lt;
	WCHAR buf[32] = L"";
	if (localtime_s(&lt, &tt) == 0) {
		swprintf_s(buf, COUNTOF(buf), L"%02d-%02d %02d:%02d", lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min);
	}
	return buf;
}

void Paint(HDC hdc) noexcept {
	EnsureFonts();
	RECT rc;
	GetClientRect(g_hwnd, &rc);
	const int w = rc.right;
	const int h = rc.bottom;
	const Palette pal = GetPalette();

	HDC mem = CreateCompatibleDC(hdc);
	HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
	const HGDIOBJ oldBmp = SelectObject(mem, bmp);

	UiDraw::FillRect(mem, rc, pal.bg);

	// ---- top bar ----
	const int topH = TopBarHeight();
	RECT bar = { 0, 0, w, topH };
	UiDraw::FillRect(mem, bar, pal.head);
	{
		const bool filtered = !g_filterPath.empty();
		std::wstring title = filtered ? U(L"Git History", L"Git 历史") : U(L"Git Graph", L"Git 图谱");
		RECT tr = { NcScale(10), 0, w - NcScale(100), topH };
		DrawTextAt(mem, g_fonts.bold, pal.text, tr, tr.left, (topH - g_fonts.hUI) / 2, title);
		if (!g_repoRoot.empty()) {
			std::wstring branch = g_branch.empty() ? U(L"(detached)", L"（游离）") : g_branch;
			WCHAR info[512];
			if (filtered) {
				swprintf_s(info, COUNTOF(info),
					U(L"  ·  %.300s  ·  %d commits", L"  ·  %.300s  ·  %d 个提交").c_str(),
					g_filterPath.c_str(), static_cast<int>(g_commits.size()));
			} else {
				swprintf_s(info, COUNTOF(info),
					U(L"  ·  %s  ·  %s  ·  %d commits  ·  %d changes",
					  L"  ·  %s  ·  %s  ·  %d 个提交  ·  %d 处改动").c_str(),
					PathFindFileNameW(g_repoRoot.c_str()), branch.c_str(),
					static_cast<int>(g_commits.size()), static_cast<int>(g_status.size()));
			}
			RECT ir = { NcScale(100), 0, w - NcScale(100), topH };
			DrawTextAt(mem, g_fonts.smallFont, pal.muted, ir, ir.left, (topH - g_fonts.hSmall) / 2, info,
				DT_END_ELLIPSIS);
		}
		auto drawButton = [&](const RECT &r, const std::wstring &label) {
			const HBRUSH brBtn = CreateSolidBrush(pal.panel);
			const HPEN penBtn = CreatePen(PS_SOLID, 1, pal.border);
			const HGDIOBJ oldBr = SelectObject(mem, brBtn);
			const HGDIOBJ oldPen = SelectObject(mem, penBtn);
			RoundRect(mem, r.left, r.top, r.right, r.bottom, NcScale(6), NcScale(6));
			SelectObject(mem, oldBr);
			SelectObject(mem, oldPen);
			DeleteObject(brBtn);
			DeleteObject(penBtn);
			RECT rr = r;
			DrawTextAt(mem, g_fonts.smallFont, pal.text, rr, rr.left,
				rr.top + (rr.bottom - rr.top - g_fonts.hSmall) / 2, label, DT_CENTER);
		};
		if (filtered || !g_requiredHash.empty()) drawButton(g_rcClearFilter, U(L"All commits", L"全部提交"));
		drawButton(g_rcRefresh, U(L"Refresh", L"刷新"));
	}
	{
		RECT line = { 0, topH - 1, w, topH };
		UiDraw::FillRect(mem, line, pal.border);
	}

	if (!g_error.empty()) {
		RECT r = { 0, topH, w, h };
		const HGDIOBJ oldFont = SelectObject(mem, g_fonts.ui);
		SetBkMode(mem, TRANSPARENT);
		SetTextColor(mem, pal.muted);
		DrawTextW(mem, g_error.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		SelectObject(mem, oldFont);
	} else {
		// ---- left list ----
		const int rowH = RowHeight();
		const int listH = g_rcLeftList.bottom - g_rcLeftList.top;
		const int listRight = g_rcLeftList.right;
		const int saved = SaveDC(mem);
		IntersectClipRect(mem, 0, g_rcLeftList.top, listRight, g_rcLeftList.bottom);
		const int firstRow = std::max(0, g_leftScroll / rowH);
		const int lastRow = std::min(static_cast<int>(g_commits.size()), firstRow + listH / rowH + 2);
		const int graphX = NcScale(8);
		const int textX = graphX + GraphWidth() + NcScale(6);
		const int rowEnd = lastRow;
		for (int row = firstRow; row <= rowEnd && row <= static_cast<int>(g_commits.size()); ++row) {
			const int rowTop = g_rcLeftList.top + row * rowH - g_leftScroll;
			if (rowTop + rowH < g_rcLeftList.top || rowTop > g_rcLeftList.bottom) continue;
			RECT rowRect = { 0, rowTop, listRight, rowTop + rowH };
			if (row == g_selRow) UiDraw::FillRect(mem, rowRect, pal.selection);
			if (row == 0) {
				// working tree entry
				int wtCount = static_cast<int>(g_status.size());
				if (!g_filterPath.empty()) {
					// file history: count only the tracked file's changes
					const std::wstring target = NormalizeGitPath(g_filterPath);
					wtCount = 0;
					for (const StatusEntry &s : g_status) {
						if (NormalizeGitPath(s.path) == target) ++wtCount;
					}
				}
				const int yc = rowTop + rowH / 2;
				const int r = NcScale(5);
				const COLORREF dotCol = wtCount == 0 ? pal.muted : pal.add;
				const HBRUSH br = CreateSolidBrush(dotCol);
				const HPEN pen = CreatePen(PS_NULL, 0, dotCol);
				const HGDIOBJ ob = SelectObject(mem, br);
				const HGDIOBJ op = SelectObject(mem, pen);
				Ellipse(mem, graphX + LaneWidth() / 2 - r, yc - r, graphX + LaneWidth() / 2 + r, yc + r);
				SelectObject(mem, ob);
				SelectObject(mem, op);
				DeleteObject(br);
				DeleteObject(pen);
				WCHAR label[128];
				if (wtCount == 0) {
					swprintf_s(label, COUNTOF(label), U(L"Working tree (clean)", L"工作区改动（无）").c_str());
				} else {
					swprintf_s(label, COUNTOF(label), U(L"Working tree (%d files)", L"工作区改动（%d 个文件）").c_str(),
						wtCount);
				}
				RECT tr = { textX, rowTop, listRight - NcScale(8), rowTop + rowH };
				DrawTextAt(mem, g_fonts.bold, wtCount == 0 ? pal.muted : pal.text, tr, tr.left,
					rowTop + (rowH - g_fonts.hUI) / 2, label, DT_END_ELLIPSIS);
			} else {
				const GitCommit &c = g_commits[static_cast<size_t>(row - 1)];
				DrawCommitGraphRow(mem, c, rowTop, rowH, graphX, pal);
				int x = textX;
				RECT clipRow = { textX, rowTop, listRight - NcScale(8), rowTop + rowH };
				DrawRefBadges(mem, c.refs, clipRow, x, rowTop, rowH, pal);
				std::wstring subject = c.subject;
				const int listRightEdge = listRight - NcScale(8);
				const int metaW = NcScale(150);
				const int metaLeft = std::max(x + NcScale(20), listRightEdge - metaW);
				const int authorW = (metaLeft - x > NcScale(220)) ? NcScale(110) : 0;
				const int subjectRight = std::max(x + NcScale(20), metaLeft - authorW);
				RECT sr = { x, rowTop, subjectRight, rowTop + rowH };
				DrawTextAt(mem, g_fonts.ui, pal.text, sr, x, rowTop + (rowH - g_fonts.hUI) / 2, subject,
					DT_END_ELLIPSIS);
				if (authorW > 0) {
					const std::wstring &who = c.committer.empty() ? c.author : c.committer;
					RECT ar = { subjectRight, rowTop, metaLeft, rowTop + rowH };
					DrawTextAt(mem, g_fonts.smallFont, pal.muted, ar, ar.left + NcScale(8),
						rowTop + (rowH - g_fonts.hSmall) / 2, who, DT_END_ELLIPSIS);
				}
				if (listRightEdge - metaLeft > NcScale(60)) {
					const std::wstring meta = c.hash.substr(0, 7) + L"  " + FormatShortDate(c.time);
					RECT mr = { metaLeft, rowTop, listRightEdge, rowTop + rowH };
					DrawTextAt(mem, g_fonts.smallFont, pal.muted, mr, mr.left,
						rowTop + (rowH - g_fonts.hSmall) / 2, meta, DT_RIGHT | DT_END_ELLIPSIS);
				}
			}
		}
		RestoreDC(mem, saved);

		// divider
		RECT dv = { g_splitX - 1, topH, g_splitX + 1, h };
		UiDraw::FillRect(mem, dv, pal.border);

		// ---- right: details + changed-file list ----
		{
			const int savedR = SaveDC(mem);
			IntersectClipRect(mem, g_rcRightHead.left, g_rcRightHead.top, g_rcRightHead.right, g_rcRightHead.bottom);
			int y = g_rcRightHead.top + NcScale(8) - g_headScroll;
			for (const RLine &rl : g_headLines) {
				int lh = g_fonts.hUI;
				HFONT font = g_fonts.ui;
				COLORREF color = pal.text;
				switch (rl.style) {
				case RL_TITLE: font = g_fonts.bold; lh = g_fonts.hUI + NcScale(4); color = pal.text; break;
				case RL_SUBJECT: font = g_fonts.bold; color = pal.text; break;
				case RL_META: font = g_fonts.smallFont; lh = g_fonts.hSmall + NcScale(1); color = pal.muted; break;
				case RL_BODY: color = pal.text; break;
				default: break;
				}
				RECT tr = { g_rcRightHead.left + NcScale(12), y, g_rcRightHead.right - NcScale(8), y + lh };
				DrawTextAt(mem, font, color, tr, tr.left, y, rl.text, DT_END_ELLIPSIS);
				y += lh;
			}
			// changed files: click a row to view its diff below
			y = g_rcRightHead.top - g_headScroll + FilesTopOffset();
			{
				WCHAR hdr[128];
				swprintf_s(hdr, COUNTOF(hdr),
					U(L"Changed files (%d)  ·  click to view diff",
					  L"变更文件（%d） · 点击查看差异").c_str(),
					static_cast<int>(g_files.size()));
				RECT hr = { g_rcRightHead.left + NcScale(12), y, g_rcRightHead.right - NcScale(8), y + HeadHeaderHeight() };
				DrawTextAt(mem, g_fonts.smallFont, pal.muted, hr, hr.left, y + NcScale(3), hdr, DT_END_ELLIPSIS);
				y += HeadHeaderHeight();
			}
			const int fileRowH = FileRowHeight();
			const int statsW = NcScale(78);
			for (size_t i = 0; i < g_files.size(); ++i) {
				const int rowTop = y + static_cast<int>(i) * fileRowH;
				if (rowTop + fileRowH < g_rcRightHead.top) continue;
				if (rowTop > g_rcRightHead.bottom) break;
				RECT row = { g_rcRightHead.left + NcScale(6), rowTop, g_rcRightHead.right - NcScale(4), rowTop + fileRowH };
				if (static_cast<int>(i) == g_selFile) UiDraw::FillRect(mem, row, pal.selection);
				const GitFile &f = g_files[i];
				COLORREF stCol = pal.hunk;
				if (f.status == L"A" || f.status == L"??") stCol = pal.add;
				else if (f.status == L"D") stCol = pal.del;
				else if (f.status == L"R" || f.status == L"C") stCol = pal.accent;
				RECT stR = { row.left + NcScale(4), rowTop, row.left + NcScale(26), rowTop + fileRowH };
				DrawTextAt(mem, g_fonts.bold, stCol, stR, stR.left, rowTop + (fileRowH - g_fonts.hUI) / 2, f.status, 0);
				RECT pr = { row.left + NcScale(28), rowTop, row.right - statsW, rowTop + fileRowH };
				DrawTextAt(mem, g_fonts.ui, pal.text, pr, pr.left, rowTop + (fileRowH - g_fonts.hUI) / 2, f.path,
					DT_END_ELLIPSIS);
				if (f.adds >= 0 || f.dels >= 0) {
					std::wstring st;
					if (f.adds >= 0) st += L"+" + std::to_wstring(f.adds);
					if (f.dels >= 0) {
						if (!st.empty()) st += L" ";
						st += L"-" + std::to_wstring(f.dels);
					}
					RECT sr = { row.right - statsW, rowTop, row.right - NcScale(2), rowTop + fileRowH };
					DrawTextAt(mem, g_fonts.smallFont, pal.muted, sr, 0,
						rowTop + (fileRowH - g_fonts.hSmall) / 2, st, DT_RIGHT);
				}
			}
			RestoreDC(mem, savedR);
			RECT hline = { g_splitX, g_rcRightHead.bottom, w, g_rcRightHead.bottom + 1 };
			UiDraw::FillRect(mem, hline, pal.border);
		}

		// ---- right: diff of the selected file (hidden until a file is clicked) ----
		{
			const int savedR = SaveDC(mem);
			IntersectClipRect(mem, g_rcRightDiff.left, g_rcRightDiff.top, g_rcRightDiff.right, g_rcRightDiff.bottom);
			if (g_diffLines.empty()) {
				RECT hr = g_rcRightDiff;
				const std::wstring hint = U(L"Select a file above to view its diff",
					L"点击上方文件查看差异");
				const HGDIOBJ oldFont = SelectObject(mem, g_fonts.ui);
				SetBkMode(mem, TRANSPARENT);
				SetTextColor(mem, pal.muted);
				DrawTextW(mem, hint.c_str(), -1, &hr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
				SelectObject(mem, oldFont);
			} else {
				const int lineH = g_fonts.hMono;
				const int firstLine = std::max(0, g_rightScroll / lineH);
				const int visible = g_diffH / lineH + 2;
				for (int i = firstLine; i < static_cast<int>(g_diffLines.size()) && i < firstLine + visible; ++i) {
					const DiffLine &dl = g_diffLines[static_cast<size_t>(i)];
					const int y = g_rcRightDiff.top + (i - firstLine) * lineH;
					if (y + lineH < g_rcRightDiff.top || y > g_rcRightDiff.bottom) continue;
					COLORREF color = pal.text;
					bool bg = false;
					switch (dl.style) {
					case DL_ADD: color = pal.add; bg = true; break;
					case DL_DEL: color = pal.del; bg = true; break;
					case DL_HUNK: color = pal.hunk; break;
					case DL_META: color = pal.muted; break;
					case DL_FILEHDR: color = pal.muted; break;
					default: break;
					}
					if (bg) {
						RECT br = { g_rcRightDiff.left, y, g_rcRightDiff.right, y + lineH };
						UiDraw::FillRect(mem, br, dl.style == DL_ADD ? pal.addBg : pal.delBg);
					}
					RECT tr = { g_rcRightDiff.left + NcScale(8), y, g_rcRightDiff.right - NcScale(4), y + lineH };
					DrawTextAt(mem, g_fonts.mono, color, tr, tr.left, y, dl.text, 0);
				}
			}
			RestoreDC(mem, savedR);
		}
	}

	BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
	SelectObject(mem, oldBmp);
	DeleteObject(bmp);
	DeleteDC(mem);
}

//----------------------------------------------------------------------
// selection / actions
//----------------------------------------------------------------------

void SelectRow(int row) noexcept {
	const int maxRow = static_cast<int>(g_commits.size());
	if (row < 0) row = 0;
	if (row > maxRow) row = maxRow;
	if (row == g_selRow) return;
	g_selRow = row;
	g_selHash = (row > 0) ? g_commits[static_cast<size_t>(row - 1)].hash : std::wstring();
	g_rightScroll = 0;
	LoadDetailsForSelection();
	EnsureSelectionVisible();
	Layout();
	if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
}

// pane: 0 = commit list, 1 = details/file list, 2 = diff
void ScrollBy(int pane, int delta) noexcept {
	if (pane == 0) {
		g_leftScroll = std::max(0, g_leftScroll + delta);
	} else if (pane == 1) {
		g_headScroll = std::max(0, g_headScroll + delta);
	} else {
		g_rightScroll = std::max(0, g_rightScroll + delta);
	}
	UpdateScrollbars();
	if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
}

void RefreshKeepSelection() noexcept {
	RefreshRepo(true);
	if (g_hwnd != nullptr) {
		Layout();
		InvalidateRect(g_hwnd, nullptr, FALSE);
	}
}

//----------------------------------------------------------------------
// window procedure
//----------------------------------------------------------------------

LRESULT CALLBACK GitWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	if (umsg == UiTheme_Message()) {
		EnsureFonts();
		Layout();
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}
	switch (umsg) {
	case WM_CREATE: {
		EnsureFonts();
		g_sbLeft = CreateWindowExW(0, L"SCROLLBAR", nullptr, WS_CHILD | WS_VISIBLE | SBS_VERT,
			0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(0x7B30)),
			GetModuleHandleW(nullptr), nullptr);
		g_sbHead = CreateWindowExW(0, L"SCROLLBAR", nullptr, WS_CHILD | WS_VISIBLE | SBS_VERT,
			0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(0x7B32)),
			GetModuleHandleW(nullptr), nullptr);
		g_sbRight = CreateWindowExW(0, L"SCROLLBAR", nullptr, WS_CHILD | WS_VISIBLE | SBS_VERT,
			0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(0x7B31)),
			GetModuleHandleW(nullptr), nullptr);
		DarkMode_ApplyScrollBarTheme(g_sbLeft);
		DarkMode_ApplyScrollBarTheme(g_sbHead);
		DarkMode_ApplyScrollBarTheme(g_sbRight);
		if (DarkMode_IsActive()) DarkMode_SetDarkTitleBar(hwnd, TRUE);
		Layout();
		return 0;
	}
	case WM_SIZE:
		if (wParam != SIZE_MINIMIZED) {
			Layout();
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		return 0;
	case WM_GETMINMAXINFO: {
		MINMAXINFO *mmi = reinterpret_cast<MINMAXINFO *>(lParam);
		mmi->ptMinTrackSize.x = NcScale(640);
		mmi->ptMinTrackSize.y = NcScale(400);
		return 0;
	}
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC hdc = BeginPaint(hwnd, &ps);
		if (hdc != nullptr) Paint(hdc);
		EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_THEMECHANGED:
	case WM_SETTINGCHANGE:
		DarkMode_ApplyScrollBarTheme(g_sbLeft);
		DarkMode_ApplyScrollBarTheme(g_sbHead);
		DarkMode_ApplyScrollBarTheme(g_sbRight);
		if (DarkMode_IsActive()) DarkMode_SetDarkTitleBar(hwnd, TRUE);
		DestroyFonts();
		EnsureFonts();
		Layout();
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	case WM_APP + 0x61:
		// posted by GitViewNotifyChanged() after agent edits / file changes
		RefreshKeepSelection();
		return 0;
	case WM_ACTIVATE:
		if (LOWORD(wParam) != WA_INACTIVE && g_visible) {
			RefreshKeepSelection();
		}
		return 0;
	case WM_VSCROLL: {
		HWND sb = reinterpret_cast<HWND>(lParam);
		const int pane = (sb == g_sbLeft) ? 0 : (sb == g_sbHead ? 1 : 2);
		SCROLLINFO si;
		memset(&si, 0, sizeof(si));
		si.cbSize = sizeof(si);
		si.fMask = SIF_ALL;
		GetScrollInfo(sb, SB_CTL, &si);
		const int cur = (pane == 0) ? g_leftScroll : (pane == 1 ? g_headScroll : g_rightScroll);
		const int step = (pane == 0) ? RowHeight() : (pane == 1 ? FileRowHeight() : g_fonts.hMono);
		const int page = (pane == 0) ? (g_rcLeftList.bottom - g_rcLeftList.top)
			: (pane == 1 ? g_headH : g_diffH);
		int pos = cur;
		switch (LOWORD(wParam)) {
		case SB_LINEUP: pos -= step; break;
		case SB_LINEDOWN: pos += step; break;
		case SB_PAGEUP: pos -= page; break;
		case SB_PAGEDOWN: pos += page; break;
		case SB_THUMBTRACK:
		case SB_THUMBPOSITION: pos = si.nTrackPos; break;
		case SB_TOP: pos = 0; break;
		case SB_BOTTOM: pos = si.nMax; break;
		default: break;
		}
		ScrollBy(pane, pos - cur);
		return 0;
	}
	case WM_MOUSEWHEEL: {
		POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		ScreenToClient(hwnd, &pt);
		const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
		const int lines = (delta / WHEEL_DELTA) * 3;
		int pane = 0;
		if (pt.x >= g_splitX) pane = (pt.y < g_diffTop) ? 1 : 2;
		const int step = (pane == 0) ? RowHeight() : (pane == 1 ? FileRowHeight() : g_fonts.hMono);
		ScrollBy(pane, -lines * step);
		return 0;
	}
	case WM_LBUTTONDOWN: {
		const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		SetFocus(hwnd);
		if (PtInRect(&g_rcRefresh, pt)) {
			RefreshKeepSelection();
			return 0;
		}
		if ((!g_filterPath.empty() || !g_requiredHash.empty()) && PtInRect(&g_rcClearFilter, pt)) {
			// back to the full repository graph
			g_filterPath.clear();
			g_requiredHash.clear();
			g_repoDir.clear();
			RefreshRepo(false);
			Layout();
			InvalidateRect(hwnd, nullptr, FALSE);
			return 0;
		}
		// splitter drag
		if (std::abs(pt.x - g_splitX) <= NcScale(5)) {
			g_draggingSplit = true;
			g_dragOffset = pt.x;
			SetCapture(hwnd);
			return 0;
		}
		if (pt.y >= g_rcLeftList.top && pt.x < g_rcLeftList.right && pt.y < g_rcLeftList.bottom) {
			const int row = (pt.y - g_rcLeftList.top + g_leftScroll) / RowHeight();
			if (row >= 0 && row <= static_cast<int>(g_commits.size())) {
				SelectRow(row);
			}
			return 0;
		}
		// right pane: click a changed file row to show / hide its diff
		if (pt.x >= g_splitX && pt.y >= g_rcRightHead.top && pt.y < g_rcRightHead.bottom
			&& pt.x < g_rcRightHead.right) {
			const int contentY = pt.y - g_rcRightHead.top + g_headScroll;
			const int filesTop = FilesRowsTop();
			if (contentY >= filesTop) {
				const int idx = (contentY - filesTop) / FileRowHeight();
				if (idx >= 0 && idx < static_cast<int>(g_files.size())) {
					g_selFile = (g_selFile == idx) ? -1 : idx;	// click again to hide the diff
					LoadFileDiff();
					UpdateScrollbars();
					InvalidateRect(hwnd, nullptr, FALSE);
					return 0;
				}
			}
		}
		return 0;
	}
	case WM_MOUSEMOVE:
		if (g_draggingSplit) {
			const int x = GET_X_LPARAM(lParam);
			g_leftW += x - g_dragOffset;
			g_dragOffset = x;
			Layout();
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		return 0;
	case WM_LBUTTONUP:
		if (g_draggingSplit) {
			g_draggingSplit = false;
			ReleaseCapture();
		}
		return 0;
	case WM_SETCURSOR:
		if (LOWORD(lParam) == HTCLIENT) {
			POINT pt;
			GetCursorPos(&pt);
			ScreenToClient(hwnd, &pt);
			if (std::abs(pt.x - g_splitX) <= NcScale(5)) {
				SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
				return TRUE;
			}
		}
		break;
	case WM_KEYDOWN:
		switch (wParam) {
		case VK_F5:
			RefreshKeepSelection();
			return 0;
		case VK_ESCAPE:
		case VK_F4:
			PostMessageW(hwnd, WM_CLOSE, 0, 0);
			return 0;
		case VK_UP:
			SelectRow(g_selRow - 1);
			return 0;
		case VK_DOWN:
			SelectRow(g_selRow + 1);
			return 0;
		case VK_PRIOR:
			ScrollBy(2, -std::max(g_fonts.hMono, g_diffH - g_fonts.hMono));
			return 0;
		case VK_NEXT:
			ScrollBy(2, std::max(g_fonts.hMono, g_diffH - g_fonts.hMono));
			return 0;
		default:
			break;
		}
		break;
	case WM_CLOSE:
		DestroyWindow(hwnd);
		return 0;
	case WM_DESTROY:
		if (g_measureDC != nullptr) {
			DeleteDC(g_measureDC);
			g_measureDC = nullptr;
		}
		DestroyFonts();
		g_hwnd = nullptr;
		g_sbLeft = nullptr;
		g_sbHead = nullptr;
		g_sbRight = nullptr;
		g_visible = false;
		return 0;
	default:
		break;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

bool EnsureWindow(HWND owner) noexcept {
	if (g_hwnd != nullptr) return true;
	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = GitWndProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpszClassName = kGitClass;
	RegisterClassExW(&wc);

	RECT wa = { 0, 0, 1280, 720 };
	SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
	const int w = std::min(NcScale(1080),
		std::max(NcScale(720), static_cast<int>(wa.right - wa.left) - NcScale(120)));
	const int h = std::min(NcScale(760),
		std::max(NcScale(480), static_cast<int>(wa.bottom - wa.top) - NcScale(120)));
	int x = wa.left + (wa.right - wa.left - w) / 2;
	int y = wa.top + (wa.bottom - wa.top - h) / 2;
	if (owner != nullptr && IsWindowVisible(owner)) {
		RECT ow;
		GetWindowRect(owner, &ow);
		x = (ow.left + ow.right - w) / 2;
		y = (ow.top + ow.bottom - h) / 2;
	}
	if (x < wa.left) x = wa.left;
	if (y < wa.top) y = wa.top;
	g_hwnd = CreateWindowExW(0, kGitClass, U(L"Git Graph - NotaCode", L"Git 图谱 - NotaCode").c_str(),
		WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, w, h, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
	if (g_hwnd == nullptr) return false;
	// centre owner as owner window
	if (owner != nullptr) SetWindowLongPtrW(g_hwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner));
	return true;
}

} // namespace

//----------------------------------------------------------------------
// public interface
//----------------------------------------------------------------------

// Shows the window with the current scope (g_filterPath / g_repoDir / g_requiredHash).
static void ShowGitWindow(HWND ownerMain) noexcept {
	if (!EnsureWindow(ownerMain != nullptr ? ownerMain : hwndMain)) return;
	RefreshRepo(false);
	g_selRow = 0;
	LoadDetailsForSelection();
	g_leftScroll = 0;
	g_rightScroll = 0;
	Layout();
	g_visible = true;
	SetWindowTextW(g_hwnd, g_filterPath.empty()
		? U(L"Git Graph - NotaCode", L"Git 图谱 - NotaCode").c_str()
		: U(L"Git History - NotaCode", L"Git 历史 - NotaCode").c_str());
	ShowWindow(g_hwnd, SW_SHOWNORMAL);
	SetForegroundWindow(g_hwnd);
	SetFocus(g_hwnd);
	InvalidateRect(g_hwnd, nullptr, FALSE);
}

void GitViewShow(HWND ownerMain) noexcept {
	g_filterPath.clear();
	g_repoDir.clear();
	g_requiredHash.clear();
	ShowGitWindow(ownerMain);
}

void GitViewHide() noexcept {
	g_visible = false;
	if (g_hwnd != nullptr) {
		HWND hwnd = g_hwnd;
		DestroyWindow(hwnd);
	}
}

bool GitViewIsShown() noexcept {
	return g_hwnd != nullptr && g_visible;
}

void GitViewToggle(HWND ownerMain) noexcept {
	if (g_hwnd != nullptr && g_visible && IsWindowVisible(g_hwnd)) {
		GitViewHide();
		return;
	}
	GitViewShow(ownerMain);
}


void GitViewShowLineHistory(HWND ownerMain, LPCWSTR filePath, int line) noexcept {
	if (filePath == nullptr || *filePath == L'\0' || line <= 0) return;
	std::wstring root, rel;
	if (!ResolveFileRepo(filePath, root, rel)) return;

	const std::wstring lineText = std::to_wstring(line);
	bool ok = false;
	const std::wstring blame = RunGitW(
		L"blame --porcelain -L " + lineText + L"," + lineText + L" -- " + QuoteGitPath(rel),
		root, &ok);
	std::wstring hash;
	int origLine = 0;
	if (ok && !blame.empty()) {
		const size_t nl = blame.find(L'\n');
		const std::wstring first = (nl == std::wstring::npos) ? blame : blame.substr(0, nl);
		// "<hash> <line in the commit> <line in the working file> <line count>"
		const std::vector<std::wstring> f = Split(first, L' ');
		if (!f.empty()) hash = Trim(f[0]);
		if (f.size() >= 2) origLine = _wtoi(f[1].c_str());
	}
	// lines not committed yet are blamed on the all-zero hash
	if (hash.find_first_not_of(L'0') == std::wstring::npos) hash.clear();

	g_repoDir = root;
	g_filterPath = rel;		// the file's own history list
	g_requiredHash = hash;
	// line number to jump to in the diff: inside the blamed commit, or in the
	// working file for lines that are not committed yet
	g_lineFocus = hash.empty() ? line : (origLine > 0 ? origLine : line);
	ShowGitWindow(ownerMain);
	if (g_hwnd == nullptr) {
		g_lineFocus = 0;
		return;
	}
	bool found = false;
	if (!hash.empty()) {
		for (size_t i = 0; i < g_commits.size(); ++i) {
			if (_wcsnicmp(g_commits[i].hash.c_str(), hash.c_str(), hash.size()) == 0) {
				SelectRow(static_cast<int>(i) + 1);
				found = true;
				break;
			}
		}
	}
	if (!found && g_selRow != 0) SelectRow(0);
	// the file list holds this file only: open its diff and jump to the line
	if (!g_files.empty()) {
		g_selFile = 0;
		LoadFileDiff();
		FocusDiffLine(g_lineFocus);
		UpdateScrollbars();
		InvalidateRect(g_hwnd, nullptr, FALSE);
	}
	g_lineFocus = 0;
}

void GitViewShowFileHistory(HWND ownerMain, LPCWSTR filePath) noexcept {
	if (filePath == nullptr || *filePath == L'\0') return;
	std::wstring root, rel;
	if (!ResolveFileRepo(filePath, root, rel)) return;
	g_repoDir = root;
	g_filterPath = rel;
	g_requiredHash.clear();
	ShowGitWindow(ownerMain);
	// start at the most recent commit that touched the file
	if (g_hwnd != nullptr && !g_commits.empty()) SelectRow(1);
}
std::wstring GitViewGetBranchLabel() noexcept {
	std::wstring dir = FindStartDir();
	std::wstring gitDir;
	while (!dir.empty()) {
		while (dir.size() > 3 && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
		const std::wstring candidate = dir + L"\\.git";
		const DWORD attrs = GetFileAttributesW(candidate.c_str());
		if (attrs != INVALID_FILE_ATTRIBUTES) {
			if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
				gitDir = candidate;
			} else {
				HANDLE h = CreateFileW(candidate.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
					nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (h != INVALID_HANDLE_VALUE) {
					char buf[2048];
					DWORD got = 0;
					if (ReadFile(h, buf, sizeof(buf) - 1, &got, nullptr) && got > 0) {
						buf[got] = '\0';
						const std::string text(buf, got);
						const size_t pos = text.find("gitdir:");
						if (pos != std::string::npos) {
							std::string p = text.substr(pos + 7);
							while (!p.empty() && (p.front() == ' ' || p.front() == '\t' || p.front() == '\r' || p.front() == '\n')) p.erase(0, 1);
							while (!p.empty() && (p.back() == ' ' || p.back() == '\t' || p.back() == '\r' || p.back() == '\n')) p.pop_back();
							const std::wstring gp = Utf8ToWide(p);
							if (!gp.empty()) {
								if ((gp.size() >= 2 && gp[1] == L':') || gp[0] == L'\\' || gp[0] == L'/') {
									gitDir = gp;
								} else {
									gitDir = dir + L"\\" + gp;
								}
							}
						}
					}
					CloseHandle(h);
				}
			}
			break;
		}
		if (dir.size() <= 3) break;
		const size_t slash = dir.find_last_of(L"\\/");
		if (slash == std::wstring::npos) break;
		dir.resize(slash);
		if (dir.size() == 2 && dir[1] == L':') dir += L'\\';
	}
	if (gitDir.empty()) return std::wstring();
	std::wstring headPath = gitDir;
	if (headPath.back() != L'\\' && headPath.back() != L'/') headPath += L'\\';
	headPath += L"HEAD";
	HANDLE h = CreateFileW(headPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) return std::wstring();
	char buf[512];
	DWORD got = 0;
	std::wstring head;
	if (ReadFile(h, buf, sizeof(buf) - 1, &got, nullptr) && got > 0) {
		buf[got] = '\0';
		head = Trim(Utf8ToWide(std::string(buf, got)));
	}
	CloseHandle(h);
	if (head.empty()) return std::wstring();
	if (head.rfind(L"ref:", 0) == 0) {
		const std::wstring ref = Trim(head.substr(4));
		const std::wstring prefix = L"refs/heads/";
		if (ref.rfind(prefix, 0) == 0) return ref.substr(prefix.size());
		return ref;
	}
	if (head.size() >= 7 && head.find(L' ') == std::wstring::npos) {
		return U(L"(detached)", L"（游离）");
	}
	return head;
}

void GitViewNotifyChanged() noexcept {
	if (g_hwnd == nullptr || !g_visible || !IsWindowVisible(g_hwnd)) return;
	// refresh on the next message-loop turn so bursts of edits coalesce
	PostMessageW(g_hwnd, WM_APP + 0x61, 0, 0);
}

void GitViewDestroy() noexcept {
	if (g_hwnd != nullptr) {
		HWND h = g_hwnd;
		g_hwnd = nullptr;
		if (IsWindow(h)) DestroyWindow(h);
	}
	g_visible = false;
}
