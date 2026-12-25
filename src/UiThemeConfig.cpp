// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// UiThemeConfig.cpp - "Customize Interface" dialog
//
// Edits the [UiTheme] / [UiFonts] / [UiMetrics] sections of the active
// theme file (main ini for light, NotaCode DarkTheme.ini for dark).
// Colors and font roles are shown in a single owner-drawn list.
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
#include "UiTheme.h"
#include "Styles.h"
#include "resource.h"
#include "UiThemeConfig.h"

namespace {

const int kColorRowCount = 15;
const int kFontRowStart = kColorRowCount;
const int kDensityRow = kFontRowStart + UiFont_BaseCount;
const int kRowCount = kDensityRow + 1;

const WCHAR *const kColorKeys[kColorRowCount] = {
	L"window", L"surface", L"elevated", L"border", L"borderSubtle",
	L"text", L"textMuted", L"textDim", L"accent", L"accentFg",
	L"hover", L"active", L"danger", L"warn", L"ok",
};

COLORREF UiColors::* const kColorMembers[kColorRowCount] = {
	&UiColors::window, &UiColors::surface, &UiColors::elevated, &UiColors::border, &UiColors::borderSubtle,
	&UiColors::text, &UiColors::textMuted, &UiColors::textDim, &UiColors::accent, &UiColors::accentFg,
	&UiColors::hover, &UiColors::active, &UiColors::danger, &UiColors::warn, &UiColors::ok,
};

const WCHAR *const kColorUsageEn[kColorRowCount] = {
	L"Title bar, tab bar, panel headers, status bar",
	L"Editor and panel content background",
	L"Cards, popups, input fields",
	L"1px separators and outer borders",
	L"Weaker inner separator lines",
	L"Primary text",
	L"Secondary text, panel titles, status bar text",
	L"Placeholders and disabled items",
	L"Selection, links, primary buttons, highlights",
	L"Text drawn on an accent background",
	L"Hovered item background",
	L"Pressed / selected item background",
	L"Errors and destructive actions",
	L"Warnings, search matches",
	L"Success and additions",
};

const WCHAR *const kColorUsageZh[kColorRowCount] = {
	L"标题栏、标签栏、面板头、状态栏底色",
	L"编辑器与面板内容底色",
	L"卡片、浮层、输入框底色",
	L"1px 分隔线与外边框",
	L"更弱的内部细线",
	L"主文字",
	L"次要文字、面板标题、状态栏文字",
	L"占位符与禁用项",
	L"选中、链接、主按钮、高亮",
	L"强调色背景上的文字",
	L"悬停项背景",
	L"按下 / 选中项背景",
	L"错误与危险操作",
	L"警告、搜索匹配",
	L"成功与新增",
};

const WCHAR *const kFontKeys[UiFont_BaseCount] = {
	L"ui", L"small", L"headline", L"mono", L"icon",
};

const WCHAR *const kFontUsageEn[UiFont_BaseCount] = {
	L"Body text: tabs, lists, dialogs, menus",
	L"Small text: status bar, panel titles, metadata",
	L"Headline text: empty states, headings",
	L"Monospace: code blocks, $(Code) follows the editor font",
	L"Icon glyphs: uses Segoe Fluent Icons / MDL2 on Windows",
};

const WCHAR *const kFontUsageZh[UiFont_BaseCount] = {
	L"正文：标签、列表、对话框、菜单",
	L"小字：状态栏、面板标题、元信息",
	L"标题：空状态、大标题",
	L"等宽：代码块，$(Code) 跟随编辑器字体",
	L"图标字形：使用 Segoe Fluent Icons / MDL2",
};

struct ThemeDlgState {
	UiColors colors;
	WCHAR fontSpec[UiFont_BaseCount][128];
	int density;
	bool dark;
	HBRUSH listBrush;
};

ThemeDlgState *StateOf(HWND dlg) noexcept {
	return reinterpret_cast<ThemeDlgState *>(GetWindowLongPtrW(dlg, DWLP_USER));
}

const WCHAR *DensityName(int density) noexcept {
	if (density == 1) return L"compact";
	if (density == 2) return L"comfortable";
	return L"default";
}

void FormatColor(COLORREF color, LPWSTR buf, int cch) noexcept {
	UNREFERENCED_PARAMETER(cch);
	wsprintfW(buf, L"#%02X%02X%02X", GetRValue(color), GetGValue(color), GetBValue(color));
}

void UpdateInfo(HWND dlg) noexcept {
	HWND list = GetDlgItem(dlg, IDC_UITHEME_LIST);
	if (list == nullptr) return;
	const int sel = static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0));
	ThemeDlgState *st = StateOf(dlg);
	if (st == nullptr || sel < 0 || sel >= kRowCount) {
		SetDlgItemTextW(dlg, IDC_UITHEME_INFO, L"");
		return;
	}
	WCHAR buf[512];
	buf[0] = L'\0';
	if (sel < kColorRowCount) {
		const COLORREF col = st->colors.*(kColorMembers[sel]);
		WCHAR hex[16];
		FormatColor(col, hex, COUNTOF(hex));
		const WCHAR *usage = UiIsChinese() ? kColorUsageZh[sel] : kColorUsageEn[sel];
		wsprintfW(buf, L"%s\r\n%s\r\n\r\n%s", kColorKeys[sel], hex, usage);
	} else if (sel < kDensityRow) {
		const int role = sel - kFontRowStart;
		const WCHAR *usage = UiIsChinese() ? kFontUsageZh[role] : kFontUsageEn[role];
		wsprintfW(buf, L"%s\r\n%s\r\n\r\n%s", kFontKeys[role], st->fontSpec[role], usage);
	} else {
		wsprintfW(buf, L"density\r\n%s\r\n\r\n%s", DensityName(st->density),
			UiText(L"compact | default | comfortable: changes tab bar, panel header, tree row height",
				L"compact | default | comfortable：调整标签栏、面板头、文件树行高"));
	}
	SetDlgItemTextW(dlg, IDC_UITHEME_INFO, buf);
}

void ParseSpec(const WCHAR *spec, LPWSTR face, int cchFace, int *px, bool *bold, bool *italic) noexcept {
	face[0] = L'\0';
	*px = 13;
	*bold = false;
	*italic = false;
	if (spec == nullptr) return;
	const WCHAR *p = wcsstr(spec, L"font:");
	if (p != nullptr) {
		p += 5;
		while (*p == L' ' || *p == L'\t') ++p;
		const WCHAR *end = p;
		while (*end != L'\0' && *end != L';') ++end;
		int len = static_cast<int>(end - p);
		while (len > 0 && (p[len - 1] == L' ' || p[len - 1] == L'\t')) --len;
		if (len >= cchFace) len = cchFace - 1;
		memcpy(face, p, static_cast<size_t>(len) * sizeof(WCHAR));
		face[len] = L'\0';
	}
	p = wcsstr(spec, L"size:");
	if (p != nullptr) {
		p += 5;
		while (*p == L' ' || *p == L'\t') ++p;
		const int value = static_cast<int>(wcstol(p, nullptr, 10));
		if (value > 0) *px = value;
	}
	p = spec;
	while (*p != L'\0') {
		while (*p == L';' || *p == L' ' || *p == L'\t') ++p;
		if (*p == L'\0') break;
		const WCHAR *end = p;
		while (*end != L'\0' && *end != L';') ++end;
		int len = static_cast<int>(end - p);
		while (len > 0 && (p[len - 1] == L' ' || p[len - 1] == L'\t')) --len;
		WCHAR token[32];
		if (len > 0 && len < COUNTOF(token)) {
			memcpy(token, p, static_cast<size_t>(len) * sizeof(WCHAR));
			token[len] = L'\0';
			if (_wcsicmp(token, L"bold") == 0) *bold = true;
			else if (_wcsicmp(token, L"italic") == 0) *italic = true;
		}
		p = end;
	}
}

bool PickFont(HWND dlg, LPWSTR spec, int cchSpec) noexcept {
	WCHAR face[LF_FACESIZE];
	int px = 13;
	bool bold = false;
	bool italic = false;
	ParseSpec(spec, face, COUNTOF(face), &px, &bold, &italic);
	if (face[0] == L'$') {
		WCHAR resolved[LF_FACESIZE] = L"";
		if (Style_StrGetFontEx(spec, resolved, COUNTOF(resolved), false) && resolved[0] != L'\0') {
			lstrcpynW(face, resolved, COUNTOF(face));
		} else {
			face[0] = L'\0';
		}
	}
	if (face[0] == L'\0') {
		lstrcpynW(face, L"Segoe UI", COUNTOF(face));
	}

	LOGFONTW lf = {};
	lf.lfHeight = -NcScale(px);
	lf.lfWeight = bold ? FW_BOLD : FW_NORMAL;
	lf.lfItalic = italic ? TRUE : FALSE;
	lf.lfCharSet = DEFAULT_CHARSET;
	lstrcpynW(lf.lfFaceName, face, LF_FACESIZE);

	CHOOSEFONTW cf = {};
	cf.lStructSize = sizeof(cf);
	cf.hwndOwner = dlg;
	cf.lpLogFont = &lf;
	cf.rgbColors = GetSysColor(COLOR_WINDOWTEXT);
	cf.Flags = CF_INITTOLOGFONTSTRUCT | CF_SCREENFONTS | CF_EFFECTS | CF_NOVERTFONTS;
	DialogHook_Start(DialogRefData_ChooseFont);
	const BOOL ok = ChooseFontW(&cf);
	DialogHook_Stop();
	if (!ok || lf.lfFaceName[0] == L'\0') return false;

	const UINT dpi = g_uCurrentDPI ? g_uCurrentDPI : USER_DEFAULT_SCREEN_DPI;
	int height = -lf.lfHeight;
	if (height < 0) height = -height;
	int newPx = MulDiv(height, USER_DEFAULT_SCREEN_DPI, static_cast<int>(dpi));
	if (newPx < 6) newPx = 6;
	if (newPx > 40) newPx = 40;

	WCHAR out[160];
	wsprintfW(out, L"font:%s; size:%d", lf.lfFaceName, newPx);
	if (lf.lfWeight >= FW_SEMIBOLD) lstrcatW(out, L"; bold");
	if (lf.lfItalic) lstrcatW(out, L"; italic");
	lstrcpynW(spec, out, cchSpec);
	return true;
}

void EditSelected(HWND dlg) noexcept {
	HWND list = GetDlgItem(dlg, IDC_UITHEME_LIST);
	if (list == nullptr) return;
	ThemeDlgState *st = StateOf(dlg);
	const int sel = static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0));
	if (st == nullptr || sel < 0 || sel >= kRowCount) return;
	if (sel < kColorRowCount) {
		COLORREF cur = st->colors.*(kColorMembers[sel]);
		WCHAR style[64];
		wsprintfW(style, L"fore:#%06X", static_cast<unsigned>(cur));
		if (Style_SelectColor(dlg, style, COUNTOF(style), true)) {
			COLORREF rgb = cur;
			if (Style_StrGetForeColor(style, &rgb)) {
				st->colors.*(kColorMembers[sel]) = rgb;
				InvalidateRect(list, nullptr, TRUE);
				UpdateInfo(dlg);
			}
		}
	} else if (sel < kDensityRow) {
		const int role = sel - kFontRowStart;
		if (PickFont(dlg, st->fontSpec[role], COUNTOF(st->fontSpec[role]))) {
			InvalidateRect(list, nullptr, TRUE);
			UpdateInfo(dlg);
		}
	} else {
		st->density = (st->density + 1) % 3;
		InvalidateRect(list, nullptr, TRUE);
		UpdateInfo(dlg);
	}
}

void ResetSelected(HWND dlg) noexcept {
	HWND list = GetDlgItem(dlg, IDC_UITHEME_LIST);
	if (list == nullptr) return;
	ThemeDlgState *st = StateOf(dlg);
	const int sel = static_cast<int>(SendMessageW(list, LB_GETCURSEL, 0, 0));
	if (st == nullptr || sel < 0 || sel >= kRowCount) return;
	const UiColors &def = UiTheme_DefaultColors(st->dark);
	if (sel < kColorRowCount) {
		st->colors.*(kColorMembers[sel]) = def.*(kColorMembers[sel]);
	} else if (sel < kDensityRow) {
		const int role = sel - kFontRowStart;
		lstrcpynW(st->fontSpec[role], UiTheme_DefaultFontSpec(static_cast<UiFontRole>(role)), COUNTOF(st->fontSpec[role]));
	} else {
		st->density = 0;
	}
	InvalidateRect(list, nullptr, TRUE);
	UpdateInfo(dlg);
}

void ResetAll(HWND dlg) noexcept {
	ThemeDlgState *st = StateOf(dlg);
	if (st == nullptr) return;
	st->colors = UiTheme_DefaultColors(st->dark);
	for (int role = 0; role < UiFont_BaseCount; ++role) {
		lstrcpynW(st->fontSpec[role], UiTheme_DefaultFontSpec(static_cast<UiFontRole>(role)), COUNTOF(st->fontSpec[role]));
	}
	st->density = 0;
	HWND list = GetDlgItem(dlg, IDC_UITHEME_LIST);
	if (list != nullptr) InvalidateRect(list, nullptr, TRUE);
	UpdateInfo(dlg);
}

void SaveTheme(HWND dlg) noexcept {
	ThemeDlgState *st = StateOf(dlg);
	const WCHAR *path = UiTheme_ActiveThemeFilePath();
	if (st == nullptr || path == nullptr || path[0] == L'\0') return;
	for (int i = 0; i < kColorRowCount; ++i) {
		const COLORREF col = st->colors.*(kColorMembers[i]);
		WCHAR hex[16];
		FormatColor(col, hex, COUNTOF(hex));
		WritePrivateProfileStringW(L"UiTheme", kColorKeys[i], hex, path);
	}
	for (int i = 0; i < UiFont_BaseCount; ++i) {
		WritePrivateProfileStringW(L"UiFonts", kFontKeys[i], st->fontSpec[i], path);
	}
	WritePrivateProfileStringW(L"UiMetrics", L"density", DensityName(st->density), path);
	const HWND owner = GetParent(dlg);
	UiTheme_Refresh(owner);
}

INT_PTR CALLBACK UiThemeDlgProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	switch (umsg) {
	case WM_INITDIALOG: {
		DarkMode_InitDialog(hwnd);
		ThemeDlgState *st = new ThemeDlgState();
		st->colors = UiTheme_Colors();
		for (int i = 0; i < UiFont_BaseCount; ++i) {
			lstrcpynW(st->fontSpec[i], UiTheme_FontSpec(static_cast<UiFontRole>(i)), COUNTOF(st->fontSpec[i]));
		}
		st->density = UiTheme_Density();
		st->dark = UiTheme_IsDark();
		st->listBrush = nullptr;
		SetWindowLongPtrW(hwnd, DWLP_USER, reinterpret_cast<LONG_PTR>(st));

		HWND list = GetDlgItem(hwnd, IDC_UITHEME_LIST);
		if (list != nullptr) {
			SendMessageW(list, LB_SETITEMHEIGHT, 0, NcScale(24));
			for (int i = 0; i < kRowCount; ++i) {
				SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L""));
				SendMessageW(list, LB_SETITEMDATA, i, i);
			}
			SendMessageW(list, LB_SETCURSEL, 0, 0);
			SendMessageW(list, WM_SETFONT, reinterpret_cast<WPARAM>(UiTheme_Font(UiFont_Body)), TRUE);
		}
		SetDlgItemTextW(hwnd, IDC_UITHEME_INFO, L"");
		UpdateInfo(hwnd);
		return TRUE;
	}

	case WM_CTLCOLORLISTBOX: {
		ThemeDlgState *st = StateOf(hwnd);
		HDC hdc = reinterpret_cast<HDC>(wParam);
		const UiColors &c = UiTheme_Colors();
		SetTextColor(hdc, c.text);
		SetBkColor(hdc, c.elevated);
		if (st != nullptr) {
			if (st->listBrush == nullptr) {
				st->listBrush = CreateSolidBrush(c.elevated);
			}
			return reinterpret_cast<INT_PTR>(st->listBrush);
		}
		break;
	}

	case WM_DRAWITEM: {
		const DRAWITEMSTRUCT *dis = reinterpret_cast<const DRAWITEMSTRUCT *>(lParam);
		if (dis == nullptr || dis->CtlID != IDC_UITHEME_LIST) break;
		if (dis->itemID == static_cast<UINT>(-1)) return TRUE;
		ThemeDlgState *st = StateOf(hwnd);
		if (st == nullptr) return TRUE;
		const int row = static_cast<int>(dis->itemData);
		HDC dc = dis->hDC;
		RECT rc = dis->rcItem;
		const bool selected = (dis->itemState & ODS_SELECTED) != 0;
		const UiColors &ui = UiTheme_Colors();
		const COLORREF back = selected ? UiTheme_Blend(ui.elevated, ui.accent, 28) : ui.elevated;
		HBRUSH br = CreateSolidBrush(back);
		FillRect(dc, &rc, br);
		DeleteObject(br);

		const HGDIOBJ oldFont = SelectObject(dc, UiTheme_Font(UiFont_Small));
		SetBkMode(dc, TRANSPARENT);
		SetTextColor(dc, ui.text);
		RECT rcText = rc;
		rcText.left += NcScale(8);
		rcText.right -= NcScale(50);
		WCHAR text[256];
		if (row < kColorRowCount) {
			WCHAR hex[16];
			FormatColor(st->colors.*(kColorMembers[row]), hex, COUNTOF(hex));
			wsprintfW(text, L"%s   %s", kColorKeys[row], hex);
			DrawTextW(dc, text, -1, &rcText, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
			RECT sw = { rc.right - NcScale(44), rc.top + NcScale(4), rc.right - NcScale(8), rc.bottom - NcScale(4) };
			HBRUSH sb = CreateSolidBrush(st->colors.*(kColorMembers[row]));
			FillRect(dc, &sw, sb);
			DeleteObject(sb);
			HBRUSH fb = CreateSolidBrush(ui.border);
			FrameRect(dc, &sw, fb);
			DeleteObject(fb);
		} else if (row < kDensityRow) {
			const int role = row - kFontRowStart;
			wsprintfW(text, L"%s   %s", kFontKeys[role], st->fontSpec[role]);
			DrawTextW(dc, text, -1, &rcText, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
		} else {
			wsprintfW(text, L"density   %s", DensityName(st->density));
			DrawTextW(dc, text, -1, &rcText, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
		}
		if (oldFont != nullptr) SelectObject(dc, oldFont);
		return TRUE;
	}

	case WM_COMMAND: {
		const int id = LOWORD(wParam);
		const int code = HIWORD(wParam);
		if (id == IDC_UITHEME_LIST && code == LBN_SELCHANGE) {
			UpdateInfo(hwnd);
			return TRUE;
		}
		if (id == IDC_UITHEME_EDIT && code == BN_CLICKED) {
			EditSelected(hwnd);
			return TRUE;
		}
		if (id == IDC_UITHEME_RESET && code == BN_CLICKED) {
			ResetSelected(hwnd);
			return TRUE;
		}
		if (id == IDC_UITHEME_RESETALL && code == BN_CLICKED) {
			ResetAll(hwnd);
			return TRUE;
		}
		if (id == IDOK) {
			SaveTheme(hwnd);
			EndDialog(hwnd, IDOK);
			return TRUE;
		}
		if (id == IDCANCEL) {
			EndDialog(hwnd, IDCANCEL);
			return TRUE;
		}
		break;
	}

	case WM_CLOSE:
		EndDialog(hwnd, IDCANCEL);
		return TRUE;

	case WM_DESTROY: {
		ThemeDlgState *st = StateOf(hwnd);
		if (st != nullptr) {
			if (st->listBrush != nullptr) DeleteObject(st->listBrush);
			delete st;
			SetWindowLongPtrW(hwnd, DWLP_USER, 0);
		}
		return TRUE;
	}

	default:
		break;
	}
	return FALSE;
}

} // namespace

void UiThemeConfigDlg(HWND hwndOwner) noexcept {
	ThemedDialogBoxParam(g_hInstance, MAKEINTRESOURCEW(IDD_UITHEME), hwndOwner, UiThemeDlgProc, 0);
}
