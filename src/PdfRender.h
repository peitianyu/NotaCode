// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// PdfRender.h - PDF page rendering through the built-in Windows.Data.Pdf
// WinRT API (no third-party DLL).
//
// Rendering is synchronous and must run on a worker thread; the function
// initializes the WinRT apartment for that thread itself.
//======================================================================
#pragma once

#include <windows.h>
#include <string>
#include <vector>

// Renders `pageIndex` (0-based) of the PDF at `path` into PNG bytes.
// `targetWidth` is the desired render width in pixels (e.g. 1600).
// On success returns true and fills pageCount/outWidth/outHeight/png.
// On failure returns false and fills `error`.
bool PdfRenderPagePng(const std::wstring &path, int pageIndex, int targetWidth,
	int &pageCount, std::vector<BYTE> &png, int &outWidth, int &outHeight,
	std::wstring &error) noexcept;
