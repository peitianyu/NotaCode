// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// UiDialog.h - flat token-based skin for custom Win32 dialogs
//======================================================================
#pragma once

#include <windows.h>

// Installs the UiTheme skin (token colors, flat rounded buttons,
// check/radio/group box) on a dialog window and its button controls.
void UiDialog_Init(HWND hwnd) noexcept;
