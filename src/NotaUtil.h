// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// NotaUtil.h - small shared helpers for the NotaCode UI modules
//======================================================================
#pragma once

#include <windows.h>
#include <cstring>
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

// %LOCALAPPDATA%\NotaCode (optionally with a child folder or file name).
inline std::wstring NotaLocalDataPath(const WCHAR *leaf, bool createLeafDir) noexcept {
	WCHAR base[MAX_PATH];
	if (GetEnvironmentVariableW(L"LOCALAPPDATA", base, COUNTOF(base)) == 0) return std::wstring();
	std::wstring path = std::wstring(base) + L"\\NotaCode";
	CreateDirectoryW(path.c_str(), nullptr);
	if (leaf != nullptr && *leaf != L'\0') {
		path += L"\\";
		path += leaf;
		if (createLeafDir) CreateDirectoryW(path.c_str(), nullptr);
	}
	return path;
}
// Copies text to the clipboard as CF_UNICODETEXT.
inline bool SetClipboardText(HWND owner, const std::wstring &text) noexcept {
	if (text.empty()) return false;
	const size_t bytes = (text.size() + 1) * sizeof(WCHAR);
	HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
	if (mem == nullptr) return false;
	void *dst = GlobalLock(mem);
	if (dst == nullptr) {
		GlobalFree(mem);
		return false;
	}
	memcpy(dst, text.c_str(), bytes);
	GlobalUnlock(mem);
	if (!OpenClipboard(owner)) {
		GlobalFree(mem);
		return false;
	}
	EmptyClipboard();
	const bool ok = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
	CloseClipboard();
	if (!ok) GlobalFree(mem);
	return ok;
}

// Path helpers (the editor accepts both slash styles in paths).
inline std::wstring FileNameOf(const std::wstring &path) noexcept {
	const size_t slash = path.find_last_of(L"\\/");
	return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

inline std::wstring DirNameOf(const std::wstring &path) noexcept {
	const size_t slash = path.find_last_of(L"\\/");
	return slash == std::wstring::npos ? std::wstring() : path.substr(0, slash);
}

// Whitespace trimming helpers.
inline std::wstring TrimLeftW(const std::wstring &s) noexcept {
	size_t i = 0;
	while (i < s.size() && (s[i] == L' ' || s[i] == L'\t')) ++i;
	return s.substr(i);
}

inline std::wstring TrimRightW(const std::wstring &s) noexcept {
	size_t n = s.size();
	while (n > 0 && (s[n - 1] == L' ' || s[n - 1] == L'\t')) --n;
	return s.substr(0, n);
}

inline std::wstring TrimW(const std::wstring &s) noexcept {
	return TrimLeftW(TrimRightW(s));
}

inline std::wstring Trim(const std::wstring &s) noexcept {
	size_t a = 0, b = s.size();
	while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) ++a;
	while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) --b;
	return s.substr(a, b - a);
}

// Decodes base64 text, ignoring line breaks and other non-alphabet characters.
inline std::string Base64Decode(const char *data, int len) noexcept {
	std::string out;
	if (data == nullptr || len <= 0) return out;
	out.reserve(static_cast<size_t>(len) / 4 * 3 + 3);
	unsigned acc = 0;
	int bits = 0;
	for (int i = 0; i < len; ++i) {
		const char c = data[i];
		if (c == '=') break;
		int v;
		if (c >= 'A' && c <= 'Z') v = c - 'A';
		else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
		else if (c >= '0' && c <= '9') v = c - '0' + 52;
		else if (c == '+') v = 62;
		else if (c == '/') v = 63;
		else continue;
		acc = (acc << 6) | static_cast<unsigned>(v);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out.push_back(static_cast<char>((acc >> bits) & 0xFF));
		}
	}
	return out;
}

inline std::string Base64Decode(const std::string &in) noexcept {
	return Base64Decode(in.data(), static_cast<int>(in.size()));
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
