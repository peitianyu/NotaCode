// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// Workspace.cpp - "open folder" workspace root (M1)
//
// The workspace folder is used by:
//   - file tree root (M2)
//   - terminal working directory (M3)
//   - open/save dialog initial directory
//   - hax agent cwd (P7)
//======================================================================
#include <windows.h>
#include <algorithm>
#include <windowsx.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>
#include "SciCall.h"
#include "config.h"
#include "Helpers.h"
#include "NotaCode.h"
#include "Panel.h"
#include "Workspace.h"
#include "Remote.h"
#include "FileTree.h"
#include "ShellMenu.h"
#include "AgentPanel.h"
#include "Terminal.h"
#include "RecentView.h"
#include "Tabs.h"
#include "UiDialog.h"
#include "UiTheme.h"
#include "NotaUtil.h"
#include "DarkMode.h"
#include "resource.h"

extern HWND hwndMain;
extern HWND hwndStatus;
void NotaCodeSetTerminalShell(LPCWSTR shell) noexcept;
static bool WorkspaceOpenRemoteFolderDlg(HWND hwnd) noexcept;

static WCHAR szWorkspaceFolder[MAX_PATH] = L"";
static WorkspaceSshProfile g_sshProfile = { L"", L"", L"", 22 };
// name of the [SshEnvs] entry the current remote workspace belongs to
static std::wstring g_sshEnvName;
// true until startup finishes: the workspace restored from the ini file must not
// open the SSH connection dialog before the command line folder is applied
static bool g_workspaceStartup = true;

namespace {
// hourglass while a network operation runs on the UI thread
struct WaitCursor {
	HCURSOR hOld;
	WaitCursor() noexcept : hOld(SetCursor(LoadCursorW(nullptr, IDC_WAIT))) {}
	~WaitCursor() { SetCursor(hOld); }
};
}

LPCWSTR WorkspaceGetFolder() noexcept {
	return szWorkspaceFolder;
}

LPCWSTR WorkspaceCurrentSshEnv() noexcept {
	return g_sshEnvName.c_str();
}

void WorkspaceSetCurrentSshEnv(LPCWSTR lpszName) noexcept {
	g_sshEnvName = (lpszName != nullptr) ? lpszName : L"";
}

static void WorkspaceEnsureRemoteConnected() noexcept;

static void WorkspaceNormalize() noexcept {
	if (RemoteIsPath(szWorkspaceFolder)) {
		// "ssh://user@host:port/folder": '/' separators, no trailing slash
		for (WCHAR *p = szWorkspaceFolder; *p != L'\0'; ++p) {
			if (*p == L'\\') {
				*p = L'/';
			}
		}
		const int rlen = lstrlen(szWorkspaceFolder);
		if (rlen > 8 && szWorkspaceFolder[rlen - 1] == L'/') {
			szWorkspaceFolder[rlen - 1] = L'\0';
		}
		return;
	}
	const int len = lstrlen(szWorkspaceFolder);
	// strip trailing backslash unless it is a drive root like "C:\"
	if (len > 3 && szWorkspaceFolder[len - 1] == L'\\') {
		szWorkspaceFolder[len - 1] = L'\0';
	}
}

void WorkspaceLoad(LPCWSTR lpszFolder) noexcept {
	if (lpszFolder == nullptr) {
		szWorkspaceFolder[0] = L'\0';
		return;
	}
	lstrcpyn(szWorkspaceFolder, lpszFolder, COUNTOF(szWorkspaceFolder));
	WorkspaceNormalize();
}

namespace {
// Switching between a local folder and an SSH folder (or back): a file that was
// open in the old workspace is reopened at the same relative path in the new
// workspace when it exists there, so the other environment's files never stay
// on screen. Returns empty when there is no corresponding file.
std::wstring WorkspaceMapFileTo(const std::wstring &oldRoot, const std::wstring &newRoot, const std::wstring &file) noexcept {
	if (oldRoot.empty() || newRoot.empty() || file.empty()) return std::wstring();
	if (_wcsicmp(oldRoot.c_str(), newRoot.c_str()) == 0) return std::wstring();
	const bool oldRemote = RemoteIsPath(oldRoot.c_str());
	const bool newRemote = RemoteIsPath(newRoot.c_str());
	if (oldRemote == newRemote) return std::wstring();	// only local <-> ssh switches
	const size_t rootLen = oldRoot.size();
	if (file.size() <= rootLen + 1) return std::wstring();
	if (_wcsnicmp(file.c_str(), oldRoot.c_str(), rootLen) != 0) return std::wstring();
	const WCHAR sep = file[rootLen];
	if (sep != L'\\' && sep != L'/') return std::wstring();
	std::wstring rel = file.substr(rootLen + 1);
	if (newRemote) {
		for (WCHAR &ch : rel) {
			if (ch == L'\\') ch = L'/';
		}
		const std::wstring target = RemoteJoin(newRoot.c_str(), rel.c_str());
		return RemoteFileExists(target.c_str()) ? target : std::wstring();
	}
	for (WCHAR &ch : rel) {
		if (ch == L'/') ch = L'\\';
	}
	std::wstring target = newRoot;
	if (!target.empty() && target.back() != L'\\') target += L'\\';
	target += rel;
	const DWORD attr = GetFileAttributesW(target.c_str());
	if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) return std::wstring();
	return target;
}
}
void WorkspaceRefreshUI() noexcept {
	if (!g_workspaceStartup && RemoteIsPath(szWorkspaceFolder)) {
		// remote workspace restored from the ini / recent list: ask for the
		// password when there is no key / agent / cached password to reuse
		WorkspaceEnsureRemoteConnected();
	}
	if (hwndStatus != nullptr) {
		// the flexible (empty) status bar part shows the workspace root
		StatusSetText(hwndStatus, StatusItem_Empty, szWorkspaceFolder);
	}
	// the terminal environment label follows the workspace: an SSH folder runs
	// the remote session ("SSH: <env>") instead of the local shell
	UpdateStatusBarCache(StatusItem_Terminal);
	UpdateStatusbar();
	FileTreeSetRoot(szWorkspaceFolder);
	AgentPanelOnWorkspaceChanged();
	TerminalOnWorkspaceChanged();
	WelcomeViewOnWorkspaceChanged();
	UpdateWindowTitle();	// untitled window title shows the folder name
}

void WorkspaceSetFolder(LPCWSTR lpszFolder) noexcept {
	const std::wstring oldFolder = szWorkspaceFolder;
	const bool bInitialized = NotaCodeIsInitialized();
	std::vector<std::wstring> oldFiles;
	if (bInitialized && !oldFolder.empty()) {
		TabsSaveWorkspaceState(oldFolder.c_str());
		TabOpenDoc docs[64];
		const int n = TabsGetOpenDocs(docs, 64);
		for (int i = 0; i < n; ++i) {
			if (docs[i].file[0] != L'\0') oldFiles.push_back(docs[i].file);
		}
	}
	WorkspaceLoad(lpszFolder);
	if (!RemoteIsPath(szWorkspaceFolder)) {
		// leaving a remote folder closes its ssh session
		RemoteDisconnect();
		g_sshEnvName.clear();
	}
	if (NotaCodeIsInitialized() && !RemoteIsPath(szWorkspaceFolder)) {
		WCHAR distro[128] = L"";
		WCHAR curDistro[128] = L"";
		if (WslUncSplitPath(szWorkspaceFolder, distro, COUNTOF(distro), nullptr, 0)
				&& (!TerminalCurrentWslDistroName(curDistro, COUNTOF(curDistro)) || _wcsicmp(curDistro, distro) != 0)) {
			WCHAR shell[600];
			TerminalMakeWslShell(distro, shell, COUNTOF(shell));
			NotaCodeSetTerminalShell(shell);
		}
	}
	WorkspaceRefreshUI();
	if (szWorkspaceFolder[0] != L'\0') {
		if (!RemoteIsPath(szWorkspaceFolder)) {
			// remember it for the taskbar jump list ("最近常用") + the in-app list
			ShellFoldersAdd(szWorkspaceFolder);
		}
		RecentItemsRecord(szWorkspaceFolder, true);	// also refreshes the jump list
	}
	if (bInitialized && _wcsicmp(oldFolder.c_str(), szWorkspaceFolder) != 0) {
		const bool restored = TabsRestoreWorkspaceState(szWorkspaceFolder, true);
		if (!restored) {
			// target workspace has no saved tabs: show the corresponding files
			// of the old workspace instead (local <-> ssh)
			for (int i = static_cast<int>(oldFiles.size()) - 1; i >= 0; --i) {
				const std::wstring mapped = WorkspaceMapFileTo(oldFolder, szWorkspaceFolder, oldFiles[static_cast<size_t>(i)]);
				if (!mapped.empty()) FileLoad(FileLoadFlag_Default, mapped.c_str());
			}
		}
	}
}

bool WorkspaceWslPathFromLocal(LPCWSTR lpszLocal, LPCWSTR lpszDistro, LPWSTR pszOut, int cchOut) noexcept {
	if (lpszLocal == nullptr || pszOut == nullptr || cchOut <= 0) return false;
	if (WslUncSplitPath(lpszLocal, nullptr, 0, nullptr, 0)) {
		lstrcpynW(pszOut, lpszLocal, cchOut);
		return true;
	}
	if (lpszDistro == nullptr || *lpszDistro == L'\0') return false;
	WCHAR wsl[MAX_PATH + 32];
	if (!WslPathFromWinPath(lpszLocal, wsl, COUNTOF(wsl))) return false;
	std::wstring unc = std::wstring(L"\\\\wsl.localhost\\") + lpszDistro;
	for (WCHAR *p = wsl; *p != L'\0'; ++p) {
		unc += (*p == L'/') ? L'\\' : *p;
	}
	if (static_cast<int>(unc.size()) >= cchOut) return false;
	lstrcpynW(pszOut, unc.c_str(), cchOut);
	return true;
}

static bool WorkspaceOpenFolderDlgLocal(HWND hwnd, LPCWSTR lpszWslDistro) noexcept {
	IFileOpenDialog *pDlg = nullptr;
	const HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pDlg));
	if (FAILED(hr) || pDlg == nullptr) {
		return false;
	}
	DWORD dwOptions = 0;
	pDlg->GetOptions(&dwOptions);
	pDlg->SetOptions(dwOptions | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
	if (lpszWslDistro != nullptr && *lpszWslDistro != L'\0') {
		std::wstring initial;
		WCHAR curDistro[128] = L"", curLinux[MAX_PATH] = L"";
		if (WslUncSplitPath(szWorkspaceFolder, curDistro, COUNTOF(curDistro), curLinux, COUNTOF(curLinux))
				&& _wcsicmp(curDistro, lpszWslDistro) == 0) {
			initial = szWorkspaceFolder;
		} else {
			const std::wstring root = std::wstring(L"\\\\wsl.localhost\\") + lpszWslDistro;
			const std::wstring home = root + L"\\home";
			initial = (GetFileAttributesW(home.c_str()) != INVALID_FILE_ATTRIBUTES) ? home : root;
		}
		IShellItem *pFolder = nullptr;
		if (SUCCEEDED(SHCreateItemFromParsingName(initial.c_str(), nullptr, IID_IShellItem, reinterpret_cast<void **>(&pFolder)))) {
			pDlg->SetFolder(pFolder);
			pFolder->Release();
		}
		WCHAR title[256];
		wsprintfW(title, UiText(L"Open Folder in WSL: %s", L"在 WSL 中打开文件夹：%s"), lpszWslDistro);
		pDlg->SetTitle(title);
	}
	bool bOk = false;
	if (SUCCEEDED(pDlg->Show(hwnd))) {
		IShellItem *pItem = nullptr;
		if (SUCCEEDED(pDlg->GetResult(&pItem))) {
			PWSTR pszPath = nullptr;
			if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &pszPath))) {
				std::wstring selected = pszPath;
				static const WCHAR kDollar[] = L"\\\\wsl$\\";
				static const WCHAR kLocal[] = L"\\\\wsl.localhost\\";
				if (_wcsnicmp(selected.c_str(), kDollar, COUNTOF(kDollar) - 1) == 0) {
					selected = std::wstring(kLocal) + selected.substr(COUNTOF(kDollar) - 1);
				}
				if (lpszWslDistro != nullptr && *lpszWslDistro != L'\0') {
					WCHAR mapped[2 * MAX_PATH];
					if (WorkspaceWslPathFromLocal(selected.c_str(), lpszWslDistro, mapped, COUNTOF(mapped))) {
						selected = mapped;
					}
				}
				WorkspaceSetFolder(selected.c_str());
				CoTaskMemFree(pszPath);
				bOk = true;
			}
			pItem->Release();
		}
	}
	pDlg->Release();
	if (bOk && !PanelIsVisible(PanelSlot_Sidebar)) {
		PanelToggle(PanelSlot_Sidebar, hwndMain);
		FileTreeFocus();
	}
	return bOk;
}

namespace {

enum {
	kWfList = 100,
	kWfPath,
	kWfGo,
	kWfUp,
	kWfRoot,
	kWfLocal,
	kWfOpen,
	kWfCancel,
};

struct WslFolderDlgState {
	HWND hwnd = nullptr;
	HWND list = nullptr;
	HWND path = nullptr;
	HWND btnGo = nullptr;
	HWND btnUp = nullptr;
	HWND btnRoot = nullptr;
	HWND btnLocal = nullptr;
	HWND btnOpen = nullptr;
	HWND btnCancel = nullptr;
	std::wstring distro;
	std::wstring linuxPath;
	bool done = false;
	bool accepted = false;
	bool wantLocal = false;
};

std::wstring WslUncFromLinux(const std::wstring &distro, const std::wstring &linux) noexcept {
	std::wstring unc = std::wstring(L"\\\\wsl.localhost\\") + distro;
	for (WCHAR ch : linux) {
		unc += (ch == L'/') ? L'\\' : ch;
	}
	return unc;
}

std::wstring WslWorkspaceRootFromLinux(const std::wstring &distro, const std::wstring &linux) noexcept {
	WCHAR win[2 * MAX_PATH] = L"";
	if (WinPathFromWslPath(linux.c_str(), distro.c_str(), win, COUNTOF(win)) && win[0] != L'\0' && win[1] == L':') {
		return win;
	}
	return WslUncFromLinux(distro, linux);
}

std::wstring WslJoinPath(const std::wstring &dir, const std::wstring &name) noexcept {
	if (dir.empty() || dir == L"/") return L"/" + name;
	if (dir.back() == L'/') return dir + name;
	return dir + L"/" + name;
}

std::wstring WslParentPath(const std::wstring &path) noexcept {
	if (path.empty() || path == L"/") return std::wstring();
	std::wstring t = path;
	while (t.size() > 1 && t.back() == L'/') t.pop_back();
	const size_t pos = t.rfind(L'/');
	if (pos == std::wstring::npos || pos == 0) return L"/";
	return t.substr(0, pos);
}

std::wstring WslNormalizeLinuxPath(const std::wstring &input, const std::wstring &distro) noexcept {
	size_t a = 0, b = input.size();
	while (a < b && (input[a] == L' ' || input[a] == L'	')) ++a;
	while (b > a && (input[b - 1] == L' ' || input[b - 1] == L'	')) --b;
	if (a >= b) return std::wstring();
	const std::wstring raw = input.substr(a, b - a);
	WCHAR d[128] = L"", l[1024] = L"";
	if (WslUncSplitPath(raw.c_str(), d, COUNTOF(d), l, COUNTOF(l))) {
		if (_wcsicmp(d, distro.c_str()) != 0) return std::wstring();
		return l;
	}
	if (raw.size() >= 2 && raw[1] == L':') {
		WCHAR linuxPath[1024] = L"";
		if (WslPathFromWinPath(raw.c_str(), linuxPath, COUNTOF(linuxPath))) {
			return linuxPath;
		}
		return std::wstring();
	}
	std::wstring p = raw;
	for (WCHAR &ch : p) {
		if (ch == L'\\') ch = L'/';
	}
	if (p.empty() || p[0] != L'/') {
		p = L"/" + p;
	}
	std::vector<std::wstring> parts;
	size_t start = 1;
	while (start <= p.size()) {
		size_t end = p.find(L'/', start);
		if (end == std::wstring::npos) end = p.size();
		const std::wstring seg = p.substr(start, end - start);
		if (!seg.empty() && seg != L".") {
			if (seg == L"..") {
				if (!parts.empty()) parts.pop_back();
			} else {
				parts.push_back(seg);
			}
		}
		if (end == p.size()) break;
		start = end + 1;
	}
	std::wstring out = L"/";
	for (size_t i = 0; i < parts.size(); ++i) {
		if (i != 0) out += L'/';
		out += parts[i];
	}
	return out;
}

const std::wstring &WslExeForPicker() noexcept {
	static std::wstring exe;
	static bool lookedUp = false;
	if (!lookedUp) {
		lookedUp = true;
		WCHAR buf[MAX_PATH];
		if (SearchPathW(nullptr, L"wsl.exe", nullptr, COUNTOF(buf), buf, nullptr) != 0) {
			exe = buf;
		}
	}
	return exe;
}

std::wstring WslQuoteArg(const std::wstring &arg) noexcept {
	if (!arg.empty() && arg.find_first_of(L" 	\"	\"") == std::wstring::npos) {
		return arg;
	}
	return L"\"" + arg + L"\"";
}

bool WslRunCapture(const std::wstring &distro, const std::wstring &linuxPath, std::string &out, DWORD &exitCode) noexcept {
	out.clear();
	exitCode = 1;
	const std::wstring &exe = WslExeForPicker();
	if (exe.empty()) return false;
	const std::wstring cmdline = L"\"" + exe + L"\" -d " + WslQuoteArg(distro)
			+ L" -- ls -1Ap --color=never -- " + WslQuoteArg(linuxPath);

	SECURITY_ATTRIBUTES sa;
	memset(&sa, 0, sizeof(sa));
	sa.nLength = sizeof(sa);
	sa.bInheritHandle = TRUE;
	HANDLE rd = nullptr, wr = nullptr;
	if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
	SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
	const HANDLE nulIn = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
		&sa, OPEN_EXISTING, 0, nullptr);
	const HANDLE nulErr = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
		&sa, OPEN_EXISTING, 0, nullptr);

	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	memset(&si, 0, sizeof(si));
	memset(&pi, 0, sizeof(pi));
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	si.hStdInput = nulIn;
	si.hStdOutput = wr;
	si.hStdError = nulErr;

	std::wstring mutableCmd = cmdline;
	const BOOL created = CreateProcessW(nullptr, &mutableCmd[0], nullptr, nullptr, TRUE,
		CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
	CloseHandle(wr);
	if (!created) {
		CloseHandle(rd);
		if (nulIn != INVALID_HANDLE_VALUE) CloseHandle(nulIn);
		if (nulErr != INVALID_HANDLE_VALUE) CloseHandle(nulErr);
		return false;
	}
	CloseHandle(pi.hThread);

	char chunk[8192];
	for (;;) {
		DWORD got = 0;
		if (!ReadFile(rd, chunk, sizeof(chunk), &got, nullptr) || got == 0) break;
		out.append(chunk, got);
		if (out.size() > (8u << 20)) break;
	}
	CloseHandle(rd);
	if (nulIn != INVALID_HANDLE_VALUE) CloseHandle(nulIn);
	if (nulErr != INVALID_HANDLE_VALUE) CloseHandle(nulErr);
	if (WaitForSingleObject(pi.hProcess, 15000) != WAIT_OBJECT_0) {
		TerminateProcess(pi.hProcess, 1);
		WaitForSingleObject(pi.hProcess, 1000);
	}
	GetExitCodeProcess(pi.hProcess, &exitCode);
	CloseHandle(pi.hProcess);
	return true;
}

bool WslListDir(const std::wstring &distro, const std::wstring &linuxPath,
	std::vector<std::wstring> &dirs, std::vector<std::wstring> &files, std::wstring &err) noexcept {
	dirs.clear();
	files.clear();
	err.clear();
	std::string raw;
	DWORD exitCode = 0;
	if (!WslRunCapture(distro, linuxPath, raw, exitCode)) {
		err = UiText(L"wsl.exe was not found on PATH.", L"未在 PATH 中找到 wsl.exe。");
		return false;
	}
	if (exitCode != 0) {
		WCHAR msg[320];
		wsprintfW(msg, UiText(L"Cannot read folder: %s", L"无法读取文件夹：%s"), linuxPath.c_str());
		err = msg;
		return false;
	}
	std::wstring text;
	if (!raw.empty()) {
		const int n = MultiByteToWideChar(CP_UTF8, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
		if (n > 0) {
			text.resize(static_cast<size_t>(n));
			MultiByteToWideChar(CP_UTF8, 0, raw.data(), static_cast<int>(raw.size()), &text[0], n);
		}
	}
	size_t pos = 0;
	while (pos < text.size()) {
		size_t nl = text.find(L'\n', pos);
		if (nl == std::wstring::npos) nl = text.size();
		std::wstring line = text.substr(pos, nl - pos);
		if (!line.empty() && line.back() == L'\r') line.pop_back();
		if (!line.empty()) {
			const bool bDir = line.back() == L'/';
			if (bDir) line.pop_back();
			if (!line.empty()) {
				(bDir ? dirs : files).push_back(line);
			}
		}
		pos = nl + 1;
	}
	auto cmp = [](const std::wstring &a, const std::wstring &b) {
		return _wcsicmp(a.c_str(), b.c_str()) < 0;
	};
	std::sort(dirs.begin(), dirs.end(), cmp);
	std::sort(files.begin(), files.end(), cmp);
	return true;
}

bool WslFolderShowDir(WslFolderDlgState *st, const std::wstring &linuxPath, bool bReportError) noexcept {
	std::vector<std::wstring> dirs, files;
	std::wstring err;
	{
		WaitCursor wait;
		if (!WslListDir(st->distro, linuxPath, dirs, files, err)) {
			if (bReportError && !err.empty()) {
				MessageBoxW(st->hwnd, err.c_str(), UiText(L"Open WSL Folder", L"打开 WSL 文件夹"), MB_OK | MB_ICONWARNING);
			}
			return false;
		}
	}
	st->linuxPath = linuxPath;
	SetWindowTextW(st->path, linuxPath.c_str());
	SendMessageW(st->list, LB_RESETCONTENT, 0, 0);
	for (const std::wstring &name : dirs) {
		const std::wstring label = name + L"/";
		const LRESULT idx = SendMessageW(st->list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
		if (idx != LB_ERR) SendMessageW(st->list, LB_SETITEMDATA, idx, 1);
	}
	for (const std::wstring &name : files) {
		const LRESULT idx = SendMessageW(st->list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
		if (idx != LB_ERR) SendMessageW(st->list, LB_SETITEMDATA, idx, 0);
	}
	return true;
}

void WslFolderGoToEdit(WslFolderDlgState *st) noexcept {
	WCHAR buf[1024];
	buf[0] = L'\0';
	GetWindowTextW(st->path, buf, COUNTOF(buf));
	const std::wstring normalized = WslNormalizeLinuxPath(buf, st->distro);
	if (normalized.empty()) {
		MessageBoxW(st->hwnd, UiText(L"Folder not found or outside this WSL distribution.",
			L"文件夹不存在或不属于当前 WSL 发行版。"),
			UiText(L"Open WSL Folder", L"打开 WSL 文件夹"), MB_OK | MB_ICONWARNING);
		SetWindowTextW(st->path, st->linuxPath.c_str());
		return;
	}
	if (!WslFolderShowDir(st, normalized, true)) {
		SetWindowTextW(st->path, st->linuxPath.c_str());
	}
	SetFocus(st->list);
	SendMessageW(st->list, LB_SETCURSEL, static_cast<WPARAM>(-1), 0);
}

void WslFolderActivateItem(WslFolderDlgState *st) noexcept {
	const int sel = static_cast<int>(SendMessageW(st->list, LB_GETCURSEL, 0, 0));
	if (sel == LB_ERR) return;
	if (SendMessageW(st->list, LB_GETITEMDATA, sel, 0) != 1) return;
	WCHAR name[512];
	name[0] = L'\0';
	SendMessageW(st->list, LB_GETTEXT, sel, reinterpret_cast<LPARAM>(name));
	std::wstring dirName = name;
	if (!dirName.empty() && dirName.back() == L'/') dirName.pop_back();
	WslFolderShowDir(st, WslJoinPath(st->linuxPath, dirName), true);
	SetFocus(st->list);
	SendMessageW(st->list, LB_SETCURSEL, static_cast<WPARAM>(-1), 0);
}

void WslFolderGoUp(WslFolderDlgState *st) noexcept {
	const std::wstring parent = WslParentPath(st->linuxPath);
	if (parent.empty()) return;
	WslFolderShowDir(st, parent, true);
	SetFocus(st->list);
	SendMessageW(st->list, LB_SETCURSEL, static_cast<WPARAM>(-1), 0);
}

void WslFolderLayout(WslFolderDlgState *st) noexcept {
	RECT rc;
	GetClientRect(st->hwnd, &rc);
	const int margin = NcScale(8);
	const int gap = NcScale(6);
	const int btnH = NcScale(24);
	const int btnW = NcScale(86);
	const int goW = NcScale(64);
	const int upW = NcScale(78);
	const int rootW = NcScale(72);
	const int localW = NcScale(118);
	const int pathH = NcScale(24);
	const int width = rc.right - rc.left;
	const int topW = width - 2 * margin - goW - gap;
	MoveWindow(st->path, margin, margin, topW, pathH, TRUE);
	MoveWindow(st->btnGo, margin + topW + gap, margin, goW, pathH, TRUE);
	const int listTop = margin + pathH + gap;
	const int bottom = rc.bottom - margin - btnH;
	MoveWindow(st->list, margin, listTop, width - 2 * margin, bottom - listTop - gap, TRUE);
	int x = margin;
	MoveWindow(st->btnUp, x, bottom, upW, btnH, TRUE);
	x += upW + gap;
	MoveWindow(st->btnRoot, x, bottom, rootW, btnH, TRUE);
	x += rootW + gap;
	MoveWindow(st->btnLocal, x, bottom, localW, btnH, TRUE);
	const int right = rc.right - margin;
	MoveWindow(st->btnCancel, right - btnW, bottom, btnW, btnH, TRUE);
	MoveWindow(st->btnOpen, right - 2 * btnW - gap, bottom, btnW, btnH, TRUE);
}

LRESULT CALLBACK WslFolderProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	WslFolderDlgState *st = reinterpret_cast<WslFolderDlgState *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	if (umsg == WM_NCCREATE) {
		const CREATESTRUCTW *cs = reinterpret_cast<const CREATESTRUCTW *>(lParam);
		st = static_cast<WslFolderDlgState *>(cs->lpCreateParams);
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
		st->hwnd = hwnd;
		return DefWindowProcW(hwnd, umsg, wParam, lParam);
	}
	if (st == nullptr) return DefWindowProcW(hwnd, umsg, wParam, lParam);
	switch (umsg) {
	case WM_CREATE: {
		const HFONT font = UiTheme_Font(UiFont_Body);
		const auto make = [&](LPCWSTR cls, LPCWSTR text, DWORD style, int id) noexcept {
			HWND h = CreateWindowExW(0, cls, text, style | WS_CHILD | WS_VISIBLE, 0, 0, 0, 0,
				hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_hInstance, nullptr);
			if (h != nullptr && font != nullptr) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
			return h;
		};
		st->path = make(L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER, kWfPath);
		st->btnGo = make(L"BUTTON", UiText(L"Go", L"转到"), BS_PUSHBUTTON, kWfGo);
		st->list = make(L"LISTBOX", L"", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_BORDER | WS_VSCROLL | WS_HSCROLL, kWfList);
		st->btnUp = make(L"BUTTON", UiText(L"Up", L"上一级"), BS_PUSHBUTTON, kWfUp);
		st->btnRoot = make(L"BUTTON", UiText(L"Root /", L"根目录 /"), BS_PUSHBUTTON, kWfRoot);
		st->btnLocal = make(L"BUTTON", UiText(L"Local Folder...", L"本地文件夹..."), BS_PUSHBUTTON, kWfLocal);
		st->btnOpen = make(L"BUTTON", UiText(L"Open", L"打开"), BS_DEFPUSHBUTTON, kWfOpen);
		st->btnCancel = make(L"BUTTON", UiText(L"Cancel", L"取消"), BS_PUSHBUTTON, kWfCancel);
		WslFolderLayout(st);
		if (!WslFolderShowDir(st, st->linuxPath, false)) {
			WslFolderShowDir(st, L"/", false);
		} else if (SendMessageW(st->list, LB_GETCOUNT, 0, 0) == 0 && st->linuxPath != L"/") {
			std::wstring parent = WslParentPath(st->linuxPath);
			if (parent.empty()) parent = L"/";
			WslFolderShowDir(st, parent, false);
		}
		SetFocus(st->list);
		return 0;
	}
	case WM_SIZE:
		WslFolderLayout(st);
		return 0;
	case WM_COMMAND: {
		const int id = LOWORD(wParam);
		const int code = HIWORD(wParam);
		if (id == kWfList && code == LBN_DBLCLK) {
			WslFolderActivateItem(st);
			return 0;
		}
		if (id == kWfGo) {
			WslFolderGoToEdit(st);
		} else if (id == kWfOpen || id == IDOK) {
			st->accepted = true;
			st->done = true;
			DestroyWindow(hwnd);
		} else if (id == kWfCancel || id == IDCANCEL) {
			st->done = true;
			DestroyWindow(hwnd);
		} else if (id == kWfLocal) {
			st->wantLocal = true;
			st->done = true;
			DestroyWindow(hwnd);
		} else if (id == kWfUp) {
			WslFolderGoUp(st);
		} else if (id == kWfRoot) {
			if (WslFolderShowDir(st, L"/", true)) {
				SetFocus(st->list);
				SendMessageW(st->list, LB_SETCURSEL, static_cast<WPARAM>(-1), 0);
			}
		}
		return 0;
	}
	case WM_KEYDOWN:
		if (wParam == VK_ESCAPE) {
			st->done = true;
			DestroyWindow(hwnd);
			return 0;
		}
		break;
	case WM_CLOSE:
			st->done = true;
			DestroyWindow(hwnd);
			return 0;
	case WM_DESTROY:
		st->hwnd = nullptr;
		return 0;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

bool WslFolderRegisterClass() noexcept {
	static bool registered = false;
	if (registered) return true;
	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.style = CS_DBLCLKS;
	wc.lpfnWndProc = WslFolderProc;
	wc.hInstance = g_hInstance;
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
	wc.lpszClassName = L"NP4WslFolderPicker";
	registered = RegisterClassExW(&wc) != 0;
	return registered;
}

}	// namespace

static bool WorkspaceOpenWslFolderDlg(HWND hwnd, LPCWSTR lpszDistro) noexcept {
	if (lpszDistro == nullptr || *lpszDistro == L'\0' || !WslFolderRegisterClass()) return false;
	WslFolderDlgState st;
	st.distro = lpszDistro;
	WCHAR d[128] = L"", linux[1024] = L"";
	if (szWorkspaceFolder[0] != L'\0' && WslUncSplitPath(szWorkspaceFolder, d, COUNTOF(d), linux, COUNTOF(linux))
			&& _wcsicmp(d, lpszDistro) == 0) {
		st.linuxPath = linux;
	} else if (szWorkspaceFolder[0] != L'\0' && !RemoteIsPath(szWorkspaceFolder)) {
		WCHAR localLinux[1024] = L"";
		if (WslPathFromWinPath(szWorkspaceFolder, localLinux, COUNTOF(localLinux))) {
			st.linuxPath = localLinux;
		}
	}
	if (st.linuxPath.empty()) st.linuxPath = L"/";
	WCHAR title[256];
	wsprintfW(title, UiText(L"Open WSL Folder - %s", L"打开 WSL 文件夹 - %s"), lpszDistro);
	const int width = NcScale(640);
	const int height = NcScale(440);
	RECT owner = { 0, 0, 0, 0 };
	if (hwnd != nullptr && IsWindow(hwnd)) GetWindowRect(hwnd, &owner);
	const int x = owner.left + ((owner.right - owner.left) - width) / 2;
	const int y = owner.top + ((owner.bottom - owner.top) - height) / 2;
	HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"NP4WslFolderPicker", title,
		WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_CLIPCHILDREN,
		x, y, width, height, hwnd, nullptr, g_hInstance, &st);
	if (dlg == nullptr) return false;
	if (hwnd != nullptr) EnableWindow(hwnd, FALSE);
	ShowWindow(dlg, SW_SHOW);
	UpdateWindow(dlg);
	MSG msg;
	while (!st.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
		if (msg.message == WM_KEYDOWN && msg.hwnd == st.path && msg.wParam == VK_RETURN) {
			WslFolderGoToEdit(&st);
			continue;
		}
		if (msg.message == WM_KEYDOWN && msg.hwnd == st.list && msg.wParam == VK_RETURN) {
			WslFolderActivateItem(&st);
			continue;
		}
		if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
			st.done = true;
			if (IsWindow(dlg)) DestroyWindow(dlg);
			break;
		}
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}
	if (IsWindow(dlg)) DestroyWindow(dlg);
	if (hwnd != nullptr) {
		EnableWindow(hwnd, TRUE);
		SetForegroundWindow(hwnd);
	}
	if (st.wantLocal) {
		return WorkspaceOpenFolderDlgLocal(hwnd, nullptr);
	}
	if (!st.accepted) return false;
	WorkspaceSetFolder(WslWorkspaceRootFromLinux(st.distro, st.linuxPath).c_str());
	if (!PanelIsVisible(PanelSlot_Sidebar)) {
		PanelToggle(PanelSlot_Sidebar, hwndMain);
	}
	FileTreeFocus();
	return true;
}

bool WorkspaceOpenFolderDlg(HWND hwnd) noexcept {
	if (RemoteIsPath(szWorkspaceFolder)) {
		return WorkspaceOpenRemoteFolderDlg(hwnd);
	}
	WCHAR wslDistro[128] = L"";
	if (!TerminalCurrentWslDistroName(wslDistro, COUNTOF(wslDistro)) || wslDistro[0] == L'\0') {
		WCHAR curDistro[128] = L"", curLinux[MAX_PATH] = L"";
		if (WslUncSplitPath(szWorkspaceFolder, curDistro, COUNTOF(curDistro), curLinux, COUNTOF(curLinux))) {
			lstrcpynW(wslDistro, curDistro, COUNTOF(wslDistro));
		}
	}
	if (wslDistro[0] != L'\0') {
		if (WorkspaceOpenWslFolderDlg(hwnd, wslDistro)) {
			return true;
		}
		return WorkspaceOpenFolderDlgLocal(hwnd, wslDistro);
	}
	return WorkspaceOpenFolderDlgLocal(hwnd, nullptr);
}

//=============================================================================
// SSH remote folder
//=============================================================================
void WorkspaceGetSshProfile(WorkspaceSshProfile &profile) noexcept {
	profile = g_sshProfile;
}

void WorkspaceSetSshProfile(const WorkspaceSshProfile &profile) noexcept {
	g_sshProfile = profile;
}

static bool WorkspaceConnectSshEx(LPCWSTR lpszHost, int port, LPCWSTR lpszUser, LPCWSTR lpszPassword, LPCWSTR lpszFolder, LPCWSTR lpszEnvName) noexcept {
	if (lpszHost == nullptr || *lpszHost == L'\0') {
		return false;
	}
	RemoteTarget t;
	t.host = lpszHost;
	t.user = (lpszUser != nullptr) ? lpszUser : L"";
	t.port = (port > 0) ? port : 22;
	t.path = L"/";
	std::wstring uri = RemoteMakeUri(t);
	if (lpszPassword != nullptr && *lpszPassword != L'\0') {
		RemoteSetPassword(uri.c_str(), lpszPassword);
	}

	std::wstring err;
	bool bOk = false;
	{
		WaitCursor wait;
		bOk = RemoteEnsureConnected(uri.c_str(), err);
		if (bOk) {
			// "~", empty or a relative folder: expand against the remote home folder
			std::wstring rel;
			if (lpszFolder != nullptr) {
				rel = lpszFolder;
			}
			while (!rel.empty() && (rel.back() == L' ' || rel.back() == L'\t')) {
				rel.pop_back();
			}
			if (rel.empty() || rel[0] == L'~' || rel[0] != L'/') {
				std::wstring home;
				if (RemoteHomeDir(uri.c_str(), home)) {
					if (rel.empty() || rel == L"~") {
						t.path = home;
					} else if (rel[0] == L'~') {
						t.path = home + rel.substr(1);
					} else {
						t.path = home + L"/" + rel;
					}
					uri = RemoteMakeUri(t);
				} else if (rel.empty()) {
					t.path = L"/";
					uri = RemoteMakeUri(t);
				}
			} else {
				t.path = rel;
				uri = RemoteMakeUri(t);
			}
			if (!RemoteIsDir(uri.c_str())) {
				err = UiText(L"The remote folder does not exist.", L"远程文件夹不存在。");
				bOk = false;
			}
		}
	}
	if (!bOk) {
		if (err.empty()) {
			err = UiText(L"Could not connect to the server.", L"无法连接到服务器。");
		}
		MessageBoxW(hwndMain, err.c_str(), UiText(L"SSH Connection", L"SSH 连接"), MB_OK | MB_ICONWARNING);
		return false;
	}

	lstrcpynW(g_sshProfile.host, lpszHost, COUNTOF(g_sshProfile.host));
	lstrcpynW(g_sshProfile.user, t.user.c_str(), COUNTOF(g_sshProfile.user));
	lstrcpynW(g_sshProfile.folder, t.path.c_str(), COUNTOF(g_sshProfile.folder));
	g_sshProfile.port = t.port;

	// which named [SshEnvs] environment does this target belong to?
	std::wstring envName = (lpszEnvName != nullptr) ? lpszEnvName : L"";
	std::vector<RemoteSshEnv> envs;
	RemoteSshEnvLoad(szIniFile, envs);
	if (envName.empty()) {
		for (const RemoteSshEnv &e : envs) {
			if (_wcsicmp(e.host.c_str(), t.host.c_str()) == 0 && e.port == t.port
				&& _wcsicmp(e.user.c_str(), t.user.c_str()) == 0) {
				envName = e.name;
				break;
			}
		}
	}
	if (envName.empty()) {
		envName = t.user.empty() ? t.host : (t.user + L"@" + t.host);
	}
	g_sshEnvName = envName;

	WorkspaceSetFolder(uri.c_str());
	if (hwndMain != nullptr && !PanelIsVisible(PanelSlot_Sidebar)) {
		PanelToggle(PanelSlot_Sidebar, hwndMain);
	}
	FileTreeFocus();
	return true;
}

namespace {

struct SshDlgParams {
	WCHAR host[128];
	WCHAR user[64];
	WCHAR password[256];
	WCHAR folder[260];
	int port;
	bool passwordOnly;
};

HWND FindSshFieldLabel(HWND dlg, HWND edit) noexcept {
	if (edit == nullptr) return nullptr;
	RECT er;
	GetWindowRect(edit, &er);
	MapWindowPoints(nullptr, dlg, reinterpret_cast<POINT *>(&er), 2);
	HWND best = nullptr;
	LONG bestRight = 0;
	for (HWND c = GetWindow(dlg, GW_CHILD); c != nullptr; c = GetWindow(c, GW_HWNDNEXT)) {
		if (c == edit) continue;
		WCHAR cls[16];
		if (GetClassNameW(c, cls, COUNTOF(cls)) == 0 || lstrcmpiW(cls, WC_STATIC) != 0) continue;
		RECT r;
		GetWindowRect(c, &r);
		MapWindowPoints(nullptr, dlg, reinterpret_cast<POINT *>(&r), 2);
		if (r.right <= er.left && r.bottom > er.top && r.top < er.bottom) {
			if (best == nullptr || r.right > bestRight) {
				best = c;
				bestRight = r.right;
			}
		}
	}
	return best;
}

void HideSshRow(HWND dlg, int editId) noexcept {
	HWND edit = GetDlgItem(dlg, editId);
	if (edit == nullptr) return;
	if (HWND label = FindSshFieldLabel(dlg, edit)) ShowWindow(label, SW_HIDE);
	ShowWindow(edit, SW_HIDE);
}

void SetSshCtrlRect(HWND dlg, HWND ctrl, int x, int y, int cx, int cy) noexcept {
	if (ctrl == nullptr) return;
	RECT r = { x, y, x + cx, y + cy };
	MapDialogRect(dlg, &r);
	SetWindowPos(ctrl, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

const UINT_PTR kSshPassSubclassId = 0x53534850;	// 'SSHP'

void PaintSshPassCue(HWND hwnd) noexcept {
	if (GetWindowTextLengthW(hwnd) != 0) return;
	RECT rc;
	GetClientRect(hwnd, &rc);
	if (rc.right <= rc.left || rc.bottom <= rc.top) return;
	HDC dc = GetDC(hwnd);
	if (dc == nullptr) return;
	HFONT font = GetWindowFont(hwnd);
	const HGDIOBJ oldFont = SelectObject(dc, font != nullptr ? font : UiTheme_Font(UiFont_Body));
	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, UiTheme_Colors().textDim);
	RECT tr = rc;
	tr.left += NcScale(3);
	DrawTextW(dc, UiText(L"Enter SSH password", L"请输入ssh密码"), -1, &tr,
		DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
	SelectObject(dc, oldFont);
	ReleaseDC(hwnd, dc);
}

LRESULT CALLBACK SshPassEditProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam,
		UINT_PTR uIdSubclass, DWORD_PTR) noexcept {
	if (umsg == WM_NCDESTROY) {
		RemoveWindowSubclass(hwnd, SshPassEditProc, uIdSubclass);
	} else if (umsg == WM_PAINT) {
		const LRESULT result = DefSubclassProc(hwnd, umsg, wParam, lParam);
		PaintSshPassCue(hwnd);
		return result;
	} else if (umsg == WM_KEYDOWN && wParam == VK_RETURN) {
		PostMessageW(GetParent(hwnd), WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), reinterpret_cast<LPARAM>(hwnd));
		return 0;
	} else if (umsg == WM_KEYDOWN && wParam == VK_ESCAPE) {
		PostMessageW(GetParent(hwnd), WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
		return 0;
	}
	return DefSubclassProc(hwnd, umsg, wParam, lParam);
}

// The host / port / user / folder come from NotaCode.ini or from the workspace URI:
// only the password is missing, so show nothing but a single password edit box.
void SetupSshPasswordOnly(HWND dlg, const SshDlgParams *) noexcept {
	HideSshRow(dlg, IDC_SSH_HOST);
	HideSshRow(dlg, IDC_SSH_PORT);
	HideSshRow(dlg, IDC_SSH_USER);
	HideSshRow(dlg, IDC_SSH_FOLDER);
	if (HWND hHint = GetDlgItem(dlg, IDC_SSH_HINT)) ShowWindow(hHint, SW_HIDE);

	const HWND hPass = GetDlgItem(dlg, IDC_SSH_PASSWORD);
	if (HWND hPassLabel = FindSshFieldLabel(dlg, hPass)) ShowWindow(hPassLabel, SW_HIDE);
	if (HWND hOk = GetDlgItem(dlg, IDOK)) ShowWindow(hOk, SW_HIDE);
	if (HWND hCancel = GetDlgItem(dlg, IDCANCEL)) ShowWindow(hCancel, SW_HIDE);
	SetSshCtrlRect(dlg, hPass, 2, 2, 232, 14);
	SetWindowSubclass(hPass, SshPassEditProc, kSshPassSubclassId, 0);

	// borderless popup: no caption / border, sized to just the input box
	const LONG_PTR style = GetWindowLongPtrW(dlg, GWL_STYLE);
	SetWindowLongPtrW(dlg, GWL_STYLE,
		(style & ~(WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_DLGFRAME | WS_BORDER)) | WS_POPUP);
	SetWindowLongPtrW(dlg, GWL_EXSTYLE,
		GetWindowLongPtrW(dlg, GWL_EXSTYLE) & ~WS_EX_DLGMODALFRAME);
	RECT rNew = { 0, 0, 236, 18 };
	MapDialogRect(dlg, &rNew);
	SetWindowPos(dlg, nullptr, 0, 0, rNew.right - rNew.left, rNew.bottom - rNew.top,
		SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void TrimEditText(LPWSTR psz) noexcept {
	if (psz == nullptr) return;
	LPWSTR p = psz;
	while (*p == L' ' || *p == L'\t') p++;
	if (p != psz) {
		memmove(psz, p, (lstrlenW(p) + 1) * sizeof(WCHAR));
	}
	int len = lstrlenW(psz);
	while (len > 0 && (psz[len - 1] == L' ' || psz[len - 1] == L'\t')) {
		psz[--len] = L'\0';
	}
}

INT_PTR CALLBACK SshConnectDlgProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) {
	switch (umsg) {
	case WM_INITDIALOG: {
		SshDlgParams *params = reinterpret_cast<SshDlgParams *>(lParam);
		SetWindowLongPtrW(hwnd, DWLP_USER, reinterpret_cast<LONG_PTR>(params));
		SetDlgItemTextW(hwnd, IDC_SSH_HOST, params->host);
		SetDlgItemInt(hwnd, IDC_SSH_PORT, static_cast<UINT>(params->port > 0 ? params->port : 22), FALSE);
		SetDlgItemTextW(hwnd, IDC_SSH_USER, params->user);
		SetDlgItemTextW(hwnd, IDC_SSH_FOLDER, params->folder);
		if (params->passwordOnly) {
			SetupSshPasswordOnly(hwnd, params);
		} else {
			SetDlgItemTextW(hwnd, IDC_SSH_HINT, UiText(
				L"Leave the password empty to use keys or ssh-agent. Leave the folder empty for your home folder.",
				L"密码留空则使用密钥或 ssh-agent；文件夹留空则打开远程主目录。"));
		}
		DarkMode_InitDialog(hwnd);
		if (params->passwordOnly) {
			SetFocus(GetDlgItem(hwnd, IDC_SSH_PASSWORD));
		} else if (params->host[0] == L'\0') {
			SetFocus(GetDlgItem(hwnd, IDC_SSH_HOST));
		} else if (params->folder[0] == L'\0') {
			SetFocus(GetDlgItem(hwnd, IDC_SSH_FOLDER));
		} else {
			SetFocus(GetDlgItem(hwnd, IDC_SSH_HOST));
			SendDlgItemMessageW(hwnd, IDC_SSH_HOST, EM_SETSEL, 0, -1);
		}
		return FALSE;
	}
	case WM_COMMAND:
		switch (LOWORD(wParam)) {
		case IDOK: {
			SshDlgParams *params = reinterpret_cast<SshDlgParams *>(GetWindowLongPtrW(hwnd, DWLP_USER));
			if (params == nullptr) return TRUE;
			GetDlgItemTextW(hwnd, IDC_SSH_HOST, params->host, COUNTOF(params->host));
			GetDlgItemTextW(hwnd, IDC_SSH_USER, params->user, COUNTOF(params->user));
			GetDlgItemTextW(hwnd, IDC_SSH_PASSWORD, params->password, COUNTOF(params->password));
			GetDlgItemTextW(hwnd, IDC_SSH_FOLDER, params->folder, COUNTOF(params->folder));
			BOOL bTranslated = FALSE;
			params->port = static_cast<int>(GetDlgItemInt(hwnd, IDC_SSH_PORT, &bTranslated, FALSE));
			if (!bTranslated || params->port <= 0) {
				params->port = 22;
			}
			TrimEditText(params->host);
			TrimEditText(params->user);
			TrimEditText(params->folder);
			if (params->host[0] == L'\0') {
				MessageBoxW(hwnd, UiText(L"Please enter a host name or IP address.", L"请输入主机名或 IP 地址。"),
					UiText(L"SSH Connection", L"SSH 连接"), MB_OK | MB_ICONWARNING);
				SetFocus(GetDlgItem(hwnd, IDC_SSH_HOST));
				return TRUE;
			}
			EndDialog(hwnd, IDOK);
			return TRUE;
		}
		case IDCANCEL:
			EndDialog(hwnd, IDCANCEL);
			return TRUE;
		}
		break;
	}
	return FALSE;
}

}	// namespace

static bool WorkspaceConnectSshEx(LPCWSTR lpszHost, int port, LPCWSTR lpszUser, LPCWSTR lpszPassword, LPCWSTR lpszFolder, LPCWSTR lpszEnvName) noexcept;

bool WorkspaceConnectSsh(LPCWSTR lpszHost, int port, LPCWSTR lpszUser, LPCWSTR lpszPassword, LPCWSTR lpszFolder) noexcept {
	return WorkspaceConnectSshEx(lpszHost, port, lpszUser, lpszPassword, lpszFolder, nullptr);
}

// Remote workspace is already set (restored from the ini / recent list): make
// sure a session exists, asking for the password when nothing cached works
static void WorkspaceEnsureRemoteConnected() noexcept {
	if (!RemoteIsPath(szWorkspaceFolder) || RemoteIsConnected(szWorkspaceFolder)) {
		return;
	}
	{
		WaitCursor wait;
		std::wstring err;
		if (RemoteEnsureConnected(szWorkspaceFolder, err)) {
			return;
		}
	}
	// no key / agent / cached password: ask for the password (everything prefilled)
	RemoteTarget t;
	if (!RemoteParseUri(szWorkspaceFolder, t)) {
		return;
	}
	SshDlgParams params;
	memset(&params, 0, sizeof(params));
	lstrcpynW(params.host, t.host.c_str(), COUNTOF(params.host));
	lstrcpynW(params.user, t.user.c_str(), COUNTOF(params.user));
	lstrcpynW(params.folder, t.path.c_str(), COUNTOF(params.folder));
	params.port = t.port;
	params.passwordOnly = true;
	const INT_PTR result = ThemedDialogBoxParam(g_hInstance, MAKEINTRESOURCE(IDD_SSHCONNECT), hwndMain,
		SshConnectDlgProc, reinterpret_cast<LPARAM>(&params));
	if (result == IDOK) {
		RemoteSetPassword(szWorkspaceFolder, params.password);
		SecureZeroMemory(params.password, sizeof(params.password));
		WaitCursor wait;
		std::wstring err;
		if (RemoteEnsureConnected(szWorkspaceFolder, err)) {
			lstrcpynW(g_sshProfile.host, t.host.c_str(), COUNTOF(g_sshProfile.host));
			lstrcpynW(g_sshProfile.user, t.user.c_str(), COUNTOF(g_sshProfile.user));
			lstrcpynW(g_sshProfile.folder, t.path.c_str(), COUNTOF(g_sshProfile.folder));
			g_sshProfile.port = t.port;
		} else {
			if (err.empty()) {
				err = UiText(L"Could not connect to the server.", L"无法连接到服务器。");
			}
			MessageBoxW(hwndMain, err.c_str(), UiText(L"SSH Connection", L"SSH 连接"), MB_OK | MB_ICONWARNING);
		}
	}
}

namespace {

enum {
	kRfList = 100,
	kRfPath,
	kRfUp,
	kRfLocal,
	kRfOpen,
	kRfCancel,
};

struct RemoteFolderDlgState {
	HWND hwnd = nullptr;
	HWND list = nullptr;
	HWND path = nullptr;
	HWND btnUp = nullptr;
	HWND btnLocal = nullptr;
	HWND btnOpen = nullptr;
	HWND btnCancel = nullptr;
	std::wstring uri;
	bool done = false;
	bool accepted = false;
	bool wantLocal = false;
};

void RemoteFolderLayout(RemoteFolderDlgState *st) noexcept {
	RECT rc;
	GetClientRect(st->hwnd, &rc);
	const int margin = NcScale(8);
	const int gap = NcScale(6);
	const int btnH = NcScale(24);
	const int btnW = NcScale(86);
	const int localW = NcScale(112);
	const int pathH = NcScale(22);
	const int bottom = rc.bottom - margin - btnH;
	MoveWindow(st->path, margin, margin, rc.right - rc.left - 2 * margin, pathH, TRUE);
	MoveWindow(st->list, margin, margin + pathH + gap,
		rc.right - rc.left - 2 * margin, bottom - (margin + pathH + gap) - gap, TRUE);
	int x = margin;
	MoveWindow(st->btnUp, x, bottom, btnW, btnH, TRUE);
	x += btnW + gap;
	MoveWindow(st->btnLocal, x, bottom, localW, btnH, TRUE);
	const int right = rc.right - margin;
	MoveWindow(st->btnCancel, right - btnW, bottom, btnW, btnH, TRUE);
	MoveWindow(st->btnOpen, right - 2 * btnW - gap, bottom, btnW, btnH, TRUE);
}

bool RemoteFolderLoad(RemoteFolderDlgState *st, const std::wstring &uri) noexcept {
	std::vector<RemoteEntry> dirs, files;
	std::wstring err;
	{
		WaitCursor wait;
		if (!RemoteListDir(uri.c_str(), dirs, files, err)) {
			if (!err.empty()) {
				MessageBoxW(st->hwnd, err.c_str(), UiText(L"Open Remote Folder", L"打开远程文件夹"), MB_OK | MB_ICONWARNING);
			}
			return false;
		}
	}
	st->uri = uri;
	SetWindowTextW(st->path, uri.c_str());
	SendMessageW(st->list, LB_RESETCONTENT, 0, 0);
	for (const RemoteEntry &e : dirs) {
		const std::wstring label = e.name + L"/";
		const LRESULT idx = SendMessageW(st->list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
		if (idx != LB_ERR) SendMessageW(st->list, LB_SETITEMDATA, idx, 1);
	}
	for (const RemoteEntry &e : files) {
		const LRESULT idx = SendMessageW(st->list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(e.name.c_str()));
		if (idx != LB_ERR) SendMessageW(st->list, LB_SETITEMDATA, idx, 0);
	}
	return true;
}

void RemoteFolderGoUp(RemoteFolderDlgState *st) noexcept {
	const std::wstring parent = RemoteParent(st->uri.c_str());
	if (parent.empty()) return;
	RemoteTarget cur, up;
	if (!RemoteParseUri(st->uri.c_str(), cur) || !RemoteParseUri(parent.c_str(), up)) return;
	if (up.path == cur.path) return;
	RemoteFolderLoad(st, RemoteMakeUri(up));
}

LRESULT CALLBACK RemoteFolderProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	RemoteFolderDlgState *st = reinterpret_cast<RemoteFolderDlgState *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
	if (umsg == WM_NCCREATE) {
		const CREATESTRUCTW *cs = reinterpret_cast<const CREATESTRUCTW *>(lParam);
		st = static_cast<RemoteFolderDlgState *>(cs->lpCreateParams);
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
		st->hwnd = hwnd;
		return DefWindowProcW(hwnd, umsg, wParam, lParam);
	}
	if (st == nullptr) return DefWindowProcW(hwnd, umsg, wParam, lParam);
	switch (umsg) {
	case WM_CREATE: {
		const HFONT font = UiTheme_Font(UiFont_Body);
		const auto make = [&](LPCWSTR cls, LPCWSTR text, DWORD style, int id) noexcept {
			HWND h = CreateWindowExW(0, cls, text, style | WS_CHILD | WS_VISIBLE, 0, 0, 0, 0,
				hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_hInstance, nullptr);
			if (h != nullptr && font != nullptr) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
			return h;
		};
		st->path = make(L"EDIT", L"", ES_AUTOHSCROLL | ES_READONLY | WS_BORDER, kRfPath);
		st->list = make(L"LISTBOX", L"", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_BORDER | WS_VSCROLL | WS_HSCROLL, kRfList);
		st->btnUp = make(L"BUTTON", UiText(L"Up", L"上一级"), BS_PUSHBUTTON, kRfUp);
		st->btnLocal = make(L"BUTTON", UiText(L"Local Folder...", L"本地文件夹..."), BS_PUSHBUTTON, kRfLocal);
		st->btnOpen = make(L"BUTTON", UiText(L"Open", L"打开"), BS_DEFPUSHBUTTON, kRfOpen);
		st->btnCancel = make(L"BUTTON", UiText(L"Cancel", L"取消"), BS_PUSHBUTTON, kRfCancel);
		RemoteFolderLayout(st);
		RemoteFolderLoad(st, st->uri);
		return 0;
	}
	case WM_SIZE:
		RemoteFolderLayout(st);
		return 0;
	case WM_COMMAND: {
		const int id = LOWORD(wParam);
		const int code = HIWORD(wParam);
		if (id == kRfList && code == LBN_DBLCLK) {
			const int sel = static_cast<int>(SendMessageW(st->list, LB_GETCURSEL, 0, 0));
			if (sel != LB_ERR && SendMessageW(st->list, LB_GETITEMDATA, sel, 0) == 1) {
				WCHAR name[512];
				name[0] = L'\0';
				SendMessageW(st->list, LB_GETTEXT, sel, reinterpret_cast<LPARAM>(name));
				std::wstring dirName = name;
				if (!dirName.empty() && dirName.back() == L'/') dirName.pop_back();
				RemoteFolderLoad(st, RemoteJoin(st->uri.c_str(), dirName.c_str()));
			}
			return 0;
		}
		if (id == kRfOpen || id == IDOK) {
			st->accepted = true;
			st->done = true;
			DestroyWindow(hwnd);
		} else if (id == kRfCancel || id == IDCANCEL) {
			st->done = true;
			DestroyWindow(hwnd);
		} else if (id == kRfLocal) {
			st->wantLocal = true;
			st->done = true;
			DestroyWindow(hwnd);
		} else if (id == kRfUp) {
			RemoteFolderGoUp(st);
		}
		return 0;
	}
	case WM_KEYDOWN:
		if (wParam == VK_ESCAPE) {
			st->done = true;
			DestroyWindow(hwnd);
			return 0;
		}
		break;
	case WM_CLOSE:
		st->done = true;
		DestroyWindow(hwnd);
		return 0;
	case WM_DESTROY:
		st->hwnd = nullptr;
		return 0;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

bool RemoteFolderRegisterClass() noexcept {
	static bool registered = false;
	if (registered) return true;
	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.style = CS_DBLCLKS;
	wc.lpfnWndProc = RemoteFolderProc;
	wc.hInstance = g_hInstance;
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
	wc.lpszClassName = L"NP4RemoteFolderPicker";
	registered = RegisterClassExW(&wc) != 0;
	return registered;
}

}	// namespace

static bool WorkspaceOpenRemoteFolderDlg(HWND hwnd) noexcept {
	if (!RemoteIsPath(szWorkspaceFolder)) return false;
	WorkspaceEnsureRemoteConnected();
	if (!RemoteIsConnected(szWorkspaceFolder)) return false;
	if (!RemoteFolderRegisterClass()) return false;
	RemoteFolderDlgState st;
	st.uri = szWorkspaceFolder;
	WCHAR title[384];
	RemoteTarget target;
	if (RemoteParseUri(szWorkspaceFolder, target) && !target.user.empty()) {
		wsprintfW(title, UiText(L"Open Remote Folder - %s@%s", L"打开远程文件夹 - %s@%s"), target.user.c_str(), target.host.c_str());
	} else if (RemoteParseUri(szWorkspaceFolder, target)) {
		wsprintfW(title, UiText(L"Open Remote Folder - %s", L"打开远程文件夹 - %s"), target.host.c_str());
	} else {
		lstrcpynW(title, UiText(L"Open Remote Folder", L"打开远程文件夹"), COUNTOF(title));
	}
	const int width = NcScale(600);
	const int height = NcScale(420);
	RECT owner = { 0, 0, 0, 0 };
	if (hwnd != nullptr && IsWindow(hwnd)) GetWindowRect(hwnd, &owner);
	const int x = owner.left + ((owner.right - owner.left) - width) / 2;
	const int y = owner.top + ((owner.bottom - owner.top) - height) / 2;
	HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"NP4RemoteFolderPicker", title,
		WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_CLIPCHILDREN,
		x, y, width, height, hwnd, nullptr, g_hInstance, &st);
	if (dlg == nullptr) return false;
	if (hwnd != nullptr) EnableWindow(hwnd, FALSE);
	ShowWindow(dlg, SW_SHOW);
	UpdateWindow(dlg);
	MSG msg;
	while (!st.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
		if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
			st.done = true;
			if (IsWindow(dlg)) DestroyWindow(dlg);
			break;
		}
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}
	if (IsWindow(dlg)) DestroyWindow(dlg);
	if (hwnd != nullptr) {
		EnableWindow(hwnd, TRUE);
		SetForegroundWindow(hwnd);
	}
	if (st.wantLocal) {
		return WorkspaceOpenFolderDlgLocal(hwnd, nullptr);
	}
	if (!st.accepted) return false;
	RemoteTarget t;
	if (!RemoteParseUri(st.uri.c_str(), t)) return false;
	lstrcpynW(g_sshProfile.host, t.host.c_str(), COUNTOF(g_sshProfile.host));
	lstrcpynW(g_sshProfile.user, t.user.c_str(), COUNTOF(g_sshProfile.user));
	lstrcpynW(g_sshProfile.folder, t.path.c_str(), COUNTOF(g_sshProfile.folder));
	g_sshProfile.port = t.port;
	WorkspaceSetFolder(st.uri.c_str());
	if (!PanelIsVisible(PanelSlot_Sidebar)) {
		PanelToggle(PanelSlot_Sidebar, hwndMain);
	}
	FileTreeFocus();
	return true;
}

bool WorkspaceOpenSshEnv(LPCWSTR lpszName) noexcept {
	RemoteSshEnv env;
	if (lpszName == nullptr || !RemoteSshEnvFind(szIniFile, lpszName, env)) {
		MessageBoxW(hwndMain, UiText(L"This SSH environment is not in [SshEnvs] of NotaCode.ini.",
			L"NotaCode.ini 的 [SshEnvs] 里没有这个 SSH 环境。"),
			UiText(L"SSH Connection", L"SSH 连接"), MB_OK | MB_ICONWARNING);
		return false;
	}
	// fast path: keys / ssh-agent or a password cached earlier this session
	const std::wstring uri = RemoteSshEnvUri(env);
	bool bConnected = false;
	{
		WaitCursor wait;
		std::wstring err;
		bConnected = RemoteEnsureConnected(uri.c_str(), err);
	}
	if (bConnected) {
		return WorkspaceConnectSshEx(env.host.c_str(), env.port, env.user.c_str(), L"", env.folder.c_str(), env.name.c_str());
	}
	// the password is the only missing piece: everything else is prefilled
	SshDlgParams params;
	memset(&params, 0, sizeof(params));
	lstrcpynW(params.host, env.host.c_str(), COUNTOF(params.host));
	lstrcpynW(params.user, env.user.c_str(), COUNTOF(params.user));
	lstrcpynW(params.folder, env.folder.c_str(), COUNTOF(params.folder));
	params.port = (env.port > 0) ? env.port : 22;
	params.passwordOnly = true;
	const INT_PTR result = ThemedDialogBoxParam(g_hInstance, MAKEINTRESOURCE(IDD_SSHCONNECT), hwndMain,
		SshConnectDlgProc, reinterpret_cast<LPARAM>(&params));
	bool bOk = false;
	if (result == IDOK) {
		bOk = WorkspaceConnectSshEx(params.host, params.port, params.user, params.password, params.folder, env.name.c_str());
		SecureZeroMemory(params.password, sizeof(params.password));
	}
	return bOk;
}

void WorkspaceStartupDone() noexcept {
	if (!g_workspaceStartup) return;
	g_workspaceStartup = false;
	// only the final workspace (after the command line folder was applied)
	// may open a remote connection
	if (RemoteIsPath(szWorkspaceFolder)) {
		WorkspaceRefreshUI();
	}
}

bool WorkspaceOpenSshDlg(HWND hwnd) noexcept {
	WorkspaceSshProfile profile;
	WorkspaceGetSshProfile(profile);
	SshDlgParams params;
	memset(&params, 0, sizeof(params));
	lstrcpynW(params.host, profile.host, COUNTOF(params.host));
	lstrcpynW(params.user, profile.user, COUNTOF(params.user));
	lstrcpynW(params.folder, profile.folder, COUNTOF(params.folder));
	params.port = (profile.port > 0) ? profile.port : 22;
	const INT_PTR result = ThemedDialogBoxParam(g_hInstance, MAKEINTRESOURCE(IDD_SSHCONNECT), hwnd,
		SshConnectDlgProc, reinterpret_cast<LPARAM>(&params));
	if (result != IDOK) {
		return false;
	}
	const bool bOk = WorkspaceConnectSsh(params.host, params.port, params.user, params.password, params.folder);
	// never leave the password in a stack buffer longer than needed
	SecureZeroMemory(params.password, sizeof(params.password));
	return bOk;
}
