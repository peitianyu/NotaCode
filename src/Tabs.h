// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Tabs.h - lightweight document tabs (P8)
//
// Each tab owns one Scintilla document (SCI_CREATEDOCUMENT) plus a copy
// of the per-document globals that NotaCode keeps in NotaCode.cpp.
// Tab switching is just SCI_SETDOCPOINTER + restoring those globals, so
// the whole upstream file load/save path keeps working unchanged.
//======================================================================
#pragma once

#include "Edit.h"

struct TabDocState {
	HANDLE	doc;			// Scintilla document pointer (owned by the tab)
	const void *lexer;		// PEDITLEXER at capture time
	int		encoding;		// iCurrentEncoding
	int		originalEncoding;	// iOriginalEncoding
	int		eolMode;		// iCurrentEOLMode
	int		lexLangIndex;	// np2LexLangIndex
	int		cursorPos;		// SciCall_GetCurrentPos()
	int		anchorPos;		// SciCall_GetAnchor()
	int		firstVisibleLine;
	int		xOffset;
	bool	modified;
	bool	readOnlyFile;
	bool	readOnlyMode;
	EditFileVars fv;
	WCHAR	file[MAX_PATH + 40];
	WCHAR	excerpt[128];
};

// Bridge to the static document state in NotaCode.cpp
void TabBridgeCapture(TabDocState *st) noexcept;
void TabBridgeResetToNew() noexcept;
void TabBridgeActivate(const TabDocState *st) noexcept;
LPCWSTR TabBridgeCurrentFile() noexcept;

// Tab bar + tab management (Tabs.cpp)
bool TabsIsEnabled() noexcept;
void TabsInit(HWND hwndMain) noexcept;
bool TabsIsShown() noexcept;
void TabsSetShown(bool bShow) noexcept;
int  TabsBarHeight() noexcept;
void TabsBarLayout(int x, int y, int cx) noexcept;
HWND TabsBarWindow() noexcept;
void TabsRefresh() noexcept;
void TabsBeforeNewDocument() noexcept;
bool TabsBeforeOpenFile(LPCWSTR path) noexcept;
bool TabsCloseCurrent() noexcept;
// Closes any tabs showing a file that was deleted from disk without a save prompt.
void TabsFileDeleted(LPCWSTR path) noexcept;
void TabsNext() noexcept;
void TabsPrev() noexcept;
bool TabsSaveAllOnExit() noexcept;
int  TabsCount() noexcept;

// Per-workspace open-file session persistence.
void TabsSaveWorkspaceState(LPCWSTR workspace) noexcept;
bool TabsRestoreWorkspaceState(LPCWSTR workspace, bool replaceExisting) noexcept;
void TabsForgetWorkspaceState(LPCWSTR workspace) noexcept;
void TabsWorkspaceSessionEnableAutoSave() noexcept;

// Enumerate open documents (active tab first), for the search popup.
struct TabOpenDoc {
	HANDLE doc;
	WCHAR file[MAX_PATH + 40];
	bool active;
};
int TabsGetOpenDocs(TabOpenDoc *out, int maxCount) noexcept;
// Activate the tab that owns doc; false if no tab uses it.
bool TabsActivateDoc(HANDLE doc) noexcept;

// Side-by-side editor split (both panes share the same tab list).
void TabsToggleSplit() noexcept;
void TabsSplitWithTab(int index) noexcept;
bool TabsIsSplit() noexcept;
void TabsLayoutEditors(int x, int y, int cx, int cy,
	int *activeX = nullptr, int *activeY = nullptr, int *activeCX = nullptr, int *activeCY = nullptr) noexcept;
