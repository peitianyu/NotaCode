// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Update.cpp - check GitHub releases and one-click self update
//
// Uses WinHTTP (loaded dynamically so old Windows without it still runs),
// parses the GitHub "latest release" JSON with a small scanner (no extra
// dependency) and downloads the x64 zip asset.  A tiny PowerShell script
// waits for NotaCode to exit, extracts the zip over the application folder
// and restarts NotaCode.
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <winhttp.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <cstdint>
#include <cstring>
#include <string>
#include "config.h"
#include "Helpers.h"
#include "Version.h"
#include "Update.h"

namespace {

//----------------------------------------------------------------------
// dynamically loaded WinHTTP entry points
//----------------------------------------------------------------------

using PFN_WinHttpOpen = HINTERNET (WINAPI *)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
using PFN_WinHttpConnect = HINTERNET (WINAPI *)(HINTERNET, LPCWSTR, INTERNET_PORT, DWORD);
using PFN_WinHttpOpenRequest = HINTERNET (WINAPI *)(HINTERNET, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR *, DWORD);
using PFN_WinHttpSendRequest = BOOL (WINAPI *)(HINTERNET, LPCWSTR, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR);
using PFN_WinHttpReceiveResponse = BOOL (WINAPI *)(HINTERNET, LPVOID);
using PFN_WinHttpQueryHeaders = BOOL (WINAPI *)(HINTERNET, DWORD, LPCWSTR, LPVOID, LPDWORD, LPDWORD);
using PFN_WinHttpQueryDataAvailable = BOOL (WINAPI *)(HINTERNET, LPDWORD);
using PFN_WinHttpReadData = BOOL (WINAPI *)(HINTERNET, LPVOID, DWORD, LPDWORD);
using PFN_WinHttpCloseHandle = BOOL (WINAPI *)(HINTERNET);
using PFN_WinHttpSetTimeouts = BOOL (WINAPI *)(HINTERNET, int, int, int, int);
using PFN_WinHttpCrackUrl = BOOL (WINAPI *)(LPCWSTR, DWORD, DWORD, LPURL_COMPONENTS);
using PFN_WinHttpSetOption = BOOL (WINAPI *)(HINTERNET, DWORD, LPVOID, DWORD);

struct WinHttpApi {
	HMODULE hMod = nullptr;
	PFN_WinHttpOpen pOpen = nullptr;
	PFN_WinHttpConnect pConnect = nullptr;
	PFN_WinHttpOpenRequest pOpenRequest = nullptr;
	PFN_WinHttpSendRequest pSendRequest = nullptr;
	PFN_WinHttpReceiveResponse pReceiveResponse = nullptr;
	PFN_WinHttpQueryHeaders pQueryHeaders = nullptr;
	PFN_WinHttpQueryDataAvailable pQueryDataAvailable = nullptr;
	PFN_WinHttpReadData pReadData = nullptr;
	PFN_WinHttpCloseHandle pCloseHandle = nullptr;
	PFN_WinHttpSetTimeouts pSetTimeouts = nullptr;
	PFN_WinHttpCrackUrl pCrackUrl = nullptr;
	PFN_WinHttpSetOption pSetOption = nullptr;

	bool Load() noexcept {
		if (hMod != nullptr) return true;
		hMod = LoadLibraryW(L"winhttp.dll");
		if (hMod == nullptr) return false;
		pOpen = reinterpret_cast<PFN_WinHttpOpen>(GetProcAddress(hMod, "WinHttpOpen"));
		pConnect = reinterpret_cast<PFN_WinHttpConnect>(GetProcAddress(hMod, "WinHttpConnect"));
		pOpenRequest = reinterpret_cast<PFN_WinHttpOpenRequest>(GetProcAddress(hMod, "WinHttpOpenRequest"));
		pSendRequest = reinterpret_cast<PFN_WinHttpSendRequest>(GetProcAddress(hMod, "WinHttpSendRequest"));
		pReceiveResponse = reinterpret_cast<PFN_WinHttpReceiveResponse>(GetProcAddress(hMod, "WinHttpReceiveResponse"));
		pQueryHeaders = reinterpret_cast<PFN_WinHttpQueryHeaders>(GetProcAddress(hMod, "WinHttpQueryHeaders"));
		pQueryDataAvailable = reinterpret_cast<PFN_WinHttpQueryDataAvailable>(GetProcAddress(hMod, "WinHttpQueryDataAvailable"));
		pReadData = reinterpret_cast<PFN_WinHttpReadData>(GetProcAddress(hMod, "WinHttpReadData"));
		pCloseHandle = reinterpret_cast<PFN_WinHttpCloseHandle>(GetProcAddress(hMod, "WinHttpCloseHandle"));
		pSetTimeouts = reinterpret_cast<PFN_WinHttpSetTimeouts>(GetProcAddress(hMod, "WinHttpSetTimeouts"));
		pCrackUrl = reinterpret_cast<PFN_WinHttpCrackUrl>(GetProcAddress(hMod, "WinHttpCrackUrl"));
		pSetOption = reinterpret_cast<PFN_WinHttpSetOption>(GetProcAddress(hMod, "WinHttpSetOption"));
		return pOpen && pConnect && pOpenRequest && pSendRequest && pReceiveResponse && pQueryHeaders
			&& pQueryDataAvailable && pReadData && pCloseHandle && pSetTimeouts && pCrackUrl && pSetOption;
	}
};

WinHttpApi g_http;

#ifndef WINHTTP_OPTION_REDIRECT_POLICY
#define WINHTTP_OPTION_REDIRECT_POLICY	88
#endif
#ifndef WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS
#define WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS	2
#endif
#ifndef WINHTTP_QUERY_STATUS_CODE
#define WINHTTP_QUERY_STATUS_CODE	19
#endif
#ifndef WINHTTP_QUERY_FLAG_NUMBER
#define WINHTTP_QUERY_FLAG_NUMBER	0x20000000
#endif

//----------------------------------------------------------------------
// simple HTTP GET over WinHTTP
//----------------------------------------------------------------------

struct HttpResponse {
	HINTERNET hRequest = nullptr;
	HINTERNET hConnect = nullptr;
	HINTERNET hSession = nullptr;

	~HttpResponse() {
		if (hRequest) g_http.pCloseHandle(hRequest);
		if (hConnect) g_http.pCloseHandle(hConnect);
		if (hSession) g_http.pCloseHandle(hSession);
	}
};

bool HttpOpenGet(const std::wstring &url, LPCWSTR extraHeaders, HttpResponse &resp) noexcept {
	if (!g_http.Load()) return false;

	URL_COMPONENTS uc;
	memset(&uc, 0, sizeof(uc));
	uc.dwStructSize = sizeof(uc);
	WCHAR szHost[256];
	WCHAR szPath[4096];
	szHost[0] = L'\0';
	szPath[0] = L'\0';
	uc.lpszHostName = szHost;
	uc.dwHostNameLength = COUNTOF(szHost);
	uc.lpszUrlPath = szPath;
	uc.dwUrlPathLength = COUNTOF(szPath);
	if (!g_http.pCrackUrl(url.c_str(), 0, 0, &uc)) return false;

	INTERNET_PORT port = uc.nPort != 0 ? uc.nPort : (uc.nScheme == INTERNET_SCHEME_HTTPS ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT);
	DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;

	// prefer the system (WinINET / automatic) proxy settings on Windows 8.1+;
	// fall back to WinHTTP's own default proxy configuration on older systems
	resp.hSession = g_http.pOpen(L"NotaCode/26.12", 4 /* WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY */, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (!resp.hSession) {
		resp.hSession = g_http.pOpen(L"NotaCode/26.12", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	}
	if (!resp.hSession) return false;
	g_http.pSetTimeouts(resp.hSession, 15000, 15000, 30000, 30000);

	resp.hConnect = g_http.pConnect(resp.hSession, szHost, port, 0);
	if (!resp.hConnect) return false;

	resp.hRequest = g_http.pOpenRequest(resp.hConnect, L"GET", szPath, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
	if (!resp.hRequest) return false;

	DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
	g_http.pSetOption(resp.hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

	if (!g_http.pSendRequest(resp.hRequest, extraHeaders, extraHeaders ? (DWORD)-1L : 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
		return false;
	}
	if (!g_http.pReceiveResponse(resp.hRequest, nullptr)) return false;

	DWORD status = 0;
	DWORD statusSize = sizeof(status);
	if (!g_http.pQueryHeaders(resp.hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX)) {
		return false;
	}
	return status >= 200 && status < 300;
}

bool HttpReadAll(HINTERNET hRequest, std::string &out) noexcept {
	out.clear();
	for (;;) {
		DWORD avail = 0;
		if (!g_http.pQueryDataAvailable(hRequest, &avail)) return false;
		if (avail == 0) break;
		char buf[8192];
		DWORD want = avail < sizeof(buf) ? avail : sizeof(buf);
		DWORD got = 0;
		if (!g_http.pReadData(hRequest, buf, want, &got)) return false;
		if (got == 0) break;
		out.append(buf, got);
		if (out.size() > 4 * 1024 * 1024) return false;
	}
	return true;
}

bool HttpGetString(const std::wstring &url, LPCWSTR headers, std::string &out) noexcept {
	HttpResponse resp;
	if (!HttpOpenGet(url, headers, resp)) return false;
	return HttpReadAll(resp.hRequest, out);
}

bool HttpDownloadFile(const std::wstring &url, LPCWSTR destPath) noexcept {
	HttpResponse resp;
	if (!HttpOpenGet(url, L"User-Agent: NotaCode\r\nAccept: application/octet-stream\r\n", resp)) return false;
	HANDLE hFile = CreateFileW(destPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) return false;
	bool ok = true;
	for (;;) {
		DWORD avail = 0;
		if (!g_http.pQueryDataAvailable(resp.hRequest, &avail)) { ok = false; break; }
		if (avail == 0) break;
		char buf[8192];
		DWORD want = avail < sizeof(buf) ? avail : sizeof(buf);
		DWORD got = 0;
		if (!g_http.pReadData(resp.hRequest, buf, want, &got)) { ok = false; break; }
		if (got == 0) break;
		DWORD written = 0;
		if (!WriteFile(hFile, buf, got, &written, nullptr) || written != got) { ok = false; break; }
	}
	CloseHandle(hFile);
	if (!ok) DeleteFileW(destPath);
	return ok;
}

//----------------------------------------------------------------------
// tiny JSON helpers (enough for the GitHub release payload)
//----------------------------------------------------------------------

std::string JsonStringField(const std::string &json, const char *key, size_t from = 0, size_t *after = nullptr) noexcept {
	std::string needle = "\"";
	needle += key;
	needle += "\"";
	size_t pos = json.find(needle, from);
	if (pos == std::string::npos) return std::string();
	pos = json.find(':', pos + needle.size());
	if (pos == std::string::npos) return std::string();
	++pos;
	while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\r' || json[pos] == '\n')) ++pos;
	if (pos >= json.size() || json[pos] != '"') return std::string();
	++pos;
	std::string out;
	while (pos < json.size()) {
		char c = json[pos++];
		if (c == '"') break;
		if (c == '\\' && pos < json.size()) {
			char e = json[pos++];
			switch (e) {
			case 'n': out.push_back('\n'); break;
			case 'r': out.push_back('\r'); break;
			case 't': out.push_back('\t'); break;
			case 'b': out.push_back('\b'); break;
			case 'f': out.push_back('\f'); break;
			default: out.push_back(e); break;
			}
		} else {
			out.push_back(c);
		}
	}
	if (after) *after = pos;
	return out;
}

std::wstring Utf8ToWide(const std::string &s) noexcept {
	if (s.empty()) return std::wstring();
	int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
	if (len <= 0) return std::wstring();
	std::wstring out(static_cast<size_t>(len), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &out[0], len);
	return out;
}

//----------------------------------------------------------------------
// version comparison
//----------------------------------------------------------------------

bool ParseVersion(const std::wstring &s, int out[3]) noexcept {
	out[0] = out[1] = out[2] = 0;
	int index = 0;
	const WCHAR *p = s.c_str();
	while (*p != L'\0' && index < 3) {
		while (*p != L'\0' && (*p < L'0' || *p > L'9')) ++p;
		if (*p == L'\0') break;
		int v = 0;
		while (*p >= L'0' && *p <= L'9') {
			v = v * 10 + (*p - L'0');
			++p;
		}
		out[index++] = v;
	}
	return index > 0;
}

int CompareVersion(const int a[3], const int b[3]) noexcept {
	for (int i = 0; i < 3; ++i) {
		if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
	}
	return 0;
}

//----------------------------------------------------------------------
// update installer script
//----------------------------------------------------------------------

void ShowMessage(HWND hwnd, LPCWSTR text, UINT flags) noexcept {
	MessageBoxW(hwnd, text, UiText(L"NotaCode Update", L"NotaCode 检查更新"), flags | MB_SETFOREGROUND);
}

std::wstring QuoteSingle(const std::wstring &s) noexcept {
	std::wstring out;
	out.reserve(s.size() + 8);
	for (WCHAR c : s) {
		out.push_back(c);
		if (c == L'\'') out.push_back(L'\'');
	}
	return out;
}

bool WriteUtf8FileBom(LPCWSTR path, const std::wstring &text) noexcept {
	int len = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
	if (len <= 0) return false;
	std::string utf8(static_cast<size_t>(len), '\0');
	WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), &utf8[0], len, nullptr, nullptr);
	HANDLE hFile = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) return false;
	const unsigned char bom[3] = { 0xEF, 0xBB, 0xBF };
	DWORD written = 0;
	bool ok = WriteFile(hFile, bom, sizeof(bom), &written, nullptr) && written == sizeof(bom)
		&& WriteFile(hFile, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr)
		&& written == static_cast<DWORD>(utf8.size());
	CloseHandle(hFile);
	if (!ok) DeleteFileW(path);
	return ok;
}

bool RunUpdateScript(HWND hwnd, const std::wstring &zipPath, const std::wstring &appDir) noexcept {
	WCHAR tempDir[MAX_PATH];
	GetTempPathW(COUNTOF(tempDir), tempDir);
	WCHAR scriptPath[MAX_PATH];
	PathCombineW(scriptPath, tempDir, L"NotaCodeUpdate\\apply_update.ps1");

	std::wstring script;
	script += L"$ErrorActionPreference = 'Stop'\n";
	script += L"$pidToWait = " + std::to_wstring(GetCurrentProcessId()) + L"\n";
	script += L"try { $p = Get-Process -Id $pidToWait -ErrorAction SilentlyContinue; if ($p) { [void]$p.WaitForExit(120000) } } catch {}\n";
	script += L"if (Get-Process -Id $pidToWait -ErrorAction SilentlyContinue) { exit 1 }\n";
	script += L"$zip = '" + QuoteSingle(zipPath) + L"'\n";
	script += L"$dest = '" + QuoteSingle(appDir) + L"'\n";
	script += L"$ext = Join-Path $env:TEMP ('NotaCodeUpdateExtract_' + [Guid]::NewGuid().ToString('N'))\n";
	script += L"try {\n";
	script += L"  try { Expand-Archive -LiteralPath $zip -DestinationPath $ext -Force }\n";
	script += L"  catch { Add-Type -AssemblyName System.IO.Compression.FileSystem; [System.IO.Compression.ZipFile]::ExtractToDirectory($zip, $ext) }\n";
	script += L"  $exe = Get-ChildItem -LiteralPath $ext -Recurse -Filter 'NotaCode.exe' | Select-Object -First 1\n";
	script += L"  if (-not $exe) { throw 'NotaCode.exe was not found in the update package' }\n";
	script += L"  $root = $exe.Directory.FullName\n";
	script += L"  Get-ChildItem -LiteralPath $root -Recurse -File | ForEach-Object {\n";
	script += L"    $rel = $_.FullName.Substring($root.Length).TrimStart('\\')\n";
	script += L"    if ($rel -ieq 'NotaCode.ini') { return }\n";
	script += L"    $target = Join-Path $dest $rel\n";
	script += L"    $dir = Split-Path -Parent $target\n";
	script += L"    if (-not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Path $dir -Force | Out-Null }\n";
	script += L"    Copy-Item -LiteralPath $_.FullName -Destination $target -Force\n";
	script += L"  }\n";
	script += L"  Remove-Item -LiteralPath $ext -Recurse -Force -ErrorAction SilentlyContinue\n";
	script += L"  Remove-Item -LiteralPath $zip -Force -ErrorAction SilentlyContinue\n";
	script += L"  Start-Process -FilePath (Join-Path $dest 'NotaCode.exe') -WorkingDirectory $dest\n";
	script += L"} catch {\n";
	script += L"  $msg = $_.Exception.Message\n";
	script += L"  try { (New-Object -ComObject WScript.Shell).Popup(\"NotaCode update failed:`n$msg\", 0, 'NotaCode Update', 16) | Out-Null } catch {}\n";
	script += L"}\n";

	if (!WriteUtf8FileBom(scriptPath, script)) {
		ShowMessage(hwnd, UiText(L"Failed to write the update script.", L"写入更新脚本失败。"), MB_OK | MB_ICONERROR);
		return false;
	}

	WCHAR psExe[MAX_PATH];
	GetSystemDirectoryW(psExe, COUNTOF(psExe));
	PathAppendW(psExe, L"WindowsPowerShell\\v1.0\\powershell.exe");
	if (GetFileAttributesW(psExe) == INVALID_FILE_ATTRIBUTES) {
		lstrcpynW(psExe, L"powershell.exe", COUNTOF(psExe));
	}

	std::wstring cmdLine = L"\"";
	cmdLine += psExe;
	cmdLine += L"\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -WindowStyle Hidden -File \"";
	cmdLine += scriptPath;
	cmdLine += L"\"";

	STARTUPINFOW si;
	memset(&si, 0, sizeof(si));
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	PROCESS_INFORMATION pi;
	memset(&pi, 0, sizeof(pi));
	std::wstring mutableCmd = cmdLine;
	if (!CreateProcessW(nullptr, &mutableCmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
		ShowMessage(hwnd, UiText(L"Failed to start the updater (PowerShell).", L"无法启动更新程序（PowerShell）。"), MB_OK | MB_ICONERROR);
		return false;
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return true;
}

struct LatestRelease {
	std::wstring tag;
	std::wstring zipUrl;
};

// Query the latest release: GitHub API first (no rate limit issues for
// normal users), fall back to the releases.atom feed when the API is
// rate-limited or unreachable behind a shared proxy.
bool FetchLatestRelease(LatestRelease &out) noexcept {
	std::string body;
	if (HttpGetString(
			L"https://api.github.com/repos/peitianyu/NotaCode/releases/latest",
			L"User-Agent: NotaCode\r\nAccept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n",
			body)) {
		std::string tagJson = JsonStringField(body, "tag_name");
		if (!tagJson.empty()) {
			out.tag = Utf8ToWide(tagJson);
			std::wstring fallbackUrl;
			size_t scan = body.find("\"assets\"");
			while (scan != std::string::npos) {
				size_t next = 0;
				std::string url = JsonStringField(body, "browser_download_url", scan, &next);
				if (url.empty()) break;
				scan = next;
				if (url.size() >= 4 && url.compare(url.size() - 4, 4, ".zip") == 0) {
					std::wstring wide = Utf8ToWide(url);
					if (fallbackUrl.empty()) fallbackUrl = wide;
					if (wide.find(L"x64") != std::wstring::npos) { out.zipUrl = wide; break; }
				}
			}
			if (out.zipUrl.empty()) out.zipUrl = fallbackUrl;
			if (!out.zipUrl.empty()) return true;
		}
	}

	std::string atom;
	if (HttpGetString(
			L"https://github.com/peitianyu/NotaCode/releases.atom",
			L"User-Agent: NotaCode\r\nAccept: application/atom+xml\r\n",
			atom)) {
		size_t pos = atom.find("releases/tag/");
		if (pos != std::string::npos) {
			pos += strlen("releases/tag/");
			size_t end = atom.find('"', pos);
			if (end == std::string::npos || end > pos + 100) end = atom.find('<', pos);
			if (end != std::string::npos && end > pos) {
				std::wstring tag = Utf8ToWide(atom.substr(pos, end - pos));
				if (!tag.empty()) {
					out.tag = tag;
					out.zipUrl = L"https://github.com/peitianyu/NotaCode/releases/download/" + tag + L"/NotaCode-" + tag + L"-x64.zip";
					return true;
				}
			}
		}
	}
	return false;
}

} // namespace

void UpdateCheckForUpdates(HWND hwnd) noexcept {
	HCURSOR hOldCursor = SetCursor(LoadCursor(nullptr, IDC_WAIT));

	LatestRelease release;
	bool fetched = FetchLatestRelease(release);

	SetCursor(hOldCursor);
	if (!fetched) {
		ShowMessage(hwnd, UiText(
			L"Failed to check for updates.\nPlease check your network connection and try again.",
			L"检查更新失败，请检查网络连接后重试。"), MB_OK | MB_ICONERROR);
		return;
	}

	std::wstring latestTag = release.tag;
	std::wstring zipUrl = release.zipUrl;
	if (zipUrl.empty()) {
		ShowMessage(hwnd, UiText(
			L"No suitable update package was found in the latest release.",
			L"最新发布版本中没有找到可用的更新包。"), MB_OK | MB_ICONERROR);
		return;
	}

	int remoteVer[3] = { 0, 0, 0 };
	int localVer[3] = { VERSION_MINOR, VERSION_BUILD, VERSION_REV };
	ParseVersion(latestTag, remoteVer);
	if (CompareVersion(remoteVer, localVer) <= 0) {
		WCHAR msg[256];
		wsprintfW(msg, UiText(
			L"You are running the latest version (v%d.%d.%d).",
			L"当前已是最新版本（v%d.%d.%d）。"), VERSION_MINOR, VERSION_BUILD, VERSION_REV);
		ShowMessage(hwnd, msg, MB_OK | MB_ICONINFORMATION);
		return;
	}

	WCHAR prompt[512];
	wsprintfW(prompt, UiText(
		L"A new version %s is available (current v%d.%d.%d).\n\nDownload and install it now?\nNotaCode will restart automatically after the update.",
		L"发现新版本 %s（当前 v%d.%d.%d）。\n\n是否立即下载并安装？\n更新完成后 NotaCode 将自动重启。"),
		latestTag.c_str(), VERSION_MINOR, VERSION_BUILD, VERSION_REV);
	if (MessageBoxW(hwnd, prompt, UiText(L"NotaCode Update", L"NotaCode 检查更新"), MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND) != IDYES) {
		return;
	}

	WCHAR appExe[MAX_PATH];
	GetModuleFileNameW(nullptr, appExe, COUNTOF(appExe));
	WCHAR appDir[MAX_PATH];
	lstrcpynW(appDir, appExe, COUNTOF(appDir));
	PathRemoveFileSpecW(appDir);

	WCHAR tempDir[MAX_PATH];
	GetTempPathW(COUNTOF(tempDir), tempDir);
	WCHAR updateDir[MAX_PATH];
	PathCombineW(updateDir, tempDir, L"NotaCodeUpdate");
	CreateDirectoryW(updateDir, nullptr);
	WCHAR zipPath[MAX_PATH];
	PathCombineW(zipPath, updateDir, L"NotaCode-latest.zip");
	DeleteFileW(zipPath);

	SetCursor(LoadCursor(nullptr, IDC_WAIT));
	bool downloaded = HttpDownloadFile(zipUrl, zipPath);
	SetCursor(hOldCursor);
	if (!downloaded) {
		ShowMessage(hwnd, UiText(
			L"Failed to download the update package.",
			L"下载更新包失败。"), MB_OK | MB_ICONERROR);
		return;
	}

	if (!RunUpdateScript(hwnd, zipPath, appDir)) {
		return;
	}

	// close normally so settings and open files are saved
	PostMessageW(hwnd, WM_CLOSE, 0, 0);
}
