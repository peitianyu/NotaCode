// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// QuickOpen.h - legacy Ctrl+Alt+P quick open entry (forwards to CommandPalette)
//======================================================================
#pragma once

void QuickOpenShow(HWND hwndMain) noexcept;	// toggle popup
void QuickOpenHide() noexcept;
bool QuickOpenIsOpen() noexcept;
// Message loop hook: true if the message belongs to the quick open popup and
// must bypass the main window accelerator table.
bool QuickOpenEatsKey(const MSG *msg) noexcept;
