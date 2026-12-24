// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// ImageViewer.h - GDI+ backed image loading/drawing helpers (gdiplus.dll
// is bound at runtime, so there is no extra link dependency) and the
// popup full-size image viewer used by the agent chat thumbnails.
//======================================================================
#pragma once

#include <windows.h>
#include <string>

// Loads `path` (PNG/JPEG/GIF/WebP/BMP) through GDI+, caching the decoded
// bitmap. Returns an opaque handle, or nullptr when the file is missing or
// not a supported image. `width`/`height` receive the pixel dimensions.
void *ImageLoadCached(const std::wstring &path, int *width = nullptr, int *height = nullptr) noexcept;

// Decodes an in-memory encoded image (PNG/JPEG/etc.) into a GDI+ bitmap.
// The returned handle is independent of the file cache; free it with ImageDispose.
void *ImageLoadFromMemory(const void *data, size_t len) noexcept;
void ImageDispose(void *image) noexcept;

// Draws a handle returned by ImageLoadCached() scaled into `dst`.
void ImageDrawScaled(HDC dc, void *image, const RECT &dst) noexcept;

// Animated images (GIF): frame count (1 for static images), current-frame delay
// in milliseconds, and switching the cached image's active frame.
int  ImageAnimationFrameCount(void *image) noexcept;
int  ImageAnimationFrameDelayMs(void *image) noexcept;
void ImageAnimationSelectFrame(void *image, int frame) noexcept;

// Encodes a CF_DIB clipboard block (BITMAPINFOHEADER + pixel data) to a PNG
// file. Returns false on failure.
bool ImageWriteDibAsPng(const void *dib, size_t dibSize, const std::wstring &path) noexcept;

// Encodes a GDI bitmap (CF_BITMAP clipboard data) to a PNG file.
bool ImageWriteHbitmapAsPng(HBITMAP hbm, const std::wstring &path) noexcept;

// Drops one cached bitmap (the file was reloaded from disk).
void ImageCacheForget(const std::wstring &path) noexcept;

// Releases every cached bitmap (close the viewer first).
void ImageCacheClear() noexcept;

// Evicts least-recently-used cached images when the cache exceeds its budget.
void ImageCacheTrim() noexcept;

// Opens (or retargets) the popup viewer showing `path`; `title` is the
// caption (usually the file name). The popup is owned by `owner`.
void ImageViewerShow(HWND owner, const std::wstring &path, const std::wstring &title) noexcept;
void ImageViewerClose() noexcept;
