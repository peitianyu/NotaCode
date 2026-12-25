// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Search.h - search text in the current file / all open tabs
//
//  Alt+Shift+F opens a popup with a search box and a list of matching
//  lines below it. Enter or double-click jumps to the match (switching
//  to the tab that owns it if needed).
//======================================================================
#pragma once

// Shows (or toggles) the search popup. When initialText is given, it becomes the
// query and is preselected so typing replaces it.
void SearchShow(HWND hwndMain, LPCWSTR initialText = nullptr) noexcept;
// Opens the search popup scoped to a folder and searches files inside it
// recursively (results open the file on disk when selected).
void SearchShowInFolder(HWND hwndMain, LPCWSTR folderPath) noexcept;
// Message loop hook: true if the message belongs to the search popup and
// must not be eaten by the main window accelerator table.
bool SearchEatsKey(const MSG *msg) noexcept;
