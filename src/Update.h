// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Update.h - check GitHub releases and one-click self update
//======================================================================
#pragma once

#include <windows.h>

// Check peitianyu/NotaCode latest release, prompt to download and install.
void UpdateCheckForUpdates(HWND hwnd) noexcept;
