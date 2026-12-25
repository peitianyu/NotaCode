// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Remote.cpp - SSH remote workspace
//
// One long-lived `ssh.exe` process per connection carries a tiny line protocol:
//
//   <shell commands>\n
//   printf '\n__NCE<tag>__%d\n' "$?"
//
// The client writes commands to the child's stdin and reads stdout until the
// tagged marker line shows up; the digits are the exit status of the commands.
// Binary data is moved as base64 text in both directions. stderr goes to a temp
// file so it can never fill up a pipe and is read back on failure.
//
// Password authentication uses OpenSSH's SSH_ASKPASS hook: this executable is
// spawned again as the askpass program (see RemoteAskpassMain) and prints the
// password stored in a per-connection temp file.
//======================================================================
#include <windows.h>
#include <tlhelp32.h>
#include <cstdlib>
#include <cwctype>
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include "compiler.h"
#include "Remote.h"

namespace {

//---------------------------------------------------------------- utf8
std::string ToUtf8(const std::wstring &w) {
	if (w.empty()) {
		return std::string();
	}
	const int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
	std::string s(static_cast<size_t>(len), '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), len, nullptr, nullptr);
	return s;
}

std::wstring FromUtf8(const char *p, size_t len) {
	if (p == nullptr || len == 0) {
		return std::wstring();
	}
	const int n = MultiByteToWideChar(CP_UTF8, 0, p, static_cast<int>(len), nullptr, 0);
	std::wstring w(static_cast<size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, p, static_cast<int>(len), w.data(), n);
	return w;
}

std::wstring FromUtf8(const std::string &s) {
	return FromUtf8(s.data(), s.size());
}

// single quoted POSIX shell word
std::string ShQuote(const std::wstring &s) {
	std::string q = "'";
	for (char ch : ToUtf8(s)) {
		if (ch == '\'') {
			q += "'\\''";
		} else {
			q += ch;
		}
	}
	q += "'";
	return q;
}

//---------------------------------------------------------------- base64
std::string Base64Encode(const std::string &in, int width) {
	static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	const size_t n = in.size();
	int col = 0;
	for (size_t i = 0; i < n; i += 3) {
		const unsigned int b0 = static_cast<unsigned char>(in[i]);
		const unsigned int b1 = (i + 1 < n) ? static_cast<unsigned char>(in[i + 1]) : 0;
		const unsigned int b2 = (i + 2 < n) ? static_cast<unsigned char>(in[i + 2]) : 0;
		char c[4];
		c[0] = tbl[b0 >> 2];
		c[1] = tbl[((b0 & 3) << 4) | (b1 >> 4)];
		c[2] = tbl[((b1 & 15) << 2) | (b2 >> 6)];
		c[3] = tbl[b2 & 63];
		if (i + 1 >= n) {
			c[2] = '=';
		}
		if (i + 2 >= n) {
			c[3] = '=';
		}
		for (int k = 0; k < 4; k++) {
			if (width > 0 && col == width) {
				out += '\n';
				col = 0;
			}
			out += c[k];
			col++;
		}
	}
	if (width > 0 && !out.empty() && out.back() != '\n') {
		out += '\n';
	}
	return out;
}

std::string Base64Decode(const std::string &in) {
	signed char tbl[256];
	memset(tbl, -1, sizeof(tbl));
	const char *chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	for (int i = 0; i < 64; i++) {
		tbl[static_cast<unsigned char>(chars[i])] = static_cast<signed char>(i);
	}
	std::string out;
	out.reserve(in.size() / 4 * 3 + 3);
	unsigned int acc = 0;
	int bits = 0;
	for (char raw : in) {
		if (raw == '=') {
			break;
		}
		const signed char v = tbl[static_cast<unsigned char>(raw)];
		if (v < 0) {
			continue;	// ignore line breaks
		}
		acc = (acc << 6) | static_cast<unsigned int>(v);
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out += static_cast<char>((acc >> bits) & 0xFF);
		}
	}
	return out;
}

//---------------------------------------------------------------- helpers
bool StartsWithNoCase(LPCWSTR psz, LPCWSTR pszPrefix) noexcept {
	for (; *pszPrefix != L'\0'; psz++, pszPrefix++) {
		if (towlower(*psz) != towlower(*pszPrefix)) {
			return false;
		}
	}
	return true;
}

std::wstring TrimSpace(const std::wstring &s) {
	size_t a = 0;
	size_t b = s.size();
	while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) {
		a++;
	}
	while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) {
		b--;
	}
	return s.substr(a, b - a);
}

std::wstring KeyOf(const RemoteTarget &t) {
	WCHAR port[16];
	wsprintfW(port, L":%d", t.port);
	return t.user + L"@" + t.host + port;
}

std::wstring ExePath() {
	WCHAR buf[MAX_PATH * 4];
	buf[0] = L'\0';
	GetModuleFileNameW(nullptr, buf, COUNTOF(buf));
	return buf;
}

std::wstring TempFilePath(LPCWSTR pszPrefix) {
	WCHAR dir[MAX_PATH];
	dir[0] = L'\0';
	GetTempPathW(COUNTOF(dir), dir);
	WCHAR name[64];
	wsprintfW(name, L"%s%d-%u.tmp", pszPrefix, static_cast<int>(GetCurrentProcessId()), static_cast<unsigned>(GetTickCount()));
	return std::wstring(dir) + name;
}

//---------------------------------------------------------------- session
struct Session {
	std::wstring key;
	HANDLE hProc = nullptr;
	HANDLE hStdin = nullptr;
	HANDLE hStdout = nullptr;
	HANDLE hStderr = nullptr;		// temp file collecting the child's stderr
	ULONGLONG stderrBase = 0;		// size of that file before the current command
	std::wstring stderrPath;
	std::wstring passPath;
	std::string buf;				// stdout bytes not consumed yet
	bool alive = false;
};

Session g_sess;
std::map<std::wstring, std::wstring> g_passwords;	// "user@host:port" -> password
unsigned int g_tag = 0;

void CloseHandleSafe(HANDLE &h) noexcept {
	if (h != nullptr) {
		CloseHandle(h);
		h = nullptr;
	}
}

void ClearAskpassEnv() noexcept {
	SetEnvironmentVariableW(L"SSH_ASKPASS", nullptr);
	SetEnvironmentVariableW(L"SSH_ASKPASS_REQUIRE", nullptr);
	SetEnvironmentVariableW(L"NOTACODE_ASKPASS_FILE", nullptr);
}

void SessionClose() noexcept {
	Session &s = g_sess;
	if (s.alive) {
		// leave the remote shell politely, then make sure the process is gone
		const char bye[] = "exit\n";
		DWORD written = 0;
		if (s.hStdin != nullptr) {
			WriteFile(s.hStdin, bye, sizeof(bye) - 1, &written, nullptr);
		}
		if (s.hProc != nullptr && WaitForSingleObject(s.hProc, 300) != WAIT_OBJECT_0) {
			TerminateProcess(s.hProc, 1);
			WaitForSingleObject(s.hProc, 500);
		}
	}
	CloseHandleSafe(s.hStdin);
	CloseHandleSafe(s.hStdout);
	CloseHandleSafe(s.hStderr);
	CloseHandleSafe(s.hProc);
	if (!s.stderrPath.empty()) {
		DeleteFileW(s.stderrPath.c_str());
		s.stderrPath.clear();
	}
	if (!s.passPath.empty()) {
		DeleteFileW(s.passPath.c_str());
		s.passPath.clear();
	}
	ClearAskpassEnv();
	s.key.clear();
	s.buf.clear();
	s.alive = false;
}

std::wstring ReadStderrText() noexcept {
	Session &s = g_sess;
	std::wstring text;
	if (s.hStderr != nullptr) {
		LARGE_INTEGER pos;
		pos.QuadPart = static_cast<LONGLONG>(s.stderrBase);
		SetFilePointerEx(s.hStderr, pos, nullptr, FILE_BEGIN);
		char buf[4096];
		DWORD got = 0;
		if (ReadFile(s.hStderr, buf, sizeof(buf), &got, nullptr) && got > 0) {
			text = FromUtf8(buf, got);
		}
	}
	return TrimSpace(text);
}

// error message with the stderr text of the command that just failed
std::wstring FailDetail(LPCWSTR pszMessage) {
	const std::wstring detail = ReadStderrText();
	if (detail.empty()) {
		return pszMessage;
	}
	return std::wstring(pszMessage) + L": " + detail;
}

bool WriteAll(HANDLE h, const char *data, size_t len) {
	while (len > 0) {
		DWORD written = 0;
		const DWORD chunk = (len > 0x10000000u) ? 0x10000000u : static_cast<DWORD>(len);
		if (!WriteFile(h, data, chunk, &written, nullptr) || written == 0) {
			return false;
		}
		data += written;
		len -= written;
	}
	return true;
}

// Reads stdout until the tagged marker line; returns the text before it and the
// exit status printed right after the marker.
bool WaitForMarker(Session &s, const std::string &marker, std::string &out, DWORD &rc, DWORD timeoutMs, std::wstring &err) {
	const ULONGLONG deadline = GetTickCount64() + timeoutMs;
	for (;;) {
		const size_t pos = s.buf.find(marker);
		if (pos != std::string::npos) {
			const size_t lineEnd = s.buf.find('\n', pos + marker.size());
			if (lineEnd != std::string::npos) {
				out.assign(s.buf, 0, pos);
				rc = 0;
				for (size_t i = pos + marker.size(); i < lineEnd; i++) {
					if (s.buf[i] < '0' || s.buf[i] > '9') {
						break;
					}
					rc = rc * 10 + static_cast<DWORD>(s.buf[i] - '0');
				}
				s.buf.erase(0, lineEnd + 1);
				return true;
			}
		}

		DWORD avail = 0;
		const BOOL peeked = PeekNamedPipe(s.hStdout, nullptr, 0, nullptr, &avail, nullptr);
		if (peeked && avail > 0) {
			char tmp[65536];
			DWORD got = 0;
			const DWORD want = (avail < sizeof(tmp)) ? avail : static_cast<DWORD>(sizeof(tmp));
			if (ReadFile(s.hStdout, tmp, want, &got, nullptr) && got > 0) {
				s.buf.append(tmp, got);
				continue;
			}
		}
		if (!peeked) {
			// pipe closed: the ssh process is gone
			s.alive = false;
			const std::wstring detail = ReadStderrText();
			err = detail.empty() ? L"connection closed by ssh" : detail;
			return false;
		}
		if (avail == 0 && s.hProc != nullptr && WaitForSingleObject(s.hProc, 0) == WAIT_OBJECT_0) {
			s.alive = false;
			const std::wstring detail = ReadStderrText();
			err = detail.empty() ? L"ssh exited unexpectedly" : detail;
			return false;
		}
		if (GetTickCount64() > deadline) {
			err = L"remote command timed out";
			return false;
		}
		Sleep(2);
	}
}

bool BuildEnvBlock(const std::vector<std::pair<std::wstring, std::wstring>> &overrides, std::vector<WCHAR> &out) {
	std::vector<std::wstring> entries;
	LPWCH env = GetEnvironmentStringsW();
	if (env == nullptr) {
		return false;
	}
	for (LPCWCH p = env; *p != L'\0'; p += lstrlenW(p) + 1) {
		std::wstring entry(p);
		const size_t eq = (entry[0] == L'=') ? entry.find(L'=', 1) : entry.find(L'=');
		const std::wstring name = (eq == std::wstring::npos) ? entry : entry.substr(0, eq);
		bool overridden = false;
		for (const auto &kv : overrides) {
			if (_wcsicmp(kv.first.c_str(), name.c_str()) == 0) {
				overridden = true;
				break;
			}
		}
		if (!overridden) {
			entries.push_back(entry);
		}
	}
	FreeEnvironmentStringsW(env);
	for (const auto &kv : overrides) {
		entries.push_back(kv.first + L"=" + kv.second);
	}
	out.clear();
	for (const std::wstring &e : entries) {
		out.insert(out.end(), e.begin(), e.end());
		out.push_back(L'\0');
	}
	out.push_back(L'\0');
	return true;
}

std::wstring SshProgram() {
	WCHAR buf[MAX_PATH];
	const UINT n = GetEnvironmentVariableW(L"NOTACODE_SSH_CMD", buf, COUNTOF(buf));
	if (n > 0 && n < COUNTOF(buf)) {
		return buf;		// override: custom ssh path, or a local shell for testing
	}
	WCHAR sys[MAX_PATH];
	sys[0] = L'\0';
	GetSystemDirectoryW(sys, COUNTOF(sys));
	std::wstring full = std::wstring(sys) + L"\\OpenSSH\\ssh.exe";
	if (GetFileAttributesW(full.c_str()) != INVALID_FILE_ATTRIBUTES) {
		return full;
	}
	return L"ssh.exe";
}

bool SshCommandOverridden() {
	return GetEnvironmentVariableW(L"NOTACODE_SSH_CMD", nullptr, 0) != 0;
}

// stdout of an interactive ssh.exe
bool SessionOpen(const RemoteTarget &t, const std::wstring &password, std::wstring &err) {
	Session &s = g_sess;
	SessionClose();

	// password file for the askpass helper
	s.passPath = TempFilePath(L"nc-askpass-");
	{
		const std::string pass = ToUtf8(password);
		HANDLE h = CreateFileW(s.passPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (h == INVALID_HANDLE_VALUE) {
			s.passPath.clear();
			err = L"cannot create the temporary password file";
			return false;
		}
		DWORD written = 0;
		if (!pass.empty()) {
			WriteFile(h, pass.data(), static_cast<DWORD>(pass.size()), &written, nullptr);
		}
		CloseHandle(h);
	}

	s.stderrPath = TempFilePath(L"nc-ssh-err-");
	SECURITY_ATTRIBUTES saErr;
	memset(&saErr, 0, sizeof(saErr));
	saErr.nLength = sizeof(saErr);
	saErr.bInheritHandle = TRUE;
	// the child writes through its own handle; a second handle gives us an
	// independent file pointer for reading the log back
	HANDLE hErrChild = CreateFileW(s.stderrPath.c_str(), GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE, &saErr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hErrChild == INVALID_HANDLE_VALUE) {
		s.stderrPath.clear();
		SessionClose();
		err = L"cannot create the temporary error log";
		return false;
	}
	s.hStderr = CreateFileW(s.stderrPath.c_str(), GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (s.hStderr == INVALID_HANDLE_VALUE) {
		s.hStderr = nullptr;
		CloseHandle(hErrChild);
		s.stderrPath.clear();
		SessionClose();
		err = L"cannot open the temporary error log";
		return false;
	}
	s.stderrBase = 0;

	SECURITY_ATTRIBUTES sa;
	memset(&sa, 0, sizeof(sa));
	sa.nLength = sizeof(sa);
	sa.bInheritHandle = TRUE;

	HANDLE hInR = nullptr, hInW = nullptr, hOutR = nullptr, hOutW = nullptr;
	if (!CreatePipe(&hInR, &hInW, &sa, 0) || !CreatePipe(&hOutR, &hOutW, &sa, 0)) {
		CloseHandleSafe(hInR);
		CloseHandleSafe(hInW);
		CloseHandleSafe(hOutR);
		CloseHandleSafe(hOutW);
		CloseHandleSafe(hErrChild);
		SessionClose();
		err = L"cannot create the ssh pipes";
		return false;
	}
	SetHandleInformation(hInW, HANDLE_FLAG_INHERIT, 0);
	SetHandleInformation(hOutR, HANDLE_FLAG_INHERIT, 0);

	std::wstring cmdLine = L"\"" + SshProgram() + L"\"";
	if (!SshCommandOverridden()) {
		cmdLine += L" -T -x -o BatchMode=no -o NumberOfPasswordPrompts=1";
		cmdLine += L" -o StrictHostKeyChecking=accept-new -o ConnectTimeout=15";
		cmdLine += L" -o ServerAliveInterval=30 -o ServerAliveCountMax=3 -o Compression=yes";
		if (t.port > 0) {
			cmdLine += L" -p " + std::to_wstring(t.port);
		}
		if (!t.user.empty()) {
			cmdLine += L" -l \"" + t.user + L"\"";
		}
		cmdLine += L" \"" + t.host + L"\"";
	}

	// askpass: this executable, fed by the password temp file
	std::vector<std::pair<std::wstring, std::wstring>> envOverrides;
	envOverrides.emplace_back(L"SSH_ASKPASS", ExePath());
	envOverrides.emplace_back(L"SSH_ASKPASS_REQUIRE", L"force");
	envOverrides.emplace_back(L"DISPLAY", L"notacode:0");
	envOverrides.emplace_back(L"NOTACODE_ASKPASS_FILE", s.passPath);
	std::vector<WCHAR> envBlock;
	const bool bEnvOk = BuildEnvBlock(envOverrides, envBlock);

	STARTUPINFOW si;
	memset(&si, 0, sizeof(si));
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	si.hStdInput = hInR;
	si.hStdOutput = hOutW;
	si.hStdError = hErrChild;

	PROCESS_INFORMATION pi;
	memset(&pi, 0, sizeof(pi));
	std::vector<WCHAR> cmdBuf(cmdLine.begin(), cmdLine.end());
	cmdBuf.push_back(L'\0');
	const BOOL bStarted = CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, TRUE,
		CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, bEnvOk ? envBlock.data() : nullptr, nullptr, &si, &pi);
	CloseHandleSafe(hInR);
	CloseHandleSafe(hOutW);
	CloseHandleSafe(hErrChild);
	if (!bStarted) {
		const DWORD dwError = GetLastError();
		CloseHandleSafe(hInW);
		CloseHandleSafe(hOutR);
		SessionClose();
		WCHAR msg[128];
		wsprintfW(msg, L"cannot start ssh.exe (error %u)", static_cast<unsigned>(dwError));
		err = msg;
		return false;
	}
	CloseHandle(pi.hThread);
	s.hProc = pi.hProcess;
	s.hStdin = hInW;
	s.hStdout = hOutR;
	s.key = KeyOf(t);
	s.alive = true;
	s.buf.clear();

	// handshake: make sure the login shell is up and the login succeeded
	{
		const char hello[] = "printf '\\n__NCRDY__0\\n'\n";
		if (!WriteAll(s.hStdin, hello, sizeof(hello) - 1)) {
			err = L"cannot write to the ssh process";
			SessionClose();
			return false;
		}
		std::string out;
		DWORD rc = 0;
		if (!WaitForMarker(s, "__NCRDY__", out, rc, 30000, err)) {
			if (err.empty()) {
				err = L"ssh connection failed";
			}
			SessionClose();
			return false;
		}
	}
	// terminal tabs spawned later authenticate the same way
	SetEnvironmentVariableW(L"SSH_ASKPASS", ExePath().c_str());
	SetEnvironmentVariableW(L"SSH_ASKPASS_REQUIRE", L"force");
	SetEnvironmentVariableW(L"DISPLAY", L"notacode:0");
	SetEnvironmentVariableW(L"NOTACODE_ASKPASS_FILE", s.passPath.c_str());
	return true;
}

//---------------------------------------------------------------- commands
bool RunShell(LPCWSTR lpszUri, const std::string &cmd, std::string &out, DWORD &rc, DWORD timeoutMs, std::wstring &err) {
	if (!RemoteEnsureConnected(lpszUri, err)) {
		return false;
	}
	Session &s = g_sess;
	WCHAR tagBuf[32];
	wsprintfW(tagBuf, L"%08x%08x", static_cast<unsigned>(GetTickCount()), ++g_tag);
	const std::string marker = "__NCE" + ToUtf8(std::wstring(tagBuf)) + "__";
	std::string req = "LC_ALL=C\n";
	req += cmd;
	req += "\n__nc_rc=$?\nprintf '\\n";
	req += marker;
	req += "%d\\n' \"$__nc_rc\"\n";
	err.clear();
	if (s.hStderr != nullptr) {
		// only the stderr written from now on belongs to this command
		LARGE_INTEGER size;
		size.QuadPart = 0;
		if (GetFileSizeEx(s.hStderr, &size)) {
			s.stderrBase = (size.QuadPart > 0) ? static_cast<ULONGLONG>(size.QuadPart) : 0;
		}
	}
	if (!WriteAll(s.hStdin, req.data(), req.size())) {
		err = L"cannot write to the ssh process";
		SessionClose();
		return false;
	}
	if (!WaitForMarker(s, marker, out, rc, timeoutMs, err)) {
		if (err.empty()) {
			err = L"remote command failed";
		}
		return false;
	}
	return true;
}

// "d" directory, "f" anything else that exists, "-" missing
wchar_t QueryType(LPCWSTR lpszUri) noexcept {
	RemoteTarget t;
	if (!RemoteParseUri(lpszUri, t)) {
		return L'-';
	}
	const std::string q = ShQuote(t.path);
	const std::string cmd = "if [ -d " + q + " ]; then printf d; elif [ -e " + q + " ]; then printf f; else printf -; fi";
	std::string out;
	DWORD rc = 0;
	std::wstring err;
	if (!RunShell(lpszUri, cmd, out, rc, 15000, err)) {
		return L'-';
	}
	return out.empty() ? L'-' : out[0];
}

}	// namespace

//=============================================================================
// URI helpers
//=============================================================================
bool RemoteIsPath(LPCWSTR lpszPath) noexcept {
	return lpszPath != nullptr && StartsWithNoCase(lpszPath, L"ssh://");
}

void RemoteNormalizeSlashes(std::wstring &path) noexcept {
	if (!RemoteIsPath(path.c_str())) {
		return;
	}
	for (WCHAR &ch : path) {
		if (ch == L'\\') {
			ch = L'/';
		}
	}
}

bool RemoteParseUri(LPCWSTR lpszUri, RemoteTarget &out) noexcept {
	out = RemoteTarget();
	if (!RemoteIsPath(lpszUri)) {
		return false;
	}
	LPCWSTR p = lpszUri + 6;	// skip "ssh://"
	LPCWSTR slash = p;
	while (*slash != L'\0' && *slash != L'/' && *slash != L'\\') {
		++slash;
	}
	if (*slash == L'\0') {
		slash = nullptr;
	}
	const std::wstring authority = (slash != nullptr) ? std::wstring(p, static_cast<size_t>(slash - p)) : std::wstring(p);
	if (authority.empty()) {
		return false;
	}
	std::wstring hostPort = authority;
	const size_t at = authority.rfind(L'@');
	if (at != std::wstring::npos) {
		out.user = authority.substr(0, at);
		hostPort = authority.substr(at + 1);
	}
	if (!hostPort.empty() && hostPort[0] == L'[') {
		// IPv6 literal: [::1]:2222
		const size_t close = hostPort.find(L']');
		if (close == std::wstring::npos) {
			return false;
		}
		out.host = hostPort.substr(1, close - 1);
		if (close + 1 < hostPort.size() && hostPort[close + 1] == L':') {
			out.port = _wtoi(hostPort.c_str() + close + 2);
		}
	} else {
		const size_t colon = hostPort.rfind(L':');
		if (colon != std::wstring::npos) {
			out.host = hostPort.substr(0, colon);
			out.port = _wtoi(hostPort.c_str() + colon + 1);
		} else {
			out.host = hostPort;
		}
	}
	if (out.host.empty()) {
		return false;
	}
	if (out.port <= 0) {
		out.port = 22;
	}
	out.path = (slash != nullptr) ? std::wstring(slash) : std::wstring(L"/");
	for (WCHAR &ch : out.path) {
		if (ch == L'\\') {
			ch = L'/';
		}
	}
	while (out.path.size() > 1 && out.path.back() == L'/') {
		out.path.pop_back();
	}
	return true;
}

std::wstring RemoteMakeUri(const RemoteTarget &t) noexcept {
	std::wstring uri = L"ssh://";
	if (!t.user.empty()) {
		uri += t.user;
		uri += L'@';
	}
	uri += t.host;
	if (t.port != 22 && t.port > 0) {
		WCHAR port[16];
		wsprintfW(port, L":%d", t.port);
		uri += port;
	}
	if (t.path.empty() || t.path[0] != L'/') {
		uri += L'/';
	}
	uri += t.path;
	while (uri.size() > 8 && uri.back() == L'/') {
		uri.pop_back();
	}
	return uri;
}

//=============================================================================
// Named SSH environments ([SshEnvs] in NotaCode.ini)
//=============================================================================
static std::wstring TrimSpaces(const std::wstring &s) noexcept {
	size_t b = 0, e = s.size();
	while (b < e && (s[b] == L' ' || s[b] == L'\t')) b++;
	while (e > b && (s[e - 1] == L' ' || s[e - 1] == L'\t')) e--;
	return s.substr(b, e - b);
}

void RemoteSshEnvLoad(LPCWSTR lpszIniFile, std::vector<RemoteSshEnv> &out) noexcept {
	out.clear();
	if (lpszIniFile == nullptr || *lpszIniFile == L'\0') return;
	std::vector<WCHAR> buf(64 * 1024);
	const DWORD n = GetPrivateProfileSectionW(L"SshEnvs", buf.data(), static_cast<DWORD>(buf.size()), lpszIniFile);
	if (n == 0) return;
	const WCHAR *p = buf.data();
	while (*p != L'\0') {
		const std::wstring raw = p;
		p += raw.size() + 1;
		const std::wstring line = TrimSpaces(raw);
		if (line.empty() || line[0] == L';' || line[0] == L'#') continue;
		const size_t eq = line.find(L'=');
		if (eq == std::wstring::npos) continue;
		RemoteSshEnv e;
		e.name = TrimSpaces(line.substr(0, eq));
		if (e.name.empty()) continue;
		// <host>|<port>|<user>|<folder>, the trailing fields may be omitted
		std::wstring rest = line.substr(eq + 1);
		std::wstring fields[4];
		for (int i = 0; i < 4 && !rest.empty(); i++) {
			const size_t bar = (i < 3) ? rest.find(L'|') : std::wstring::npos;
			fields[i] = TrimSpaces((bar == std::wstring::npos) ? rest : rest.substr(0, bar));
			if (bar == std::wstring::npos) break;
			rest = rest.substr(bar + 1);
		}
		e.host = fields[0];
		e.user = fields[2];
		e.folder = fields[3];
		// lenient "user@host" spelling when there is no separate user field
		const size_t at = e.host.find(L'@');
		if (at != std::wstring::npos && e.user.empty()) {
			e.user = e.host.substr(0, at);
			e.host = e.host.substr(at + 1);
		}
		if (!fields[1].empty()) {
			const int port = _wtoi(fields[1].c_str());
			if (port > 0 && port <= 65535) e.port = port;
		}
		if (e.host.empty()) continue;
		out.push_back(std::move(e));
		if (out.size() >= 64) break;
	}
}

bool RemoteSshEnvFind(LPCWSTR lpszIniFile, LPCWSTR lpszName, RemoteSshEnv &out) noexcept {
	if (lpszName == nullptr || *lpszName == L'\0') return false;
	std::vector<RemoteSshEnv> envs;
	RemoteSshEnvLoad(lpszIniFile, envs);
	for (const RemoteSshEnv &e : envs) {
		if (_wcsicmp(e.name.c_str(), lpszName) == 0) {
			out = e;
			return true;
		}
	}
	return false;
}

std::wstring RemoteSshEnvUri(const RemoteSshEnv &env) noexcept {
	RemoteTarget t;
	t.host = env.host;
	t.user = env.user;
	t.port = (env.port > 0) ? env.port : 22;
	t.path = L"/";
	return RemoteMakeUri(t);
}

void RemoteSshEnvEnsureSection(LPCWSTR lpszIniFile) noexcept {
	if (lpszIniFile == nullptr || *lpszIniFile == L'\0') return;
	WCHAR buf[16];
	if (GetPrivateProfileSectionW(L"SshEnvs", buf, COUNTOF(buf), lpszIniFile) > 0) return;
	// write a comment line so the empty section shows up with a format hint
	WritePrivateProfileSectionW(L"SshEnvs",
		L"; name=host|port|user|folder   e.g.  u20=192.168.1.10|22|me|/home/me/project", lpszIniFile);
}

std::wstring RemoteJoin(LPCWSTR lpszDir, LPCWSTR lpszName) noexcept {
	if (lpszDir == nullptr) {
		lpszDir = L"";
	}
	if (lpszName == nullptr) {
		lpszName = L"";
	}
	std::wstring out = lpszDir;
	if (RemoteIsPath(lpszDir)) {
		while (out.size() > 8 && out.back() == L'/') {
			out.pop_back();
		}
		out += L'/';
		out += lpszName;
		return out;
	}
	if (!out.empty() && out.back() != L'\\' && out.back() != L'/') {
		out += L'\\';
	}
	out += lpszName;
	return out;
}

std::wstring RemoteParent(LPCWSTR lpszUri) noexcept {
	if (!RemoteIsPath(lpszUri)) {
		return std::wstring();
	}
	std::wstring uri = lpszUri;
	while (uri.size() > 8 && uri.back() == L'/') {
		uri.pop_back();
	}
	const size_t authSlash = uri.find(L'/', 6);
	if (authSlash == std::wstring::npos) {
		return uri;
	}
	const size_t last = uri.rfind(L'/');
	if (last <= authSlash) {
		return uri.substr(0, authSlash);	// parent of "/x" is the host
	}
	return uri.substr(0, last);
}

std::wstring RemoteBaseName(LPCWSTR lpszUri) noexcept {
	return RemoteBaseNamePtr(lpszUri);
}

LPCWSTR RemoteBaseNamePtr(LPCWSTR lpszPath) noexcept {
	if (lpszPath == nullptr || *lpszPath == L'\0') {
		return L"";
	}
	if (RemoteIsPath(lpszPath)) {
		const WCHAR *p = lpszPath + 6;
		while (*p != L'\0' && *p != L'/') {
			p++;
		}
		if (*p == L'\0') {
			return lpszPath + 6;	// "ssh://user@host" has no folder part
		}
		const WCHAR *base = lpszPath + 6;
		for (const WCHAR *q = p; *q != L'\0'; q++) {
			if (*q == L'/' && q[1] != L'\0') {
				base = q + 1;
			}
		}
		return base;
	}
	const WCHAR *base = lpszPath;
	for (const WCHAR *p = lpszPath; *p != L'\0'; p++) {
		if (*p == L'\\' || *p == L'/' || *p == L':') {
			base = p + 1;
		}
	}
	return base;
}

//=============================================================================
// Connection
//=============================================================================
void RemoteSetPassword(LPCWSTR lpszUri, LPCWSTR lpszPassword) noexcept {
	RemoteTarget t;
	if (!RemoteParseUri(lpszUri, t)) {
		return;
	}
	const std::wstring key = KeyOf(t);
	if (lpszPassword != nullptr && lpszPassword[0] != L'\0') {
		g_passwords[key] = lpszPassword;
	} else {
		g_passwords.erase(key);
	}
}

std::wstring RemoteGetPassword(LPCWSTR lpszUri) noexcept {
	RemoteTarget t;
	if (!RemoteParseUri(lpszUri, t)) {
		return std::wstring();
	}
	const auto it = g_passwords.find(KeyOf(t));
	return (it != g_passwords.end()) ? it->second : std::wstring();
}

void RemoteDisconnect() noexcept {
	SessionClose();
}

bool RemoteIsConnected(LPCWSTR lpszUri) noexcept {
	RemoteTarget t;
	if (!RemoteParseUri(lpszUri, t)) {
		return false;
	}
	return g_sess.alive && g_sess.key == KeyOf(t);
}

bool RemoteEnsureConnected(LPCWSTR lpszUri, std::wstring &err) noexcept {
	RemoteTarget t;
	if (!RemoteParseUri(lpszUri, t)) {
		err = L"invalid ssh path";
		return false;
	}
	const std::wstring key = KeyOf(t);
	if (g_sess.alive && g_sess.key == key) {
		return true;
	}
	const auto it = g_passwords.find(key);
	const std::wstring password = (it != g_passwords.end()) ? it->second : std::wstring();
	return SessionOpen(t, password, err);
}

//=============================================================================
// File system operations
//=============================================================================
bool RemoteListDir(LPCWSTR lpszUri, std::vector<RemoteEntry> &dirs, std::vector<RemoteEntry> &files, std::wstring &err) noexcept {
	dirs.clear();
	files.clear();
	RemoteTarget t;
	if (!RemoteParseUri(lpszUri, t)) {
		err = L"invalid ssh path";
		return false;
	}
	// POSIX shell globbing only (no GNU find dependency), and the cd runs in a
	// subshell so the login shell never sits inside a folder it may have to rename
	const std::string cmd = "( cd " + ShQuote(t.path) + " 2>/dev/null && for nc_f in * .*; do case \"$nc_f\" in .|..) continue;; esac; [ -e \"$nc_f\" ] || [ -L \"$nc_f\" ] || continue; if [ -d \"$nc_f\" ]; then printf 'd\\t'; else printf 'f\\t'; fi; printf '%s\\0' \"$nc_f\"; done ) | base64";
	std::string out;
	DWORD rc = 0;
	if (!RunShell(lpszUri, cmd, out, rc, 30000, err)) {
		return false;
	}
	const std::string data = Base64Decode(out);
	size_t start = 0;
	while (start < data.size()) {
		size_t end = data.find('\0', start);
		if (end == std::string::npos) {
			end = data.size();
		}
		const std::string rec = data.substr(start, end - start);
		start = end + 1;
		if (rec.size() < 3) {
			continue;
		}
		const size_t tab = rec.find('\t');
		if (tab == std::string::npos) {
			continue;
		}
		const char type = rec[0];
		const std::wstring name = FromUtf8(rec.data() + tab + 1, rec.size() - tab - 1);
		if (name == L"." || name == L"..") {
			continue;
		}
		RemoteEntry e;
		e.name = name;
		e.bDir = (type == 'd');
		if (e.bDir) {
			dirs.push_back(e);
		} else {
			files.push_back(e);
		}
	}
	auto cmp = [](const RemoteEntry &a, const RemoteEntry &b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; };
	std::sort(dirs.begin(), dirs.end(), cmp);
	std::sort(files.begin(), files.end(), cmp);
	return true;
}

bool RemoteHasEntries(LPCWSTR lpszUri) noexcept {
	RemoteTarget t;
	if (!RemoteParseUri(lpszUri, t)) {
		return false;
	}
	const std::string cmd = "( cd " + ShQuote(t.path) + " 2>/dev/null && for nc_f in * .*; do case \"$nc_f\" in .|..) continue;; esac; [ -e \"$nc_f\" ] && { printf x; break; }; done )";
	std::string out;
	DWORD rc = 0;
	std::wstring err;
	if (!RunShell(lpszUri, cmd, out, rc, 15000, err)) {
		return false;
	}
	return out.find('x') != std::string::npos;
}

bool RemoteIsDir(LPCWSTR lpszUri) noexcept {
	return QueryType(lpszUri) == L'd';
}

bool RemoteFileExists(LPCWSTR lpszUri) noexcept {
	return QueryType(lpszUri) != L'-';
}

bool RemoteReadFile(LPCWSTR lpszUri, std::string &data, std::wstring &err) noexcept {
	data.clear();
	RemoteTarget t;
	if (!RemoteParseUri(lpszUri, t)) {
		err = L"invalid ssh path";
		return false;
	}
	const std::string cmd = "base64 < " + ShQuote(t.path);
	std::string out;
	DWORD rc = 0;
	if (!RunShell(lpszUri, cmd, out, rc, 60000, err)) {
		return false;
	}
	if (rc != 0) {
		err = FailDetail(L"cannot read the remote file");
		return false;
	}
	data = Base64Decode(out);
	return true;
}

bool RemoteWriteFile(LPCWSTR lpszUri, LPCSTR lpData, size_t cbData, std::wstring &err) noexcept {
	RemoteTarget t;
	if (!RemoteParseUri(lpszUri, t)) {
		err = L"invalid ssh path";
		return false;
	}
	const std::wstring tmpPath = t.path + L".nctmp";
	const std::string payload = (lpData != nullptr && cbData > 0) ? std::string(lpData, cbData) : std::string();
	std::string cmd = "base64 -d > " + ShQuote(tmpPath) + " <<'__NCEOF__'\n";
	cmd += Base64Encode(payload, 76);
	cmd += "__NCEOF__\n";
	cmd += "__nc_w=$?\n";
	cmd += "if [ $__nc_w -eq 0 ]; then cat " + ShQuote(tmpPath) + " > " + ShQuote(t.path) + "; __nc_w=$?; fi\n";
	cmd += "rm -f " + ShQuote(tmpPath) + "\n";
	cmd += "(exit $__nc_w)";
	std::string out;
	DWORD rc = 0;
	const DWORD timeout = 30000 + static_cast<DWORD>(cbData / 512) + 1000;
	if (!RunShell(lpszUri, cmd, out, rc, timeout, err)) {
		return false;
	}
	if (rc != 0) {
		err = FailDetail(L"cannot write the remote file");
		return false;
	}
	return true;
}

bool RemoteHomeDir(LPCWSTR lpszUri, std::wstring &out) noexcept {
	out.clear();
	std::string raw;
	DWORD rc = 0;
	std::wstring err;
	if (!RunShell(lpszUri, "printf '%s' \"$HOME\"", raw, rc, 15000, err)) {
		return false;
	}
	out = FromUtf8(raw);
	return !out.empty();
}

bool RemoteCreateFile(LPCWSTR lpszUri, std::wstring &err) noexcept {
	RemoteTarget t;
	if (!RemoteParseUri(lpszUri, t)) {
		err = L"invalid ssh path";
		return false;
	}
	const std::string cmd = "( set -C; : > " + ShQuote(t.path) + " ) 2>/dev/null";
	std::string out;
	DWORD rc = 0;
	if (!RunShell(lpszUri, cmd, out, rc, 15000, err)) {
		return false;
	}
	if (rc != 0) {
		err = FailDetail(L"cannot create the remote file (it may already exist)");
		return false;
	}
	return true;
}

bool RemoteMkdir(LPCWSTR lpszUri, std::wstring &err) noexcept {
	RemoteTarget t;
	if (!RemoteParseUri(lpszUri, t)) {
		err = L"invalid ssh path";
		return false;
	}
	const std::string cmd = "mkdir -p -- " + ShQuote(t.path);
	std::string out;
	DWORD rc = 0;
	if (!RunShell(lpszUri, cmd, out, rc, 15000, err)) {
		return false;
	}
	if (rc != 0) {
		err = FailDetail(L"cannot create the remote folder");
		return false;
	}
	return true;
}

bool RemoteDelete(LPCWSTR lpszUri, bool bRecursive, std::wstring &err) noexcept {
	UNREFERENCED_PARAMETER(bRecursive);
	RemoteTarget t;
	if (!RemoteParseUri(lpszUri, t)) {
		err = L"invalid ssh path";
		return false;
	}
	const std::string cmd = "rm -rf -- " + ShQuote(t.path);
	std::string out;
	DWORD rc = 0;
	if (!RunShell(lpszUri, cmd, out, rc, 30000, err)) {
		return false;
	}
	if (rc != 0) {
		err = FailDetail(L"cannot delete the remote entry");
		return false;
	}
	return true;
}

bool RemoteRename(LPCWSTR lpszSrcUri, LPCWSTR lpszDstUri, std::wstring &err) noexcept {
	RemoteTarget src, dst;
	if (!RemoteParseUri(lpszSrcUri, src) || !RemoteParseUri(lpszDstUri, dst)) {
		err = L"invalid ssh path";
		return false;
	}
	if (KeyOf(src) != KeyOf(dst)) {
		err = L"cannot move between two servers";
		return false;
	}
	const std::string cmd = "mv -f -- " + ShQuote(src.path) + " " + ShQuote(dst.path);
	std::string out;
	DWORD rc = 0;
	if (!RunShell(lpszSrcUri, cmd, out, rc, 30000, err)) {
		return false;
	}
	if (rc != 0) {
		err = FailDetail(L"cannot rename the remote entry");
		return false;
	}
	return true;
}

//=============================================================================
// shell
//=============================================================================
std::wstring RemoteQuoteWord(LPCWSTR lpszText) noexcept {
	if (lpszText == nullptr || *lpszText == L'\0') {
		return L"''";
	}
	return FromUtf8(ShQuote(lpszText));
}

bool RemoteRunCommand(LPCWSTR lpszUri, LPCWSTR lpszCommand, std::string &out, DWORD &rc, DWORD timeoutMs, std::wstring &err) noexcept {
	out.clear();
	rc = 0;
	err.clear();
	if (lpszCommand == nullptr || *lpszCommand == L'\0') {
		return false;
	}
	return RunShell(lpszUri, ToUtf8(std::wstring(lpszCommand)), out, rc, timeoutMs, err);
}

//=============================================================================
// terminal / askpass
//=============================================================================
bool RemoteBuildSshCommand(LPCWSTR lpszUri, bool bTty, bool bCdPath, LPWSTR pszCmd, int cchCmd) noexcept {
	if (pszCmd == nullptr || cchCmd <= 0) {
		return false;
	}
	pszCmd[0] = L'\0';
	RemoteTarget t;
	if (!RemoteParseUri(lpszUri, t)) {
		return false;
	}
	std::wstring cmd = L"\"" + SshProgram() + L"\"";
	cmd += bTty ? L" -tt" : L" -T";
	cmd += L" -o StrictHostKeyChecking=accept-new -o ConnectTimeout=15 -o ServerAliveInterval=30";
	if (t.port > 0) {
		cmd += L" -p " + std::to_wstring(t.port);
	}
	if (!t.user.empty()) {
		cmd += L" -l \"" + t.user + L"\"";
	}
	cmd += L" \"" + t.host + L"\"";
	if (bCdPath) {
		// start a login shell inside the remote folder
		cmd += L" \"cd ";
		cmd += FromUtf8(ShQuote(t.path));
		cmd += L" 2>/dev/null; exec \\\"${SHELL:-/bin/sh}\\\" -l\"";
	}
	lstrcpynW(pszCmd, cmd.c_str(), cchCmd);
	return true;
}

// ssh.exe spawns this executable as its askpass helper; no matter what it asks,
// such a call must never fall through to starting the editor
static bool AskpassParentIsSsh() noexcept {
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE) {
		return false;
	}
	PROCESSENTRY32W pe;
	memset(&pe, 0, sizeof(pe));
	pe.dwSize = sizeof(pe);
	DWORD ppid = 0;
	if (Process32FirstW(snap, &pe)) {
		do {
			if (pe.th32ProcessID == GetCurrentProcessId()) {
				ppid = pe.th32ParentProcessID;
				break;
			}
		} while (Process32NextW(snap, &pe));
	}
	bool bSsh = false;
	if (ppid != 0) {
		memset(&pe, 0, sizeof(pe));
		pe.dwSize = sizeof(pe);
		if (Process32FirstW(snap, &pe)) {
			do {
				if (pe.th32ProcessID == ppid) {
					bSsh = (_wcsicmp(pe.szExeFile, L"ssh.exe") == 0);
					break;
				}
			} while (Process32NextW(snap, &pe));
		}
	}
	CloseHandle(snap);
	return bSsh;
}

static void AskpassWriteStdout(const char *text, size_t len) noexcept {
	HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
	if (hOut != nullptr && hOut != INVALID_HANDLE_VALUE) {
		DWORD written = 0;
		WriteFile(hOut, text, static_cast<DWORD>(len), &written, nullptr);
	}
}

int RemoteAskpassMain() noexcept {
	WCHAR path[MAX_PATH * 4];
	const DWORD n = GetEnvironmentVariableW(L"NOTACODE_ASKPASS_FILE", path, COUNTOF(path));
	if (n == 0 || n >= COUNTOF(path)) {
		return -1;
	}
	// ssh.exe passes the prompt as the only command line argument; a normal
	// startup (a file to open, or nothing) must not be taken for an askpass call
	LPCWSTR cmdLine = GetCommandLineW();
	bool bPasswordPrompt = false;
	bool bColon = false;
	bool bConfirm = false;
	if (cmdLine != nullptr) {
		std::wstring lower(cmdLine);
		for (WCHAR &ch : lower) {
			ch = static_cast<WCHAR>(towlower(ch));
		}
		bPasswordPrompt = (lower.find(L"password") != std::wstring::npos || lower.find(L"passphrase") != std::wstring::npos);
		bColon = (lower.find(L':') != std::wstring::npos || lower.find(L'?') != std::wstring::npos);
		// host key question of a first connection: answer yes, like
		// StrictHostKeyChecking=accept-new would
		bConfirm = (lower.find(L"continue connecting") != std::wstring::npos || lower.find(L"yes/no") != std::wstring::npos);
	}
	const bool bSshParent = AskpassParentIsSsh();
	if (!bSshParent && !(bColon && (bPasswordPrompt || bConfirm))) {
		return -1;
	}
	if (bConfirm) {
		AskpassWriteStdout("yes\r\n", 5);
		return 0;
	}
	std::string pass;
	HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
	if (h != INVALID_HANDLE_VALUE) {
		char buf[2048];
		DWORD got = 0;
		while (ReadFile(h, buf, sizeof(buf), &got, nullptr) && got > 0) {
			pass.append(buf, got);
			if (pass.size() > 1024) {
				break;
			}
		}
		CloseHandle(h);
	}
	while (!pass.empty() && (pass.back() == '\n' || pass.back() == '\r')) {
		pass.pop_back();
	}
	pass += "\r\n";
	AskpassWriteStdout(pass.data(), pass.size());
	return 0;
}
