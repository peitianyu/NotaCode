// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// UiTheme.cpp - UI design tokens: colors, fonts, metrics
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>
#include <cstdlib>
#include <cwchar>
#include "config.h"
#include "Helpers.h"
#include "NotaUtil.h"
#include "DarkMode.h"
#include "UiTheme.h"
#include "Styles.h"

// Built-in One Dark baseline (dark theme) and One Light baseline (light theme).
// VS Code "2026" style dark palette (sampled from the editor screenshot):
// editor #121314, chrome #191A1B, border #242526, text #C9D1D9, muted #8B949E,
// accent/selection tint #569CD6 -> #253A42, types #4EC9B0.
static const UiColors kDarkColors = {
	/*window*/       RGB(0x19, 0x1A, 0x1B),
	/*surface*/      RGB(0x12, 0x13, 0x14),
	/*elevated*/     RGB(0x20, 0x21, 0x22),
	/*border*/       RGB(0x24, 0x25, 0x26),
	/*borderSubtle*/ RGB(0x20, 0x21, 0x22),
	/*text*/         RGB(0xC9, 0xD1, 0xD9),
	/*textMuted*/    RGB(0x8B, 0x94, 0x9E),
	/*textDim*/      RGB(0x6E, 0x76, 0x81),
	/*accent*/       RGB(0x56, 0x9C, 0xD6),
	/*accentFg*/     RGB(0x0B, 0x12, 0x20),
	/*hover*/        RGB(0x24, 0x25, 0x26),
	/*active*/       RGB(0x2A, 0x2B, 0x2C),
	/*danger*/       RGB(0xFF, 0x7B, 0x72),
	/*warn*/         RGB(0xD2, 0x99, 0x22),
	/*ok*/           RGB(0x3F, 0xB9, 0x50),
};

// VS Code "2026" style light palette (mirrors the dark theme's structure).
static const UiColors kLightColors = {
	/*window*/       RGB(0xF3, 0xF3, 0xF3),
	/*surface*/      RGB(0xFF, 0xFF, 0xFF),
	/*elevated*/     RGB(0xFF, 0xFF, 0xFF),
	/*border*/       RGB(0xD8, 0xD8, 0xD8),
	/*borderSubtle*/ RGB(0xE8, 0xE8, 0xE8),
	/*text*/         RGB(0x3B, 0x3B, 0x3B),
	/*textMuted*/    RGB(0x5B, 0x64, 0x70),
	/*textDim*/      RGB(0x7F, 0x86, 0x8F),
	/*accent*/       RGB(0x00, 0x69, 0xAE),
	/*accentFg*/     RGB(0xFF, 0xFF, 0xFF),
	/*hover*/        RGB(0xE8, 0xE8, 0xE8),
	/*active*/       RGB(0xDC, 0xDC, 0xDC),
	/*danger*/       RGB(0xCD, 0x31, 0x31),
	/*warn*/         RGB(0x8F, 0x65, 0x00),
	/*ok*/           RGB(0x08, 0x7D, 0x52),
};

// VS Code style ANSI palette for the embedded terminal; mirrors the shipped [TerminalColors] defaults.
static const UiTerminalColors kDarkTerminal = {
	RGB(0xC9, 0xD1, 0xD9), RGB(0x12, 0x13, 0x14),
	RGB(0x56, 0x9C, 0xD6), RGB(0x25, 0x3A, 0x42),
	{
		RGB(0x12, 0x13, 0x14), RGB(0xFF, 0x7B, 0x72), RGB(0x3F, 0xB9, 0x50), RGB(0xD2, 0x99, 0x22),
		RGB(0x56, 0x9C, 0xD6), RGB(0xFF, 0x7B, 0x72), RGB(0x4E, 0xC9, 0xB0), RGB(0xC9, 0xD1, 0xD9),
		RGB(0x6E, 0x76, 0x81), RGB(0xFF, 0x7B, 0x72), RGB(0x3F, 0xB9, 0x50), RGB(0xD2, 0x99, 0x22),
		RGB(0x56, 0x9C, 0xD6), RGB(0xFF, 0x7B, 0x72), RGB(0x4E, 0xC9, 0xB0), RGB(0xFF, 0xFF, 0xFF),
	},
};

static const UiTerminalColors kLightTerminal = {
	RGB(0x3B, 0x3B, 0x3B), RGB(0xFF, 0xFF, 0xFF),
	RGB(0x05, 0x50, 0xAE), RGB(0xD6, 0xE7, 0xFF),
	{
		RGB(0x3B, 0x3B, 0x3B), RGB(0xCF, 0x22, 0x2E), RGB(0x1A, 0x7F, 0x37), RGB(0xBF, 0x87, 0x00),
		RGB(0x05, 0x50, 0xAE), RGB(0x82, 0x50, 0xDF), RGB(0x26, 0x7F, 0x99), RGB(0x65, 0x6D, 0x76),
		RGB(0x6E, 0x77, 0x81), RGB(0xCF, 0x22, 0x2E), RGB(0x1A, 0x7F, 0x37), RGB(0xBF, 0x87, 0x00),
		RGB(0x05, 0x50, 0xAE), RGB(0x82, 0x50, 0xDF), RGB(0x26, 0x7F, 0x99), RGB(0xFF, 0xFF, 0xFF),
	},
};

static const UiGitColors kDarkGit = {
	{ RGB(0x61, 0xAF, 0xEF), RGB(0xC6, 0x78, 0xDD), RGB(0x98, 0xC3, 0x79), RGB(0xE5, 0xC0, 0x7B),
	  RGB(0xE0, 0x6C, 0x75), RGB(0x56, 0xB6, 0xC2), RGB(0xD1, 0x9A, 0x66), RGB(0x7F, 0x84, 0x8E) },
	RGB(0x98, 0xC3, 0x79), RGB(0xE0, 0x6C, 0x75), RGB(0x7F, 0x84, 0x8E), RGB(0x61, 0xAF, 0xEF),
};

static const UiGitColors kLightGit = {
	{ RGB(0x40, 0x78, 0xF2), RGB(0xA6, 0x26, 0xA4), RGB(0x50, 0xA1, 0x4F), RGB(0xC1, 0x84, 0x01),
	  RGB(0xE4, 0x56, 0x49), RGB(0x01, 0x84, 0xBC), RGB(0x98, 0x68, 0x01), RGB(0x69, 0x6C, 0x77) },
	RGB(0x50, 0xA1, 0x4F), RGB(0xE4, 0x56, 0x49), RGB(0x69, 0x6C, 0x77), RGB(0x40, 0x78, 0xF2),
};

// Default metric values at 96 DPI: default / compact / comfortable.
enum {
	MetricRow_Tabbar = 0,
	MetricRow_PanelHeader,
	MetricRow_TreeRow,
	MetricRow_Splitter,
	MetricRow_Scrollbar,
	MetricRow_RadiusSmall,
	MetricRow_RadiusCard,
	MetricRow_Count,
};

// Font sizes are aligned with the editor's default 11 pt (15 logical px at 96 DPI)
// so file tree, editor, terminal and agent text share one type size at startup.
static const int kMetrics[3][MetricRow_Count] = {
	{ 30, 32, 26, 6, 10, 4, 8 },	// default
	{ 26, 28, 22, 6, 10, 4, 8 },	// compact
	{ 34, 36, 30, 6, 10, 4, 8 },	// comfortable
};

static const WCHAR *const kDefaultFontSpec[UiFont_BaseCount] = {
	L"font:Segoe UI Variable Text; size:15",
	L"font:Segoe UI Variable Text; size:13",
	L"font:Segoe UI Variable Display; size:17; bold",
	L"font:$(Code); size:15",
	L"font:Segoe Fluent Icons; size:18",
};

static const WCHAR *const kFontKeys[UiFont_BaseCount] = {
	L"ui", L"small", L"headline", L"mono", L"icon",
};

static UiColors s_colors = kDarkColors;
static UiTerminalColors s_termColors = kDarkTerminal;
static UiGitColors s_gitColors = kDarkGit;
static int s_density = 0;
static WCHAR s_fontSpec[UiFont_BaseCount][128];
static HFONT s_fonts[UiFont_Count] = {};
static bool s_fontsValid = false;
static UINT s_fontRevision = 1;
static UINT s_themeMsg = 0;
static LPCWSTR ThemeFilePath() noexcept;

static UiFontRole BaseFontRole(UiFontRole role) noexcept {
	switch (role) {
	case UiFont_BodyBold:
	case UiFont_BodyItalic:
	case UiFont_BodyBoldItalic:
		return UiFont_Body;
	case UiFont_SmallBold:
		return UiFont_Small;
	case UiFont_MonoBold:
		return UiFont_Mono;
	default:
		return (role >= 0 && role < UiFont_BaseCount) ? role : UiFont_Body;
	}
}

bool UiTheme_IsDark() noexcept {
	return DarkMode_IsActive() != 0;
}

static bool QueryHighContrast() noexcept {
	HIGHCONTRASTW hc{};
	hc.cbSize = sizeof(hc);
	return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

bool UiTheme_IsHighContrast() noexcept {
	return QueryHighContrast();
}

static void ApplyHighContrastColors() noexcept {
	const COLORREF window = GetSysColor(COLOR_BTNFACE);
	const COLORREF surface = GetSysColor(COLOR_WINDOW);
	const COLORREF text = GetSysColor(COLOR_WINDOWTEXT);
	const COLORREF highlight = GetSysColor(COLOR_HIGHLIGHT);
	const COLORREF highlightText = GetSysColor(COLOR_HIGHLIGHTTEXT);
	const COLORREF hoverBg = GetSysColor(COLOR_BTNSHADOW);
	s_colors.window = window;
	s_colors.surface = surface;
	s_colors.elevated = surface;
	s_colors.border = text;
	s_colors.borderSubtle = GetSysColor(COLOR_GRAYTEXT);
	s_colors.text = text;
	s_colors.textMuted = text;
	s_colors.textDim = GetSysColor(COLOR_GRAYTEXT);
	s_colors.accent = highlight;
	s_colors.accentFg = highlightText;
	s_colors.hover = hoverBg;
	s_colors.active = hoverBg;
	s_colors.danger = text;
	s_colors.warn = text;
	s_colors.ok = text;
	s_termColors.fore = text;
	s_termColors.back = surface;
	s_termColors.cursor = text;
	s_termColors.selection = highlight;
}

UINT UiTheme_Message() noexcept {
	if (s_themeMsg == 0) {
		s_themeMsg = RegisterWindowMessageW(L"NotaCode.UiThemeChanged");
	}
	return s_themeMsg;
}

const UiColors &UiTheme_Colors() noexcept {
	return s_colors;
}

const UiTerminalColors &UiTheme_TerminalColors() noexcept {
	return s_termColors;
}

const UiGitColors &UiTheme_GitColors() noexcept {
	return s_gitColors;
}

int UiTheme_Density() noexcept {
	return s_density;
}

LPCWSTR UiTheme_FontSpec(UiFontRole role) noexcept {
	return s_fontSpec[BaseFontRole(role)];
}

const UiColors &UiTheme_DefaultColors(bool dark) noexcept {
	return dark ? kDarkColors : kLightColors;
}

LPCWSTR UiTheme_DefaultFontSpec(UiFontRole role) noexcept {
	return kDefaultFontSpec[BaseFontRole(role)];
}

UINT UiTheme_FontRevision() noexcept {
	return s_fontRevision;
}

LPCWSTR UiTheme_ActiveThemeFilePath() noexcept {
	return ThemeFilePath();
}

static LPCWSTR ThemeFilePath() noexcept {
	if (UiTheme_IsDark() && darkStyleThemeFilePath[0] != L'\0') {
		return darkStyleThemeFilePath;
	}
	return szIniFile;
}

static bool ParseColor(LPCWSTR text, COLORREF *out) noexcept {
	if (text == nullptr) return false;
	while (*text == L' ' || *text == L'\t') ++text;
	if (*text == L'#') ++text;
	if (lstrlenW(text) != 6) return false;
	WCHAR *end = nullptr;
	const unsigned long value = wcstoul(text, &end, 16);
	if (end == text || *end != L'\0') return false;
	*out = RGB((value >> 16) & 0xFF, (value >> 8) & 0xFF, value & 0xFF);
	return true;
}

static void ReadColor(LPCWSTR section, LPCWSTR key, COLORREF *target, LPCWSTR path) noexcept {
	WCHAR buf[64];
	buf[0] = L'\0';
	GetPrivateProfileStringW(section, key, L"", buf, COUNTOF(buf), path);
	COLORREF value;
	if (ParseColor(buf, &value)) {
		*target = value;
	}
}

static void LoadFontSpecs(LPCWSTR path) noexcept {
	for (int i = 0; i < UiFont_BaseCount; ++i) {
		GetPrivateProfileStringW(L"UiFonts", kFontKeys[i], kDefaultFontSpec[i],
			s_fontSpec[i], COUNTOF(s_fontSpec[i]), path);
	}
}

void UiTheme_InvalidateFonts() noexcept {
	for (int i = 0; i < UiFont_Count; ++i) {
		if (s_fonts[i] != nullptr) {
			DeleteObject(s_fonts[i]);
			s_fonts[i] = nullptr;
		}
	}
	s_fontsValid = false;
	++s_fontRevision;
}

void UiTheme_Load() noexcept {
	const bool dark = UiTheme_IsDark();
	s_colors = dark ? kDarkColors : kLightColors;
	s_termColors = dark ? kDarkTerminal : kLightTerminal;
	s_gitColors = dark ? kDarkGit : kLightGit;
	s_density = 0;

	const LPCWSTR path = ThemeFilePath();
	if (path != nullptr && path[0] != L'\0') {
		struct ColorKey {
			LPCWSTR key;
			COLORREF UiColors::*field;
		};
		static const ColorKey kColorKeys[] = {
			{ L"window", &UiColors::window },
			{ L"surface", &UiColors::surface },
			{ L"elevated", &UiColors::elevated },
			{ L"border", &UiColors::border },
			{ L"borderSubtle", &UiColors::borderSubtle },
			{ L"text", &UiColors::text },
			{ L"textMuted", &UiColors::textMuted },
			{ L"textDim", &UiColors::textDim },
			{ L"accent", &UiColors::accent },
			{ L"accentFg", &UiColors::accentFg },
			{ L"hover", &UiColors::hover },
			{ L"active", &UiColors::active },
			{ L"danger", &UiColors::danger },
			{ L"warn", &UiColors::warn },
			{ L"ok", &UiColors::ok },
		};
		for (const ColorKey &entry : kColorKeys) {
			ReadColor(L"UiTheme", entry.key, &(s_colors.*entry.field), path);
		}

		ReadColor(L"TerminalColors", L"fore", &s_termColors.fore, path);
		ReadColor(L"TerminalColors", L"back", &s_termColors.back, path);
		ReadColor(L"TerminalColors", L"cursor", &s_termColors.cursor, path);
		ReadColor(L"TerminalColors", L"selection", &s_termColors.selection, path);
		for (int i = 0; i < 16; ++i) {
			WCHAR key[16];
			wsprintfW(key, L"ansi%d", i);
			ReadColor(L"TerminalColors", key, &s_termColors.ansi[i], path);
		}

		for (int i = 0; i < 8; ++i) {
			WCHAR key[16];
			wsprintfW(key, L"lane%d", i);
			ReadColor(L"GitColors", key, &s_gitColors.lane[i], path);
		}
		ReadColor(L"GitColors", L"added", &s_gitColors.added, path);
		ReadColor(L"GitColors", L"deleted", &s_gitColors.deleted, path);
		ReadColor(L"GitColors", L"context", &s_gitColors.context, path);
		ReadColor(L"GitColors", L"header", &s_gitColors.header, path);

		WCHAR density[32];
		density[0] = L'\0';
		GetPrivateProfileStringW(L"UiMetrics", L"density", L"default", density, COUNTOF(density), path);
		if (_wcsicmp(density, L"compact") == 0) {
			s_density = 1;
		} else if (_wcsicmp(density, L"comfortable") == 0) {
			s_density = 2;
		}
		LoadFontSpecs(path);
	} else {
		for (int i = 0; i < UiFont_BaseCount; ++i) {
			lstrcpynW(s_fontSpec[i], kDefaultFontSpec[i], COUNTOF(s_fontSpec[i]));
		}
	}
	if (QueryHighContrast()) {
		ApplyHighContrastColors();
	}
	UiTheme_InvalidateFonts();
}

int UiTheme_Metric(UiMetric metric) noexcept {
	if (metric < 0 || metric >= UiMetric_Count) {
		return 0;
	}
	int row = MetricRow_Count;
	switch (metric) {
	case UiMetric_TabbarHeight: row = MetricRow_Tabbar; break;
	case UiMetric_PanelHeaderHeight: row = MetricRow_PanelHeader; break;
	case UiMetric_TreeRowHeight: row = MetricRow_TreeRow; break;
	case UiMetric_SplitterWidth: row = MetricRow_Splitter; break;
	case UiMetric_ScrollbarWidth: row = MetricRow_Scrollbar; break;
	case UiMetric_RadiusSmall: row = MetricRow_RadiusSmall; break;
	case UiMetric_RadiusCard: row = MetricRow_RadiusCard; break;
	default: break;
	}
	if (row >= MetricRow_Count) return 0;
	const int density = (s_density >= 0 && s_density <= 2) ? s_density : 0;
	return NcScale(kMetrics[density][row]);
}

COLORREF UiTheme_Blend(COLORREF base, COLORREF overlay, int percent) noexcept {
	if (percent <= 0) return base;
	if (percent >= 100) return overlay;
	const int r = (GetRValue(base) * (100 - percent) + GetRValue(overlay) * percent) / 100;
	const int g = (GetGValue(base) * (100 - percent) + GetGValue(overlay) * percent) / 100;
	const int b = (GetBValue(base) * (100 - percent) + GetBValue(overlay) * percent) / 100;
	return RGB(r, g, b);
}

//----------------------------------------------------------------------
// Fonts
//----------------------------------------------------------------------

static int CALLBACK FontEnumProc(const LOGFONTW *, const TEXTMETRICW *, DWORD, LPARAM lParam) noexcept {
	*reinterpret_cast<bool *>(lParam) = true;
	return 0;
}

static bool FontFamilyExists(LPCWSTR face) noexcept {
	if (face == nullptr || face[0] == L'\0') return false;
	HDC dc = GetDC(nullptr);
	if (dc == nullptr) return false;
	LOGFONTW lf = {};
	lf.lfCharSet = DEFAULT_CHARSET;
	lstrcpynW(lf.lfFaceName, face, LF_FACESIZE);
	bool found = false;
	EnumFontFamiliesExW(dc, &lf, FontEnumProc, reinterpret_cast<LPARAM>(&found), 0);
	ReleaseDC(nullptr, dc);
	return found;
}

static int DefaultFontSize(int role) noexcept {
	switch (role) {
	case UiFont_Body: return 15;
	case UiFont_Small: return 13;
	case UiFont_Headline: return 17;
	case UiFont_Mono: return 15;
	case UiFont_Icon: return 18;
	default: return 15;
	}
}

static LPCWSTR DefaultFontFace(int role) noexcept {
	switch (role) {
	case UiFont_Mono: return L"Consolas";
	case UiFont_Icon: return L"Segoe Fluent Icons";
	default: return L"Segoe UI";
	}
}

static LPCWSTR FallbackFontFace(int role) noexcept {
	switch (role) {
	case UiFont_Mono: return L"Consolas";
	case UiFont_Icon:
		return FontFamilyExists(L"Segoe Fluent Icons") ? L"Segoe Fluent Icons"
			: (FontFamilyExists(L"Segoe MDL2 Assets") ? L"Segoe MDL2 Assets" : L"Segoe UI Symbol");
	default:
		return FontFamilyExists(L"Segoe UI Variable Text") ? L"Segoe UI Variable Text" : L"Segoe UI";
	}
}

static void ParseFontValue(LPCWSTR spec, LPWSTR face, int cchFace, int *px, bool *bold, bool *italic) noexcept {
	face[0] = L'\0';
	*px = 0;
	*bold = false;
	*italic = false;
	if (spec == nullptr) return;

	LPCWSTR p = wcsstr(spec, L"font:");
	if (p != nullptr) {
		p += 5;
		while (*p == L' ' || *p == L'\t') ++p;
		LPCWSTR end = p;
		while (*end != L'\0' && *end != L';') ++end;
		int len = static_cast<int>(end - p);
		while (len > 0 && (p[len - 1] == L' ' || p[len - 1] == L'\t')) --len;
		if (len >= cchFace) len = cchFace - 1;
		if (len > 0) {
			memcpy(face, p, static_cast<size_t>(len) * sizeof(WCHAR));
		}
		face[len] = L'\0';
	}

	p = wcsstr(spec, L"size:");
	if (p != nullptr) {
		p += 5;
		while (*p == L' ' || *p == L'\t') ++p;
		const int value = static_cast<int>(wcstol(p, nullptr, 10));
		if (value > 0) *px = value;
	}

	// Attributes live in their own ';' separated tokens.
	p = spec;
	while (*p != L'\0') {
		while (*p == L';' || *p == L' ' || *p == L'\t') ++p;
		if (*p == L'\0') break;
		LPCWSTR end = p;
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

int UiTheme_FontPx(UiFontRole role) noexcept {
	const UiFontRole base = BaseFontRole(role);
	WCHAR face[LF_FACESIZE];
	int px = 0;
	bool bold = false;
	bool italic = false;
	ParseFontValue(s_fontSpec[base], face, COUNTOF(face), &px, &bold, &italic);
	if (px <= 0) px = DefaultFontSize(base);
	return px;
}

static HFONT BuildFont(int role) noexcept {
	WCHAR face[LF_FACESIZE];
	int px = 0;
	bool bold = false;
	bool italic = false;
	const UiFontRole base = BaseFontRole(static_cast<UiFontRole>(role));
	LPCWSTR spec = s_fontSpec[base];
	ParseFontValue(spec, face, COUNTOF(face), &px, &bold, &italic);
	if (px <= 0) px = DefaultFontSize(base);
	switch (role) {
	case UiFont_BodyBold:
	case UiFont_SmallBold:
	case UiFont_MonoBold:
		bold = true;
		break;
	case UiFont_BodyItalic:
		italic = true;
		break;
	case UiFont_BodyBoldItalic:
		bold = true;
		italic = true;
		break;
	default:
		break;
	}

	if (face[0] == L'$') {
		WCHAR resolved[LF_FACESIZE] = L"";
		if (Style_StrGetFontEx(spec, resolved, COUNTOF(resolved), false) && resolved[0] != L'\0') {
			lstrcpynW(face, resolved, COUNTOF(face));
		} else {
			face[0] = L'\0';
		}
	}
	if (face[0] == L'\0') {
		lstrcpynW(face, DefaultFontFace(role), COUNTOF(face));
	}
	if (!FontFamilyExists(face)) {
		lstrcpynW(face, FallbackFontFace(role), COUNTOF(face));
	}
	if (!FontFamilyExists(face)) {
		lstrcpynW(face, L"Segoe UI", COUNTOF(face));
	}
	const int height = -NcScale((px > 4) ? px : 4);
	return CreateFontW(height, 0, 0, 0, bold ? FW_SEMIBOLD : FW_NORMAL,
		italic ? TRUE : FALSE, FALSE, FALSE, DEFAULT_CHARSET,
		OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
		DEFAULT_PITCH | FF_DONTCARE, face);
}

HFONT UiTheme_Font(UiFontRole role) noexcept {
	if (role < 0 || role >= UiFont_Count) {
		role = UiFont_Body;
	}
	if (!s_fontsValid) {
		for (int i = 0; i < UiFont_Count; ++i) {
			s_fonts[i] = BuildFont(i);
		}
		s_fontsValid = true;
	}
	if (s_fonts[role] == nullptr) {
		s_fonts[role] = BuildFont(role);
	}
	return s_fonts[role];
}

//----------------------------------------------------------------------
// Broadcast
//----------------------------------------------------------------------

static BOOL CALLBACK ThemeChangedChildProc(HWND hwnd, LPARAM lParam) noexcept {
	if (IsWindow(hwnd)) {
		SendMessageW(hwnd, static_cast<UINT>(lParam), 0, 0);
	}
	return TRUE;
}

void UiTheme_Refresh(HWND hwndMain) noexcept {
	UiTheme_Load();
	if (hwndMain != nullptr && IsWindow(hwndMain)) {
		const UINT msg = UiTheme_Message();
		EnumChildWindows(hwndMain, ThemeChangedChildProc, static_cast<LPARAM>(msg));
		InvalidateRect(hwndMain, nullptr, TRUE);
	}
}
