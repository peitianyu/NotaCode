// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// ShellMenu.cpp - Explorer right-click integration ("Open with NotaCode")
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlguid.h>
#include <propsys.h>
#include <propkey.h>
#include <shellapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>
#include <string>
#include <vector>
#include "config.h"
#include "Helpers.h"
#include "ShellMenu.h"
#include "RecentView.h"
#include "Workspace.h"
#include "Remote.h"

extern WCHAR g_wchAppUserModelID[64];
extern HWND hwndMain;

static const WCHAR * const kShellMenuKeys[] = {
	L"Software\\Classes\\Directory\\shell\\NotaCode",
	L"Software\\Classes\\Directory\\Background\\shell\\NotaCode",
	L"Software\\Classes\\Drive\\shell\\NotaCode",
	L"Software\\Classes\\*\\shell\\NotaCode",
};

// entries written by the Notepad4 build this fork started from: they point at a
// Notepad4.exe that no longer exists after the rename, so drop them
static const WCHAR * const kLegacyShellMenuKeys[] = {
	L"Software\\Classes\\Directory\\shell\\Notepad4",
	L"Software\\Classes\\Directory\\Background\\shell\\Notepad4",
	L"Software\\Classes\\Drive\\shell\\Notepad4",
	L"Software\\Classes\\*\\shell\\Notepad4",
};

static bool ShellMenuWriteKey(LPCWSTR lpszSubKey, LPCWSTR lpszLabel, LPCWSTR lpszIcon, LPCWSTR lpszCommand) noexcept {
	HKEY hKey = nullptr;
	if (RegCreateKeyExW(HKEY_CURRENT_USER, lpszSubKey, 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
		return false;
	}
	bool ok = true;
	RegSetValueExW(hKey, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE *>(lpszLabel),
		(lstrlenW(lpszLabel) + 1) * sizeof(WCHAR));
	if (lpszIcon != nullptr) {
		RegSetValueExW(hKey, L"Icon", 0, REG_SZ, reinterpret_cast<const BYTE *>(lpszIcon),
			(lstrlenW(lpszIcon) + 1) * sizeof(WCHAR));
	}
	HKEY hCommand = nullptr;
	if (RegCreateKeyExW(hKey, L"command", 0, nullptr, 0, KEY_WRITE, nullptr, &hCommand, nullptr) == ERROR_SUCCESS) {
		if (RegSetValueExW(hCommand, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE *>(lpszCommand),
				(lstrlenW(lpszCommand) + 1) * sizeof(WCHAR)) != ERROR_SUCCESS) {
			ok = false;
		}
		RegCloseKey(hCommand);
	} else {
		ok = false;
	}
	RegCloseKey(hKey);
	return ok;
}

// Explorer resolves the taskbar jump list's application entry (name + icon)
// through the Start Menu shortcut that carries our AppUserModelID; without it
// the entry shows a stale placeholder with an old icon.
// propkey.h hides the Windows 7 AppUserModel keys while _WIN32_WINNT < 0x0601.
static const PROPERTYKEY PKEY_AppUserModel_ID_Local = {
	{ 0x9F4C2855, 0x9F79, 0x4B39, { 0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3 } }, 5
};

static void ShellShortcutWrite(LPCWSTR lpszLinkPath) noexcept {
	IShellLinkW *psl = nullptr;
	if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&psl)))) {
		return;
	}
	WCHAR szExe[MAX_PATH];
	GetModuleFileNameW(nullptr, szExe, COUNTOF(szExe));
	WCHAR szDir[MAX_PATH];
	lstrcpyn(szDir, szExe, COUNTOF(szDir));
	PathRemoveFileSpecW(szDir);
	psl->SetPath(szExe);
	psl->SetWorkingDirectory(szDir);
	psl->SetIconLocation(szExe, 0);
	psl->SetDescription(UiText(L"NotaCode Text Editor", L"NotaCode 文本编辑器"));
	IPropertyStore *pps = nullptr;
	if (SUCCEEDED(psl->QueryInterface(IID_PPV_ARGS(&pps)))) {
		PROPVARIANT pv;
		memset(&pv, 0, sizeof(pv));
		pv.vt = VT_LPWSTR;
		pv.pwszVal = const_cast<LPWSTR>(L"NotaCode");
		pps->SetValue(PKEY_Title, pv);
		memset(&pv, 0, sizeof(pv));
		pv.vt = VT_LPWSTR;
		pv.pwszVal = (g_wchAppUserModelID[0] != L'\0') ? g_wchAppUserModelID : const_cast<LPWSTR>(L"NotaCode Text Editor");
		pps->SetValue(PKEY_AppUserModel_ID_Local, pv);
		pps->Commit();
		pps->Release();
	}
	IPersistFile *ppf = nullptr;
	if (SUCCEEDED(psl->QueryInterface(IID_PPV_ARGS(&ppf)))) {
		ppf->Save(lpszLinkPath, TRUE);
		ppf->Release();
	}
	psl->Release();
}

static bool ShellShortcutPath(WCHAR *pszLink) noexcept {
	WCHAR szDir[MAX_PATH];
	if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PROGRAMS, nullptr, 0, szDir))) {
		return false;
	}
	PathCombineW(pszLink, szDir, L"NotaCode.lnk");
	return true;
}

static void ShellShortcutInstall(bool bInstall) noexcept {
	WCHAR szLink[MAX_PATH];
	if (!ShellShortcutPath(szLink)) {
		return;
	}
	if (bInstall) {
		ShellShortcutWrite(szLink);
	} else {
		DeleteFileW(szLink);
	}
}

static bool ShellRegValueEquals(LPCWSTR lpszSubKey, LPCWSTR lpszValue, LPCWSTR lpszExpected) noexcept {
	HKEY hKey = nullptr;
	if (RegOpenKeyExW(HKEY_CURRENT_USER, lpszSubKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
		return false;
	}
	DWORD type = 0;
	DWORD cb = 0;
	LSTATUS status = RegQueryValueExW(hKey, lpszValue, nullptr, &type, nullptr, &cb);
	if (status != ERROR_SUCCESS || type != REG_SZ || cb == 0 || (cb % sizeof(WCHAR)) != 0) {
		RegCloseKey(hKey);
		return false;
	}
	std::wstring value(static_cast<size_t>(cb) / sizeof(WCHAR), L'\0');
	status = RegQueryValueExW(hKey, lpszValue, nullptr, &type,
		reinterpret_cast<BYTE *>(&value[0]), &cb);
	RegCloseKey(hKey);
	if (status != ERROR_SUCCESS || type != REG_SZ) {
		return false;
	}
	return _wcsicmp(value.c_str(), lpszExpected) == 0;
}

static bool ShellKeyExists(LPCWSTR lpszSubKey) noexcept {
	HKEY hKey = nullptr;
	if (RegOpenKeyExW(HKEY_CURRENT_USER, lpszSubKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
		return false;
	}
	RegCloseKey(hKey);
	return true;
}

static bool ShellShortcutMatches(LPCWSTR lpszLinkPath, LPCWSTR lpszExe) noexcept {
	if (GetFileAttributesW(lpszLinkPath) == INVALID_FILE_ATTRIBUTES) {
		return false;
	}
	IShellLinkW *psl = nullptr;
	if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&psl)))) {
		return false;
	}
	bool matches = false;
	IPersistFile *ppf = nullptr;
	if (SUCCEEDED(psl->QueryInterface(IID_PPV_ARGS(&ppf)))) {
		if (SUCCEEDED(ppf->Load(lpszLinkPath, STGM_READ))) {
			WCHAR szTarget[MAX_PATH];
			szTarget[0] = L'\0';
			if (SUCCEEDED(psl->GetPath(szTarget, COUNTOF(szTarget), nullptr, 0))
				&& _wcsicmp(szTarget, lpszExe) == 0) {
				matches = true;
			}
		}
		ppf->Release();
	}
	psl->Release();
	return matches;
}

bool ShellMenuInstall(bool bInstall) noexcept {
	WCHAR szExe[MAX_PATH];
	GetModuleFileNameW(nullptr, szExe, COUNTOF(szExe));
	LPCWSTR lpszLabel = UiText(L"Open with NotaCode", L"用 NotaCode 打开");
	WCHAR cmdFolder[2 * MAX_PATH + 16];
	wsprintfW(cmdFolder, L"\"%s\" \"%%V\"", szExe);
	WCHAR cmdFile[2 * MAX_PATH + 16];
	wsprintfW(cmdFile, L"\"%s\" \"%%1\"", szExe);

	if (bInstall) {
		bool upToDate = true;
		for (size_t i = 0; i < COUNTOF(kShellMenuKeys); i++) {
			const WCHAR *cmd = (i + 1 < COUNTOF(kShellMenuKeys)) ? cmdFolder : cmdFile;
			std::wstring key(kShellMenuKeys[i]);
			if (!ShellRegValueEquals(key.c_str(), nullptr, lpszLabel)
				|| !ShellRegValueEquals(key.c_str(), L"Icon", szExe)
				|| !ShellRegValueEquals((key + L"\\command").c_str(), nullptr, cmd)) {
				upToDate = false;
				break;
			}
		}
		for (size_t i = 0; upToDate && i < COUNTOF(kLegacyShellMenuKeys); i++) {
			if (ShellKeyExists(kLegacyShellMenuKeys[i])) {
				upToDate = false;
			}
		}
		WCHAR szLink[MAX_PATH];
		if (upToDate && (!ShellShortcutPath(szLink) || !ShellShortcutMatches(szLink, szExe))) {
			upToDate = false;
		}
		if (upToDate) {
			return true;
		}
	}

	for (const WCHAR *key : kShellMenuKeys) {
		SHDeleteKeyW(HKEY_CURRENT_USER, key);
	}
	for (const WCHAR *key : kLegacyShellMenuKeys) {
		if (ShellKeyExists(key)) {
			SHDeleteKeyW(HKEY_CURRENT_USER, key);
		}
	}
	ShellShortcutInstall(bInstall);
	if (bInstall) {
		for (size_t i = 0; i + 1 < COUNTOF(kShellMenuKeys); i++) {
			ShellMenuWriteKey(kShellMenuKeys[i], lpszLabel, szExe, cmdFolder);
		}
		ShellMenuWriteKey(kShellMenuKeys[COUNTOF(kShellMenuKeys) - 1], lpszLabel, szExe, cmdFile);
		// make Explorer (re)read the exe's icon for its taskbar / jump list entry
		SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, szExe, nullptr);
	}
	// tell the shell that association data changed so Explorer picks it up at once
	SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
	return bInstall ? ShellMenuIsInstalled() : true;
}

bool ShellMenuIsInstalled() noexcept {
	HKEY hKey = nullptr;
	const bool ok = RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\shell\\NotaCode\\command", 0, KEY_READ, &hKey) == ERROR_SUCCESS;
	if (ok) {
		RegCloseKey(hKey);
	}
	return ok;
}

// ------------------------------------------------------------------ recent folders + jump list

// shobjidl.h hides the Windows 7 jump list API while _WIN32_WINNT < 0x0601, so
// declare the minimal interface / CLSID locally (the vtable is stable since Win7)
enum {
	LocalKDC_Frequent = 1,
	LocalKDC_Recent = 2,
};
struct __declspec(uuid("6332debf-87b5-4670-90c0-5e57b408a49e")) ICustomDestinationListLocal : public IUnknown {
	virtual HRESULT STDMETHODCALLTYPE SetAppID(LPCWSTR pszAppID) = 0;
	virtual HRESULT STDMETHODCALLTYPE BeginList(UINT *pcMinSlots, REFIID riid, void **ppv) = 0;
	virtual HRESULT STDMETHODCALLTYPE AppendCategory(LPCWSTR pszCategory, IObjectArray *poa) = 0;
	virtual HRESULT STDMETHODCALLTYPE AppendKnownCategory(int category) = 0;
	virtual HRESULT STDMETHODCALLTYPE AddUserTasks(IObjectArray *poa) = 0;
	virtual HRESULT STDMETHODCALLTYPE CommitList() = 0;
	virtual HRESULT STDMETHODCALLTYPE GetRemovedDestinations(REFIID riid, void **ppv) = 0;
	virtual HRESULT STDMETHODCALLTYPE DeleteList(LPCWSTR pszAppID) = 0;
	virtual HRESULT STDMETHODCALLTYPE AbortList() = 0;
};
static const GUID CLSID_DestinationListLocal = { 0x77f10cf0, 0x3db5, 0x4966, { 0xb5, 0x20, 0xb7, 0xc5, 0x4f, 0xd3, 0x5e, 0xd6 } };

static const size_t kMaxRecentFolders = 12;
static std::vector<std::wstring> s_folders;

void ShellFoldersReset() noexcept {
	s_folders.clear();
}

void ShellFoldersAppend(LPCWSTR lpszFolder) noexcept {
	if (lpszFolder == nullptr || *lpszFolder == L'\0') {
		return;
	}
	for (const std::wstring &f : s_folders) {
		if (_wcsicmp(f.c_str(), lpszFolder) == 0) {
			return;
		}
	}
	if (s_folders.size() < kMaxRecentFolders) {
		s_folders.emplace_back(lpszFolder);
	}
}

void ShellFoldersAdd(LPCWSTR lpszFolder) noexcept {
	if (lpszFolder == nullptr || *lpszFolder == L'\0') {
		return;
	}
	std::wstring folder(lpszFolder);
	while (folder.size() > 3 && folder.back() == L'\\') {
		folder.resize(folder.size() - 1);
	}
	for (size_t i = 0; i < s_folders.size(); i++) {
		if (_wcsicmp(s_folders[i].c_str(), folder.c_str()) == 0) {
			s_folders.erase(s_folders.begin() + i);
			break;
		}
	}
	s_folders.insert(s_folders.begin(), folder);
	while (s_folders.size() > kMaxRecentFolders) {
		s_folders.pop_back();
	}
}

void ShellFoldersRemove(LPCWSTR lpszFolder) noexcept {
	if (lpszFolder == nullptr || *lpszFolder == L'\0') {
		return;
	}
	std::wstring folder(lpszFolder);
	while (folder.size() > 3 && folder.back() == L'\\') {
		folder.resize(folder.size() - 1);
	}
	for (size_t i = 0; i < s_folders.size(); i++) {
		if (_wcsicmp(s_folders[i].c_str(), folder.c_str()) == 0) {
			s_folders.erase(s_folders.begin() + i);
			break;
		}
	}
}

int ShellFoldersCount() noexcept {
	return static_cast<int>(s_folders.size());
}

LPCWSTR ShellFoldersGet(int index) noexcept {
	if (index < 0 || index >= static_cast<int>(s_folders.size())) {
		return nullptr;
	}
	return s_folders[static_cast<size_t>(index)].c_str();
}

// set the display title of a jump list entry (IShellLink exposes IPropertyStore)
static void ShellJumpListSetTitle(IShellLinkW *psl, LPCWSTR lpszTitle) noexcept {
	IPropertyStore *pps = nullptr;
	if (FAILED(psl->QueryInterface(IID_PPV_ARGS(&pps)))) {
		return;
	}
	PROPVARIANT pv;
	memset(&pv, 0, sizeof(pv));
	pv.vt = VT_LPWSTR;
	pv.pwszVal = const_cast<LPWSTR>(lpszTitle);
	pps->SetValue(PKEY_Title, pv);
	pps->Commit();
	pps->Release();
}

// The shell reports destinations the user removed from the jump list (right-click
// -> Remove from this list). Forget the matching recent entry so it does not come back.
static void ShellJumpListHandleRemoved(IObjectArray *pRemoved) noexcept {
	if (pRemoved == nullptr) return;
	UINT count = 0;
	if (FAILED(pRemoved->GetCount(&count))) return;
	for (UINT i = 0; i < count; i++) {
		IUnknown *punk = nullptr;
		if (FAILED(pRemoved->GetAt(i, IID_IUnknown, reinterpret_cast<void **>(&punk))) || punk == nullptr) continue;
		bool handled = false;
		IShellLinkW *psl = nullptr;
		if (SUCCEEDED(punk->QueryInterface(IID_PPV_ARGS(&psl)))) {
			WCHAR args[1024] = L"";
			psl->GetArguments(args, COUNTOF(args));
			LPCWSTR q1 = wcschr(args, L'"');
			if (q1 != nullptr) {
				LPCWSTR q2 = wcschr(q1 + 1, L'"');
				if (q2 != nullptr) {
					std::wstring path(q1 + 1, q2 - q1 - 1);
					RecentItemsRemovePath(path.c_str());
					handled = true;
				}
			} else if (args[0] != L'\0') {
				RecentItemsRemovePath(args);
				handled = true;
			}
			psl->Release();
		}
		if (!handled) {
			IShellItem *psi = nullptr;
			if (SUCCEEDED(punk->QueryInterface(IID_PPV_ARGS(&psi)))) {
				PWSTR name = nullptr;
				if (SUCCEEDED(psi->GetDisplayName(SIGDN_FILESYSPATH, &name)) && name != nullptr) {
					RecentItemsRemovePath(name);
					CoTaskMemFree(name);
				}
				psi->Release();
			}
		}
		punk->Release();
	}
}

void ShellJumpListUpdate() noexcept {
	if (g_wchAppUserModelID[0] == L'\0') {
		return;	// no AppUserModelID -> the shell keeps no jump list for this process
	}
	ICustomDestinationListLocal *pcdl = nullptr;
	if (FAILED(CoCreateInstance(CLSID_DestinationListLocal, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pcdl)))) {
		return;
	}
	pcdl->SetAppID(g_wchAppUserModelID);
	UINT cMinSlots = 0;
	IObjectArray *pRemoved = nullptr;
	if (FAILED(pcdl->BeginList(&cMinSlots, IID_PPV_ARGS(&pRemoved)))) {
		pcdl->Release();
		return;
	}
	if (pRemoved != nullptr) {
		ShellJumpListHandleRemoved(pRemoved);
		pRemoved->Release();
	}

	WCHAR szExe[MAX_PATH];
	GetModuleFileNameW(nullptr, szExe, COUNTOF(szExe));

	// custom category: recent items ("最近常用", newest 6) from the in-app recent
	// list, each annotated with the terminal environment it was used with
	IObjectCollection *pocFolders = nullptr;
	if (SUCCEEDED(CoCreateInstance(CLSID_EnumerableObjectCollection, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pocFolders)))) {
		UINT added = 0;
		for (int i = 0; i < 6; i++) {
			RecentItemInfo info;
			if (!RecentItemsGet(i, info)) break;
			if (info.path == nullptr || *info.path == L'\0') continue;
			// ssh:// workspaces do not exist locally: keep them in the list
			const bool bRemote = RemoteIsPath(info.path);
			if (!bRemote && GetFileAttributesW(info.path) == INVALID_FILE_ATTRIBUTES) continue;
			IShellLinkW *psl = nullptr;
			if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&psl)))) {
				continue;
			}
			psl->SetPath(szExe);
			WCHAR args[MAX_PATH + 256];
			if (info.env != nullptr && *info.env != L'\0') {
				wsprintfW(args, L"-env=%s \"%s\"", info.env, info.path);
			} else {
				wsprintfW(args, L"\"%s\"", info.path);
			}
			psl->SetArguments(args);
			LPCWSTR name = RemoteBaseNamePtr(info.path);
			if (name == nullptr || *name == L'\0') name = info.path;
			WCHAR title[MAX_PATH + 64];
			if (info.env != nullptr && *info.env != L'\0') {
				wsprintfW(title, L"%s  ·  %s", name, info.env);
			} else {
				lstrcpynW(title, name, COUNTOF(title));
			}
			ShellJumpListSetTitle(psl, title);
			if (SUCCEEDED(pocFolders->AddObject(psl))) {
				added++;
			}
			psl->Release();
		}
		if (added > 0) {
			pcdl->AppendCategory(UiText(L"Recent", L"最近常用"), pocFolders);
		}
		pocFolders->Release();
	}

	// the taskbar jump list intentionally omits the automatic "Recent" files category


	// tasks: a new window
	IObjectCollection *pocTasks = nullptr;
	if (SUCCEEDED(CoCreateInstance(CLSID_EnumerableObjectCollection, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pocTasks)))) {
		IShellLinkW *psl = nullptr;
		if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&psl)))) {
			psl->SetPath(szExe);
			// "New Window" opened while in an ssh workspace: start in that workspace too
			LPCWSTR wsFolder = WorkspaceGetFolder();
			WCHAR newArgs[MAX_PATH + 160];
			if (RemoteIsPath(wsFolder)) {
				LPCWSTR env = WorkspaceCurrentSshEnv();
				if (env != nullptr && *env != L'\0') {
					wsprintfW(newArgs, L"-n -env=ssh:%s \"%s\"", env, wsFolder);
				} else {
					wsprintfW(newArgs, L"-n \"%s\"", wsFolder);
				}
			} else {
				lstrcpynW(newArgs, L"-n", COUNTOF(newArgs));
			}
			psl->SetArguments(newArgs);
			ShellJumpListSetTitle(psl, UiText(L"New Window", L"新窗口"));
			if (SUCCEEDED(pocTasks->AddObject(psl))) {
				pcdl->AddUserTasks(pocTasks);
			}
			psl->Release();
		}
		pocTasks->Release();
	}

	// the user may have removed the list in the taskbar; retry once on failure
	if (FAILED(pcdl->CommitList())) {
		pcdl->DeleteList(nullptr);
		pcdl->CommitList();
	}
	pcdl->Release();
}

static bool s_jumpListPending = false;

void ShellJumpListScheduleUpdate() noexcept {
	s_jumpListPending = true;
	if (hwndMain != nullptr && IsWindow(hwndMain)) {
		SetTimer(hwndMain, IDT_SHELL_JUMPLIST, 300, nullptr);
	}
}

void ShellJumpListRunPendingUpdate() noexcept {
	if (!s_jumpListPending) {
		return;
	}
	s_jumpListPending = false;
	ShellJumpListUpdate();
}
