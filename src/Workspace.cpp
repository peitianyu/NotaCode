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

bool WorkspaceOpenFolderDlg(HWND hwnd) noexcept {
	IFileOpenDialog *pDlg = nullptr;
	const HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pDlg));
	if (FAILED(hr) || pDlg == nullptr) {
		return false;
	}
	DWORD dwOptions = 0;
	pDlg->GetOptions(&dwOptions);
	pDlg->SetOptions(dwOptions | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
	bool bOk = false;
	if (SUCCEEDED(pDlg->Show(hwnd))) {
		IShellItem *pItem = nullptr;
		if (SUCCEEDED(pDlg->GetResult(&pItem))) {
			PWSTR pszPath = nullptr;
			if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &pszPath))) {
				WorkspaceSetFolder(pszPath);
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
