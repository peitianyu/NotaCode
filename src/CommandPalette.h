// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// CommandPalette.h - centered command palette (files + menu commands)
//
// Ctrl+P opens the palette in file mode, Ctrl+Shift+P opens it with the
// ">" command prefix. The popup is drawn with the UI theme tokens; the
// input line is a borderless edit control so IME input keeps working.
//======================================================================
#pragma once

#include <windows.h>

// Toggles the palette. commandsMode prefills '>' (commands) vs empty (files).
void CommandPaletteShow(HWND hwndMain, HMENU hmenuMain, bool commandsMode) noexcept;
// Hides the palette if it is open.
void CommandPaletteHide() noexcept;
bool CommandPaletteIsOpen() noexcept;
// Keeps plain keys inside the palette from reaching main-window accelerators.
bool CommandPaletteEatsKey(const MSG *msg) noexcept;
// Frees palette resources on application shutdown.
void CommandPaletteDestroy() noexcept;
