// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// UiDraw.h - small drawing layer shared by custom-drawn UI controls
//
// GDI fills/text plus anti-aliased shapes and vector icons through the
// system gdiplus.dll, loaded on demand (GDI fallback when unavailable).
//======================================================================
#pragma once

#include <windows.h>

namespace UiDraw {

// Double-buffered paint surface: draw into surface.dc, then End() blits.
struct Surface {
	HDC dc;
	HDC target;
	HBITMAP bmp;
	HBITMAP oldBmp;
	RECT rc;
	int width;
	int height;
	bool ok;
};

bool Begin(HDC target, const RECT &rc, COLORREF bg, Surface *surface) noexcept;
void End(Surface *surface) noexcept;

void FillRect(HDC dc, const RECT &rc, COLORREF color) noexcept;
RECT CenterBox(const RECT &rc, int box) noexcept;
// Rounded rectangle, anti-aliased. stroke passes CLR_INVALID to skip the border.
void FillRoundRect(HDC dc, const RECT &rc, int radius, COLORREF fill, COLORREF stroke) noexcept;
void StrokeRoundRect(HDC dc, const RECT &rc, int radius, COLORREF stroke, int width = 1) noexcept;
void DrawLine(HDC dc, int x0, int y0, int x1, int y1, COLORREF color, int width = 1) noexcept;

enum IconId {
	Icon_Close = 0,
	Icon_Plus,
	Icon_Minimize,
	Icon_Maximize,
	Icon_Restore,
	Icon_ChevronDown,
	Icon_ChevronRight,
	Icon_Search,
	Icon_Folder,
};

// Draws a 16x16 vector icon centered in rc, colored with color.
void DrawIcon(HDC dc, IconId icon, const RECT &rc, COLORREF color, int strokeWidth = 0) noexcept;

} // namespace UiDraw
