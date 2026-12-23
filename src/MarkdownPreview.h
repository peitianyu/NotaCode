// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// MarkdownPreview.h - rendered Markdown preview shown over the editor area
//
// Toggled from the "Preview" button on the tab bar when the active document
// is a Markdown file. The preview is a child window laid out over hwndEdit
// (like ImagePreview); it renders the current editor text (including unsaved
// edits) with headings, emphasis, inline code, fenced code blocks, lists,
// quotes, tables, links and horizontal rules.
//======================================================================
#pragma once

#include <windows.h>
#include <string>

void MarkdownPreviewInit(HWND hwndParent) noexcept;
void MarkdownPreviewDestroy() noexcept;

// True when the file name has a Markdown extension.
bool MarkdownPreviewIsMarkdownFile(LPCWSTR path) noexcept;

// True when the preview toggle is on.
bool MarkdownPreviewIsOn() noexcept;

// Shows the preview for a Markdown document (when the toggle is on) or hides it
// for any other document. Reloads the editor text when showing.
void MarkdownPreviewSync(LPCWSTR path) noexcept;

// The document text changed while the preview is visible: re-render soon.
void MarkdownPreviewContentChanged() noexcept;

// Tab bar button: toggles the preview for the active document.
void MarkdownPreviewToggle() noexcept;

// Positions the preview over the editor rect (called from MsgSize()).
void MarkdownPreviewLayout(int x, int y, int cx, int cy) noexcept;

// Opens a link target: http/https/mailto via the shell, other targets as workspace files.
void FollowLinkTarget(const std::wstring &target) noexcept;
