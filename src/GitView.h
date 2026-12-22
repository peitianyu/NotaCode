// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// GitView.h - Git graph + working-tree diff review window
//
// A modeless owned window showing the repository's commit graph (colored
// lanes, branch/tag refs) and, for the selected commit, its details and
// colorized unified diff. The first list entry is the working tree: it
// lists uncommitted changes (including files edited by the AI agent) with
// their diff, so agent edits can be reviewed before committing.
//======================================================================
#pragma once

#include <windows.h>

// Toggles the Git window (creates it on first use, refreshes when shown).
void GitViewToggle(HWND hwndMain) noexcept;
void GitViewShow(HWND hwndMain) noexcept;
void GitViewHide() noexcept;
bool GitViewIsShown() noexcept;

// Called after the agent modified a workspace file: schedule a refresh.
void GitViewNotifyChanged() noexcept;

// Destroys the window (main window is shutting down).
void GitViewDestroy() noexcept;
