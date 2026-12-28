// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// ImageViewer.cpp - GDI+ image helpers + popup full-size image viewer
//
//  - gdiplus.dll is loaded on demand through GetProcAddress; the exe keeps
//    no gdiplus.lib dependency and every entry point degrades gracefully
//    when the DLL or an image codec is missing.
//  - decoded bitmaps are cached per path so thumbnail repaints during
//    streaming do not hit the disk.
//  - the viewer window is a frameless popup: wheel zooms around the cursor,
//    double-click toggles 100%, dragging pans, Esc / the close button closes.
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>
#include "config.h"
#include "Helpers.h"
#include "NotaUtil.h"
#include "DarkMode.h"
#include "UiTheme.h"
#include "Remote.h"
#include "ImageViewer.h"

namespace {

//----------------------------------------------------------------------
// GDI+ flat API, bound at runtime
//----------------------------------------------------------------------

typedef LONG GpStatus;
typedef ULONG_PTR GpToken;

struct GdiplusStartupInputCompat {
	UINT32 version;
	void *debugEventCallback;
	BOOL suppressBackgroundThread;
	BOOL suppressExternalCodecs;
};

// Mirrors Gdiplus::ImageCodecInfo (gdiplusimaging.h); returned by
// GdipGetImageEncoders() in a caller-allocated byte buffer.
struct GdiplusCodecInfo {
	BYTE clsid[16];
	BYTE formatId[16];
	const WCHAR *codecName;
	const WCHAR *dllName;
	const WCHAR *formatDescription;
	const WCHAR *filenameExtension;
	const WCHAR *mimeType;
	DWORD flags;
	DWORD version;
	DWORD sigCount;
	DWORD sigSize;
	const BYTE *sigPattern;
	const BYTE *sigMask;
};

struct GdiplusPropertyItemCompat {
	ULONG id;
	ULONG length;
	WORD type;
	void *value;
};

struct GdiplusApi {
	HMODULE mod = nullptr;
	GpToken token = 0;
	bool ready = false;
	bool tried = false;

	GpStatus (WINAPI *startup)(GpToken *, const GdiplusStartupInputCompat *, void *) = nullptr;
	void (WINAPI *shutdown)(GpToken) = nullptr;
	GpStatus (WINAPI *createBitmapFromFile)(const WCHAR *, void **) = nullptr;
	GpStatus (WINAPI *createBitmapFromStream)(IStream *, void **) = nullptr;
	GpStatus (WINAPI *createBitmapFromScan0)(INT, INT, INT, INT, BYTE *, void **) = nullptr;
	GpStatus (WINAPI *createBitmapFromHBITMAP)(HBITMAP, HPALETTE, void **) = nullptr;
	GpStatus (WINAPI *disposeImage)(void *) = nullptr;
	GpStatus (WINAPI *getImageWidth)(void *, UINT *) = nullptr;
	GpStatus (WINAPI *getImageHeight)(void *, UINT *) = nullptr;
	GpStatus (WINAPI *createFromHDC)(HDC, void **) = nullptr;
	GpStatus (WINAPI *deleteGraphics)(void *) = nullptr;
	GpStatus (WINAPI *setInterpolationMode)(void *, INT) = nullptr;
	GpStatus (WINAPI *setPixelOffsetMode)(void *, INT) = nullptr;
	GpStatus (WINAPI *drawImageRectI)(void *, void *, INT, INT, INT, INT) = nullptr;
	GpStatus (WINAPI *getFrameDimensionsCount)(void *, UINT *) = nullptr;
	GpStatus (WINAPI *getFrameDimensionsList)(void *, GUID *, UINT) = nullptr;
	GpStatus (WINAPI *getFrameCount)(void *, const GUID *, UINT *) = nullptr;
	GpStatus (WINAPI *selectActiveFrame)(void *, const GUID *, UINT) = nullptr;
	GpStatus (WINAPI *getPropertyItemSize)(void *, ULONG, UINT *) = nullptr;
	GpStatus (WINAPI *getPropertyItem)(void *, ULONG, UINT, void *) = nullptr;
	GpStatus (WINAPI *getImageEncodersSize)(UINT *, UINT *) = nullptr;
	GpStatus (WINAPI *getImageEncoders)(UINT, UINT, void *) = nullptr;
	GpStatus (WINAPI *saveImageToFile)(void *, const WCHAR *, const void *, const void *) = nullptr;

	bool Ensure() noexcept {
		if (ready) return true;
		if (tried) return false;
		tried = true;
		mod = LoadLibraryW(L"gdiplus.dll");
		if (mod == nullptr) return false;
		startup = reinterpret_cast<decltype(startup)>(GetProcAddress(mod, "GdiplusStartup"));
		shutdown = reinterpret_cast<decltype(shutdown)>(GetProcAddress(mod, "GdiplusShutdown"));
		createBitmapFromFile = reinterpret_cast<decltype(createBitmapFromFile)>(GetProcAddress(mod, "GdipCreateBitmapFromFile"));
		createBitmapFromStream = reinterpret_cast<decltype(createBitmapFromStream)>(GetProcAddress(mod, "GdipCreateBitmapFromStream"));
		createBitmapFromScan0 = reinterpret_cast<decltype(createBitmapFromScan0)>(GetProcAddress(mod, "GdipCreateBitmapFromScan0"));
		createBitmapFromHBITMAP = reinterpret_cast<decltype(createBitmapFromHBITMAP)>(GetProcAddress(mod, "GdipCreateBitmapFromHBITMAP"));
		disposeImage = reinterpret_cast<decltype(disposeImage)>(GetProcAddress(mod, "GdipDisposeImage"));
		getImageWidth = reinterpret_cast<decltype(getImageWidth)>(GetProcAddress(mod, "GdipGetImageWidth"));
		getImageHeight = reinterpret_cast<decltype(getImageHeight)>(GetProcAddress(mod, "GdipGetImageHeight"));
		createFromHDC = reinterpret_cast<decltype(createFromHDC)>(GetProcAddress(mod, "GdipCreateFromHDC"));
		deleteGraphics = reinterpret_cast<decltype(deleteGraphics)>(GetProcAddress(mod, "GdipDeleteGraphics"));
		setInterpolationMode = reinterpret_cast<decltype(setInterpolationMode)>(GetProcAddress(mod, "GdipSetInterpolationMode"));
		setPixelOffsetMode = reinterpret_cast<decltype(setPixelOffsetMode)>(GetProcAddress(mod, "GdipSetPixelOffsetMode"));
		drawImageRectI = reinterpret_cast<decltype(drawImageRectI)>(GetProcAddress(mod, "GdipDrawImageRectI"));
		getFrameDimensionsCount = reinterpret_cast<decltype(getFrameDimensionsCount)>(GetProcAddress(mod, "GdipImageGetFrameDimensionsCount"));
		getFrameDimensionsList = reinterpret_cast<decltype(getFrameDimensionsList)>(GetProcAddress(mod, "GdipImageGetFrameDimensionsList"));
		getFrameCount = reinterpret_cast<decltype(getFrameCount)>(GetProcAddress(mod, "GdipImageGetFrameCount"));
		selectActiveFrame = reinterpret_cast<decltype(selectActiveFrame)>(GetProcAddress(mod, "GdipImageSelectActiveFrame"));
		getPropertyItemSize = reinterpret_cast<decltype(getPropertyItemSize)>(GetProcAddress(mod, "GdipGetPropertyItemSize"));
		getPropertyItem = reinterpret_cast<decltype(getPropertyItem)>(GetProcAddress(mod, "GdipGetPropertyItem"));
		getImageEncodersSize = reinterpret_cast<decltype(getImageEncodersSize)>(GetProcAddress(mod, "GdipGetImageEncodersSize"));
		getImageEncoders = reinterpret_cast<decltype(getImageEncoders)>(GetProcAddress(mod, "GdipGetImageEncoders"));
		saveImageToFile = reinterpret_cast<decltype(saveImageToFile)>(GetProcAddress(mod, "GdipSaveImageToFile"));
		if (startup == nullptr || shutdown == nullptr || createBitmapFromFile == nullptr
			|| createBitmapFromStream == nullptr
			|| createBitmapFromScan0 == nullptr || createBitmapFromHBITMAP == nullptr
			|| disposeImage == nullptr
			|| getImageWidth == nullptr || getImageHeight == nullptr
			|| createFromHDC == nullptr || deleteGraphics == nullptr
			|| setInterpolationMode == nullptr || setPixelOffsetMode == nullptr
			|| drawImageRectI == nullptr || getImageEncodersSize == nullptr
			|| getImageEncoders == nullptr || saveImageToFile == nullptr) {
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

GdiplusApi g_gdip;

// GDI+ enum values (gdiplusenums.h / gdipluspixelformats.h)
constexpr int kPixelOffsetHalf = 4;
constexpr int kInterpolationHighQualityBicubic = 7;
constexpr int kPixelFormat32bppARGB = 0x0026200A;	// PixelFormat32bppARGB (gdipluspixelformats.h)

//----------------------------------------------------------------------
// decoded-image cache
//----------------------------------------------------------------------

const GUID kFrameDimensionTime = { 0x6aedbd6d, 0x3fb5, 0x418a, { 0x83, 0xa6, 0x7f, 0x45, 0x22, 0x9d, 0xc8, 0x72 } };

struct CachedImage {
	std::wstring path;
	void *bitmap = nullptr;
	int width = 0;
	int height = 0;
	bool animated = false;
	int frameCount = 0;
	int activeFrame = 0;
	std::vector<UINT> frameDelays;	// 100ths of a second per frame (GIF PropertyTagFrameDelay)
	unsigned long long bytes = 0;
	unsigned long long lastUse = 0;
};

std::vector<CachedImage> g_cache;
unsigned long long g_cacheTotalBytes = 0;
unsigned long long g_cacheClock = 0;

unsigned long long CachedImageBytes(const CachedImage &c) noexcept {
	unsigned long long b = static_cast<unsigned long long>(std::max(c.width, 0))
		* static_cast<unsigned long long>(std::max(c.height, 0)) * 4ULL;
	if (c.animated && c.frameCount > 1) {
		b *= static_cast<unsigned long long>(std::min(c.frameCount, 64));
	}
	return b;
}

void ForgetCachedImage(const std::wstring &path) noexcept {
	for (size_t i = 0; i < g_cache.size(); ++i) {
		if (g_cache[i].path == path) {
			if (g_cache[i].bitmap != nullptr && g_gdip.disposeImage != nullptr) {
				g_gdip.disposeImage(g_cache[i].bitmap);
			}
			g_cacheTotalBytes -= std::min(g_cacheTotalBytes, g_cache[i].bytes);
			g_cache.erase(g_cache.begin() + static_cast<ptrdiff_t>(i));
			return;
		}
	}
}

// Saves a GDI+ bitmap as PNG and consumes (disposes) it.
bool SaveBitmapAsPng(void *bitmap, const std::wstring &path) noexcept {
	if (bitmap == nullptr) return false;
	UINT numEncoders = 0, encodersSize = 0;
	g_gdip.getImageEncodersSize(&numEncoders, &encodersSize);
	bool saved = false;
	if (encodersSize > 0 && numEncoders > 0) {
		std::vector<BYTE> buffer(encodersSize);
		if (g_gdip.getImageEncoders(numEncoders, encodersSize, buffer.data()) == 0) {
			const GdiplusCodecInfo *infos = reinterpret_cast<const GdiplusCodecInfo *>(buffer.data());
			for (UINT i = 0; i < numEncoders; ++i) {
				if (infos[i].mimeType != nullptr && wcscmp(infos[i].mimeType, L"image/png") == 0) {
					saved = g_gdip.saveImageToFile(bitmap, path.c_str(), infos[i].clsid, nullptr) == 0;
					break;
				}
			}
		}
	}
	g_gdip.disposeImage(bitmap);
	if (saved) ForgetCachedImage(path);
	return saved;
}

//----------------------------------------------------------------------
// viewer window
//----------------------------------------------------------------------

const WCHAR *const kViewerClass = L"NP4ImageViewer";
#define IDT_VIEWER_ANIM 1

struct ViewerState {
	HWND hwnd = nullptr;
	void *image = nullptr;
	std::wstring title;
	int imgW = 0;
	int imgH = 0;
	double zoom = 1.0;		// 1.0 = fit the window
	double panX = 0.0;
	double panY = 0.0;
	bool dragging = false;
	POINT dragOrigin = { 0, 0 };
	double dragPanX = 0.0;
	double dragPanY = 0.0;
	HFONT titleFont = nullptr;
	HFONT smallFont = nullptr;
	int headerH = 0;
	RECT rcClose = { 0, 0, 0, 0 };
	RECT rcArea = { 0, 0, 0, 0 };
	bool closeHot = false;
	int animFrame = 0;
	int animCount = 0;
};

ViewerState g_viewer;

void TrimImageCache(void *protectBitmap) noexcept {
	static const unsigned long long kMaxCacheBytes = 32ULL * 1024ULL * 1024ULL;
	static const size_t kMaxCacheEntries = 24;
	while (g_cacheTotalBytes > kMaxCacheBytes || g_cache.size() > kMaxCacheEntries) {
		size_t victim = g_cache.size();
		unsigned long long oldest = ~0ULL;
		for (size_t i = 0; i < g_cache.size(); ++i) {
			const CachedImage &c = g_cache[i];
			if (c.bitmap != nullptr && (c.bitmap == protectBitmap || c.bitmap == g_viewer.image)) {
				continue;
			}
			if (c.lastUse < oldest) {
				oldest = c.lastUse;
				victim = i;
			}
		}
		if (victim == g_cache.size()) break;
		CachedImage &c = g_cache[victim];
		if (c.bitmap != nullptr && g_gdip.disposeImage != nullptr) {
			g_gdip.disposeImage(c.bitmap);
		}
		g_cacheTotalBytes -= std::min(g_cacheTotalBytes, c.bytes);
		g_cache.erase(g_cache.begin() + static_cast<ptrdiff_t>(victim));
	}
}

struct ViewerColors {
	COLORREF bg, header, border, text, muted, closeHotBg;
};

ViewerColors ViewerPalette() noexcept {
	const UiColors &ui = UiTheme_Colors();
	ViewerColors c;
	c.closeHotBg = RGB(196, 43, 28);
	c.bg = ui.surface;
	c.header = ui.window;
	c.border = ui.border;
	c.text = ui.text;
	c.muted = ui.textMuted;
	return c;
}

void ViewerUpdateRects() noexcept {
	if (g_viewer.hwnd == nullptr) return;
	RECT rc;
	GetClientRect(g_viewer.hwnd, &rc);
	const int headerH = g_viewer.headerH;
	g_viewer.rcArea = { 0, headerH, rc.right, rc.bottom };
	const int btn = NcScale(26);
	const int top = (headerH - btn) / 2;
	g_viewer.rcClose = { rc.right - btn - NcScale(10), top, rc.right - NcScale(10), top + btn };
}

double ViewerFitScale() noexcept {
	if (g_viewer.imgW <= 0 || g_viewer.imgH <= 0) return 1.0;
	const double aw = static_cast<double>(g_viewer.rcArea.right - g_viewer.rcArea.left);
	const double ah = static_cast<double>(g_viewer.rcArea.bottom - g_viewer.rcArea.top);
	if (aw <= 1.0 || ah <= 1.0) return 1.0;
	const double fit = std::min(aw / g_viewer.imgW, ah / g_viewer.imgH);
	return fit > 1.0 ? 1.0 : fit;	// fit shrinks large images, never blows up small ones
}

double ViewerScaleNow() noexcept {
	return ViewerFitScale() * g_viewer.zoom;
}

void ViewerClampPan() noexcept {
	if (g_viewer.image == nullptr || g_viewer.imgW <= 0 || g_viewer.imgH <= 0) {
		g_viewer.panX = 0.0;
		g_viewer.panY = 0.0;
		return;
	}
	const double scale = ViewerScaleNow();
	const double dw = g_viewer.imgW * scale;
	const double dh = g_viewer.imgH * scale;
	const double aw = static_cast<double>(g_viewer.rcArea.right - g_viewer.rcArea.left);
	const double ah = static_cast<double>(g_viewer.rcArea.bottom - g_viewer.rcArea.top);
	const double maxX = dw > aw ? (dw - aw) / 2.0 : 0.0;
	const double maxY = dh > ah ? (dh - ah) / 2.0 : 0.0;
	g_viewer.panX = std::clamp(g_viewer.panX, -maxX, maxX);
	g_viewer.panY = std::clamp(g_viewer.panY, -maxY, maxY);
}

bool ViewerCanPan() noexcept {
	if (g_viewer.image == nullptr || g_viewer.imgW <= 0 || g_viewer.imgH <= 0) return false;
	const double scale = ViewerScaleNow();
	const double aw = static_cast<double>(g_viewer.rcArea.right - g_viewer.rcArea.left);
	const double ah = static_cast<double>(g_viewer.rcArea.bottom - g_viewer.rcArea.top);
	return g_viewer.imgW * scale > aw + 0.5 || g_viewer.imgH * scale > ah + 0.5;
}

RECT ViewerImageRect() noexcept {
	const double scale = ViewerScaleNow();
	const double dw = g_viewer.imgW * scale;
	const double dh = g_viewer.imgH * scale;
	const double cx = (g_viewer.rcArea.left + g_viewer.rcArea.right) / 2.0 + g_viewer.panX;
	const double cy = (g_viewer.rcArea.top + g_viewer.rcArea.bottom) / 2.0 + g_viewer.panY;
	RECT r;
	r.left = static_cast<LONG>(std::lround(cx - dw / 2.0));
	r.top = static_cast<LONG>(std::lround(cy - dh / 2.0));
	r.right = static_cast<LONG>(std::lround(cx + dw / 2.0));
	r.bottom = static_cast<LONG>(std::lround(cy + dh / 2.0));
	return r;
}

int ViewerTextWidth(HDC dc, HFONT font, const std::wstring &text) noexcept {
	const HGDIOBJ old = SelectObject(dc, font);
	SIZE sz = { 0, 0 };
	GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &sz);
	SelectObject(dc, old);
	return sz.cx;
}

void ViewerPaint(HWND hwnd, HDC hdc) noexcept {
	RECT rc;
	GetClientRect(hwnd, &rc);
	const int w = rc.right;
	const int h = rc.bottom;
	const ViewerColors col = ViewerPalette();

	HDC mem = CreateCompatibleDC(hdc);
	HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
	const HGDIOBJ oldBitmap = SelectObject(mem, bmp);

	HBRUSH br = CreateSolidBrush(col.bg);
	FillRect(mem, &rc, br);
	DeleteObject(br);

	// ---- header ----
	RECT hr = { 0, 0, w, g_viewer.headerH };
	br = CreateSolidBrush(col.header);
	FillRect(mem, &hr, br);
	DeleteObject(br);
	RECT line = { 0, g_viewer.headerH - 1, w, g_viewer.headerH };
	br = CreateSolidBrush(col.border);
	FillRect(mem, &line, br);
	DeleteObject(br);

	// right side: dimensions + zoom + hint (hint is dropped when the popup is narrow)
	std::wstring rightText;
	if (g_viewer.imgW > 0 && g_viewer.imgH > 0) {
		WCHAR info[128];
		const int pct = static_cast<int>(std::lround(ViewerScaleNow() * 100.0));
		swprintf_s(info, COUNTOF(info), L"%d × %d  ·  %d%%", g_viewer.imgW, g_viewer.imgH, pct);
		rightText = info;
		const std::wstring hint = UiText(
			L"Wheel to zoom · Double-click 100% · Esc to close",
			L"滚轮缩放 · 双击 100% · Esc 关闭");
		if (ViewerTextWidth(mem, g_viewer.smallFont, rightText + L"  ·  " + hint) < w - NcScale(220)) {
			rightText += L"  ·  " + hint;
		}
	}
	int titleRight = g_viewer.rcClose.left - NcScale(8);
	if (!rightText.empty()) {
		const int tw = ViewerTextWidth(mem, g_viewer.smallFont, rightText);
		const int pad = NcScale(12);
		RECT rr = { titleRight - tw, 0, titleRight, g_viewer.headerH };
		const HGDIOBJ oldFont = SelectObject(mem, g_viewer.smallFont);
		SetBkMode(mem, TRANSPARENT);
		SetTextColor(mem, col.muted);
		DrawTextW(mem, rightText.c_str(), -1, &rr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		SelectObject(mem, oldFont);
		titleRight = rr.left - pad;
	}
	{
		RECT tr = { NcScale(12), 0, titleRight, g_viewer.headerH };
		const HGDIOBJ oldFont = SelectObject(mem, g_viewer.titleFont);
		SetBkMode(mem, TRANSPARENT);
		SetTextColor(mem, col.text);
		DrawTextW(mem, g_viewer.title.c_str(), -1, &tr,
			DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
		SelectObject(mem, oldFont);
	}

	// close button
	{
		br = CreateSolidBrush(g_viewer.closeHot ? col.closeHotBg : col.header);
		FillRect(mem, &g_viewer.rcClose, br);
		DeleteObject(br);
		const HGDIOBJ oldFont = SelectObject(mem, g_viewer.titleFont);
		SetBkMode(mem, TRANSPARENT);
		SetTextColor(mem, g_viewer.closeHot ? RGB(255, 255, 255) : col.text);
		RECT cr = g_viewer.rcClose;
		DrawTextW(mem, L"✕", -1, &cr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		SelectObject(mem, oldFont);
	}

	// ---- image ----
	const int saved = SaveDC(mem);
	IntersectClipRect(mem, g_viewer.rcArea.left, g_viewer.rcArea.top, g_viewer.rcArea.right, g_viewer.rcArea.bottom);
	if (g_viewer.image != nullptr) {
		const RECT dst = ViewerImageRect();
		ImageDrawScaled(mem, g_viewer.image, dst);
	} else {
		RECT r = g_viewer.rcArea;
		const HGDIOBJ oldFont = SelectObject(mem, g_viewer.titleFont);
		SetBkMode(mem, TRANSPARENT);
		SetTextColor(mem, col.muted);
		const std::wstring msg = UiText(L"Image could not be loaded", L"无法加载该图片");
		DrawTextW(mem, msg.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		SelectObject(mem, oldFont);
	}
	RestoreDC(mem, saved);

	BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
	SelectObject(mem, oldBitmap);
	DeleteObject(bmp);
	DeleteDC(mem);
}

void ViewerZoomAt(HWND hwnd, double factor, POINT cursor) noexcept {
	if (g_viewer.image == nullptr) return;
	const double fit = ViewerFitScale();
	const double oldScale = fit * g_viewer.zoom;
	const double newZoom = std::clamp(g_viewer.zoom * factor, 1.0, 12.0);
	if (std::abs(newZoom - g_viewer.zoom) < 1e-6) return;
	const double newScale = fit * newZoom;
	const double cx = (g_viewer.rcArea.left + g_viewer.rcArea.right) / 2.0;
	const double cy = (g_viewer.rcArea.top + g_viewer.rcArea.bottom) / 2.0;
	// image coordinates currently under the cursor stay under it
	const double imgX = (cursor.x - (cx - g_viewer.imgW * oldScale / 2.0 + g_viewer.panX)) / oldScale;
	const double imgY = (cursor.y - (cy - g_viewer.imgH * oldScale / 2.0 + g_viewer.panY)) / oldScale;
	g_viewer.zoom = newZoom;
	g_viewer.panX = cursor.x - imgX * newScale - cx + g_viewer.imgW * newScale / 2.0;
	g_viewer.panY = cursor.y - imgY * newScale - cy + g_viewer.imgH * newScale / 2.0;
	ViewerClampPan();
	InvalidateRect(hwnd, nullptr, FALSE);
}

void ViewerUpdateCursor() noexcept {
	POINT pt;
	if (g_viewer.hwnd == nullptr || !GetCursorPos(&pt)) return;
	ScreenToClient(g_viewer.hwnd, &pt);
	if (PtInRect(&g_viewer.rcClose, pt)) {
		SetCursor(LoadCursorW(nullptr, IDC_HAND));
	} else if (g_viewer.dragging || (pt.y >= g_viewer.headerH && ViewerCanPan())) {
		SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
	} else {
		SetCursor(LoadCursorW(nullptr, IDC_ARROW));
	}
}

void ViewerStartAnimation() noexcept {
	if (g_viewer.hwnd == nullptr) return;
	g_viewer.animCount = g_viewer.image != nullptr ? ImageAnimationFrameCount(g_viewer.image) : 0;
	g_viewer.animFrame = 0;
	if (g_viewer.image != nullptr && g_viewer.animCount > 1) {
		ImageAnimationSelectFrame(g_viewer.image, 0);
		SetTimer(g_viewer.hwnd, IDT_VIEWER_ANIM,
			static_cast<UINT>(ImageAnimationFrameDelayMs(g_viewer.image)), nullptr);
	} else {
		KillTimer(g_viewer.hwnd, IDT_VIEWER_ANIM);
	}
}

LRESULT CALLBACK ViewerWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	if (umsg == UiTheme_Message()) {
		g_viewer.titleFont = UiTheme_Font(UiFont_BodyBold);
		g_viewer.smallFont = UiTheme_Font(UiFont_Small);
		ViewerUpdateRects();
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}
	switch (umsg) {
	case WM_CREATE: {
		g_viewer.hwnd = hwnd;
		g_viewer.headerH = NcScale(38);
		g_viewer.titleFont = UiTheme_Font(UiFont_BodyBold);
		g_viewer.smallFont = UiTheme_Font(UiFont_Small);
		ViewerUpdateRects();
		return 0;
	}
	case WM_SIZE:
		ViewerUpdateRects();
		ViewerClampPan();
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC hdc = BeginPaint(hwnd, &ps);
		if (hdc != nullptr) ViewerPaint(hwnd, hdc);
		EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_MOUSEMOVE: {
		const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (g_viewer.dragging) {
			g_viewer.panX = g_viewer.dragPanX + (pt.x - g_viewer.dragOrigin.x);
			g_viewer.panY = g_viewer.dragPanY + (pt.y - g_viewer.dragOrigin.y);
			ViewerClampPan();
			InvalidateRect(hwnd, nullptr, FALSE);
		} else {
			const bool hot = PtInRect(&g_viewer.rcClose, pt) != FALSE;
			if (hot != g_viewer.closeHot) {
				g_viewer.closeHot = hot;
				InvalidateRect(hwnd, nullptr, FALSE);
			}
		}
		break;
	}
	case WM_SETCURSOR:
		if (LOWORD(lParam) == HTCLIENT) {
			ViewerUpdateCursor();
			return TRUE;
		}
		break;
	case WM_LBUTTONDOWN: {
		const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (PtInRect(&g_viewer.rcClose, pt)) {
			PostMessageW(hwnd, WM_CLOSE, 0, 0);
			return 0;
		}
		if (pt.y < g_viewer.headerH) {
			// frameless window: hand the drag over to the default caption mover
			ReleaseCapture();
			SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
			return 0;
		}
		if (ViewerCanPan()) {
			g_viewer.dragging = true;
			g_viewer.dragOrigin = pt;
			g_viewer.dragPanX = g_viewer.panX;
			g_viewer.dragPanY = g_viewer.panY;
			SetCapture(hwnd);
			ViewerUpdateCursor();
		}
		return 0;
	}
	case WM_LBUTTONUP:
		if (g_viewer.dragging) {
			g_viewer.dragging = false;
			ReleaseCapture();
		}
		return 0;
	case WM_CAPTURECHANGED:
		g_viewer.dragging = false;
		return 0;
	case WM_LBUTTONDBLCLK: {
		const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (pt.y < g_viewer.headerH || PtInRect(&g_viewer.rcClose, pt)) return 0;
		if (g_viewer.image == nullptr) return 0;
		const double fit = ViewerFitScale();
		const double actual = fit > 0.0 ? 1.0 / fit : 1.0;	// zoom that renders 1 image pixel per screen pixel
		if (g_viewer.zoom > 1.05) {
			g_viewer.zoom = 1.0;
		} else if (actual > 1.05) {
			g_viewer.zoom = std::min(actual, 4.0);
		}
		g_viewer.panX = 0.0;
		g_viewer.panY = 0.0;
		ViewerClampPan();
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}
	case WM_MOUSEWHEEL: {
		if (g_viewer.image == nullptr) return 0;
		const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
		if (delta == 0) return 0;
		POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		ScreenToClient(hwnd, &pt);
		const double factor = std::pow(1.15, static_cast<double>(delta) / WHEEL_DELTA);
		ViewerZoomAt(hwnd, factor, pt);
		return 0;
	}
	case WM_KEYDOWN:
		if (wParam == VK_ESCAPE) {
			PostMessageW(hwnd, WM_CLOSE, 0, 0);
			return 0;
		}
		break;
	case WM_TIMER:
		if (wParam == IDT_VIEWER_ANIM) {
			if (g_viewer.image != nullptr && g_viewer.animCount > 1) {
				g_viewer.animFrame = (g_viewer.animFrame + 1) % g_viewer.animCount;
				ImageAnimationSelectFrame(g_viewer.image, g_viewer.animFrame);
				InvalidateRect(hwnd, nullptr, FALSE);
				SetTimer(hwnd, IDT_VIEWER_ANIM,
					static_cast<UINT>(ImageAnimationFrameDelayMs(g_viewer.image)), nullptr);
			} else {
				KillTimer(hwnd, IDT_VIEWER_ANIM);
			}
			return 0;
		}
		break;
	case WM_CLOSE:
		DestroyWindow(hwnd);
		return 0;
	case WM_DESTROY:
		KillTimer(hwnd, IDT_VIEWER_ANIM);
		g_viewer = ViewerState();
		return 0;
	default:
		break;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

} // namespace

//----------------------------------------------------------------------
// public helpers
//----------------------------------------------------------------------

// Fills dimensions and animation metadata for a freshly decoded bitmap.
static void FillCachedImage(CachedImage &entry, void *bitmap) noexcept {
	UINT w = 0, h = 0;
	g_gdip.getImageWidth(bitmap, &w);
	g_gdip.getImageHeight(bitmap, &h);
	entry.bitmap = bitmap;
	entry.width = static_cast<int>(w);
	entry.height = static_cast<int>(h);
	// animated GIF: time frame dimension + per-frame delay property
	if (g_gdip.getFrameDimensionsCount && g_gdip.getFrameDimensionsList
		&& g_gdip.getFrameCount && g_gdip.selectActiveFrame) {
		UINT dimCount = 0;
		if (g_gdip.getFrameDimensionsCount(bitmap, &dimCount) == 0 && dimCount > 0) {
			std::vector<GUID> dims(dimCount);
			if (g_gdip.getFrameDimensionsList(bitmap, dims.data(), dimCount) == 0) {
				for (UINT i = 0; i < dimCount; ++i) {
					if (memcmp(&dims[i], &kFrameDimensionTime, sizeof(GUID)) != 0) continue;
					UINT frames = 0;
					if (g_gdip.getFrameCount(bitmap, &dims[i], &frames) == 0 && frames > 1) {
						entry.animated = true;
						entry.frameCount = static_cast<int>(frames);
						entry.frameDelays.assign(frames, 10);
						if (g_gdip.getPropertyItemSize && g_gdip.getPropertyItem) {
							UINT propSize = 0;
							if (g_gdip.getPropertyItemSize(bitmap, 0x5100, &propSize) == 0 && propSize > 0) {
								std::vector<BYTE> buf(propSize);
								if (g_gdip.getPropertyItem(bitmap, 0x5100, propSize, buf.data()) == 0) {
									const GdiplusPropertyItemCompat *item = reinterpret_cast<const GdiplusPropertyItemCompat *>(buf.data());
									if (item->value != nullptr && item->length >= sizeof(ULONG)) {
										const ULONG *vals = static_cast<const ULONG *>(item->value);
										const size_t n = item->length / sizeof(ULONG);
										for (size_t k = 0; k < frames && k < n; ++k) {
											entry.frameDelays[k] = vals[k];
										}
									}
								}
							}
						}
						g_gdip.selectActiveFrame(bitmap, &kFrameDimensionTime, 0);
					}
					break;
				}
			}
		}
	}
}

void *ImageLoadCached(const std::wstring &path, int *width, int *height) noexcept {
	if (path.empty()) return nullptr;
	for (CachedImage &c : g_cache) {
		if (c.path == path) {
			c.lastUse = ++g_cacheClock;
			if (width != nullptr) *width = c.width;
			if (height != nullptr) *height = c.height;
			return c.bitmap;
		}
	}
	CachedImage entry;
	entry.path = path;
	if (g_gdip.Ensure()) {
		void *bitmap = nullptr;
		if (RemoteIsPath(path.c_str())) {
			// Remote files are not visible to GDI+ as local files: pull the bytes
			// over the ssh session and decode from an in-memory stream.
			std::string data;
			std::wstring err;
			if (RemoteReadFile(path.c_str(), data, err) && !data.empty()
				&& data.size() <= static_cast<size_t>(UINT_MAX)) {
				IStream *stream = SHCreateMemStream(reinterpret_cast<const BYTE *>(data.data()),
					static_cast<UINT>(data.size()));
				if (stream != nullptr) {
					if (g_gdip.createBitmapFromStream(stream, &bitmap) != 0) {
						bitmap = nullptr;
					}
					stream->Release();
				}
			}
		} else if (g_gdip.createBitmapFromFile(path.c_str(), &bitmap) != 0) {
			bitmap = nullptr;
		}
		if (bitmap != nullptr) {
			FillCachedImage(entry, bitmap);
		}
	}
	entry.bytes = CachedImageBytes(entry);
	entry.lastUse = ++g_cacheClock;
	g_cache.push_back(entry);
	g_cacheTotalBytes += entry.bytes;
	void *newBitmap = entry.bitmap;
	TrimImageCache(newBitmap);
	const CachedImage &stored = g_cache.back();
	if (width != nullptr) *width = stored.width;
	if (height != nullptr) *height = stored.height;
	return stored.bitmap;
}

void ImageCacheTrim() noexcept {
	TrimImageCache(nullptr);
}

int ImageAnimationFrameCount(void *image) noexcept {
	if (image == nullptr) return 0;
	for (const CachedImage &c : g_cache) {
		if (c.bitmap == image) {
			return c.animated ? c.frameCount : 1;
		}
	}
	return 0;
}

int ImageAnimationFrameDelayMs(void *image) noexcept {
	if (image == nullptr) return 100;
	for (const CachedImage &c : g_cache) {
		if (c.bitmap != image) continue;
		if (!c.animated || c.frameCount <= 1) return 100;
		UINT delay = 10;
		if (c.activeFrame >= 0 && c.activeFrame < static_cast<int>(c.frameDelays.size())) {
			delay = c.frameDelays[static_cast<size_t>(c.activeFrame)];
		}
		if (delay <= 1) return 100;
		const int ms = static_cast<int>(delay) * 10;
		return std::clamp(ms, 20, 1000);
	}
	return 100;
}

void ImageAnimationSelectFrame(void *image, int frame) noexcept {
	if (image == nullptr || !g_gdip.ready || g_gdip.selectActiveFrame == nullptr) return;
	for (CachedImage &c : g_cache) {
		if (c.bitmap != image) continue;
		if (!c.animated || c.frameCount <= 1) return;
		if (frame < 0) frame = 0;
		frame %= c.frameCount;
		if (g_gdip.selectActiveFrame(image, &kFrameDimensionTime, static_cast<UINT>(frame)) == 0) {
			c.activeFrame = frame;
		}
		return;
	}
}

void *ImageLoadFromMemory(const void *data, size_t len) noexcept {
	if (data == nullptr || len == 0 || !g_gdip.Ensure() || g_gdip.createBitmapFromStream == nullptr) {
		return nullptr;
	}
	IStream *stream = SHCreateMemStream(static_cast<const BYTE *>(data), static_cast<UINT>(len));
	if (stream == nullptr) return nullptr;
	void *bitmap = nullptr;
	if (g_gdip.createBitmapFromStream(stream, &bitmap) != 0) {
		bitmap = nullptr;
	}
	stream->Release();
	return bitmap;
}

void ImageDispose(void *image) noexcept {
	if (image != nullptr && g_gdip.disposeImage != nullptr) {
		g_gdip.disposeImage(image);
	}
}

void ImageDrawScaled(HDC dc, void *image, const RECT &dst) noexcept {
	if (dc == nullptr || image == nullptr || !g_gdip.ready) return;
	const int dw = dst.right - dst.left;
	const int dh = dst.bottom - dst.top;
	if (dw <= 0 || dh <= 0) return;
	void *graphics = nullptr;
	if (g_gdip.createFromHDC(dc, &graphics) != 0 || graphics == nullptr) return;
	g_gdip.setInterpolationMode(graphics, kInterpolationHighQualityBicubic);
	g_gdip.setPixelOffsetMode(graphics, kPixelOffsetHalf);
	g_gdip.drawImageRectI(graphics, image, dst.left, dst.top, dw, dh);
	g_gdip.deleteGraphics(graphics);
}

bool ImageWriteDibAsPng(const void *dib, size_t dibSize, const std::wstring &path) noexcept {
	if (dib == nullptr || dibSize < sizeof(BITMAPINFOHEADER) || path.empty()) return false;
	if (!g_gdip.Ensure()) return false;
	const BITMAPINFOHEADER *bi = static_cast<const BITMAPINFOHEADER *>(dib);
	if (bi->biSize < sizeof(BITMAPINFOHEADER) || bi->biSize > dibSize) return false;
	const int w = bi->biWidth;
	const int hRaw = bi->biHeight;
	const int h = hRaw < 0 ? -hRaw : hRaw;
	if (w <= 0 || h <= 0 || w > 20000 || h > 20000) return false;
	if (bi->biBitCount != 24 && bi->biBitCount != 32) return false;
	if (bi->biCompression != BI_RGB) return false;
	const int bytesPerPixel = bi->biBitCount / 8;
	const size_t srcStride = (static_cast<size_t>(w) * static_cast<size_t>(bi->biBitCount) + 31) / 32 * 4;
	if (dibSize < static_cast<size_t>(bi->biSize) + srcStride * static_cast<size_t>(h)) return false;
	const BYTE *src = static_cast<const BYTE *>(dib) + bi->biSize;

	// Rebuild as top-down 32bpp BGRA with an opaque alpha channel: clipboard
	// DIBs carry no usable alpha for screenshots and GDI+ expects ARGB.
	std::vector<BYTE> pixels(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
	for (int y = 0; y < h; ++y) {
		const int sy = hRaw > 0 ? (h - 1 - y) : y;
		const BYTE *row = src + static_cast<size_t>(sy) * srcStride;
		BYTE *out = pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4;
		for (int x = 0; x < w; ++x) {
			const BYTE *px = row + static_cast<size_t>(x) * static_cast<size_t>(bytesPerPixel);
			out[x * 4 + 0] = px[0];
			out[x * 4 + 1] = px[1];
			out[x * 4 + 2] = px[2];
			out[x * 4 + 3] = 0xFF;
		}
	}

	void *bitmap = nullptr;
	if (g_gdip.createBitmapFromScan0(w, h, w * 4, kPixelFormat32bppARGB, pixels.data(), &bitmap) != 0
		|| bitmap == nullptr) {
		return false;
	}
	return SaveBitmapAsPng(bitmap, path);
}

bool ImageWriteHbitmapAsPng(HBITMAP hbm, const std::wstring &path) noexcept {
	if (hbm == nullptr || path.empty()) return false;
	if (!g_gdip.Ensure()) return false;
	void *bitmap = nullptr;
	if (g_gdip.createBitmapFromHBITMAP(hbm, nullptr, &bitmap) != 0 || bitmap == nullptr) {
		return false;
	}
	return SaveBitmapAsPng(bitmap, path);
}

void ImageCacheForget(const std::wstring &path) noexcept {
	ForgetCachedImage(path);
}

void ImageCacheClear() noexcept {
	for (CachedImage &c : g_cache) {
		if (c.bitmap != nullptr && g_gdip.disposeImage != nullptr) {
			g_gdip.disposeImage(c.bitmap);
		}
	}
	g_cache.clear();
	g_cacheTotalBytes = 0;
	g_cacheClock = 0;
}

void ImageViewerShow(HWND owner, const std::wstring &path, const std::wstring &title) noexcept {
	int w = 0, h = 0;
	void *img = ImageLoadCached(path, &w, &h);
	const std::wstring caption = title.empty() ? std::wstring(UiText(L"Image", L"图片")) : title;

	if (g_viewer.hwnd != nullptr && IsWindow(g_viewer.hwnd)) {
		g_viewer.image = img;
		g_viewer.title = caption;
		g_viewer.imgW = w;
		g_viewer.imgH = h;
		g_viewer.zoom = 1.0;
		g_viewer.panX = 0.0;
		g_viewer.panY = 0.0;
		if (owner != nullptr) {
			SetWindowLongPtrW(g_viewer.hwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner));
		}
		SetWindowTextW(g_viewer.hwnd, caption.c_str());
		ViewerUpdateRects();
		ViewerClampPan();
		ViewerStartAnimation();
		InvalidateRect(g_viewer.hwnd, nullptr, FALSE);
		if (!IsWindowVisible(g_viewer.hwnd)) ShowWindow(g_viewer.hwnd, SW_SHOW);
		SetForegroundWindow(g_viewer.hwnd);
		SetFocus(g_viewer.hwnd);
		return;
	}

	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.style = CS_DBLCLKS;
	wc.lpfnWndProc = ViewerWndProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpszClassName = kViewerClass;
	RegisterClassExW(&wc);

	g_viewer = ViewerState();
	g_viewer.image = img;
	g_viewer.title = caption;
	g_viewer.imgW = w;
	g_viewer.imgH = h;
	g_viewer.zoom = 1.0;

	RECT wa = { 0, 0, 1280, 720 };
	SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
	const int workW = std::max<int>(640, wa.right - wa.left);
	const int workH = std::max<int>(480, wa.bottom - wa.top);
	const int headerH = NcScale(38);
	int showW = NcScale(520);
	int showH = NcScale(320);
	if (w > 0 && h > 0) {
		const int maxImgW = static_cast<int>(workW * 0.86);
		const int maxImgH = static_cast<int>(workH * 0.86) - headerH;
		const double s = std::min(1.0, std::min(static_cast<double>(maxImgW) / w,
			static_cast<double>(maxImgH) / h));
		showW = std::max<int>(NcScale(320), static_cast<int>(w * s));
		showH = std::max<int>(NcScale(200), static_cast<int>(h * s));
	}
	const int cw = showW;
	const int ch = headerH + showH;

	int x = wa.left + (workW - cw) / 2;
	int y = wa.top + (workH - ch) / 2;
	if (owner != nullptr && IsWindow(owner)) {
		RECT ow;
		GetWindowRect(owner, &ow);
		x = (ow.left + ow.right) / 2 - cw / 2;
		y = (ow.top + ow.bottom) / 2 - ch / 2;
	}
	if (x + cw > wa.right) x = wa.right - cw;
	if (y + ch > wa.bottom) y = wa.bottom - ch;
	if (x < wa.left) x = wa.left;
	if (y < wa.top) y = wa.top;

	HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, kViewerClass, caption.c_str(),
		WS_POPUP | WS_CLIPCHILDREN, x, y, cw, ch, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
	if (hwnd == nullptr) {
		g_viewer = ViewerState();
		return;
	}
	ViewerStartAnimation();
	ShowWindow(hwnd, SW_SHOW);
	UpdateWindow(hwnd);
	SetForegroundWindow(hwnd);
	SetFocus(hwnd);
}

void ImageViewerClose() noexcept {
	if (g_viewer.hwnd != nullptr && IsWindow(g_viewer.hwnd)) {
		DestroyWindow(g_viewer.hwnd);
	}
}
