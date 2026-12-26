// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// UiDraw.cpp - GDI + on-demand GDI+ drawing primitives for UI chrome
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>
#include <stdint.h>
#include <algorithm>
#include "config.h"
#include "Helpers.h"
#include "NotaUtil.h"
#include "UiDraw.h"

namespace UiDraw {

//----------------------------------------------------------------------
// GDI+ flat API, bound at runtime (same approach as ImageViewer.cpp)
//----------------------------------------------------------------------

typedef LONG GpStatus;
typedef ULONG_PTR GpToken;

struct GdiplusStartupInputCompat {
	UINT32 version;
	void *debugEventCallback;
	BOOL suppressBackgroundThread;
	BOOL suppressExternalCodecs;
};

struct GdiplusApi {
	HMODULE mod = nullptr;
	GpToken token = 0;
	bool ready = false;
	bool tried = false;

	GpStatus (WINAPI *startup)(GpToken *, const GdiplusStartupInputCompat *, void *) = nullptr;
	GpStatus (WINAPI *createFromHDC)(HDC, void **) = nullptr;
	GpStatus (WINAPI *deleteGraphics)(void *) = nullptr;
	GpStatus (WINAPI *setSmoothingMode)(void *, int) = nullptr;
	GpStatus (WINAPI *createSolidFill)(UINT32, void **) = nullptr;
	GpStatus (WINAPI *deleteBrush)(void *) = nullptr;
	GpStatus (WINAPI *createPen1)(UINT32, float, int, void **) = nullptr;
	GpStatus (WINAPI *deletePen)(void *) = nullptr;
	GpStatus (WINAPI *createPath)(int, void **) = nullptr;
	GpStatus (WINAPI *deletePath)(void *) = nullptr;
	GpStatus (WINAPI *startPathFigure)(void *) = nullptr;
	GpStatus (WINAPI *closePathFigure)(void *) = nullptr;
	GpStatus (WINAPI *addPathArc)(void *, float, float, float, float, float, float) = nullptr;
	GpStatus (WINAPI *addPathLine)(void *, float, float, float, float) = nullptr;
	GpStatus (WINAPI *fillPath)(void *, void *, void *) = nullptr;
	GpStatus (WINAPI *drawPath)(void *, void *, void *) = nullptr;
	GpStatus (WINAPI *drawLine)(void *, void *, float, float, float, float) = nullptr;

	bool Ensure() noexcept {
		if (ready) return true;
		if (tried) return false;
		tried = true;
		mod = LoadLibraryW(L"gdiplus.dll");
		if (mod == nullptr) return false;
		startup = reinterpret_cast<decltype(startup)>(GetProcAddress(mod, "GdiplusStartup"));
		createFromHDC = reinterpret_cast<decltype(createFromHDC)>(GetProcAddress(mod, "GdipCreateFromHDC"));
		deleteGraphics = reinterpret_cast<decltype(deleteGraphics)>(GetProcAddress(mod, "GdipDeleteGraphics"));
		setSmoothingMode = reinterpret_cast<decltype(setSmoothingMode)>(GetProcAddress(mod, "GdipSetSmoothingMode"));
		createSolidFill = reinterpret_cast<decltype(createSolidFill)>(GetProcAddress(mod, "GdipCreateSolidFill"));
		deleteBrush = reinterpret_cast<decltype(deleteBrush)>(GetProcAddress(mod, "GdipDeleteBrush"));
		createPen1 = reinterpret_cast<decltype(createPen1)>(GetProcAddress(mod, "GdipCreatePen1"));
		deletePen = reinterpret_cast<decltype(deletePen)>(GetProcAddress(mod, "GdipDeletePen"));
		createPath = reinterpret_cast<decltype(createPath)>(GetProcAddress(mod, "GdipCreatePath"));
		deletePath = reinterpret_cast<decltype(deletePath)>(GetProcAddress(mod, "GdipDeletePath"));
		startPathFigure = reinterpret_cast<decltype(startPathFigure)>(GetProcAddress(mod, "GdipStartPathFigure"));
		closePathFigure = reinterpret_cast<decltype(closePathFigure)>(GetProcAddress(mod, "GdipClosePathFigure"));
		addPathArc = reinterpret_cast<decltype(addPathArc)>(GetProcAddress(mod, "GdipAddPathArc"));
		addPathLine = reinterpret_cast<decltype(addPathLine)>(GetProcAddress(mod, "GdipAddPathLine"));
		fillPath = reinterpret_cast<decltype(fillPath)>(GetProcAddress(mod, "GdipFillPath"));
		drawPath = reinterpret_cast<decltype(drawPath)>(GetProcAddress(mod, "GdipDrawPath"));
		drawLine = reinterpret_cast<decltype(drawLine)>(GetProcAddress(mod, "GdipDrawLine"));
		if (startup == nullptr || createFromHDC == nullptr || deleteGraphics == nullptr
			|| setSmoothingMode == nullptr || createSolidFill == nullptr || deleteBrush == nullptr
			|| createPen1 == nullptr || deletePen == nullptr || createPath == nullptr
			|| deletePath == nullptr || startPathFigure == nullptr || closePathFigure == nullptr
			|| addPathArc == nullptr || addPathLine == nullptr || fillPath == nullptr
			|| drawPath == nullptr || drawLine == nullptr) {
			FreeLibrary(mod);
			mod = nullptr;
			return false;
		}
		GdiplusStartupInputCompat input = {};
		input.version = 1;
		if (startup(&token, &input, nullptr) != 0) {
			FreeLibrary(mod);
			mod = nullptr;
			return false;
		}
		ready = true;
		return true;
	}
};

static GdiplusApi GP;

static inline UINT32 ToArgb(COLORREF color) noexcept {
	return 0xFF000000u
		| (static_cast<UINT32>(GetRValue(color)) << 16)
		| (static_cast<UINT32>(GetGValue(color)) << 8)
		| static_cast<UINT32>(GetBValue(color));
}

//----------------------------------------------------------------------
// Buffered paint surface
//----------------------------------------------------------------------

bool Begin(HDC target, const RECT &rc, COLORREF bg, Surface *surface) noexcept {
	if (surface == nullptr) return false;
	*surface = {};
	surface->target = target;
	surface->rc = rc;
	const int w = rc.right - rc.left;
	const int h = rc.bottom - rc.top;
	if (target == nullptr || w <= 0 || h <= 0) return false;

	BITMAPINFO bi = {};
	bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bi.bmiHeader.biWidth = w;
	bi.bmiHeader.biHeight = -h;		// top-down
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	bi.bmiHeader.biCompression = BI_RGB;
	void *bits = nullptr;
	HBITMAP bmp = CreateDIBSection(target, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
	if (bmp == nullptr) return false;
	HDC mem = CreateCompatibleDC(target);
	if (mem == nullptr) {
		DeleteObject(bmp);
		return false;
	}
	surface->dc = mem;
	surface->bmp = bmp;
	surface->width = w;
	surface->height = h;
	surface->oldBmp = static_cast<HBITMAP>(SelectObject(mem, bmp));
	surface->ok = true;
	if (bg != CLR_INVALID) {
		RECT r = { 0, 0, w, h };
		FillRect(mem, r, bg);
	}
	return true;
}

void End(Surface *surface) noexcept {
	if (surface == nullptr || !surface->ok) return;
	BitBlt(surface->target, surface->rc.left, surface->rc.top,
		surface->width, surface->height, surface->dc, 0, 0, SRCCOPY);
	SelectObject(surface->dc, surface->oldBmp);
	DeleteDC(surface->dc);
	DeleteObject(surface->bmp);
	*surface = {};
}

//----------------------------------------------------------------------
// Primitives
//----------------------------------------------------------------------

void FillRect(HDC dc, const RECT &rc, COLORREF color) noexcept {
	if (dc == nullptr || rc.right <= rc.left || rc.bottom <= rc.top) return;
	HBRUSH brush = CreateSolidBrush(color);
	if (brush == nullptr) return;
	::FillRect(dc, &rc, brush);
	DeleteObject(brush);
}

RECT CenterBox(const RECT &rc, int box) noexcept {
	RECT out;
	out.left = (rc.left + rc.right - box) / 2;
	out.top = (rc.top + rc.bottom - box) / 2;
	out.right = out.left + box;
	out.bottom = out.top + box;
	return out;
}

static void *CreateRoundRectPath(float x, float y, float w, float h, float r) noexcept {
	if (r > w / 2.0f) r = w / 2.0f;
	if (r > h / 2.0f) r = h / 2.0f;
	void *path = nullptr;
	if (GP.createPath(0, &path) != 0 || path == nullptr) return nullptr;
	GP.startPathFigure(path);
	if (r <= 0.01f) {
		GP.addPathLine(path, x, y, x + w, y);
		GP.addPathLine(path, x + w, y, x + w, y + h);
		GP.addPathLine(path, x + w, y + h, x, y + h);
	} else {
		const float d = r * 2.0f;
		GP.addPathArc(path, x, y, d, d, 180.0f, 90.0f);
		GP.addPathArc(path, x + w - d, y, d, d, 270.0f, 90.0f);
		GP.addPathArc(path, x + w - d, y + h - d, d, d, 0.0f, 90.0f);
		GP.addPathArc(path, x, y + h - d, d, d, 90.0f, 90.0f);
	}
	GP.closePathFigure(path);
	return path;
}

static void *BeginGraphics(HDC dc, void **graphics) noexcept {
	*graphics = nullptr;
	if (dc == nullptr || !GP.Ensure()) return nullptr;
	if (GP.createFromHDC(dc, graphics) != 0 || *graphics == nullptr) {
		*graphics = nullptr;
		return nullptr;
	}
	GP.setSmoothingMode(*graphics, 4 /*SmoothingModeAntiAlias*/);
	return *graphics;
}

void FillRoundRect(HDC dc, const RECT &rc, int radius, COLORREF fill, COLORREF stroke) noexcept {
	if (dc == nullptr || rc.right <= rc.left || rc.bottom <= rc.top) return;
	if (radius <= 0) {
		FillRect(dc, rc, fill);
		if (stroke != CLR_INVALID) {
			RECT top = { rc.left, rc.top, rc.right, rc.top + 1 };
			RECT bottom = { rc.left, rc.bottom - 1, rc.right, rc.bottom };
			RECT left = { rc.left, rc.top, rc.left + 1, rc.bottom };
			RECT right = { rc.right - 1, rc.top, rc.right, rc.bottom };
			if (stroke != fill) {
				FillRect(dc, top, stroke);
				FillRect(dc, bottom, stroke);
				FillRect(dc, left, stroke);
				FillRect(dc, right, stroke);
			}
		}
		return;
	}

	const float x = static_cast<float>(rc.left);
	const float y = static_cast<float>(rc.top);
	const float w = static_cast<float>(rc.right - rc.left);
	const float h = static_cast<float>(rc.bottom - rc.top);
	const float r = static_cast<float>(radius);

	void *graphics = nullptr;
	if (BeginGraphics(dc, &graphics) != nullptr) {
		void *path = CreateRoundRectPath(x, y, w, h, r);
		if (path != nullptr) {
			if (fill != CLR_INVALID) {
				void *brush = nullptr;
				if (GP.createSolidFill(ToArgb(fill), &brush) == 0 && brush != nullptr) {
					GP.fillPath(graphics, brush, path);
					GP.deleteBrush(brush);
				}
			}
			if (stroke != CLR_INVALID && stroke != fill) {
				void *pen = nullptr;
				void *strokePath = CreateRoundRectPath(x + 0.5f, y + 0.5f, w - 1.0f, h - 1.0f, r - 0.5f);
				if (strokePath != nullptr && GP.createPen1(ToArgb(stroke), 1.0f, 2 /*UnitPixel*/, &pen) == 0 && pen != nullptr) {
					GP.drawPath(graphics, pen, strokePath);
					GP.deletePen(pen);
				}
				if (strokePath != nullptr) GP.deletePath(strokePath);
			}
			GP.deletePath(path);
		}
		GP.deleteGraphics(graphics);
		return;
	}

	// GDI fallback (aliased corners).
	HBRUSH brush = CreateSolidBrush(fill != CLR_INVALID ? fill : GetSysColor(COLOR_WINDOW));
	HPEN pen = CreatePen(PS_SOLID, 1, stroke != CLR_INVALID ? stroke : fill);
	if (brush != nullptr && pen != nullptr) {
		const HGDIOBJ oldBrush = SelectObject(dc, brush);
		const HGDIOBJ oldPen = SelectObject(dc, pen);
		::RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, radius * 2, radius * 2);
		SelectObject(dc, oldBrush);
		SelectObject(dc, oldPen);
	}
	if (brush != nullptr) DeleteObject(brush);
	if (pen != nullptr) DeleteObject(pen);
}

void StrokeRoundRect(HDC dc, const RECT &rc, int radius, COLORREF stroke, int width) noexcept {
	const float x = static_cast<float>(rc.left) + 0.5f;
	const float y = static_cast<float>(rc.top) + 0.5f;
	const float w = static_cast<float>(rc.right - rc.left) - 1.0f;
	const float h = static_cast<float>(rc.bottom - rc.top) - 1.0f;
	if (w <= 0.0f || h <= 0.0f) return;

	void *graphics = nullptr;
	if (BeginGraphics(dc, &graphics) != nullptr) {
		void *path = CreateRoundRectPath(x, y, w, h, static_cast<float>(radius) - 0.5f);
		if (path != nullptr) {
			void *pen = nullptr;
			if (GP.createPen1(ToArgb(stroke), static_cast<float>(std::max(width, 1)), 2 /*UnitPixel*/, &pen) == 0 && pen != nullptr) {
				GP.drawPath(graphics, pen, path);
				GP.deletePen(pen);
			}
			GP.deletePath(path);
		}
		GP.deleteGraphics(graphics);
		return;
	}

	HBRUSH brush = static_cast<HBRUSH>(GetStockObject(NULL_BRUSH));
	HPEN pen = CreatePen(PS_SOLID, std::max(width, 1), stroke);
	if (pen != nullptr) {
		const HGDIOBJ oldBrush = SelectObject(dc, brush);
		const HGDIOBJ oldPen = SelectObject(dc, pen);
		::RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, radius * 2, radius * 2);
		SelectObject(dc, oldBrush);
		SelectObject(dc, oldPen);
		DeleteObject(pen);
	}
}

void DrawLine(HDC dc, int x0, int y0, int x1, int y1, COLORREF color, int width) noexcept {
	void *graphics = nullptr;
	if (BeginGraphics(dc, &graphics) != nullptr) {
		void *pen = nullptr;
		if (GP.createPen1(ToArgb(color), static_cast<float>(std::max(width, 1)), 2 /*UnitPixel*/, &pen) == 0 && pen != nullptr) {
			GP.drawLine(graphics, pen,
				static_cast<float>(x0) + 0.5f, static_cast<float>(y0) + 0.5f,
				static_cast<float>(x1) + 0.5f, static_cast<float>(y1) + 0.5f);
			GP.deletePen(pen);
		}
		GP.deleteGraphics(graphics);
		return;
	}
	HPEN pen = CreatePen(PS_SOLID, std::max(width, 1), color);
	if (pen != nullptr) {
		const HGDIOBJ oldPen = SelectObject(dc, pen);
		MoveToEx(dc, x0, y0, nullptr);
		LineTo(dc, x1, y1);
		SelectObject(dc, oldPen);
		DeleteObject(pen);
	}
}

//----------------------------------------------------------------------
// Vector icons on a 16x16 grid
//----------------------------------------------------------------------

static void IconRectPath(void *path, float x0, float y0, float x1, float y1) noexcept {
	GP.startPathFigure(path);
	GP.addPathLine(path, x0, y0, x1, y0);
	GP.addPathLine(path, x1, y0, x1, y1);
	GP.addPathLine(path, x1, y1, x0, y1);
	GP.closePathFigure(path);
}

void DrawIcon(HDC dc, IconId icon, const RECT &rc, COLORREF color, int strokeWidth) noexcept {
	const int box = std::min(rc.right - rc.left, rc.bottom - rc.top);
	if (dc == nullptr || box <= 0) return;
	const float left = static_cast<float>((rc.left + rc.right) - box) / 2.0f;
	const float top = static_cast<float>((rc.top + rc.bottom) - box) / 2.0f;
	const float scale = static_cast<float>(box) / 16.0f;

	auto MapX = [left, scale](float v) noexcept { return left + v * scale; };
	auto MapY = [top, scale](float v) noexcept { return top + v * scale; };

	const float width = (strokeWidth > 0) ? static_cast<float>(strokeWidth)
		: std::max(1.0f, static_cast<float>(NcScale(1)) * 1.4f);

	void *graphics = nullptr;
	if (BeginGraphics(dc, &graphics) != nullptr) {
		void *pen = nullptr;
		if (GP.createPen1(ToArgb(color), width, 2 /*UnitPixel*/, &pen) == 0 && pen != nullptr) {
			void *path = nullptr;
			if (GP.createPath(0, &path) == 0 && path != nullptr) {
				auto Line = [&](float ax, float ay, float bx, float by) noexcept {
					GP.addPathLine(path, MapX(ax), MapY(ay), MapX(bx), MapY(by));
				};
				switch (icon) {
				case Icon_Close:
					GP.startPathFigure(path);
					Line(4.0f, 4.0f, 12.0f, 12.0f);
					GP.startPathFigure(path);
					Line(12.0f, 4.0f, 4.0f, 12.0f);
					break;
				case Icon_Plus:
					GP.startPathFigure(path);
					Line(8.0f, 3.5f, 8.0f, 12.5f);
					GP.startPathFigure(path);
					Line(3.5f, 8.0f, 12.5f, 8.0f);
					break;
				case Icon_Minimize:
					GP.startPathFigure(path);
					Line(3.5f, 8.5f, 12.5f, 8.5f);
					break;
				case Icon_Maximize:
					IconRectPath(path, MapX(3.5f), MapY(3.5f), MapX(12.5f), MapY(12.5f));
					break;
				case Icon_Restore:
					IconRectPath(path, MapX(3.5f), MapY(5.5f), MapX(10.5f), MapY(12.5f));
					GP.startPathFigure(path);
					Line(5.5f, 5.5f, 5.5f, 3.5f);
					Line(5.5f, 3.5f, 12.5f, 3.5f);
					Line(12.5f, 3.5f, 12.5f, 10.5f);
					Line(12.5f, 10.5f, 10.5f, 10.5f);
					break;
				case Icon_ChevronDown:
					GP.startPathFigure(path);
					Line(4.5f, 6.5f, 8.0f, 10.0f);
					Line(8.0f, 10.0f, 11.5f, 6.5f);
					break;
				case Icon_ChevronRight:
					GP.startPathFigure(path);
					Line(6.5f, 4.5f, 10.0f, 8.0f);
					Line(10.0f, 8.0f, 6.5f, 11.5f);
					break;
				case Icon_Search:
					GP.startPathFigure(path);
					GP.addPathArc(path, MapX(3.0f), MapY(3.0f), MapX(11.0f) - MapX(3.0f), MapY(11.0f) - MapY(3.0f), 0.0f, 359.0f);
					GP.closePathFigure(path);
					GP.startPathFigure(path);
					Line(10.2f, 10.2f, 13.5f, 13.5f);
					break;
				case Icon_Folder:
					GP.startPathFigure(path);
					Line(2.0f, 4.5f, 6.2f, 4.5f);
					Line(6.2f, 4.5f, 7.6f, 6.2f);
					Line(7.6f, 6.2f, 14.0f, 6.2f);
					Line(14.0f, 6.2f, 14.0f, 12.8f);
					Line(14.0f, 12.8f, 2.0f, 12.8f);
					Line(2.0f, 12.8f, 2.0f, 4.5f);
					break;
				}
				GP.drawPath(graphics, pen, path);
				GP.deletePath(path);
			}
			GP.deletePen(pen);
		}
		GP.deleteGraphics(graphics);
		return;
	}

	// GDI fallback: 1px lines.
	HPEN pen = CreatePen(PS_SOLID, 1, color);
	if (pen == nullptr) return;
	const HGDIOBJ oldPen = SelectObject(dc, pen);
	auto Line = [&](float ax, float ay, float bx, float by) noexcept {
		MoveToEx(dc, static_cast<int>(MapX(ax)), static_cast<int>(MapY(ay)), nullptr);
		LineTo(dc, static_cast<int>(MapX(bx)), static_cast<int>(MapY(by)));
	};
	switch (icon) {
	case Icon_Close:
		Line(4.0f, 4.0f, 12.0f, 12.0f);
		Line(12.0f, 4.0f, 4.0f, 12.0f);
		break;
	case Icon_Plus:
		Line(8.0f, 3.5f, 8.0f, 12.5f);
		Line(3.5f, 8.0f, 12.5f, 8.0f);
		break;
	case Icon_Minimize:
		Line(3.5f, 8.5f, 12.5f, 8.5f);
		break;
	case Icon_Maximize:
		Line(3.5f, 3.5f, 12.5f, 3.5f);
		Line(12.5f, 3.5f, 12.5f, 12.5f);
		Line(12.5f, 12.5f, 3.5f, 12.5f);
		Line(3.5f, 12.5f, 3.5f, 3.5f);
		break;
	case Icon_Restore:
		Line(5.5f, 3.5f, 12.5f, 3.5f);
		Line(12.5f, 3.5f, 12.5f, 10.5f);
		Line(3.5f, 5.5f, 10.5f, 5.5f);
		Line(10.5f, 5.5f, 10.5f, 12.5f);
		break;
	case Icon_ChevronDown:
		Line(4.5f, 6.5f, 8.0f, 10.0f);
		Line(8.0f, 10.0f, 11.5f, 6.5f);
		break;
	case Icon_ChevronRight:
		Line(6.5f, 4.5f, 10.0f, 8.0f);
		Line(10.0f, 8.0f, 6.5f, 11.5f);
		break;
	case Icon_Search: {
		const HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
		Ellipse(dc, static_cast<int>(MapX(3.0f)), static_cast<int>(MapY(3.0f)),
			static_cast<int>(MapX(11.0f)), static_cast<int>(MapY(11.0f)));
		SelectObject(dc, oldBrush);
		Line(10.2f, 10.2f, 13.5f, 13.5f);
		break;
	}
	case Icon_Folder:
		Line(2.0f, 4.5f, 6.2f, 4.5f);
		Line(6.2f, 4.5f, 7.6f, 6.2f);
		Line(7.6f, 6.2f, 14.0f, 6.2f);
		Line(14.0f, 6.2f, 14.0f, 12.8f);
		Line(14.0f, 12.8f, 2.0f, 12.8f);
		Line(2.0f, 12.8f, 2.0f, 4.5f);
		break;
	}
	SelectObject(dc, oldPen);
	DeleteObject(pen);
}

} // namespace UiDraw
