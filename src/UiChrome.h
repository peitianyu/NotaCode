// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// UiChrome.h - frameless window frame and custom title bar
//
// Implements the plan's P2: the system title bar is removed, the tab bar
// and caption buttons live in a single 36px strip painted on the main
// window, and the native menu bar is replaced by an app menu button.
// Set [Settings] UseNativeFrame=1 to restore the stock window frame.
//======================================================================
#pragma once

#include <windows.h>

// Reads the ini switch, applies DWM attributes, forces a frame recalculation.
// hmenu is the main menu kept alive for the app menu button.
void UiChrome_Init(HWND hwndMain, HMENU hmenu) noexcept;
bool UiChrome_IsEnabled() noexcept;
// Height of the custom title bar in pixels (0 when the native frame is used).
int UiChrome_TitleBarHeight() noexcept;
// Positions the tab bar inside the title bar and computes hit rectangles.
void UiChrome_Layout(HWND hwndMain, int cx) noexcept;

// Message helpers wired into MainWndProc.
LRESULT UiChrome_NcCalcSize(HWND hwnd, WPARAM wParam, LPARAM lParam) noexcept;
LRESULT UiChrome_NcHitTest(HWND hwnd, LPARAM lParam) noexcept;
void UiChrome_Paint(HWND hwnd, HDC hdc, int cx, int cy) noexcept;
void UiChrome_MouseMove(HWND hwnd, int x, int y) noexcept;
void UiChrome_MouseLeave(HWND hwnd) noexcept;
// Returns true when the click was consumed by the app menu button.
bool UiChrome_LButtonDown(HWND hwnd, int x, int y) noexcept;
// Handles WM_NCLBUTTONDOWN hit codes for the custom caption buttons
// (HTMINBUTTON / HTMAXBUTTON / HTCLOSE). Returns true when consumed.
bool UiChrome_NcButton(HWND hwnd, WPARAM hit) noexcept;
// Re-applies DWM border color after a theme switch.
void UiChrome_RefreshTheme(HWND hwndMain) noexcept;
