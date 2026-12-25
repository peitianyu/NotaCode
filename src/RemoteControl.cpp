// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// RemoteControl.cpp - LAN web remote control for the agent panel
//
//  - tiny HTTP/1.1 server (WinSock2, one thread per connection) serving a
//    mobile page + JSON API: /api/state (optionally ?imgs=1), /api/send,
//    /api/cancel, /api/new
//  - token auth: X-Token header or ?token= query; token persisted in
//    %LOCALAPPDATA%\NotaCode\remote.ini
//  - workspace identification: every state response and the dialog show the
//    current workspace name and path
//  - PC side dialog: start/stop the server, copy URL, regenerate token
//======================================================================
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef COUNTOF
#define COUNTOF(a) (sizeof(a) / sizeof((a)[0]))
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winuser.h>
#include <shlwapi.h>
#include <objbase.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "AgentPanel.h"
#include "Workspace.h"
#include "QrCode.h"
#include "NotaUtil.h"
#include "DarkMode.h"
#include "UiTheme.h"
#include "RemoteControl.h"

#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif

namespace {


//----------------------------------------------------------------------
// state shared with the HTTP threads
//----------------------------------------------------------------------

const int kDefaultPort = 8765;

HWND g_hwndMain = nullptr;
SOCKET g_listen = INVALID_SOCKET;
HANDLE g_thread = nullptr;
volatile LONG g_running = 0;
volatile LONG g_wsaStarted = 0;
int g_port = kDefaultPort;
std::wstring g_token;
std::string g_tokenAscii;	// UTF-8 copy for auth checks
SRWLOCK g_tokenLock = SRWLOCK_INIT;
std::wstring g_configPath;
std::wstring g_lanIp;
std::string g_htmlPage;

bool IsRunning() noexcept {
	return InterlockedCompareExchange(&g_running, 0, 0) != 0;
}

std::wstring ConfigFilePath() noexcept {
	return NotaLocalDataPath(L"remote.ini", false);
}

// 6 位数字密钥（100000-999999），方便在手机上输入
std::wstring GenerateToken() noexcept {
	unsigned value = 0;
	GUID guid = {};
	if (CoCreateGuid(&guid) == S_OK) {
		unsigned acc = guid.Data1;
		acc = acc * 131u + guid.Data2;
		acc = acc * 131u + guid.Data3;
		for (int i = 0; i < 8; ++i) acc = acc * 131u + guid.Data4[i];
		value = acc;
	} else {
		const unsigned long long t = static_cast<unsigned long long>(GetTickCount64());
		value = static_cast<unsigned>(t ^ (t >> 17) ^ GetCurrentProcessId());
	}
	WCHAR buf[16];
	swprintf_s(buf, COUNTOF(buf), L"%u", 100000u + value % 900000u);
	return buf;
}

bool IsValidToken(const std::wstring &token) noexcept {
	if (token.size() != 6) return false;
	for (WCHAR ch : token) {
		if (ch < L'0' || ch > L'9') return false;
	}
	return true;
}

void SaveConfig() noexcept {
	if (g_configPath.empty()) return;
	std::wstring token = RemoteControlGetToken();
	WritePrivateProfileStringW(L"remote", L"token", token.c_str(), g_configPath.c_str());
	WCHAR portBuf[16];
	swprintf_s(portBuf, COUNTOF(portBuf), L"%d", g_port);
	WritePrivateProfileStringW(L"remote", L"port", portBuf, g_configPath.c_str());
}

void LoadConfig() noexcept {
	if (g_configPath.empty()) return;
	WCHAR buf[256];
	buf[0] = L'\0';
	GetPrivateProfileStringW(L"remote", L"token", L"", buf, COUNTOF(buf), g_configPath.c_str());
	std::wstring token = buf;
	if (!IsValidToken(token)) {
		token = GenerateToken();	// 旧的 32 位十六进制密钥迁移为 6 位数字
	}
	{
		AcquireSRWLockExclusive(&g_tokenLock);
		g_token = token;
		g_tokenAscii = WideToUtf8(token);
		ReleaseSRWLockExclusive(&g_tokenLock);
	}
	const int port = GetPrivateProfileIntW(L"remote", L"port", kDefaultPort, g_configPath.c_str());
	g_port = (port >= 1024 && port <= 65535) ? port : kDefaultPort;
	SaveConfig();
}

const std::wstring &LanIp() noexcept {
	if (!g_lanIp.empty()) return g_lanIp;
	g_lanIp = L"127.0.0.1";
	char host[256];
	if (gethostname(host, sizeof(host)) != 0) return g_lanIp;
	addrinfo hints = {};
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	addrinfo *res = nullptr;
	if (getaddrinfo(host, nullptr, &hints, &res) != 0 || res == nullptr) return g_lanIp;
	std::wstring first;
	std::wstring priv;
	for (addrinfo *ai = res; ai != nullptr; ai = ai->ai_next) {
		const sockaddr_in *sin = reinterpret_cast<const sockaddr_in *>(ai->ai_addr);
		const unsigned char *b = reinterpret_cast<const unsigned char *>(&sin->sin_addr.s_addr);
		if (b[0] == 127) continue;
		WCHAR cand[32];
		swprintf_s(cand, COUNTOF(cand), L"%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
		if (first.empty()) first = cand;
		if (b[0] == 192 && b[1] == 168) { priv = cand; break; }
		if (b[0] == 10) { priv = cand; break; }
		if (b[0] == 172 && b[1] >= 16 && b[1] <= 31) { priv = cand; break; }
	}
	freeaddrinfo(res);
	if (!priv.empty()) g_lanIp = priv;
	else if (!first.empty()) g_lanIp = first;
	return g_lanIp;
}

std::wstring WorkspaceText() noexcept {
	LPCWSTR folder = WorkspaceGetFolder();
	if (folder != nullptr && *folder != L'\0') return folder;
	return std::wstring();
}

//----------------------------------------------------------------------
// HTTP server
//----------------------------------------------------------------------

void SendAll(SOCKET s, const char *data, size_t len) noexcept {
	size_t sent = 0;
	while (sent < len) {
		const int n = send(s, data + sent, static_cast<int>(len - sent), 0);
		if (n <= 0) break;
		sent += static_cast<size_t>(n);
	}
}

void SendResponse(SOCKET s, int status, const char *statusText, const char *contentType,
	const std::string &body) noexcept {
	char head[512];
	const int headLen = _snprintf(head, sizeof(head) - 1,
		"HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
		"Cache-Control: no-store\r\nConnection: close\r\n\r\n",
		status, statusText, contentType, body.size());
	if (headLen <= 0) return;
	SendAll(s, head, static_cast<size_t>(headLen));
	SendAll(s, body.data(), body.size());
}

void SendJson(SOCKET s, int status, const char *statusText, bool ok, const std::string &error = std::string()) noexcept {
	std::string body = std::string("{\"ok\":") + (ok ? "true" : "false");
	if (!ok && !error.empty()) {
		body += ",\"error\":\"";
		for (char ch : error) {
			if (ch == '"' || ch == '\\') body.push_back('\\');
			if (static_cast<unsigned char>(ch) >= 0x20) body.push_back(ch);
		}
		body += "\"";
	}
	body += "}";
	SendResponse(s, status, statusText, "application/json; charset=utf-8", body);
}

// Dispatches a request to the chat panel on the UI thread.
int SendAgentRequest(int type, const std::string &input, std::string *output) noexcept {
	HWND h = AgentPanelGetHwnd();
	if (h == nullptr || !IsWindow(h)) return -2;
	AgentRemoteRequest req;
	req.type = type;
	req.input = input;
	DWORD_PTR result = 0;
	if (SendMessageTimeoutW(h, WM_AGENT_REMOTE, 0, reinterpret_cast<LPARAM>(&req),
		SMTO_ABORTIFHUNG, 15000, &result) == 0) {
		return -3;
	}
	if (output != nullptr) *output = std::move(req.output);
	return req.result;
}

bool TokenMatches(const std::string &provided) noexcept {
	if (provided.empty()) return false;
	AcquireSRWLockShared(&g_tokenLock);
	const bool same = provided == g_tokenAscii;
	ReleaseSRWLockShared(&g_tokenLock);
	return same;
}

std::string QueryParam(const std::string &query, const char *name) noexcept {
	const size_t nameLen = strlen(name);
	size_t start = 0;
	while (start <= query.size()) {
		size_t end = query.find('&', start);
		if (end == std::string::npos) end = query.size();
		if (end - start > nameLen && query.compare(start, nameLen, name) == 0 && query[start + nameLen] == '=') {
			return query.substr(start + nameLen + 1, end - start - nameLen - 1);
		}
		if (end == query.size()) break;
		start = end + 1;
	}
	return std::string();
}

void HandleConnection(SOCKET s) noexcept {
	DWORD timeout = 8000;
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));

	std::string data;
	char buf[4096];
	size_t headerEnd = std::string::npos;
	while (data.size() < (128u << 10)) {
		const int n = recv(s, buf, sizeof(buf), 0);
		if (n <= 0) break;
		data.append(buf, static_cast<size_t>(n));
		headerEnd = data.find("\r\n\r\n");
		if (headerEnd != std::string::npos) break;
	}
	if (headerEnd == std::string::npos) {
		closesocket(s);
		return;
	}
	const size_t bodyStart = headerEnd + 4;

	// request line
	size_t lineEnd = data.find("\r\n");
	if (lineEnd == std::string::npos) lineEnd = headerEnd;
	const std::string requestLine = data.substr(0, lineEnd);
	const size_t sp1 = requestLine.find(' ');
	const size_t sp2 = (sp1 == std::string::npos) ? std::string::npos : requestLine.find(' ', sp1 + 1);
	if (sp1 == std::string::npos || sp2 == std::string::npos) {
		SendJson(s, 400, "Bad Request", false, "bad request");
		closesocket(s);
		return;
	}
	const std::string method = requestLine.substr(0, sp1);
	const std::string target = requestLine.substr(sp1 + 1, sp2 - sp1 - 1);
	std::string path = target;
	std::string query;
	const size_t qm = target.find('?');
	if (qm != std::string::npos) {
		path = target.substr(0, qm);
		query = target.substr(qm + 1);
	}

	// headers
	std::string headerToken;
	size_t contentLen = 0;
	{
		size_t pos = lineEnd + 2;
		while (pos < headerEnd) {
			size_t eol = data.find("\r\n", pos);
			if (eol == std::string::npos || eol > headerEnd) eol = headerEnd;
			const std::string line = data.substr(pos, eol - pos);
			const size_t colon = line.find(':');
			if (colon != std::string::npos) {
				std::string name = line.substr(0, colon);
				for (char &ch : name) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
				std::string value = line.substr(colon + 1);
				while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.erase(0, 1);
				while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) value.pop_back();
				if (name == "x-token") headerToken = value;
				else if (name == "content-length") contentLen = static_cast<size_t>(strtoul(value.c_str(), nullptr, 10));
			}
			if (eol == headerEnd) break;
			pos = eol + 2;
		}
	}
	if (contentLen > (2u << 20)) contentLen = 2u << 20;
	while (data.size() < bodyStart + contentLen) {
		const int n = recv(s, buf, sizeof(buf), 0);
		if (n <= 0) break;
		data.append(buf, static_cast<size_t>(n));
	}
	const std::string body = data.substr(bodyStart, std::min(contentLen, data.size() - bodyStart));

	// static page (no auth needed: it only contains UI code; data APIs check the token)
	if (method == "GET" && (path == "/" || path == "/index.html")) {
		SendResponse(s, 200, "OK", "text/html; charset=utf-8", g_htmlPage);
		closesocket(s);
		return;
	}
	if (path.rfind("/api/", 0) != 0) {
		SendJson(s, 404, "Not Found", false, "not found");
		closesocket(s);
		return;
	}
	// auth: X-Token header or ?token= query
	std::string token = headerToken.empty() ? QueryParam(query, "token") : headerToken;
	if (!TokenMatches(token)) {
		SendJson(s, 401, "Unauthorized", false, "unauthorized");
		closesocket(s);
		return;
	}

	if (path == "/api/state" && method == "GET") {
		const bool withImgs = QueryParam(query, "imgs") == "1";
		std::string state;
		const int rc = SendAgentRequest(withImgs ? 5 : 1, std::string(), &state);
		if (rc != 0) {
			SendJson(s, 503, "Service Unavailable", false, "agent unavailable");
		} else {
			SendResponse(s, 200, "OK", "application/json; charset=utf-8", state);
		}
	} else if (path == "/api/send" && method == "POST") {
		if (body.empty()) {
			SendJson(s, 400, "Bad Request", false, "empty message");
		} else {
			const int rc = SendAgentRequest(2, body, nullptr);
			if (rc == 0) SendJson(s, 200, "OK", true);
			else SendJson(s, 409, "Conflict", false, "send failed");
		}
	} else if (path == "/api/cancel" && method == "POST") {
		const int rc = SendAgentRequest(3, std::string(), nullptr);
		SendJson(s, 200, "OK", rc == 0, rc == 0 ? std::string() : "not running");
	} else if (path == "/api/new" && method == "POST") {
		const int rc = SendAgentRequest(4, std::string(), nullptr);
		SendJson(s, 200, "OK", rc == 0, rc == 0 ? std::string() : "failed");
	} else if (path == "/api/select" && method == "POST") {
		const int rc = SendAgentRequest(6, body, nullptr);
		SendJson(s, 200, "OK", rc == 0, rc == 0 ? std::string() : "select failed");
	} else if (path == "/api/open" && method == "POST") {
		const int rc = SendAgentRequest(7, body, nullptr);
		SendJson(s, 200, "OK", rc == 0, rc == 0 ? std::string() : "open failed");
	} else {
		SendJson(s, 404, "Not Found", false, "not found");
	}
	closesocket(s);
}

struct ConnCtx {
	SOCKET s;
};

DWORD WINAPI ConnThread(LPVOID arg) {
	ConnCtx *ctx = static_cast<ConnCtx *>(arg);
	const SOCKET s = ctx->s;
	delete ctx;
	HandleConnection(s);
	return 0;
}

DWORD WINAPI AcceptThread(LPVOID) {
	while (IsRunning()) {
		fd_set set;
		FD_ZERO(&set);
		FD_SET(g_listen, &set);
		timeval tv;
		tv.tv_sec = 0;
		tv.tv_usec = 200000;
		const int sel = select(0, &set, nullptr, nullptr, &tv);
		if (sel <= 0) continue;
		if (!FD_ISSET(g_listen, &set)) continue;
		const SOCKET c = accept(g_listen, nullptr, nullptr);
		if (c == INVALID_SOCKET) continue;
		ConnCtx *ctx = new ConnCtx{ c };
		HANDLE h = CreateThread(nullptr, 0, ConnThread, ctx, 0, nullptr);
		if (h != nullptr) CloseHandle(h);
		else {
			delete ctx;
			closesocket(c);
		}
	}
	return 0;
}

//----------------------------------------------------------------------
// PC-side dialog
//----------------------------------------------------------------------

struct DlgTpl {
	std::vector<BYTE> buf;

	void align4() {
		while (buf.size() % 4 != 0) buf.push_back(0);
	}
	void put16(WORD v) {
		buf.push_back(static_cast<BYTE>(v & 0xFF));
		buf.push_back(static_cast<BYTE>(v >> 8));
	}
	void put32(DWORD v) {
		put16(static_cast<WORD>(v & 0xFFFF));
		put16(static_cast<WORD>(v >> 16));
	}
	void putStr(const WCHAR *s) {
		if (s == nullptr) s = L"";
		do {
			put16(static_cast<WORD>(*s));
		} while (*s++ != L'\0');
	}
	void begin(DWORD style, DWORD exStyle, short x, short y, short cx, short cy, const WCHAR *title) {
		buf.clear();
		put32(style);
		put32(exStyle);
		put16(0);
		put16(static_cast<WORD>(x));
		put16(static_cast<WORD>(y));
		put16(static_cast<WORD>(cx));
		put16(static_cast<WORD>(cy));
		put16(0);
		put16(0);
		putStr(title);
	}
	void ctrl(DWORD style, short x, short y, short cx, short cy, WORD id, WORD classAtom, const WCHAR *text) {
		align4();
		put32(style);
		put32(0);
		put16(static_cast<WORD>(x));
		put16(static_cast<WORD>(y));
		put16(static_cast<WORD>(cx));
		put16(static_cast<WORD>(cy));
		put16(id);
		put16(0xFFFF);
		put16(classAtom);
		putStr(text);
		put16(0);
		const WORD cdit = static_cast<WORD>(buf[8] | (buf[9] << 8));
		buf[8] = static_cast<BYTE>((cdit + 1) & 0xFF);
		buf[9] = static_cast<BYTE>(((cdit + 1) >> 8) & 0xFF);
	}
};

const WORD kAtomButton = 0x0080;
const WORD kAtomEdit = 0x0081;
const WORD kAtomStatic = 0x0082;

enum {
	IDC_RC_WORKSPACE = 101,
	IDC_RC_STATE = 102,
	IDC_RC_URL = 103,
	IDC_RC_TOKEN = 104,
	IDC_RC_TOGGLE = 105,
	IDC_RC_COPY = 106,
	IDC_RC_RESET = 107,
	IDC_RC_URL_LABEL = 108,
	IDC_RC_TOKEN_LABEL = 109,
	IDC_RC_QR = 110,
	IDC_RC_QR_HINT = 111,
	IDC_RC_HINT = 112,
};

HBITMAP g_qrBitmap = nullptr;
int g_qrScale = 6;
int g_qrPx = 246;


//----------------------------------------------------------------------
// QR code display in the dialog
//----------------------------------------------------------------------

int QrModuleScale() noexcept {
	HDC dc = GetDC(nullptr);
	const int dpi = dc != nullptr ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
	if (dc != nullptr) ReleaseDC(nullptr, dc);
	int scale = MulDiv(6, dpi, 96);
	if (scale < 4) scale = 4;
	if (scale > 10) scale = 10;
	return scale;
}

HBITMAP QrBitmapFromUrl(const std::wstring &url, int scale) noexcept {
	std::vector<unsigned char> modules;
	int qrSize = 0;
	if (!QrCodeEncodeText(WideToUtf8(url), modules, qrSize)) return nullptr;
	const int quiet = 4;
	const int modulesAcross = qrSize + quiet * 2;
	const int px = modulesAcross * scale;
	BITMAPINFO bmi;
	memset(&bmi, 0, sizeof(bmi));
	bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bmi.bmiHeader.biWidth = px;
	bmi.bmiHeader.biHeight = -px;
	bmi.bmiHeader.biPlanes = 1;
	bmi.bmiHeader.biBitCount = 32;
	bmi.bmiHeader.biCompression = BI_RGB;
	void *bits = nullptr;
	HDC dc = GetDC(nullptr);
	HBITMAP hbm = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
	if (dc != nullptr) ReleaseDC(nullptr, dc);
	if (hbm == nullptr || bits == nullptr) {
		if (hbm != nullptr) DeleteObject(hbm);
		return nullptr;
	}
	unsigned int *pixels = static_cast<unsigned int *>(bits);
	for (int y = 0; y < px; ++y) {
		const int my = y / scale - quiet;
		for (int x = 0; x < px; ++x) {
			const int mx = x / scale - quiet;
			bool dark = false;
			if (mx >= 0 && mx < qrSize && my >= 0 && my < qrSize) {
				dark = modules[static_cast<size_t>(my * qrSize + mx)] != 0;
			}
			pixels[y * px + x] = dark ? 0x00000000u : 0x00FFFFFFu;
		}
	}
	return hbm;
}

void RefreshRemoteQr(HWND dlg) noexcept {
	HBITMAP next = nullptr;
	if (RemoteControlIsRunning()) {
		next = QrBitmapFromUrl(RemoteControlBuildUrl(), g_qrScale);
	}
	HWND qr = GetDlgItem(dlg, IDC_RC_QR);
	if (qr != nullptr) {
		SendMessageW(qr, STM_SETIMAGE, IMAGE_BITMAP, reinterpret_cast<LPARAM>(next));
		ShowWindow(qr, next != nullptr ? SW_SHOWNA : SW_HIDE);
	}
	if (g_qrBitmap != nullptr) DeleteObject(g_qrBitmap);
	g_qrBitmap = next;
	HWND hint = GetDlgItem(dlg, IDC_RC_QR_HINT);
	if (hint != nullptr) {
		ShowWindow(hint, next == nullptr ? SW_SHOWNA : SW_HIDE);
	}
}

void LayoutRemoteQr(HWND dlg) noexcept {
	g_qrScale = QrModuleScale();
	g_qrPx = (33 + 8) * g_qrScale;
	RECT urlRc = { 0, 0, 0, 0 };
	HWND url = GetDlgItem(dlg, IDC_RC_URL);
	if (url != nullptr) GetWindowRect(url, &urlRc);
	POINT pts[2] = { { urlRc.left, urlRc.top }, { urlRc.right, urlRc.bottom } };
	MapWindowPoints(nullptr, dlg, pts, 2);
	RECT cr;
	GetClientRect(dlg, &cr);
	const int margin = std::max(10, g_qrScale * 2);
	const int gap = std::max(12, g_qrScale * 2);
	const int left = pts[1].x + gap;
	const int needW = left + g_qrPx + margin;
	const int needH = g_qrPx + margin * 2;
	if (needW > cr.right || needH > cr.bottom) {
		RECT wr;
		GetWindowRect(dlg, &wr);
		const int addW = std::max(0, needW - static_cast<int>(cr.right));
		const int addH = std::max(0, needH - static_cast<int>(cr.bottom));
		SetWindowPos(dlg, nullptr, 0, 0, (wr.right - wr.left) + addW, (wr.bottom - wr.top) + addH,
			SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
		GetClientRect(dlg, &cr);
	}
	const int top = std::max(margin, (static_cast<int>(cr.bottom) - g_qrPx) / 2);
	HWND qr = GetDlgItem(dlg, IDC_RC_QR);
	if (qr != nullptr) {
		SetWindowPos(qr, nullptr, left, top, g_qrPx, g_qrPx, SWP_NOZORDER | SWP_NOACTIVATE);
	}
	HWND hint = GetDlgItem(dlg, IDC_RC_QR_HINT);
	if (hint != nullptr) {
		SetWindowPos(hint, nullptr, left, top + (g_qrPx - 36) / 2, g_qrPx, 36, SWP_NOZORDER | SWP_NOACTIVATE);
	}
}

HBRUSH RemoteDialogBrush() noexcept {
	static HBRUSH s_brush = nullptr;
	static COLORREF s_color = CLR_INVALID;
	const COLORREF bg = UiTheme_Colors().window;
	if (s_brush == nullptr || s_color != bg) {
		if (s_brush != nullptr) DeleteObject(s_brush);
		s_brush = CreateSolidBrush(bg);
		s_color = bg;
	}
	return s_brush;
}

void ApplyRemoteFonts(HWND dlg) noexcept {
	HFONT body = UiTheme_Font(UiFont_Body);
	HFONT smallFont = UiTheme_Font(UiFont_Small);
	HFONT stateFont = UiTheme_Font(UiFont_SmallBold);
	auto setFont = [dlg](int id, HFONT font) {
		HWND ctrl = GetDlgItem(dlg, id);
		if (ctrl != nullptr && font != nullptr) {
			SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
		}
	};
	setFont(IDC_RC_WORKSPACE, body);
	setFont(IDC_RC_STATE, stateFont);
	setFont(IDC_RC_URL_LABEL, smallFont);
	setFont(IDC_RC_URL, body);
	setFont(IDC_RC_TOKEN_LABEL, smallFont);
	setFont(IDC_RC_TOKEN, body);
	setFont(IDC_RC_HINT, smallFont);
	setFont(IDC_RC_TOGGLE, smallFont);
	setFont(IDC_RC_COPY, smallFont);
	setFont(IDC_RC_RESET, smallFont);
	setFont(IDCANCEL, smallFont);
	setFont(IDC_RC_QR_HINT, smallFont);
}

void UpdateRemoteDialog(HWND dlg) noexcept {
	std::wstring ws = WorkspaceText();
	if (ws.empty()) ws = U(L"(no workspace opened)", L"（未打开工作区）");
	std::wstring wsLine = U(L"Workspace: ", L"工作区：") + ws;
	SetDlgItemTextW(dlg, IDC_RC_WORKSPACE, wsLine.c_str());
	const bool running = RemoteControlIsRunning();
	const std::wstring stateText = running ? U(L"Status: running", L"状态：已启动")
		: U(L"Status: stopped", L"状态：已停止");
	SetDlgItemTextW(dlg, IDC_RC_STATE, stateText.c_str());
	if (running) {
		SetDlgItemTextW(dlg, IDC_RC_URL, RemoteControlBuildUrl().c_str());
	} else {
		const std::wstring stopped = U(L"(service stopped)", L"（服务未启动）");
		SetDlgItemTextW(dlg, IDC_RC_URL, stopped.c_str());
	}
	SetDlgItemTextW(dlg, IDC_RC_TOKEN, RemoteControlGetToken().c_str());
	const std::wstring toggleText = running ? U(L"Stop service", L"停止服务")
		: U(L"Start service", L"启动服务");
	SetDlgItemTextW(dlg, IDC_RC_TOGGLE, toggleText.c_str());
	EnableWindow(GetDlgItem(dlg, IDC_RC_COPY), running ? TRUE : FALSE);
	RefreshRemoteQr(dlg);
}

INT_PTR CALLBACK RemoteDlgProc(HWND dlg, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	(void)lParam;
	switch (umsg) {
	case WM_INITDIALOG:
		DarkMode_InitDialog(dlg);
		ApplyRemoteFonts(dlg);
		LayoutRemoteQr(dlg);
		UpdateRemoteDialog(dlg);
		return TRUE;
	case WM_CTLCOLORSTATIC: {
		HWND ctrl = reinterpret_cast<HWND>(lParam);
		const int id = GetDlgCtrlID(ctrl);
		if (id == IDC_RC_STATE || id == IDC_RC_HINT) {
			HDC dc = reinterpret_cast<HDC>(wParam);
			const UiColors &c = UiTheme_Colors();
			COLORREF fg = c.textMuted;
			if (id == IDC_RC_STATE && RemoteControlIsRunning()) fg = c.ok;
			SetTextColor(dc, fg);
			SetBkColor(dc, c.window);
			return reinterpret_cast<INT_PTR>(RemoteDialogBrush());
		}
		break;
	}
	case WM_COMMAND: {
		const int id = LOWORD(wParam);
		if (id == IDC_RC_TOGGLE) {
			if (RemoteControlIsRunning()) {
				RemoteControlStop();
			} else {
				std::wstring err;
				if (!RemoteControlStart(&err) && !err.empty()) {
					const std::wstring title = U(L"Remote control", L"远程控制");
					MessageBoxW(dlg, err.c_str(), title.c_str(), MB_OK | MB_ICONWARNING);
				}
			}
			UpdateRemoteDialog(dlg);
			return TRUE;
		}
		if (id == IDC_RC_COPY) {
			SetClipboardText(dlg, RemoteControlBuildUrl());
			return TRUE;
		}
		if (id == IDC_RC_RESET) {
			RemoteControlRegenerateToken();
			UpdateRemoteDialog(dlg);
			return TRUE;
		}
		if (id == IDCANCEL || id == IDOK) {
			EndDialog(dlg, id);
			return TRUE;
		}
		break;
	}
	case WM_CLOSE:
		EndDialog(dlg, IDCANCEL);
		return TRUE;
	case WM_DESTROY:
		if (g_qrBitmap != nullptr) {
			DeleteObject(g_qrBitmap);
			g_qrBitmap = nullptr;
		}
		return TRUE;
	default:
		break;
	}
	return FALSE;
}

// u8 literal: always UTF-8 bytes regardless of the compiler's execution charset
const char8_t kPage[] = u8R"HTML(<!doctype html>
<html lang="zh-CN"><head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1">
<title>NotaCode Agent</title>
<style>
:root{color-scheme:dark;--bg:#121314;--bar:#191a1b;--card:#202122;--card2:#181a1c;--line:#242526;--line2:#2f3236;--text:#c9d1d9;--muted:#8b949e;--dim:#6e7681;--accent:#569cd6;--accent-fg:#0b1220;--ok:#3fb950;--user:#2b5c88;--user-fg:#f2f8ff}
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}
html,body{margin:0;height:100%}
body{font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,"PingFang SC","Microsoft YaHei",sans-serif;background:var(--bg);color:var(--text);display:flex;flex-direction:column;height:100dvh;overflow:hidden;font-size:14px;-webkit-font-smoothing:antialiased}
header{background:var(--bar);border-bottom:1px solid var(--line);padding:10px 12px;display:flex;flex-direction:column;gap:7px;flex:none}
header .ws{font-size:15px;font-weight:600;color:var(--text);white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
header .convs{display:flex;flex-wrap:wrap;gap:6px}
header .convs button{flex:0 1 auto;max-width:100%;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;background:var(--card);color:var(--text);border:1px solid var(--line2);border-radius:8px;padding:7px 11px;font-size:13px;font-weight:400;text-align:left;min-height:36px;transition:background .15s,border-color .15s,color .15s}
header .convs button:active{background:var(--card2)}
header .convs button.on{background:var(--accent);border-color:var(--accent);color:var(--accent-fg);font-weight:600}
header select{max-width:100%;background:var(--bg);color:var(--muted);border:1px solid var(--line2);border-radius:8px;padding:8px 10px;font-size:13px;min-height:36px;outline:none}
header select:focus{border-color:var(--accent)}
header .meta{color:var(--muted);font-size:12px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
#log{flex:1;overflow-y:auto;padding:12px;display:flex;flex-direction:column;gap:10px;scrollbar-width:thin;scrollbar-color:var(--line2) transparent}
#log::-webkit-scrollbar,.tool .out::-webkit-scrollbar,pre::-webkit-scrollbar,details.reason .reasonbody::-webkit-scrollbar{width:6px;height:6px}
#log::-webkit-scrollbar-thumb,.tool .out::-webkit-scrollbar-thumb,pre::-webkit-scrollbar-thumb,details.reason .reasonbody::-webkit-scrollbar-thumb{background:var(--line2);border-radius:3px}
.msg{max-width:92%;padding:9px 12px;border-radius:12px;font-size:14px;line-height:1.55;word-break:break-word;white-space:pre-wrap;overflow-wrap:anywhere}
.user{align-self:flex-end;background:var(--user);color:var(--user-fg);border-bottom-right-radius:4px}
.assistant{align-self:flex-start;background:var(--card);color:var(--text);border:1px solid var(--line);border-bottom-left-radius:4px}
.note,.done{align-self:center;background:transparent;color:var(--muted);font-size:12px;padding:2px 6px}
.error{align-self:flex-start;background:rgba(255,123,114,.14);border:1px solid rgba(255,123,114,.35);color:#ffb4ae;font-size:13px}
.tool{align-self:flex-start;background:var(--card2);border:1px solid var(--line);color:var(--muted);font-size:12px;padding:8px 10px;border-radius:10px;max-width:92%}
.tool .name{color:var(--text);font-weight:600}
.tool .st{color:var(--ok);margin-left:6px}
.tool.running .st{color:var(--accent)}
.tool .out{margin:7px 0 0;padding:8px;white-space:pre-wrap;font-family:ui-monospace,"Cascadia Mono",Consolas,monospace;font-size:11.5px;line-height:1.5;color:#aeb6bf;background:var(--bg);border:1px solid var(--line);border-radius:7px;max-height:220px;overflow:auto}
details.reason{align-self:flex-start;max-width:92%;font-size:12px;color:var(--muted)}
details.reason summary{cursor:pointer;user-select:none;outline:none;list-style:none;padding:4px 6px;color:var(--muted);border-radius:6px}
details.reason summary:active{background:var(--card)}
details.reason summary::-webkit-details-marker{display:none}
details.reason summary:before{content:"▸ ";color:var(--dim)}
details.reason[open] summary:before{content:"▾ "}
details.reason .reasonbody{margin:4px 0 0 8px;padding:8px 10px;border-left:2px solid var(--line2);background:var(--card2);border-radius:0 8px 8px 0;white-space:pre-wrap;font-size:12px;line-height:1.5;color:var(--muted);max-height:260px;overflow:auto}
.imgs{display:flex;flex-wrap:wrap;gap:6px;margin-top:6px}
.imgs img{max-width:100%;max-height:180px;border-radius:8px;border:1px solid var(--line2);background:#000}
code{font-family:ui-monospace,"Cascadia Mono",Consolas,monospace;background:var(--line);padding:1px 4px;border-radius:4px;font-size:.92em}
pre{font-family:ui-monospace,"Cascadia Mono",Consolas,monospace;background:var(--bg);border:1px solid var(--line);padding:10px;border-radius:8px;overflow:auto;font-size:12px;line-height:1.5;white-space:pre}
footer{flex:none;background:var(--bar);border-top:1px solid var(--line);padding:10px 12px calc(10px + env(safe-area-inset-bottom,0px));display:flex;flex-direction:column;gap:8px}
textarea{width:100%;resize:none;border-radius:10px;border:1px solid var(--line2);background:var(--bg);color:var(--text);font-size:15px;line-height:1.45;padding:10px 12px;min-height:44px;max-height:120px;font-family:inherit;outline:none;transition:border-color .15s,box-shadow .15s}
textarea::placeholder{color:var(--dim)}
textarea:focus{border-color:var(--accent);box-shadow:0 0 0 3px rgba(86,156,214,.22)}
.row{display:flex;gap:8px}
button{flex:1;border:1px solid var(--line2);border-radius:10px;padding:10px 12px;font-size:14px;font-weight:600;background:var(--card);color:var(--text);min-height:44px;transition:background .12s,transform .08s,border-color .12s}
button:active{transform:translateY(1px);background:var(--card2)}
button.primary{background:var(--accent);border-color:var(--accent);color:var(--accent-fg)}
button.primary:active{background:var(--accent);filter:brightness(.95)}
button:disabled{opacity:.45}
.hidden{display:none}
</style></head>
<body>
<header>
<div class="ws" id="ws">连接中…</div>
<div class="convs" id="conv" title="聊天窗口"></div>
<select id="hist" title="打开历史会话"></select>
<div class="meta" id="meta"></div>
</header>
<div id="log"></div>
<footer>
<textarea id="input" rows="1" placeholder="输入消息…"></textarea>
<div class="row">
<button id="send" class="primary">发送</button>
<button id="stop" class="hidden">停止</button>
<button id="new">新会话</button>
</div>
</footer>
<script>
const qs=new URLSearchParams(location.search);
let token=qs.get('token')||localStorage.getItem('nc_token')||'';
if(qs.get('token'))localStorage.setItem('nc_token',token);
let lastState=null,cachedEntries=[],lastSig=-1,lastCount=-1,pendingFull=false,lastLogHtml='',logConv=null,switchNote='';
const expandedReasons=new Set();
const logEl=document.getElementById('log'),wsEl=document.getElementById('ws'),metaEl=document.getElementById('meta'),convEl=document.getElementById('conv');
let convSig='',convPending=null,convPendingAt=0;let stateSeq=0,stateApplied=0,stateEpoch=0;function staleState(){stateEpoch++;stateApplied=stateSeq;}
function renderConversations(st){const list=st.conversations||[];const active=String(st.activeConv!=null?st.activeConv:0);const sig=list.map(c=>c.id).join(',');if(sig!==convSig){convSig=sig;convEl.innerHTML='';for(const c of list){const b=document.createElement('button');b.type='button';b.value=String(c.id);b.onclick=()=>pickConversation(b.value);convEl.appendChild(b);}convEl.style.display=list.length?'flex':'none';}if(convPending!==null&&(convPending===active||Date.now()-convPendingAt>6000))convPending=null;const cur=(convPending!==null)?convPending:active;for(let i=0;i<list.length;i++){const c=list[i],b=convEl.children[i];if(!b)continue;const text='#'+(c.id+1)+' '+(c.title||'新会话')+(c.busy?' · 运行中':'');if(b.textContent!==text)b.textContent=text;b.classList.toggle('on',String(c.id)===cur);}}
async function pickConversation(target){target=String(target);convPending=target;convPendingAt=Date.now();if(lastState)renderConversations(lastState);try{const r=await api('/api/select',{method:'POST',body:target});if(!r||r.ok===false){convPending=null;alert('切换聊天窗口失败');}else{lastSig=-1;lastCount=-1;cachedEntries=[];expandedReasons.clear();}staleState();if(lastState)renderConversations(lastState);setTimeout(poll,120);}catch(e){convPending=null;if(lastState)renderConversations(lastState);}}
const histEl=document.getElementById('hist');let histSig='';
function renderHistory(st){const list=st.history||[];const sig=list.map(h=>h.path).join('\n');if(sig!==histSig){histSig=sig;histEl.innerHTML='';if(list.length){const ph=document.createElement('option');ph.value='';ph.textContent='历史会话 ('+list.length+')…';histEl.appendChild(ph);for(const h of list){const op=document.createElement('option');op.value=h.path;op.textContent=(h.date?h.date+' ':'')+(h.title||'历史会话');histEl.appendChild(op);}}histEl.style.display=list.length?'':'none';}}
async function openHistory(path){try{const r=await api('/api/open',{method:'POST',body:path});if(!r||r.ok===false){alert('打开历史会话失败');}else{lastSig=-1;lastCount=-1;cachedEntries=[];expandedReasons.clear();}staleState();setTimeout(poll,120);}catch(e){}}
histEl.onchange=()=>{const v=histEl.value;histEl.value='';if(v)openHistory(v);};
const inputEl=document.getElementById('input'),sendBtn=document.getElementById('send'),stopBtn=document.getElementById('stop'),newBtn=document.getElementById('new');
function esc(s){return(s||'').replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));}
function md(s){s=esc(s||'');s=s.replace(/```[^\n]*\n([\s\S]*?)```/g,(m,code)=>'<pre>'+code+'</pre>');s=s.replace(/`([^`\n]+)`/g,'<code>$1</code>');s=s.replace(/\*\*([^*\n]+)\*\*/g,'<b>$1</b>');return s;}
function needToken(){token=prompt('请输入电脑端显示的密钥：')||'';if(token)localStorage.setItem('nc_token',token);}
async function api(path,opts){opts=opts||{};opts.headers=Object.assign({'X-Token':token},opts.headers||{});const r=await fetch(path,opts);if(r.status===401){needToken();throw new Error('unauthorized');}return await r.json();}
function requestFull(ep){if(pendingFull)return;pendingFull=true;fetch('/api/state?imgs=1',{headers:{'X-Token':token}}).then(r=>r.ok?r.json():null).then(st=>{if(st&&ep===stateEpoch){lastState=st;cachedEntries=st.entries||[];lastSig=st.imgSig;lastCount=cachedEntries.length;render();}}).catch(()=>{}).finally(()=>{pendingFull=false;});}
function eachImageHTML(imgs){if(!imgs||!imgs.length)return'';let h='<div class="imgs">';for(const src of imgs){if(src)h+='<img src="'+esc(src)+'">';}h+='</div>';return h;}
function render(){if(!lastState)return;const st=lastState;
wsEl.textContent='工作区：'+(st.workspaceName||'(未打开)')+(st.workspace?'  ·  '+st.workspace:'');
document.title=(st.workspaceName||'NotaCode')+' · NotaCode Agent';
renderConversations(st);renderHistory(st);
const parts=[];if(st.provider||st.model)parts.push((st.provider||'')+' · '+(st.model||''));parts.push(st.busy?(st.status||'运行中…'):'空闲');
metaEl.textContent=parts.join('  |  ');
let html='';try{html=entriesHtml(st);}catch(err){html='<div class="msg error">消息渲染失败：'+esc(String((err&&err.message)||err))+'</div>';}
if(logConv!==null&&logConv!==st.activeConv){const mc=(st.conversations||[]).find(x=>x.id===st.activeConv);switchNote='<div class="msg note">已切换到 #'+((Number(st.activeConv)||0)+1)+(mc&&mc.title?' '+esc(mc.title):'')+'</div>';}
logConv=st.activeConv;
const stick=logEl.scrollTop+logEl.clientHeight>=logEl.scrollHeight-60;
const body=switchNote+(html||'<div class="msg note">暂无消息</div>');if(body!==lastLogHtml){lastLogHtml=body;logEl.innerHTML=body;
logEl.querySelectorAll('details.reason').forEach(d=>{const i=d.dataset.i;d.open=expandedReasons.has(i);d.addEventListener('toggle',()=>{if(d.open)expandedReasons.add(i);else expandedReasons.delete(i);});});}
if(stick)logEl.scrollTop=logEl.scrollHeight;
sendBtn.textContent=st.busy?'补充输入':'发送';
stopBtn.classList.toggle('hidden',!st.busy);
stopBtn.disabled=!st.busy;
inputEl.placeholder=st.busy?'运行中输入并发送 = 补充输入':'输入消息…';
sendBtn.disabled=!st.canSend;}
function entriesHtml(st){const entries=st.entries||[];let html='';
for(let i=0;i<entries.length;i++){const e=entries[i];let imgs=e.images;
if(!imgs&&cachedEntries[i]&&cachedEntries[i].kind===e.kind&&cachedEntries[i].images)imgs=cachedEntries[i].images;
if(e.kind==='reasoning'){html+='<details class="reason" data-i="'+i+'"><summary>思考过程</summary><div class="reasonbody">'+esc(e.text)+'</div></details>';}
else if(e.kind==='user'){html+='<div class="msg user">'+esc(e.text)+eachImageHTML(imgs)+'</div>';}
else if(e.kind==='assistant'){html+='<div class="msg assistant">'+md(e.text)+'</div>';}
else if(e.kind==='tool'){const cls=e.status==='running'?' running':'';
html+='<div class="tool'+cls+'"><span class="name">'+esc(e.name)+'</span><span class="st">'+esc(e.status)+'</span>';
if(e.output)html+='<div class="out">'+esc(e.output)+'</div>';
html+=eachImageHTML(imgs)+'</div>';}
else if(e.kind==='error'){html+='<div class="msg error">'+esc(e.text)+'</div>';}
else{html+='<div class="msg '+(e.kind==='done'?'done':'note')+'">'+esc(e.text)+'</div>';}}
return html;}
async function poll(){const seq=++stateSeq,ep=stateEpoch;try{const st=await api('/api/state');if(ep!==stateEpoch||seq<=stateApplied)return;stateApplied=seq;lastState=st;const count=(st.entries||[]).length;
if(st.imgSig!==lastSig||count!==lastCount||!cachedEntries.length){requestFull(ep);}
render();}catch(e){if(ep===stateEpoch)metaEl.textContent='连接中断，正在重试…';}}
sendBtn.onclick=async()=>{const text=inputEl.value.trim();if(!text)return;inputEl.value='';autoGrow();
try{const r=await api('/api/send',{method:'POST',body:text});if(r&&r.ok===false){alert('发送失败：'+(r.error||''));}setTimeout(poll,150);}catch(e){}};
inputEl.addEventListener('keydown',ev=>{if(ev.key==='Enter'&&!ev.shiftKey&&!ev.isComposing){ev.preventDefault();sendBtn.click();}});
stopBtn.onclick=async()=>{try{await api('/api/cancel',{method:'POST'});setTimeout(poll,150);}catch(e){}};
newBtn.onclick=async()=>{if(!confirm('开始新会话？'))return;try{await api('/api/new',{method:'POST'});lastSig=-1;lastCount=-1;cachedEntries=[];expandedReasons.clear();staleState();setTimeout(poll,200);}catch(e){}};
function autoGrow(){inputEl.style.height='auto';inputEl.style.height=Math.min(inputEl.scrollHeight,120)+'px';}
inputEl.addEventListener('input',autoGrow);
if(!token)needToken();
if(token){poll();setInterval(poll,1500);}
</script>
</body></html>
)HTML";

} // namespace

//----------------------------------------------------------------------
// public interface
//----------------------------------------------------------------------

void RemoteControlInit(HWND hwndMain) noexcept {
	g_hwndMain = hwndMain;
	{
		const char *page = reinterpret_cast<const char *>(kPage);
		g_htmlPage.assign(page, strlen(page));
	}
	g_configPath = ConfigFilePath();
	if (g_configPath.empty()) return;
	LoadConfig();
	if (GetPrivateProfileIntW(L"remote", L"autostart", 0, g_configPath.c_str()) != 0) {
		RemoteControlStart(nullptr);
	}
}

void RemoteControlDestroy() noexcept {
	RemoteControlStop();
	if (InterlockedCompareExchange(&g_wsaStarted, 0, 0) != 0) {
		WSACleanup();
		InterlockedExchange(&g_wsaStarted, 0);
	}
}

bool RemoteControlIsRunning() noexcept {
	return IsRunning();
}

const std::wstring &RemoteControlGetToken() noexcept {
	// caller-facing copy would need locking; token is replaced only under the lock
	// and readers inside this module use g_tokenAscii for comparisons
	AcquireSRWLockShared(&g_tokenLock);
	struct Guard {
		~Guard() {
			ReleaseSRWLockShared(&g_tokenLock);
		}
	} guard;
	// Return by value is required for safety; use a static thread_local copy
	static thread_local std::wstring copy;
	copy = g_token;
	return copy;
}

void RemoteControlRegenerateToken() noexcept {
	const std::wstring token = GenerateToken();
	AcquireSRWLockExclusive(&g_tokenLock);
	g_token = token;
	g_tokenAscii = WideToUtf8(token);
	ReleaseSRWLockExclusive(&g_tokenLock);
	SaveConfig();
}

std::wstring RemoteControlBuildUrl() noexcept {
	WCHAR buf[512];
	swprintf_s(buf, COUNTOF(buf), L"http://%s:%d/?token=%s", LanIp().c_str(), g_port,
		RemoteControlGetToken().c_str());
	return buf;
}

bool RemoteControlStart(std::wstring *error) noexcept {
	if (IsRunning()) return true;
	if (InterlockedCompareExchange(&g_wsaStarted, 0, 0) == 0) {
		WSADATA wsa;
		if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
			if (error) *error = U(L"Winsock initialisation failed.", L"WinSock 初始化失败。");
			return false;
		}
		InterlockedExchange(&g_wsaStarted, 1);
	}
	SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == INVALID_SOCKET) {
		if (error) *error = U(L"Could not create a socket.", L"无法创建套接字。");
		return false;
	}
	BOOL yes = TRUE;
	setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&yes), sizeof(yes));
	sockaddr_in addr = {};
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	int port = g_port;
	bool bound = false;
	for (int i = 0; i < 12 && port <= 65535; ++i, ++port) {
		addr.sin_port = htons(static_cast<u_short>(port));
		if (bind(s, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0) {
			bound = true;
			break;
		}
	}
	if (!bound) {
		closesocket(s);
		if (error) *error = U(L"No free TCP port for the remote server.", L"找不到可用的 TCP 端口供远程服务使用。");
		return false;
	}
	if (listen(s, 16) != 0) {
		closesocket(s);
		if (error) *error = U(L"Listening on the TCP port failed.", L"监听端口失败。");
		return false;
	}
	g_port = port;
	SaveConfig();
	g_listen = s;
	InterlockedExchange(&g_running, 1);
	g_thread = CreateThread(nullptr, 0, AcceptThread, nullptr, 0, nullptr);
	if (g_thread == nullptr) {
		InterlockedExchange(&g_running, 0);
		closesocket(s);
		g_listen = INVALID_SOCKET;
		if (error) *error = U(L"Could not start the server thread.", L"无法启动服务线程。");
		return false;
	}
	return true;
}

void RemoteControlStop() noexcept {
	if (!IsRunning() && g_thread == nullptr) return;
	InterlockedExchange(&g_running, 0);
	if (g_thread != nullptr) {
		if (WaitForSingleObject(g_thread, 3000) != WAIT_OBJECT_0) {
			if (g_listen != INVALID_SOCKET) closesocket(g_listen);
			g_listen = INVALID_SOCKET;
			WaitForSingleObject(g_thread, 2000);
		}
		CloseHandle(g_thread);
		g_thread = nullptr;
	}
	if (g_listen != INVALID_SOCKET) {
		closesocket(g_listen);
		g_listen = INVALID_SOCKET;
	}
}

void RemoteControlShowDialog(HWND owner) noexcept {
	DlgTpl tpl;
	const DWORD baseStyle = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER | WS_VISIBLE;
	tpl.begin(baseStyle, 0, 0, 0, 520, 180, U(L"Remote control - Agent", L"远程控制 - Agent").c_str());
	tpl.ctrl(WS_CHILD | WS_VISIBLE | SS_ENDELLIPSIS, 14, 10, 330, 12, IDC_RC_WORKSPACE, kAtomStatic, L"");
	tpl.ctrl(WS_CHILD | WS_VISIBLE, 14, 25, 330, 11, IDC_RC_STATE, kAtomStatic, L"");
	tpl.ctrl(WS_CHILD | WS_VISIBLE, 14, 48, 330, 11, IDC_RC_URL_LABEL, kAtomStatic,
		U(L"Address (open on the phone):", L"访问地址（手机浏览器打开）：").c_str());
	tpl.ctrl(WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL | ES_READONLY, 14, 60, 330, 14, IDC_RC_URL, kAtomEdit, L"");
	tpl.ctrl(WS_CHILD | WS_VISIBLE, 14, 82, 330, 11, IDC_RC_TOKEN_LABEL, kAtomStatic,
		U(L"Access token (6 digits):", L"访问密钥（6 位数字）：").c_str());
	tpl.ctrl(WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL | ES_READONLY, 14, 94, 160, 14, IDC_RC_TOKEN, kAtomEdit, L"");
	tpl.ctrl(WS_CHILD | WS_VISIBLE, 14, 118, 330, 24, IDC_RC_HINT, kAtomStatic,
		U(L"Keep the phone on the same LAN as this PC. Scan the code to view the chat, send messages or stop tasks.",
			L"手机与电脑连接同一局域网，扫码后可查看对话、继续发消息或停止任务。").c_str());
	tpl.ctrl(WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 14, 150, 82, 16, IDC_RC_TOGGLE, kAtomButton,
		U(L"Start service", L"启动服务").c_str());
	tpl.ctrl(WS_CHILD | WS_VISIBLE | WS_TABSTOP, 104, 150, 76, 16, IDC_RC_COPY, kAtomButton,
		U(L"Copy address", L"复制地址").c_str());
	tpl.ctrl(WS_CHILD | WS_VISIBLE | WS_TABSTOP, 188, 150, 76, 16, IDC_RC_RESET, kAtomButton,
		U(L"Reset token", L"重置密钥").c_str());
	tpl.ctrl(WS_CHILD | WS_VISIBLE | WS_TABSTOP, 272, 150, 72, 16, IDCANCEL, kAtomButton,
		U(L"Close", L"关闭").c_str());
	tpl.ctrl(WS_CHILD | WS_VISIBLE | SS_BITMAP | SS_CENTERIMAGE, 360, 12, 140, 140, IDC_RC_QR, kAtomStatic, L"");
	tpl.ctrl(WS_CHILD | WS_VISIBLE | SS_CENTER, 360, 64, 140, 36, IDC_RC_QR_HINT, kAtomStatic,
		U(L"Start the service to show the QR code", L"启动服务后显示二维码").c_str());
	tpl.align4();
	DialogBoxIndirectParamW(GetModuleHandleW(nullptr), reinterpret_cast<LPCDLGTEMPLATEW>(tpl.buf.data()),
		owner, RemoteDlgProc, 0);
	if (g_qrBitmap != nullptr) {
		DeleteObject(g_qrBitmap);
		g_qrBitmap = nullptr;
	}
}
