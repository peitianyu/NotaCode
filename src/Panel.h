// This file is part of Notepad4.
// See License.txt for details about distribution and modification.
//======================================================================
// Panel.h - minimal docked panel host (sidebar / bottom / chat slot)
//
// Three generic slots hosted by the main window:
//   PanelSlot_Sidebar  left    - file tree          (M2)
//   PanelSlot_Bottom   bottom  - terminal / output  (M3)
//   PanelSlot_Chat     right   - hax chat           (reserved for P7)
// Each slot is just a container HWND; modules attach their own child
// window with PanelSetSlotContent().
//======================================================================
#pragma once

enum PanelSlot {
	PanelSlot_Sidebar = 0,	// left   - file tree (M2)
	PanelSlot_Bottom,		// bottom - terminal (M3)
	PanelSlot_Chat,			// right  - hax chat (reserved for P7)
	PanelSlot_Count
};

// Sizes are in pixels at 96 DPI; PanelLayout() scales them to g_uCurrentDPI.

bool PanelCreate(HWND hwndParent) noexcept;
void PanelDestroy() noexcept;

bool PanelIsVisible(int slot) noexcept;
void PanelSetVisible(int slot, bool bVisible) noexcept;
int  PanelGetSize(int slot) noexcept;
void PanelSetSize(int slot, int size) noexcept;

// Toggles visibility of a slot and relayouts the main window.
void PanelToggle(int slot, HWND hwndMain) noexcept;

// Adjusts the editor rectangle (x, y, cx, cy) and positions the panel windows.
// Called from MsgSize(); when a slot is hidden its windows are hidden too.
void PanelLayout(HWND hwndMain, int* px, int* py, int* pcx, int* pcy) noexcept;

// Slot container window (parent for content windows), nullptr before PanelCreate().
HWND PanelGetSlotWindow(int slot) noexcept;
// Attaches hwndChild as the content of a slot (reparents + fills the slot).
void PanelSetSlotContent(int slot, HWND hwndChild) noexcept;
