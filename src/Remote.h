// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Remote.h - SSH remote workspace (ssh://user@host:port/path)
//
// A remote folder is addressed by a URI and can be used anywhere a local
// workspace folder is used. All file operations are performed over one
// long-lived `ssh.exe` process (see Remote.cpp), so no extra runtime /
// library is needed beyond the OpenSSH client shipped with Windows 10+.
//======================================================================
#pragma once

#include <windows.h>
#include <string>
#include <vector>

// "ssh://[user@]host[:port]/remote/path" (no trailing slash)
struct RemoteTarget {
	std::wstring user;
	std::wstring host;
	int port = 22;
	std::wstring path;		// POSIX path on the remote host
};

//---------------------------------------------------------------- URI helpers
bool RemoteIsPath(LPCWSTR lpszPath) noexcept;
// Converts stray backslash separators of a remote URI to '/'. Local paths are untouched.
void RemoteNormalizeSlashes(std::wstring &path) noexcept;
bool RemoteParseUri(LPCWSTR lpszUri, RemoteTarget &out) noexcept;
std::wstring RemoteMakeUri(const RemoteTarget &t) noexcept;
std::wstring RemoteJoin(LPCWSTR lpszDir, LPCWSTR lpszName) noexcept;	// '/' for remote, '\' for local
std::wstring RemoteParent(LPCWSTR lpszUri) noexcept;
std::wstring RemoteBaseName(LPCWSTR lpszUri) noexcept;					// for title / tab labels
LPCWSTR RemoteBaseNamePtr(LPCWSTR lpszPath) noexcept;					// local path returns PathFindFileName

//---------------------------------------------------------------- ssh environments
// A named, reusable SSH connection configured by hand in NotaCode.ini:
//   [SshEnvs]
//   <name>=<host>|<port>|<user>|<folder>     (port / user / folder optional)
//   u20=100.85.88.60|2222|tt|/home/tt
struct RemoteSshEnv {
	std::wstring name;
	std::wstring host;
	std::wstring user;
	std::wstring folder;
	int port = 22;
};
// Reads the [SshEnvs] section of lpszIniFile (in file order).
void RemoteSshEnvLoad(LPCWSTR lpszIniFile, std::vector<RemoteSshEnv> &out) noexcept;
bool RemoteSshEnvFind(LPCWSTR lpszIniFile, LPCWSTR lpszName, RemoteSshEnv &out) noexcept;
std::wstring RemoteSshEnvUri(const RemoteSshEnv &env) noexcept;		// "ssh://user@host:port/"
// Adds the [SshEnvs] section with a header comment when the section is missing.
void RemoteSshEnvEnsureSection(LPCWSTR lpszIniFile) noexcept;

//---------------------------------------------------------------- connection
void RemoteSetPassword(LPCWSTR lpszUri, LPCWSTR lpszPassword) noexcept;
std::wstring RemoteGetPassword(LPCWSTR lpszUri) noexcept;
void RemoteDisconnect() noexcept;
bool RemoteIsConnected(LPCWSTR lpszUri) noexcept;
// Connects to (or reuses the connection of) the host in lpszUri.
bool RemoteEnsureConnected(LPCWSTR lpszUri, std::wstring &err) noexcept;

//---------------------------------------------------------------- file system
struct RemoteEntry {
	std::wstring name;
	bool bDir;
};

bool RemoteListDir(LPCWSTR lpszUri, std::vector<RemoteEntry> &dirs, std::vector<RemoteEntry> &files, std::wstring &err) noexcept;
bool RemoteHasEntries(LPCWSTR lpszUri) noexcept;
bool RemoteIsDir(LPCWSTR lpszUri) noexcept;
bool RemoteFileExists(LPCWSTR lpszUri) noexcept;
bool RemoteReadFile(LPCWSTR lpszUri, std::string &data, std::wstring &err) noexcept;
bool RemoteWriteFile(LPCWSTR lpszUri, LPCSTR lpData, size_t cbData, std::wstring &err) noexcept;
bool RemoteHomeDir(LPCWSTR lpszUri, std::wstring &out) noexcept;		// "$HOME" of the login shell
bool RemoteCreateFile(LPCWSTR lpszUri, std::wstring &err) noexcept;		// exclusive create (empty)
bool RemoteMkdir(LPCWSTR lpszUri, std::wstring &err) noexcept;
bool RemoteDelete(LPCWSTR lpszUri, bool bRecursive, std::wstring &err) noexcept;
bool RemoteRename(LPCWSTR lpszSrcUri, LPCWSTR lpszDstUri, std::wstring &err) noexcept;

//---------------------------------------------------------------- shell
// POSIX shell single quoted word (kept as a wide string, UTF-8 bytes inside)
std::wstring RemoteQuoteWord(LPCWSTR lpszText) noexcept;
// Runs one POSIX shell command over the ssh session of lpszUri: out = stdout,
// rc = exit status of the command.
bool RemoteRunCommand(LPCWSTR lpszUri, LPCWSTR lpszCommand, std::string &out, DWORD &rc, DWORD timeoutMs, std::wstring &err) noexcept;

//---------------------------------------------------------------- terminal / askpass
// "ssh.exe [-tt] [-R 6010:127.0.0.1:6000] -p PORT [-l USER] HOST [remote command]"
// (empty when not remote); bX11 tunnels remote DISPLAY=127.0.0.1:10 to the local X server.
bool RemoteBuildSshCommand(LPCWSTR lpszUri, bool bTty, bool bCdPath, LPWSTR pszCmd, int cchCmd, bool bX11 = false) noexcept;
// ssh askpass helper entry point: returns the exit code when this process was
// started by ssh.exe as the askpass program, -1 otherwise.
int RemoteAskpassMain() noexcept;
