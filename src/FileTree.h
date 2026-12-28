// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// FileTree.h - lazy-loading folder tree for the sidebar panel (M2)
//======================================================================
#pragma once

void FileTreeCreate(HWND hwndMain) noexcept;	// creates the tree inside PanelSlot_Sidebar
void FileTreeSetRoot(LPCWSTR lpszFolder) noexcept;
void FileTreeFocus() noexcept;
// Schedules a debounced refresh of the folder tree after external changes.
void FileTreeNotifyChanged() noexcept;
// Prompts for a file name and creates/opens it in the current workspace root.
void FileTreeNewFileInWorkspace() noexcept;
