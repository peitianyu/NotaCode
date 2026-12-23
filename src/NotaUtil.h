// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// NotaUtil.h - small shared helpers for the NotaCode UI modules
//======================================================================
#pragma once

#include <windows.h>
#include <string>

extern UINT g_uCurrentDPI;
bool UiIsChinese() noexcept;

// Picks the Chinese string when the UI language is Chinese.
inline std::wstring U(const WCHAR *en, const WCHAR *zh) noexcept {
	return UiIsChinese() ? zh : en;
}

// Scales a 96-DPI pixel value to the current UI DPI.
inline int NcScale(int v) noexcept {
	const UINT dpi = g_uCurrentDPI ? g_uCurrentDPI : USER_DEFAULT_SCREEN_DPI;
	return MulDiv(v, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
}

// UTF-8 <-> UTF-16 conversion helpers.
inline std::wstring Utf8ToWide(const char *s, int len = -1) noexcept {
	if (s == nullptr) return std::wstring();
	if (len < 0) len = static_cast<int>(lstrlenA(s));
	if (len <= 0) return std::wstring();
	const int n = MultiByteToWideChar(CP_UTF8, 0, s, len, nullptr, 0);
	if (n <= 0) return std::wstring();
	std::wstring out(static_cast<size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s, len, &out[0], n);
	return out;
}

inline std::wstring Utf8ToWide(const std::string &s) noexcept {
	return Utf8ToWide(s.data(), static_cast<int>(s.size()));
}

inline std::string WideToUtf8(const std::wstring &s) noexcept {
	if (s.empty()) return std::string();
	const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
	if (n <= 0) return std::string();
	std::string out(static_cast<size_t>(n), '\0');
	WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &out[0], n, nullptr, nullptr);
	return out;
}
