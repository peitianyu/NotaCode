// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// UiTheme.h - UI design tokens (colors, fonts, metrics) for the chrome
//
// Values are read from the active color scheme file (the main ini for
// the light theme, the sibling dark theme ini for the dark theme):
//   [UiTheme]        window/surface/border/text/accent ... colors
//   [UiFonts]        ui/small/headline/mono/icon font roles
//   [UiMetrics]      density=default|compact|comfortable
//   [TerminalColors] fore/back/cursor/selection/ansi0..ansi15
//   [GitColors]      lane0..lane7/added/deleted/context/header
// Missing keys fall back to the built-in One Dark / One Light tokens.
//======================================================================
#pragma once

#include <windows.h>

// Colors currently used by the application shell.
struct UiColors {
	COLORREF window;		// title bar / tab bar / panel headers / status bar
	COLORREF surface;		// editor background, panel content
	COLORREF elevated;		// cards, popups, input fields, hover base
	COLORREF border;		// 1px separators
	COLORREF borderSubtle;	// weaker inner lines
	COLORREF text;			// primary text
	COLORREF textMuted;		// secondary text, panel titles
	COLORREF textDim;		// placeholders, disabled items
	COLORREF accent;		// selection, links, primary buttons
	COLORREF accentFg;		// text on accent background
	COLORREF hover;			// hovered item background
	COLORREF active;		// pressed / selected background
	COLORREF danger;
	COLORREF warn;
	COLORREF ok;
};

// Terminal palette (ANSI 0..15 plus default colors).
struct UiTerminalColors {
	COLORREF fore;
	COLORREF back;
	COLORREF cursor;
	COLORREF selection;
	COLORREF ansi[16];
};

// Git graph palette.
struct UiGitColors {
	COLORREF lane[8];
	COLORREF added;
	COLORREF deleted;
	COLORREF context;
	COLORREF header;
};

enum UiFontRole {
	UiFont_Body = 0,
	UiFont_Small,
	UiFont_Headline,
	UiFont_Mono,
	UiFont_Icon,
	UiFont_BaseCount,		// roles editable through [UiFonts]
	// Derived roles reuse a base role's face/size with forced weight/slant.
	UiFont_BodyBold = UiFont_BaseCount,
	UiFont_BodyItalic,
	UiFont_BodyBoldItalic,
	UiFont_SmallBold,
	UiFont_MonoBold,
	UiFont_Count,
};

enum UiMetric {
	UiMetric_TabbarHeight = 0,
	UiMetric_PanelHeaderHeight,
	UiMetric_TreeRowHeight,
	UiMetric_SplitterWidth,
	UiMetric_ScrollbarWidth,
	UiMetric_RadiusSmall,
	UiMetric_RadiusCard,
	UiMetric_Count,
};

// Reads the active theme file and rebuilds cached fonts.
void UiTheme_Load() noexcept;
// Reloads tokens and repaints every UI child window of hwndMain.
void UiTheme_Refresh(HWND hwndMain) noexcept;
// Drops cached fonts (DPI or default editor font changed).
void UiTheme_InvalidateFonts() noexcept;
// Registered message sent to child windows on theme/DPI changes.
UINT UiTheme_Message() noexcept;

const UiColors &UiTheme_Colors() noexcept;
const UiTerminalColors &UiTheme_TerminalColors() noexcept;
const UiGitColors &UiTheme_GitColors() noexcept;
bool UiTheme_IsDark() noexcept;

// True when Windows High Contrast mode is active (theme tokens are then
// overridden with system colors in UiTheme_Load).
bool UiTheme_IsHighContrast() noexcept;
// Density: 0 = default, 1 = compact, 2 = comfortable.
int UiTheme_Density() noexcept;

// Metric value at the current DPI.
int UiTheme_Metric(UiMetric metric) noexcept;
// Cached UI font for the role (never returns nullptr).
HFONT UiTheme_Font(UiFontRole role) noexcept;
// Logical pixel size (at 96 DPI) configured for a font role.
int UiTheme_FontPx(UiFontRole role) noexcept;
// Bumped whenever cached fonts are invalidated (DPI or theme reload).
// Panels cache heights/pointers and must rebuild when this changes.
UINT UiTheme_FontRevision() noexcept;

// Blends overlay over base with the given overlay opacity in percent (0..100).
COLORREF UiTheme_Blend(COLORREF base, COLORREF overlay, int percent) noexcept;

// Active theme file path (main ini for the light theme, dark theme ini for dark).
LPCWSTR UiTheme_ActiveThemeFilePath() noexcept;
// Spec string ("font:Face; size:13; bold") currently used by a font role.
LPCWSTR UiTheme_FontSpec(UiFontRole role) noexcept;
// Built-in defaults, used by the Interface customization dialog.
const UiColors &UiTheme_DefaultColors(bool dark) noexcept;
LPCWSTR UiTheme_DefaultFontSpec(UiFontRole role) noexcept;
