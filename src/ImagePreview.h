// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// ImagePreview.h - image preview shown in place of the editor area when
// the active document is an image file (PNG/JPEG/GIF/BMP/TIFF/ICO/WebP).
//
// The preview is a child window laid out over the Scintilla control; the
// image document itself stays empty in Scintilla (and read-only), so the
// normal tab / file load / file watching paths keep working.
//======================================================================
#pragma once

#include <windows.h>

// Creates the (hidden) preview window, to be called once from MsgCreate().
void ImagePreviewInit(HWND hwndParent) noexcept;
void ImagePreviewDestroy() noexcept;

// True when the file name has an image extension.
bool ImagePreviewIsImageFile(LPCWSTR path) noexcept;

bool ImagePreviewIsShown() noexcept;

// Shows the preview for `path` (image file) or hides it when `path` is empty
// or not an image. Re-showing the same file keeps zoom and pan.
void ImagePreviewSync(LPCWSTR path) noexcept;

// Re-reads the shown image from disk (file reloaded / changed on disk).
void ImagePreviewReload() noexcept;

// Positions the preview over the editor rect (called from MsgSize()).
void ImagePreviewLayout(int x, int y, int cx, int cy) noexcept;

// Tab switches: focus the preview when it is shown, else the editor.
void ImagePreviewFocus() noexcept;

// Status bar text for the active image, e.g. "PNG · 1920 × 1080".
bool ImagePreviewDescribe(LPWSTR buf, int cch) noexcept;
