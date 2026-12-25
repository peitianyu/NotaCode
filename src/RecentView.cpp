// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// RecentView.cpp - "最近常用" recent items + welcome overlay
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#include "SciCall.h"
#include "config.h"
#include "Helpers.h"
#include "NotaUtil.h"
#include "DarkMode.h"
#include "UiTheme.h"
#include "Workspace.h"
#include "Remote.h"
#include "Panel.h"
#include "Terminal.h"
#include "ShellMenu.h"
#include "RecentView.h"
#include "Tabs.h"
#include "FileTree.h"

extern HWND hwndEdit;
extern HWND hwndMain;
LPCWSTR TabBridgeCurrentFile() noexcept;
void NotaCodeOpenDocument(LPCWSTR path) noexcept;
void NotaCodeSetTerminalShell(LPCWSTR shell) noexcept;

namespace {

const WCHAR *const kWelcomeClass = L"NP4WelcomeView";
const size_t kMaxRecent = 12;
const int kShowRecent = 6;

//----------------------------------------------------------------------
// storage
//----------------------------------------------------------------------

struct RecentEntry {
	std::wstring path;
	bool isDir = true;
	std::wstring env;
};
std::vector<RecentEntry> g_recent;

std::wstring ConfigPath() noexcept {
	return NotaLocalDataPath(L"recent.ini", false);
}

std::wstring NormalizeRecentPath(const std::wstring &path) noexcept {
	std::wstring p = path;
	RemoteNormalizeSlashes(p);
	while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
	return p;
}

void SaveRecent() noexcept {
	const std::wstring cfg = ConfigPath();
	if (cfg.empty()) return;
	// wipe existing entries first
	// clear all keys, including stale leftovers beyond count
	for (int i = 0; i < 32; i++) {
		WCHAR key[32];
		swprintf_s(key, COUNTOF(key), L"item%d", i);
		WritePrivateProfileStringW(L"recent", key, nullptr, cfg.c_str());
	}
	const int count = static_cast<int>(std::min(g_recent.size(), kMaxRecent));
	for (int i = 0; i < count; i++) {
		const RecentEntry &e = g_recent[static_cast<size_t>(i)];
		const std::wstring line = std::wstring(e.isDir ? L"D|" : L"F|") + e.path + L"|" + e.env;
		WCHAR key[32];
		swprintf_s(key, COUNTOF(key), L"item%d", i);
		WritePrivateProfileStringW(L"recent", key, line.c_str(), cfg.c_str());
	}
	WCHAR cnt[16];
	swprintf_s(cnt, COUNTOF(cnt), L"%d", count);
	WritePrivateProfileStringW(L"recent", L"count", cnt, cfg.c_str());
}

bool LoadRecent() noexcept {
	bool bChanged = false;
	g_recent.clear();
	const std::wstring cfg = ConfigPath();
	if (cfg.empty()) return false;
	const int count = std::min(static_cast<int>(GetPrivateProfileIntW(L"recent", L"count", 0, cfg.c_str())), 32);
	for (int i = 0; i < count && g_recent.size() < kMaxRecent; i++) {
		WCHAR key[32];
		swprintf_s(key, COUNTOF(key), L"item%d", i);
		WCHAR buf[1024];
		buf[0] = L'\0';
		GetPrivateProfileStringW(L"recent", key, L"", buf, COUNTOF(buf), cfg.c_str());
		std::wstring line = buf;
		if (line.size() < 4) continue;
		const size_t sep1 = line.find(L'|');
		const size_t sep2 = line.rfind(L'|');
		if (sep1 == std::wstring::npos || sep2 == std::wstring::npos || sep2 <= sep1) continue;
		RecentEntry e;
		e.isDir = (line[0] != L'F');
		e.path = line.substr(sep1 + 1, sep2 - sep1 - 1);
		const std::wstring norm = NormalizeRecentPath(e.path);
		if (norm != e.path) {
			e.path = norm;
			bChanged = true;
		}
		e.env = line.substr(sep2 + 1);
		if (e.path.empty() || !e.isDir) continue;	// only recently opened folders
		bool bDuplicate = false;
		for (const RecentEntry &existing : g_recent) {
			if (_wcsicmp(existing.path.c_str(), e.path.c_str()) == 0) {
				bDuplicate = true;
				break;
			}
		}
		if (bDuplicate) {
			bChanged = true;
			continue;
		}
		g_recent.push_back(std::move(e));
	}
	return bChanged;
}

//----------------------------------------------------------------------
// environment label helpers
//----------------------------------------------------------------------

bool ApplyEnvLabel(const std::wstring &label) noexcept {
	if (label.empty()) return true;
	if (label.compare(0, 4, L"ssh:") == 0 && label.size() > 4) {
		// named SSH environment; the workspace folder of the entry is opened next
		WorkspaceSetCurrentSshEnv(label.c_str() + 4);
		return true;
	}
	WCHAR shell[600] = L"";
	if (!TerminalShellFromEnvLabel(label.c_str(), shell, COUNTOF(shell))) return false;
	NotaCodeSetTerminalShell(shell);
	return true;
}

//----------------------------------------------------------------------
// welcome overlay window
//----------------------------------------------------------------------

HWND g_hwnd = nullptr;
HWND g_hwndParent = nullptr;
bool g_visible = false;
bool g_dismissed = false;
HANDLE g_lastDoc = nullptr;
int g_hoverRow = -1;
bool g_hoverClose = false;
bool g_trackingMouse = false;

struct Fonts {
	UINT dpi = 0;
	UINT gen = 0;
	HFONT heading = nullptr, ui = nullptr, bold = nullptr, smallFont = nullptr, badge = nullptr;
	int hHeading = 26, hUI = 17, hSmall = 15;
};
Fonts g_fonts;
HDC g_measure = nullptr;

int FontHeight(HDC dc, HFONT font) noexcept {
	const HGDIOBJ old = SelectObject(dc, font);
	TEXTMETRICW tm;
	GetTextMetricsW(dc, &tm);
	SelectObject(dc, old);
	return tm.tmHeight + tm.tmExternalLeading;
}

void DestroyFonts() noexcept {
	g_fonts = Fonts();
}

void EnsureFonts() noexcept {
	const UINT gen = UiTheme_FontRevision();
	if (g_fonts.ui != nullptr && g_fonts.dpi == g_uCurrentDPI && g_fonts.gen == gen) return;
	DestroyFonts();
	if (g_measure == nullptr) g_measure = CreateCompatibleDC(nullptr);
	g_fonts.heading = UiTheme_Font(UiFont_Headline);
	g_fonts.ui = UiTheme_Font(UiFont_Body);
	g_fonts.bold = UiTheme_Font(UiFont_BodyBold);
	g_fonts.smallFont = UiTheme_Font(UiFont_Small);
	g_fonts.badge = UiTheme_Font(UiFont_SmallBold);
	g_fonts.dpi = g_uCurrentDPI;
	g_fonts.gen = gen;
	g_fonts.hHeading = FontHeight(g_measure, g_fonts.heading);
	g_fonts.hUI = FontHeight(g_measure, g_fonts.ui);
	g_fonts.hSmall = FontHeight(g_measure, g_fonts.smallFont);
}

struct Palette {
	COLORREF bg, card, cardBorder, hover, text, muted, accent, accentText, badgeBg, badgeText;
};

Palette GetPal() noexcept {
	const UiColors &c = UiTheme_Colors();
	Palette p = {};
	p.bg = c.surface;
	p.card = c.elevated;
	p.cardBorder = c.border;
	p.hover = c.hover;
	p.text = c.text;
	p.muted = c.textMuted;
	p.accent = c.accent;
	p.accentText = c.accentFg;
	p.badgeBg = UiTheme_Blend(c.surface, c.accent, 24);
	p.badgeText = c.accent;
	return p;
}

int RowHeight() noexcept {
	return NcScale(58);
}

int RowGap() noexcept {
	return NcScale(8);
}

struct Layout {
	RECT rcTitle = {};
	RECT rcSub = {};
	RECT rcNewFile = {};
	bool hasWorkspace = false;
	RECT rcRows[kShowRecent] = {};
	RECT rcClose[kShowRecent] = {};
	RECT rcEmpty = {};
	int count = 0;
};

Layout ComputeLayout(int w, int h) noexcept {
	Layout l = {};
	const int listW = std::min(std::max(w - NcScale(48), NcScale(220)), NcScale(680));
	const int x = (w - listW) / 2;
	const LPCWSTR workspace = WorkspaceGetFolder();
	l.hasWorkspace = workspace != nullptr && *workspace != L'\0';
	const int count = std::min(RecentItemsCount(), kShowRecent);
	const int rowsH = count > 0 ? count * RowHeight() + (count - 1) * RowGap() : NcScale(40);
	const int newFileH = l.hasWorkspace ? NcScale(40) + NcScale(12) : 0;
	const int total = g_fonts.hHeading + NcScale(10) + g_fonts.hSmall + NcScale(20) + newFileH + rowsH;
	int y = std::max(NcScale(24), (h - total) / 2);
	l.rcTitle = { x, y, x + listW, y + g_fonts.hHeading };
	y += g_fonts.hHeading + NcScale(10);
	l.rcSub = { x, y, x + listW, y + g_fonts.hSmall };
	y += g_fonts.hSmall + NcScale(20);
	if (l.hasWorkspace) {
		l.rcNewFile = { x, y, x + listW, y + NcScale(40) };
		y += NcScale(40) + NcScale(12);
	}
	l.count = count;
	for (int i = 0; i < count; i++) {
		l.rcRows[i] = { x, y, x + listW, y + RowHeight() };
		const int closeSize = NcScale(24);
		l.rcClose[i] = { l.rcRows[i].right - NcScale(10) - closeSize,
			l.rcRows[i].top + (RowHeight() - closeSize) / 2,
			l.rcRows[i].right - NcScale(10),
			l.rcRows[i].top + (RowHeight() + closeSize) / 2 };
		y += RowHeight() + RowGap();
	}
	if (count == 0) {
		l.rcEmpty = { x, y, x + listW, y + NcScale(40) };
	}
	return l;
}

int HitTestRow(const Layout &l, POINT pt) noexcept {
	for (int i = 0; i < l.count; i++) {
		if (PtInRect(&l.rcRows[i], pt)) return i;
	}
	return -1;
}

void FillRectColor(HDC dc, const RECT &r, COLORREF color) noexcept {
	const HBRUSH br = CreateSolidBrush(color);
	FillRect(dc, &r, br);
	DeleteObject(br);
}

void Paint(HWND hwnd, HDC hdc) noexcept {
	EnsureFonts();
	RECT rc;
	GetClientRect(hwnd, &rc);
	const int w = rc.right;
	const int h = rc.bottom;
	if (w <= 0 || h <= 0) return;
	const Palette pal = GetPal();

	HDC mem = CreateCompatibleDC(hdc);
	HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
	const HGDIOBJ oldBmp = SelectObject(mem, bmp);
	FillRectColor(mem, rc, pal.bg);

	const Layout l = ComputeLayout(w, h);
	{
		const HGDIOBJ oldFont = SelectObject(mem, g_fonts.heading);
		SetBkMode(mem, TRANSPARENT);
		SetTextColor(mem, pal.text);
		RECT tr = l.rcTitle;
		const std::wstring title = U(L"Recent", L"最近常用");
		DrawTextW(mem, title.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		SelectObject(mem, oldFont);
	}
	{
		const HGDIOBJ oldFont = SelectObject(mem, g_fonts.smallFont);
		SetBkMode(mem, TRANSPARENT);
		SetTextColor(mem, pal.muted);
		RECT sr = l.rcSub;
		const std::wstring sub = U(L"Click to open  ·  × removes from list  ·  newest 6 items  ·  tag shows the terminal environment",
			L"点击打开 · 点 × 从列表移除 · 显示最近 6 个 · 右侧标签为当时的终端环境");
		DrawTextW(mem, sub.c_str(), -1, &sr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
		SelectObject(mem, oldFont);
	}
	if (l.hasWorkspace) {
		const RECT &row = l.rcNewFile;
		const HBRUSH brCard = CreateSolidBrush(pal.card);
		const HPEN penCard = CreatePen(PS_SOLID, 1, pal.cardBorder);
		const HGDIOBJ oldBr = SelectObject(mem, brCard);
		const HGDIOBJ oldPen = SelectObject(mem, penCard);
		RoundRect(mem, row.left, row.top, row.right, row.bottom, NcScale(8), NcScale(8));
		SelectObject(mem, oldBr);
		SelectObject(mem, oldPen);
		DeleteObject(brCard);
		DeleteObject(penCard);
		const int pad = NcScale(12);
		const HGDIOBJ oldFont = SelectObject(mem, g_fonts.bold);
		SetBkMode(mem, TRANSPARENT);
		SetTextColor(mem, pal.accent);
		RECT nr = { row.left + pad, row.top, row.right - pad, row.bottom };
		const std::wstring label = U(L"+ New File", L"\u002b \u65b0\u5efa\u6587\u4ef6");
		DrawTextW(mem, label.c_str(), -1, &nr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		SelectObject(mem, oldFont);
		const HGDIOBJ oldSmall = SelectObject(mem, g_fonts.smallFont);
		SetTextColor(mem, pal.muted);
		const std::wstring wsName = FileNameOf(std::wstring(WorkspaceGetFolder()));
		RECT wr = { row.left + pad, row.top, row.right - pad, row.bottom };
		DrawTextW(mem, wsName.c_str(), -1, &wr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
		SelectObject(mem, oldSmall);
	}
	for (int i = 0; i < l.count; i++) {
		RecentItemInfo info;
		if (!RecentItemsGet(i, info)) break;
		const RECT &row = l.rcRows[i];
		const HBRUSH brCard = CreateSolidBrush(pal.card);
		const HPEN penCard = CreatePen(PS_SOLID, 1, pal.cardBorder);
		const HGDIOBJ oldBr = SelectObject(mem, brCard);
		const HGDIOBJ oldPen = SelectObject(mem, penCard);
		RoundRect(mem, row.left, row.top, row.right, row.bottom, NcScale(8), NcScale(8));
		SelectObject(mem, oldBr);
		SelectObject(mem, oldPen);
		DeleteObject(brCard);
		DeleteObject(penCard);

		const int pad = NcScale(12);
		int x = row.left + pad;
		// kind badge (folder / file)
		{
			const std::wstring kind = info.isDir ? U(L"Folder", L"文件夹") : U(L"File", L"文件");
			const HGDIOBJ oldFont = SelectObject(mem, g_fonts.smallFont);
			SIZE sz = { 0, 0 };
			GetTextExtentPoint32W(mem, kind.c_str(), static_cast<int>(kind.size()), &sz);
			const int bw = sz.cx + NcScale(12);
			const int bh = g_fonts.hSmall + NcScale(4);
			RECT kr = { x, row.top + (row.bottom - row.top - bh) / 2, x + bw, row.top + (row.bottom - row.top + bh) / 2 };
			FillRectColor(mem, kr, pal.cardBorder);
			SetBkMode(mem, TRANSPARENT);
			SetTextColor(mem, pal.text);
			DrawTextW(mem, kind.c_str(), -1, &kr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
			SelectObject(mem, oldFont);
			x += bw + NcScale(10);
		}
		// env badge on the right (leave room for the remove button)
		RECT closeRc = l.rcClose[i];
		const bool closeHover = (i == g_hoverRow && g_hoverClose);
		int rightText = closeRc.left - NcScale(6);
		{
			const std::wstring env = info.env ? info.env : L"";
			if (!env.empty()) {
				const HGDIOBJ oldFont = SelectObject(mem, g_fonts.badge);
				SIZE sz = { 0, 0 };
				GetTextExtentPoint32W(mem, env.c_str(), static_cast<int>(env.size()), &sz);
				const int bw = sz.cx + NcScale(14);
				const int bh = g_fonts.hSmall + NcScale(6);
				RECT er = { rightText - bw, row.top + (row.bottom - row.top - bh) / 2,
					rightText, row.top + (row.bottom - row.top + bh) / 2 };
				FillRectColor(mem, er, pal.badgeBg);
				SetBkMode(mem, TRANSPARENT);
				SetTextColor(mem, pal.badgeText);
				DrawTextW(mem, env.c_str(), -1, &er, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
				SelectObject(mem, oldFont);
				rightText = er.left - NcScale(10);
			}
		}
		// close button: remove this entry from the recent list
		{
			if (closeHover) {
				FillRectColor(mem, closeRc, pal.hover);
			}
			const HGDIOBJ oldFont = SelectObject(mem, g_fonts.bold);
			SetBkMode(mem, TRANSPARENT);
			SetTextColor(mem, closeHover ? pal.text : pal.muted);
			DrawTextW(mem, L"×", -1, &closeRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
			SelectObject(mem, oldFont);
		}
		// name + path
		const std::wstring full = info.path ? info.path : L"";
		const std::wstring name = FileNameOf(full);
		const std::wstring parent = DirNameOf(full);
		{
			const HGDIOBJ oldFont = SelectObject(mem, g_fonts.bold);
			SetBkMode(mem, TRANSPARENT);
			SetTextColor(mem, pal.text);
			RECT nr = { x, row.top + NcScale(7), std::max(x + NcScale(20), rightText), row.top + NcScale(7) + g_fonts.hUI };
			DrawTextW(mem, name.c_str(), -1, &nr, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
			SelectObject(mem, oldFont);
		}
		{
			const HGDIOBJ oldFont = SelectObject(mem, g_fonts.smallFont);
			SetBkMode(mem, TRANSPARENT);
			SetTextColor(mem, pal.muted);
			RECT pr = { x, row.top + NcScale(7) + g_fonts.hUI + NcScale(1),
				std::max(x + NcScale(20), rightText), row.bottom - NcScale(4) };
			DrawTextW(mem, parent.c_str(), -1, &pr, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
			SelectObject(mem, oldFont);
		}
	}
	if (RecentItemsCount() == 0) {
		RECT r = l.rcEmpty;
		const HGDIOBJ oldFont = SelectObject(mem, g_fonts.ui);
		SetBkMode(mem, TRANSPARENT);
		SetTextColor(mem, pal.muted);
		const std::wstring none = U(L"No recent items yet", L"暂无最近常用");
		DrawTextW(mem, none.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		SelectObject(mem, oldFont);
	}

	BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
	SelectObject(mem, oldBmp);
	DeleteObject(bmp);
	DeleteDC(mem);
}

void OpenItem(int index) noexcept {
	RecentItemInfo info;
	if (!RecentItemsGet(index, info)) return;
	const std::wstring path = info.path ? info.path : L"";
	const std::wstring env = info.env ? info.env : L"";
	const bool isDir = info.isDir;
	if (!env.empty()) ApplyEnvLabel(env);
	if (path.empty()) return;
	if (isDir) {
		WorkspaceSetFolder(path.c_str());
		if (!PanelIsVisible(PanelSlot_Sidebar) && g_hwndParent != nullptr) {
			PanelToggle(PanelSlot_Sidebar, g_hwndParent);
		}
		g_dismissed = false;
		if (hwndEdit != nullptr) SetFocus(hwndEdit);
		WelcomeViewSync();
	} else {
		g_dismissed = true;
		if (g_hwnd != nullptr) {
			g_visible = false;
			ShowWindow(g_hwnd, SW_HIDE);
		}
		NotaCodeOpenDocument(path.c_str());
		if (hwndEdit != nullptr) SetFocus(hwndEdit);
	}
}

void PositionOverEdit() noexcept {
	if (g_hwnd == nullptr) return;
	RECT er = { 0, 0, 0, 0 };
	if (hwndEdit != nullptr && IsWindow(hwndEdit)) {
		GetWindowRect(hwndEdit, &er);
		POINT pts[2] = { { er.left, er.top }, { er.right, er.bottom } };
		MapWindowPoints(HWND_DESKTOP, g_hwndParent, pts, 2);
		er.left = pts[0].x;
		er.top = pts[0].y;
		er.right = pts[1].x;
		er.bottom = pts[1].y;
	}
	SetWindowPos(g_hwnd, HWND_TOP, er.left, er.top, er.right - er.left, er.bottom - er.top, SWP_NOACTIVATE);
}

LRESULT CALLBACK WelcomeWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	if (umsg == UiTheme_Message()) {
		EnsureFonts();
		if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
		return 0;
	}
	switch (umsg) {
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC hdc = BeginPaint(hwnd, &ps);
		if (hdc != nullptr) Paint(hwnd, hdc);
		EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_LBUTTONDOWN: {
		const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		RECT rc;
		GetClientRect(hwnd, &rc);
		EnsureFonts();
		const Layout l = ComputeLayout(rc.right, rc.bottom);
		if (l.hasWorkspace && PtInRect(&l.rcNewFile, pt)) {
			FileTreeNewFileInWorkspace();
			return 0;
		}
		const int hit = HitTestRow(l, pt);
		if (hit >= 0) {
			if (PtInRect(&l.rcClose[hit], pt)) {
				g_hoverRow = -1;
				g_hoverClose = false;
				RecentItemsRemove(hit);
			} else {
				OpenItem(hit);
			}
		} else {
			// Ignore blank-area clicks so the welcome view stays visible instead of
			// dropping into an empty untitled edit buffer.
		}
		return 0;
	}
	case WM_MOUSEMOVE: {
		if (!g_trackingMouse) {
			TRACKMOUSEEVENT tme = {};
			tme.cbSize = sizeof(tme);
			tme.dwFlags = TME_LEAVE;
			tme.hwndTrack = hwnd;
			if (TrackMouseEvent(&tme)) g_trackingMouse = true;
		}
		const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		RECT rc;
		GetClientRect(hwnd, &rc);
		EnsureFonts();
		const Layout l = ComputeLayout(rc.right, rc.bottom);
		const int row = HitTestRow(l, pt);
		const bool overClose = row >= 0 && PtInRect(&l.rcClose[row], pt);
		if (row != g_hoverRow || overClose != g_hoverClose) {
			g_hoverRow = row;
			g_hoverClose = overClose;
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		const bool clickable = row >= 0 || (l.hasWorkspace && PtInRect(&l.rcNewFile, pt));
		SetCursor(LoadCursorW(nullptr, clickable ? IDC_HAND : IDC_ARROW));
		return 0;
	}
	case WM_MOUSELEAVE:
		g_trackingMouse = false;
		if (g_hoverRow != -1 || g_hoverClose) {
			g_hoverRow = -1;
			g_hoverClose = false;
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		return 0;
	case WM_SETCURSOR:
		if (LOWORD(lParam) == HTCLIENT) {
			POINT pt;
			if (GetCursorPos(&pt) && g_hwnd != nullptr) {
				ScreenToClient(g_hwnd, &pt);
				RECT rc;
				GetClientRect(g_hwnd, &rc);
				EnsureFonts();
				const Layout l = ComputeLayout(rc.right, rc.bottom);
				if ((l.hasWorkspace && PtInRect(&l.rcNewFile, pt)) || HitTestRow(l, pt) >= 0) {
					SetCursor(LoadCursorW(nullptr, IDC_HAND));
					return TRUE;
				}
			}
		}
		break;
	case WM_DESTROY:
		if (g_measure != nullptr) {
			DeleteDC(g_measure);
			g_measure = nullptr;
		}
		DestroyFonts();
		g_hwnd = nullptr;
		g_visible = false;
		g_hoverRow = -1;
		g_hoverClose = false;
		g_trackingMouse = false;
		return 0;
	default:
		break;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

} // namespace

//----------------------------------------------------------------------
// public interface: recent items
//----------------------------------------------------------------------

std::wstring RecentCurrentEnvLabel() noexcept {
	WCHAR label[128] = L"";
	TerminalShortEnvLabel(label, COUNTOF(label));
	return label[0] != L'\0' ? std::wstring(label) : std::wstring(L"cmd");
}

void RecentItemsInit() noexcept {
	const std::wstring cfg = ConfigPath();
	const bool hasStore = !cfg.empty() && GetFileAttributesW(cfg.c_str()) != INVALID_FILE_ATTRIBUTES;
	const bool bRecentChanged = LoadRecent();
	if (g_recent.empty() && !hasStore) {
		// seed from the current workspace and the recent folders list
		const std::wstring env = RecentCurrentEnvLabel();
		auto seed = [&](const std::wstring &path) {
			if (path.empty() || g_recent.size() >= kMaxRecent) return;
			const std::wstring norm = NormalizeRecentPath(path);
			for (const RecentEntry &e : g_recent) {
				if (_wcsicmp(e.path.c_str(), norm.c_str()) == 0) return;
			}
			RecentEntry e;
			e.path = norm;
			e.isDir = true;
			e.env = env;
			g_recent.push_back(std::move(e));
		};
		LPCWSTR ws = WorkspaceGetFolder();
		if (ws != nullptr && *ws != L'\0') seed(ws);
		const int folderCount = std::min(ShellFoldersCount(), static_cast<int>(kMaxRecent));
		for (int i = 0; i < folderCount; i++) {
			LPCWSTR folder = ShellFoldersGet(i);
			if (folder != nullptr && *folder != L'\0') seed(folder);
		}
		if (!g_recent.empty()) SaveRecent();
	} else if (bRecentChanged && !g_recent.empty()) {
		SaveRecent();
	}
	WelcomeViewRefresh();
}

void RecentItemsRemovePath(LPCWSTR path) noexcept {
	if (path == nullptr || *path == L'\0') return;
	const std::wstring norm = NormalizeRecentPath(path);
	for (size_t i = 0; i < g_recent.size(); i++) {
		if (_wcsicmp(g_recent[i].path.c_str(), norm.c_str()) == 0) {
			g_recent.erase(g_recent.begin() + static_cast<ptrdiff_t>(i));
			SaveRecent();
			ShellFoldersRemove(path);
			TabsForgetWorkspaceState(path);
			WelcomeViewRefresh();
			return;
		}
	}
}

void RecentItemsRemove(int index) noexcept {
	if (index < 0 || index >= static_cast<int>(g_recent.size())) return;
	const std::wstring path = g_recent[static_cast<size_t>(index)].path;
	g_recent.erase(g_recent.begin() + index);
	SaveRecent();
	ShellFoldersRemove(path.c_str());
	TabsForgetWorkspaceState(path.c_str());
	ShellJumpListUpdate();
	WelcomeViewRefresh();
}

void RecentItemsRecord(LPCWSTR path, bool isDir) noexcept {
	if (path == nullptr || *path == L'\0' || !isDir) return;	// folders only
	const std::wstring norm = NormalizeRecentPath(path);
	const std::wstring env = RecentCurrentEnvLabel();
	for (size_t i = 0; i < g_recent.size(); i++) {
		if (_wcsicmp(g_recent[i].path.c_str(), norm.c_str()) == 0) {
			g_recent.erase(g_recent.begin() + static_cast<ptrdiff_t>(i));
			break;
		}
	}
	RecentEntry e;
	e.path = norm;
	e.isDir = isDir;
	e.env = env;
	g_recent.insert(g_recent.begin(), std::move(e));
	while (g_recent.size() > kMaxRecent) g_recent.pop_back();
	SaveRecent();
	ShellJumpListUpdate();	// refresh the taskbar "最近常用" category
	WelcomeViewRefresh();
}

void RecentItemsRecordCurrentEnv() noexcept {
	LPCWSTR folder = WorkspaceGetFolder();
	if (folder != nullptr && *folder != L'\0') {
		RecentItemsRecord(folder, true);
	}
}

int RecentItemsCount() noexcept {
	return static_cast<int>(g_recent.size());
}

bool RecentApplyEnvLabel(const std::wstring &label) noexcept {
	return ApplyEnvLabel(label);
}

bool RecentItemsGet(int index, RecentItemInfo &out) noexcept {
	if (index < 0 || index >= static_cast<int>(g_recent.size())) return false;
	const RecentEntry &e = g_recent[static_cast<size_t>(index)];
	out.path = e.path.c_str();
	out.isDir = e.isDir;
	out.env = e.env.c_str();
	return true;
}

//----------------------------------------------------------------------
// public interface: welcome overlay
//----------------------------------------------------------------------

void WelcomeViewInit(HWND hwndParent) noexcept {
	if (g_hwnd != nullptr) return;
	g_hwndParent = hwndParent;
	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = WelcomeWndProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpszClassName = kWelcomeClass;
	RegisterClassExW(&wc);
	g_hwnd = CreateWindowExW(0, kWelcomeClass, nullptr, WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 0, 0,
		hwndParent, nullptr, GetModuleHandleW(nullptr), nullptr);
}

void WelcomeViewDestroy() noexcept {
	g_visible = false;
	if (g_hwnd != nullptr) {
		HWND h = g_hwnd;
		g_hwnd = nullptr;
		if (IsWindow(h)) DestroyWindow(h);
	}
}

void WelcomeViewLayout(int x, int y, int cx, int cy) noexcept {
	if (g_hwnd == nullptr) return;
	if (g_visible) {
		SetWindowPos(g_hwnd, HWND_TOP, x, y, cx, cy, SWP_NOACTIVATE);
		InvalidateRect(g_hwnd, nullptr, FALSE);
	} else {
		SetWindowPos(g_hwnd, nullptr, x, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE);
	}
}

void WelcomeViewSync() noexcept {
	if (g_hwnd == nullptr) return;
	if (hwndEdit == nullptr) return;
	// reset dismissal when switching to another Scintilla document
	const HANDLE doc = reinterpret_cast<HANDLE>(SendMessageW(hwndEdit, SCI_GETDOCPOINTER, 0, 0));
	if (doc != g_lastDoc) {
		g_lastDoc = doc;
		g_dismissed = false;
	}
	LPCWSTR cur = TabBridgeCurrentFile();
	const bool blank = (cur == nullptr || *cur == L'\0') && SciCall_GetLength() == 0;
	const bool show = blank && !g_dismissed;
	if (show) {
		EnsureFonts();
		PositionOverEdit();
		if (!g_visible) {
			g_visible = true;
			ShowWindow(g_hwnd, SW_SHOWNA);
		}
		InvalidateRect(g_hwnd, nullptr, FALSE);
	} else if (g_visible) {
		g_visible = false;
		ShowWindow(g_hwnd, SW_HIDE);
	}
}

void WelcomeViewOnWorkspaceChanged() noexcept {
	g_dismissed = false;
	WelcomeViewSync();
}

void WelcomeViewDismiss() noexcept {
	g_dismissed = true;
	if (g_hwnd != nullptr && g_visible) {
		g_visible = false;
		ShowWindow(g_hwnd, SW_HIDE);
	}
}

bool WelcomeViewIsVisible() noexcept {
	return g_visible;
}

void WelcomeViewContentChanged() noexcept {
	if (hwndEdit != nullptr && SciCall_GetLength() > 0) {
		g_dismissed = true;
	}
	WelcomeViewSync();
}

void WelcomeViewRefresh() noexcept {
	if (g_hwnd != nullptr && g_visible) {
		InvalidateRect(g_hwnd, nullptr, FALSE);
	}
}
