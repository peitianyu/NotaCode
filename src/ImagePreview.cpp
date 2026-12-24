// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// ImagePreview.cpp - image preview in the editor area
//
// A child window laid out over the Scintilla control (the same rect that
// MsgSize() gives hwndEdit) shows the active image document instead of
// raw bytes. The Scintilla document of an image tab stays empty and
// read-only, so tabs, window title, file watching and reload keep working.
//
// Interaction: wheel zooms around the cursor, drag pans, double-click
// toggles 100%, "0" (or Ctrl+0) fits, Ctrl +/- zooms.
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <algorithm>
#include <cmath>
#include <string>
#include "config.h"
#include "Helpers.h"
#include "NotaUtil.h"
#include "DarkMode.h"
#include "ImageViewer.h"
#include "ImagePreview.h"

extern HWND hwndEdit;

namespace {

const WCHAR *const kPreviewClass = L"NP4ImagePreview";
#define IDT_PREVIEW_ANIM 1

HWND g_hwnd = nullptr;
HWND g_hwndParent = nullptr;
std::wstring g_path;
std::wstring g_type;		// upper-case extension without the dot, e.g. "PNG"
int g_imgW = 0;
int g_imgH = 0;
int g_animCount = 0;
int g_animFrame = 0;
double g_zoom = 1.0;		// 1.0 = fit the editor area (large images shrink, small ones stay 100%)
double g_panX = 0.0;
double g_panY = 0.0;
bool g_dragging = false;
POINT g_dragOrigin = { 0, 0 };
double g_dragPanX = 0.0;
double g_dragPanY = 0.0;
bool g_visible = false;
HFONT g_font = nullptr;
UINT g_fontDpi = 0;


void EnsureFont() noexcept {
	if (g_font != nullptr && g_fontDpi == g_uCurrentDPI) return;
	if (g_font != nullptr) DeleteObject(g_font);
	g_font = CreateFontW(-NcScale(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
		OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
	g_fontDpi = g_uCurrentDPI;
}

int PadPx() noexcept {
	return NcScale(14);
}

void AreaSize(HWND hwnd, int &w, int &h) noexcept {
	RECT rc;
	GetClientRect(hwnd, &rc);
	w = rc.right - rc.left;
	h = rc.bottom - rc.top;
}

double FitScale(HWND hwnd) noexcept {
	if (g_imgW <= 0 || g_imgH <= 0) return 1.0;
	int w = 0, h = 0;
	AreaSize(hwnd, w, h);
	const double aw = static_cast<double>(w - 2 * PadPx());
	const double ah = static_cast<double>(h - 2 * PadPx());
	if (aw <= 1.0 || ah <= 1.0) return 1.0;
	const double s = std::min(aw / g_imgW, ah / g_imgH);
	return s > 1.0 ? 1.0 : s;	// fit shrinks large images, never blows up small ones
}

double CurScale(HWND hwnd) noexcept {
	return FitScale(hwnd) * g_zoom;
}

void ClampPan(HWND hwnd) noexcept {
	if (g_imgW <= 0 || g_imgH <= 0) {
		g_panX = 0.0;
		g_panY = 0.0;
		return;
	}
	int w = 0, h = 0;
	AreaSize(hwnd, w, h);
	const double scale = CurScale(hwnd);
	const double dw = g_imgW * scale;
	const double dh = g_imgH * scale;
	const double aw = static_cast<double>(w - 2 * PadPx());
	const double ah = static_cast<double>(h - 2 * PadPx());
	const double maxX = dw > aw ? (dw - aw) / 2.0 : 0.0;
	const double maxY = dh > ah ? (dh - ah) / 2.0 : 0.0;
	g_panX = std::clamp(g_panX, -maxX, maxX);
	g_panY = std::clamp(g_panY, -maxY, maxY);
}

bool CanPan(HWND hwnd) noexcept {
	if (g_imgW <= 0 || g_imgH <= 0) return false;
	int w = 0, h = 0;
	AreaSize(hwnd, w, h);
	const double scale = CurScale(hwnd);
	const double aw = static_cast<double>(w - 2 * PadPx());
	const double ah = static_cast<double>(h - 2 * PadPx());
	return g_imgW * scale > aw + 0.5 || g_imgH * scale > ah + 0.5;
}

RECT ImageRect(HWND hwnd) noexcept {
	int w = 0, h = 0;
	AreaSize(hwnd, w, h);
	const double scale = CurScale(hwnd);
	const double dw = g_imgW * scale;
	const double dh = g_imgH * scale;
	const double cx = w / 2.0 + g_panX;
	const double cy = h / 2.0 + g_panY;
	RECT r;
	r.left = static_cast<LONG>(std::lround(cx - dw / 2.0));
	r.top = static_cast<LONG>(std::lround(cy - dh / 2.0));
	r.right = static_cast<LONG>(std::lround(cx + dw / 2.0));
	r.bottom = static_cast<LONG>(std::lround(cy + dh / 2.0));
	return r;
}

void LoadImage() noexcept {
	g_imgW = 0;
	g_imgH = 0;
	g_animCount = 0;
	g_animFrame = 0;
	if (g_path.empty()) return;
	int w = 0, h = 0;
	void *image = ImageLoadCached(g_path, &w, &h);
	if (image != nullptr && w > 0 && h > 0) {
		g_imgW = w;
		g_imgH = h;
		g_animCount = ImageAnimationFrameCount(image);
		if (g_animCount > 1) {
			ImageAnimationSelectFrame(image, 0);
		}
	}
}

void UpdateAnimationTimer(HWND hwnd) noexcept {
	if (hwnd == nullptr) return;
	void *image = g_path.empty() ? nullptr : ImageLoadCached(g_path, nullptr, nullptr);
	if (g_visible && image != nullptr && g_animCount > 1) {
		SetTimer(hwnd, IDT_PREVIEW_ANIM,
			static_cast<UINT>(ImageAnimationFrameDelayMs(image)), nullptr);
	} else {
		KillTimer(hwnd, IDT_PREVIEW_ANIM);
	}
}

void PaintPreview(HWND hwnd, HDC hdc) noexcept {
	EnsureFont();
	int w = 0, h = 0;
	AreaSize(hwnd, w, h);
	if (w <= 0 || h <= 0) return;
	RECT rc = { 0, 0, w, h };

	const bool dark = DarkMode_IsActive() != 0;
	const COLORREF bgCol = dark ? RGB(30, 30, 32) : RGB(249, 249, 249);
	const COLORREF chipBg = dark ? RGB(45, 45, 48) : RGB(240, 240, 243);
	const COLORREF chipBorder = dark ? RGB(72, 72, 78) : RGB(208, 208, 212);
	const COLORREF textCol = dark ? RGB(200, 200, 206) : RGB(88, 88, 94);
	const COLORREF hintCol = dark ? RGB(118, 118, 126) : RGB(142, 142, 150);

	HDC mem = CreateCompatibleDC(hdc);
	HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
	const HGDIOBJ oldBitmap = SelectObject(mem, bmp);

	const HBRUSH brBg = CreateSolidBrush(bgCol);
	FillRect(mem, &rc, brBg);
	DeleteObject(brBg);

	void *image = g_path.empty() ? nullptr : ImageLoadCached(g_path, nullptr, nullptr);
	if (image != nullptr && g_imgW > 0 && g_imgH > 0) {
		const RECT dst = ImageRect(hwnd);
		ImageDrawScaled(mem, image, dst);
	} else {
		RECT r = rc;
		const HGDIOBJ oldFont = SelectObject(mem, g_font);
		SetBkMode(mem, TRANSPARENT);
		SetTextColor(mem, textCol);
		std::wstring msg = UiText(L"Unable to display this image.", L"无法显示该图片。");
		if (!g_path.empty()) {
			msg += L"\n";
			msg += g_path;
		}
		DrawTextW(mem, msg.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_WORDBREAK | DT_NOPREFIX);
		SelectObject(mem, oldFont);
	}

	if (!g_path.empty()) {
		WCHAR info[160];
		if (g_imgW > 0 && g_imgH > 0) {
			const int pct = static_cast<int>(std::lround(CurScale(hwnd) * 100.0));
			swprintf_s(info, COUNTOF(info), L"%s  ·  %d × %d  ·  %d%%", g_type.c_str(), g_imgW, g_imgH, pct);
		} else {
			swprintf_s(info, COUNTOF(info), L"%s", g_type.c_str());
		}
		const HGDIOBJ oldFont = SelectObject(mem, g_font);
		SetBkMode(mem, TRANSPARENT);
		SIZE sz = { 0, 0 };
		GetTextExtentPoint32W(mem, info, lstrlenW(info), &sz);
		const int padX = NcScale(10);
		const int padY = NcScale(5);
		const int margin = NcScale(12);
		const int chipH = sz.cy + padY * 2;
		RECT chip = { w - sz.cx - padX * 2 - margin, h - chipH - margin, w - margin, h - margin };
		const HBRUSH brChip = CreateSolidBrush(chipBg);
		FillRect(mem, &chip, brChip);
		DeleteObject(brChip);
		const HPEN pen = CreatePen(PS_SOLID, 1, chipBorder);
		const HGDIOBJ oldPen = SelectObject(mem, pen);
		const HGDIOBJ oldBrush = SelectObject(mem, GetStockObject(NULL_BRUSH));
		Rectangle(mem, chip.left, chip.top, chip.right, chip.bottom);
		SelectObject(mem, oldBrush);
		SelectObject(mem, oldPen);
		DeleteObject(pen);
		SetTextColor(mem, textCol);
		DrawTextW(mem, info, -1, &chip, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

		if (w >= NcScale(640)) {
			const std::wstring hint = UiText(
				L"Wheel: zoom · Drag: pan · Double-click: 100% · 0: fit",
				L"滚轮缩放 · 拖动平移 · 双击 100% · 0 适应窗口");
			SetTextColor(mem, hintCol);
			RECT hr = { NcScale(16), h - chipH - margin, chip.left - NcScale(16), h - margin };
			DrawTextW(mem, hint.c_str(), -1, &hr,
				DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
		}
		SelectObject(mem, oldFont);
	}

	BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
	SelectObject(mem, oldBitmap);
	DeleteObject(bmp);
	DeleteDC(mem);
}

void ZoomAt(HWND hwnd, double factor, POINT cursor) noexcept {
	if (g_imgW <= 0 || g_imgH <= 0) return;
	const double fit = FitScale(hwnd);
	const double oldScale = fit * g_zoom;
	const double newZoom = std::clamp(g_zoom * factor, 1.0, 16.0);
	if (std::abs(newZoom - g_zoom) < 1e-6) return;
	const double newScale = fit * newZoom;
	int w = 0, h = 0;
	AreaSize(hwnd, w, h);
	const double cx = w / 2.0;
	const double cy = h / 2.0;
	// the image point under the cursor stays under it
	const double imgX = (cursor.x - (cx - g_imgW * oldScale / 2.0 + g_panX)) / oldScale;
	const double imgY = (cursor.y - (cy - g_imgH * oldScale / 2.0 + g_panY)) / oldScale;
	g_zoom = newZoom;
	g_panX = cursor.x - imgX * newScale - cx + g_imgW * newScale / 2.0;
	g_panY = cursor.y - imgY * newScale - cy + g_imgH * newScale / 2.0;
	ClampPan(hwnd);
	InvalidateRect(hwnd, nullptr, FALSE);
}

void ZoomAtCenter(HWND hwnd, double factor) noexcept {
	int w = 0, h = 0;
	AreaSize(hwnd, w, h);
	POINT center = { w / 2, h / 2 };
	ZoomAt(hwnd, factor, center);
}

void SetFitZoom(HWND hwnd) noexcept {
	g_zoom = 1.0;
	g_panX = 0.0;
	g_panY = 0.0;
	InvalidateRect(hwnd, nullptr, FALSE);
}

void UpdateCursor(HWND hwnd) noexcept {
	if (g_dragging || CanPan(hwnd)) {
		SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
	} else {
		SetCursor(LoadCursorW(nullptr, IDC_ARROW));
	}
}

LRESULT CALLBACK PreviewWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	switch (umsg) {
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC hdc = BeginPaint(hwnd, &ps);
		if (hdc != nullptr) PaintPreview(hwnd, hdc);
		EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_TIMER:
		if (wParam == IDT_PREVIEW_ANIM) {
			if (!g_path.empty()) {
				void *image = ImageLoadCached(g_path, nullptr, nullptr);
				if (image != nullptr && g_animCount > 1) {
					g_animFrame = (g_animFrame + 1) % g_animCount;
					ImageAnimationSelectFrame(image, g_animFrame);
					InvalidateRect(hwnd, nullptr, FALSE);
					SetTimer(hwnd, IDT_PREVIEW_ANIM,
						static_cast<UINT>(ImageAnimationFrameDelayMs(image)), nullptr);
				} else {
					KillTimer(hwnd, IDT_PREVIEW_ANIM);
				}
			}
			return 0;
		}
		break;
	case WM_SIZE:
		ClampPan(hwnd);
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	case WM_MOUSEMOVE: {
		if (!g_dragging) break;
		const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		g_panX = g_dragPanX + (pt.x - g_dragOrigin.x);
		g_panY = g_dragPanY + (pt.y - g_dragOrigin.y);
		ClampPan(hwnd);
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}
	case WM_SETCURSOR:
		if (LOWORD(lParam) == HTCLIENT) {
			UpdateCursor(hwnd);
			return TRUE;
		}
		break;
	case WM_LBUTTONDOWN: {
		SetFocus(hwnd);
		if (CanPan(hwnd)) {
			const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			g_dragging = true;
			g_dragOrigin = pt;
			g_dragPanX = g_panX;
			g_dragPanY = g_panY;
			SetCapture(hwnd);
			UpdateCursor(hwnd);
		}
		return 0;
	}
	case WM_LBUTTONUP:
		if (g_dragging) {
			g_dragging = false;
			ReleaseCapture();
		}
		return 0;
	case WM_CAPTURECHANGED:
		g_dragging = false;
		return 0;
	case WM_LBUTTONDBLCLK: {
		if (g_imgW <= 0 || g_imgH <= 0) return 0;
		const double fit = FitScale(hwnd);
		const double actual = fit > 0.0 ? 1.0 / fit : 1.0;	// zoom that renders 1 image pixel per screen pixel
		if (g_zoom > 1.05) {
			SetFitZoom(hwnd);
		} else if (actual > 1.05) {
			g_zoom = std::min(actual, 8.0);
			g_panX = 0.0;
			g_panY = 0.0;
			ClampPan(hwnd);
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		return 0;
	}
	case WM_MOUSEWHEEL: {
		if (g_imgW <= 0 || g_imgH <= 0) return 0;
		const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
		if (delta == 0) return 0;
		POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		ScreenToClient(hwnd, &pt);
		ZoomAt(hwnd, std::pow(1.15, static_cast<double>(delta) / WHEEL_DELTA), pt);
		return 0;
	}
	case WM_KEYDOWN: {
		if (g_imgW <= 0 || g_imgH <= 0) break;
		const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
		if (wParam == '0') {
			SetFitZoom(hwnd);
			return 0;
		}
		if (ctrl && (wParam == VK_ADD || wParam == VK_OEM_PLUS)) {
			ZoomAtCenter(hwnd, 1.25);
			return 0;
		}
		if (ctrl && (wParam == VK_SUBTRACT || wParam == VK_OEM_MINUS)) {
			ZoomAtCenter(hwnd, 1.0 / 1.25);
			return 0;
		}
		break;
	}
	default:
		break;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

std::wstring TypeOfPath(const std::wstring &path) noexcept {
	LPCWSTR ext = PathFindExtensionW(path.c_str());
	std::wstring type = (ext != nullptr && *ext != L'\0') ? std::wstring(ext + 1) : std::wstring(L"IMG");
	for (WCHAR &c : type) {
		if (c >= L'a' && c <= L'z') c = static_cast<WCHAR>(c - L'a' + L'A');
	}
	return type;
}

void PositionOverEdit() noexcept {
	if (g_hwnd == nullptr) return;
	RECT er = { 0, 0, 0, 0 };
	if (hwndEdit != nullptr && IsWindow(hwndEdit)) {
		GetWindowRect(hwndEdit, &er);
		POINT pts[2] = { { er.left, er.top }, { er.right, er.bottom } };
		MapWindowPoints(HWND_DESKTOP, g_hwndParent, pts, 2);
		er.left = pts[0].x;
		er.top = pts[0].y;
		er.right = pts[1].x;
		er.bottom = pts[1].y;
	}
	SetWindowPos(g_hwnd, HWND_TOP, er.left, er.top, er.right - er.left, er.bottom - er.top, SWP_NOACTIVATE);
}

} // namespace

//----------------------------------------------------------------------
// public interface
//----------------------------------------------------------------------

void ImagePreviewInit(HWND hwndParent) noexcept {
	if (g_hwnd != nullptr) return;
	g_hwndParent = hwndParent;
	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.style = CS_DBLCLKS;
	wc.lpfnWndProc = PreviewWndProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpszClassName = kPreviewClass;
	RegisterClassExW(&wc);
	g_hwnd = CreateWindowExW(0, kPreviewClass, nullptr, WS_CHILD | WS_CLIPSIBLINGS,
		0, 0, 0, 0, hwndParent, nullptr, GetModuleHandleW(nullptr), nullptr);
}

void ImagePreviewDestroy() noexcept {
	if (g_hwnd != nullptr) KillTimer(g_hwnd, IDT_PREVIEW_ANIM);
	g_animCount = 0;
	g_animFrame = 0;
	if (g_font != nullptr) {
		DeleteObject(g_font);
		g_font = nullptr;
		g_fontDpi = 0;
	}
	g_visible = false;
	g_dragging = false;
	g_path.clear();
	g_type.clear();
	g_imgW = 0;
	g_imgH = 0;
	if (g_hwnd != nullptr) {
		HWND h = g_hwnd;
		g_hwnd = nullptr;
		if (IsWindow(h)) DestroyWindow(h);
	}
}

bool ImagePreviewIsImageFile(LPCWSTR path) noexcept {
	if (path == nullptr || *path == L'\0') return false;
	LPCWSTR ext = PathFindExtensionW(path);
	if (ext == nullptr || *ext == L'\0') return false;
	static const WCHAR *const kExtensions[] = {
		L".png", L".jpg", L".jpeg", L".jpe", L".jfif", L".gif", L".bmp", L".dib",
		L".tif", L".tiff", L".ico", L".webp",
	};
	for (const WCHAR *candidate : kExtensions) {
		if (_wcsicmp(ext, candidate) == 0) return true;
	}
	return false;
}

bool ImagePreviewIsShown() noexcept {
	return g_visible && g_hwnd != nullptr;
}

void ImagePreviewSync(LPCWSTR path) noexcept {
	if (g_hwnd == nullptr) return;
	const bool isImage = path != nullptr && ImagePreviewIsImageFile(path);
	if (!isImage) {
		if (g_visible) {
			g_visible = false;
			g_dragging = false;
			KillTimer(g_hwnd, IDT_PREVIEW_ANIM);
			g_path.clear();
			g_type.clear();
			g_imgW = 0;
			g_imgH = 0;
			g_animCount = 0;
			g_animFrame = 0;
			ShowWindow(g_hwnd, SW_HIDE);
			if (GetFocus() == g_hwnd && hwndEdit != nullptr) {
				SetFocus(hwndEdit);
			}
		}
		return;
	}
	if (g_visible && g_path == path) {
		ClampPan(g_hwnd);
		InvalidateRect(g_hwnd, nullptr, FALSE);
		return;
	}
	KillTimer(g_hwnd, IDT_PREVIEW_ANIM);
	g_path = path;
	g_type = TypeOfPath(g_path);
	g_zoom = 1.0;
	g_panX = 0.0;
	g_panY = 0.0;
	g_dragging = false;
	LoadImage();
	g_visible = true;
	PositionOverEdit();
	ShowWindow(g_hwnd, SW_SHOWNA);
	UpdateAnimationTimer(g_hwnd);
	InvalidateRect(g_hwnd, nullptr, FALSE);
	if (GetFocus() == hwndEdit) {
		SetFocus(g_hwnd);
	}
}

void ImagePreviewReload() noexcept {
	if (g_hwnd == nullptr || g_path.empty()) return;
	KillTimer(g_hwnd, IDT_PREVIEW_ANIM);
	ImageCacheForget(g_path);
	LoadImage();
	UpdateAnimationTimer(g_hwnd);
	ClampPan(g_hwnd);
	InvalidateRect(g_hwnd, nullptr, FALSE);
}

void ImagePreviewLayout(int x, int y, int cx, int cy) noexcept {
	if (g_hwnd == nullptr) return;
	if (g_visible) {
		SetWindowPos(g_hwnd, HWND_TOP, x, y, cx, cy, SWP_NOACTIVATE);
		InvalidateRect(g_hwnd, nullptr, FALSE);
	} else {
		SetWindowPos(g_hwnd, nullptr, x, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE);
	}
}

void ImagePreviewFocus() noexcept {
	if (g_visible && g_hwnd != nullptr) {
		SetFocus(g_hwnd);
	} else if (hwndEdit != nullptr) {
		SetFocus(hwndEdit);
	}
}

bool ImagePreviewDescribe(LPWSTR buf, int cch) noexcept {
	if (!g_visible || g_path.empty() || buf == nullptr || cch <= 0) return false;
	if (g_imgW > 0 && g_imgH > 0) {
		swprintf_s(buf, static_cast<size_t>(cch), L"%s · %d × %d", g_type.c_str(), g_imgW, g_imgH);
	} else {
		lstrcpynW(buf, g_type.c_str(), cch);
	}
	return true;
}
