// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// UiStatusBar.h - custom-drawn status bar implementing the SB_* protocol
//
// Drop-in replacement for msctls_statusbar32: the window handles the
// standard status bar messages (SB_SETPARTS / SB_SETTEXT / SB_GETTEXT /
// SB_GETRECT / SB_SIMPLE / SB_SETTIPTEXT ...) and sends the same
// NM_CLICK / NM_DBLCLK notifications, so the existing status bar code in
// NotaCode.cpp keeps working unchanged while the painting uses UiTheme
// tokens and fonts.
//======================================================================
#pragma once

#include <windows.h>

// Registers the status bar window class (idempotent).
void UiStatusBar_Init(HINSTANCE hInstance) noexcept;
// Creates the custom status bar child window.
HWND UiStatusBar_Create(HWND hwndParent, int id, bool visible) noexcept;
// True when hwnd is a custom status bar (used to skip native painting).
bool UiStatusBar_IsCustom(HWND hwnd) noexcept;
