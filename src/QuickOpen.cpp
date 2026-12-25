// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// QuickOpen.cpp - legacy Ctrl+Alt+P quick open entry
//
// Kept as a thin compatibility layer: the old native edit+listbox popup
// has been retired in favor of the themed CommandPalette file mode, so
// all quick-open entry points share one modern look and interaction.
//======================================================================
#include <windows.h>
#include "CommandPalette.h"
#include "QuickOpen.h"

void QuickOpenShow(HWND hwndMain) noexcept {
	CommandPaletteShow(hwndMain, GetMenu(hwndMain), false);
}

void QuickOpenHide() noexcept {
	CommandPaletteHide();
}

bool QuickOpenIsOpen() noexcept {
	return CommandPaletteIsOpen();
}

bool QuickOpenEatsKey(const MSG *msg) noexcept {
	return CommandPaletteEatsKey(msg);
}
