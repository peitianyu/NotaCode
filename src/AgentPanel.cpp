// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// AgentPanel.cpp - Copilot-style AI chat panel (right side slot)
//
//  - loads hax_core.dll dynamically (missing DLL = panel still shows a hint)
//  - converts the hax event stream into chat entries
//  - custom drawn message view: user bubbles, assistant markdown-ish text
//    with fenced code blocks, collapsible tool cards, muted notes/errors
//  - composer: multiline edit + Send / Stop button (Enter sends,
//    Shift+Enter newline)
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>
#include <algorithm>
#include "config.h"
#include "Helpers.h"
#include "NotaUtil.h"
#include "DarkMode.h"
#include "UiTheme.h"
#include "Workspace.h"
#include "Remote.h"
#include "Panel.h"
#include "Terminal.h"
#include "AgentPanel.h"
#include "FileTree.h"
#include "HaxHost/hax_api.h"
#include "ImageViewer.h"
#include "MarkdownPreview.h"
#include "resource.h"

#define AGENT_CLASS_NAME	L"NP4AgentPanel"
#define IDC_AGENT_EDIT		0x7B00
#define IDT_AGENT_POLL		1
#define IDT_AGENT_RESIZE	2
#define WM_AGENT_WAKE		(WM_APP + 0x51)
#define WM_AGENT_MODELS		(WM_APP + 0x54)

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4244)
#endif

//----------------------------------------------------------------------
// small helpers
//----------------------------------------------------------------------



//----------------------------------------------------------------------
// hax_core.dll loader
//----------------------------------------------------------------------

struct HaxApi {
	HMODULE hMod = nullptr;
	int (*init)(const char *) = nullptr;
	int (*set_selection)(const char *, const char *) = nullptr;
	int (*request_models)() = nullptr;
	void (*set_wsl_env)(const char *, const char *) = nullptr;
	void (*set_ssh_env)(const char *, const char *, int, const char *, const char *, const hax_ssh_io *) = nullptr;
	int (*send)(const char *) = nullptr;
	int (*inject_input)(const char *) = nullptr;
	void (*cancel)() = nullptr;
	int (*busy)() = nullptr;
	int (*poll)(hax_event *) = nullptr;
	void (*event_free)(hax_event *) = nullptr;
	void (*set_notify)(void (*)(void *), void *) = nullptr;
	void (*shutdown)() = nullptr;
	int (*has_previous_session)() = nullptr;
	int (*resume_last)() = nullptr;
	int (*session_new)() = nullptr;
	int (*session_count)() = nullptr;
	int (*session_info)(int, char *, int, char *, int, long long *) = nullptr;
	int (*resume_session)(const char *) = nullptr;
	const char *(*session_path)() = nullptr;
	const char *(*provider_name)() = nullptr;
	const char *(*model_name)() = nullptr;
	const char *(*last_error)() = nullptr;
	const char *(*version)() = nullptr;
	char *(*md_render)(const char *, int, int) = nullptr;
	void (*md_free)(char *) = nullptr;
	bool tried = false;

	bool EnsureLoaded(LPCWSTR preferred = nullptr) noexcept {
		if (tried) return hMod != nullptr;
		tried = true;
		if (preferred != nullptr && *preferred) {
			hMod = LoadLibraryW(preferred);
		} else {
			WCHAR exeDir[MAX_PATH];
			GetModuleFileNameW(nullptr, exeDir, COUNTOF(exeDir));
			PathRemoveFileSpecW(exeDir);
			WCHAR dllPath[MAX_PATH];
			PathCombineW(dllPath, exeDir, L"hax_core.dll");
			hMod = LoadLibraryW(dllPath);
			if (hMod == nullptr) {
				hMod = LoadLibraryW(L"hax_core.dll");
			}
		}
		if (hMod == nullptr) return false;
		init = reinterpret_cast<decltype(init)>(GetProcAddress(hMod, "hax_init"));
		set_selection = reinterpret_cast<decltype(set_selection)>(GetProcAddress(hMod, "hax_set_selection"));
		request_models = reinterpret_cast<decltype(request_models)>(GetProcAddress(hMod, "hax_request_models"));
		set_wsl_env = reinterpret_cast<decltype(set_wsl_env)>(GetProcAddress(hMod, "hax_set_wsl_env"));
		set_ssh_env = reinterpret_cast<decltype(set_ssh_env)>(GetProcAddress(hMod, "hax_set_ssh_env"));
		send = reinterpret_cast<decltype(send)>(GetProcAddress(hMod, "hax_send"));
		inject_input = reinterpret_cast<decltype(inject_input)>(GetProcAddress(hMod, "hax_inject_input"));
		cancel = reinterpret_cast<decltype(cancel)>(GetProcAddress(hMod, "hax_cancel"));
		busy = reinterpret_cast<decltype(busy)>(GetProcAddress(hMod, "hax_busy"));
		poll = reinterpret_cast<decltype(poll)>(GetProcAddress(hMod, "hax_poll"));
		event_free = reinterpret_cast<decltype(event_free)>(GetProcAddress(hMod, "hax_event_free"));
		set_notify = reinterpret_cast<decltype(set_notify)>(GetProcAddress(hMod, "hax_set_notify"));
		shutdown = reinterpret_cast<decltype(shutdown)>(GetProcAddress(hMod, "hax_shutdown"));
		has_previous_session = reinterpret_cast<decltype(has_previous_session)>(GetProcAddress(hMod, "hax_has_previous_session"));
		resume_last = reinterpret_cast<decltype(resume_last)>(GetProcAddress(hMod, "hax_resume_last"));
		session_new = reinterpret_cast<decltype(session_new)>(GetProcAddress(hMod, "hax_session_new"));
		session_count = reinterpret_cast<decltype(session_count)>(GetProcAddress(hMod, "hax_session_count"));
		session_info = reinterpret_cast<decltype(session_info)>(GetProcAddress(hMod, "hax_session_info"));
		resume_session = reinterpret_cast<decltype(resume_session)>(GetProcAddress(hMod, "hax_resume_session"));
		session_path = reinterpret_cast<decltype(session_path)>(GetProcAddress(hMod, "hax_session_path"));
		provider_name = reinterpret_cast<decltype(provider_name)>(GetProcAddress(hMod, "hax_provider_name"));
		model_name = reinterpret_cast<decltype(model_name)>(GetProcAddress(hMod, "hax_model_name"));
		last_error = reinterpret_cast<decltype(last_error)>(GetProcAddress(hMod, "hax_last_error"));
		version = reinterpret_cast<decltype(version)>(GetProcAddress(hMod, "hax_version"));
		md_render = reinterpret_cast<decltype(md_render)>(GetProcAddress(hMod, "hax_md_render"));
		md_free = reinterpret_cast<decltype(md_free)>(GetProcAddress(hMod, "hax_md_free"));
		if (!init || !send || !cancel || !busy || !poll || !event_free || !set_notify || !shutdown
			|| !provider_name || !model_name || !last_error) {
			FreeLibrary(hMod);
			hMod = nullptr;
			return false;
		}
		return true;
	}
};

//----------------------------------------------------------------------
// entries / state
//----------------------------------------------------------------------

enum EKind {
	K_User = 0,
	K_Assistant,
	K_Reasoning,
	K_Tool,
	K_Note,
	K_Error,
	K_Done,
	K_Fold,		// toggle row for a finished turn's reasoning + tool calls
};

enum EStyle {
	ST_BODY = 0,
	ST_HEADING,
	ST_CODE,
	ST_CODE_PAD,
	ST_MUTED,
	ST_ERROR,
	ST_TOOLOUT,
	ST_INLINECODE,	// `code` span inside prose
	ST_LINK,		// hyperlink text, drawn underlined in the accent color
	ST_BOLD,		// **strong**
	ST_ITALIC,		// *emphasis*
	ST_BOLDITALIC,	// ***strong emphasis***
	ST_TABLE_RULE,	// horizontal divider between a table's header and its body
	ST_DIFF_ADD,	// "+" line of a unified diff in a tool card
	ST_DIFF_DEL,	// "-" line of a unified diff
	ST_DIFF_HUNK,	// "@@" hunk header
	ST_DIFF_META,	// "diff --git", "index", "+++", "---" headers
};

// A styled segment of a visual line (assistant markdown only).
struct VisRun {
	std::wstring text;
	int style = ST_BODY;
	int dx = 0;		// extra pixels before this run (table column alignment)
	std::wstring url;	// OSC 8 hyperlink target (empty for plain text)
};

struct VisLine {
	std::wstring text;			// plain text of the line (concatenation of runs)
	int style = ST_BODY;		// line style: font height / code block background
	std::vector<VisRun> runs;	// non-empty for rich (markdown) lines
	int tableBg = 0;			// 0 = none, 1 = table header, 2 = alternating table row
	int x = 0, y = 0, w = 0, h = 0;
};

// A laid-out inline image thumbnail; x/y/w/h are content coordinates, the
// same space as VisLine::x/y.
struct VisImage {
	int index = 0;		// index into Entry::images
	int x = 0, y = 0, w = 0, h = 0;
};

struct Entry {
	int kind = K_Note;
	std::string text;		// UTF-8
	std::string output;		// tool live output (UTF-8)
	std::string name;
	std::string args;
	std::string callId;
	int action = 0;
	bool active = false;
	bool expanded = false;	// tool card / fold row expanded
	bool collapsed = false;	// reasoning entry collapsed
	bool hidden = false;	// folded behind a K_Fold toggle row
	bool dirty = true;
	int foldTurn = 0;		// fold group id (0 = not folded)
	int toolCount = 0;		// K_Fold: folded tool calls
	int reasoningCount = 0;	// K_Fold: folded reasoning blocks

	std::vector<VisLine> vis;
	std::vector<std::wstring> images;	// image files shown inline (pasted, tool results)
	std::vector<VisImage> imageBoxes;	// laid-out thumbnails (content coordinates)
	int top = 0;
	int height = 0;
	RECT bubble = { 0, 0, 0, 0 };
};

struct Fonts {
	UINT dpi = 0;
	UINT gen = 0;
	HFONT ui = nullptr, bold = nullptr, smallFont = nullptr, mono = nullptr;
	HFONT title = nullptr, heading = nullptr, icon = nullptr, send = nullptr;
	HFONT uiItalic = nullptr, boldItalic = nullptr;
	int hUI = 14, hSmall = 13, hMono = 14, hHeading = 18;
};

struct Palette {
	COLORREF bg, header, border, text, muted, accent, accentText;
	COLORREF bubbleBg, bubbleText, cardBg, codeBg, codeText, error, success, warn, editBg;
	COLORREF tableHeaderBg, tableAltBg;
};

static Palette GetPalette() noexcept {
	const UiColors &c = UiTheme_Colors();
	Palette p;
	p.bg = c.surface;
	p.header = c.window;
	p.border = c.border;
	p.text = c.text;
	p.muted = c.textMuted;
	p.accent = c.accent;
	p.accentText = c.accentFg;
	// Quiet card instead of a saturated bubble: matches the Zed style.
	p.bubbleBg = c.elevated;
	p.bubbleText = c.text;
	p.cardBg = c.elevated;
	p.codeBg = c.elevated;
	p.codeText = c.text;
	p.error = c.danger;
	p.success = c.ok;
	p.warn = c.warn;
	p.editBg = c.elevated;
	p.tableHeaderBg = c.elevated;
	p.tableAltBg = c.surface;
	return p;
}

static HWND g_hwndMain = nullptr;
static HWND g_hwnd = nullptr;
static HWND g_hwndEdit = nullptr;
static WNDPROC g_editOldProc = nullptr;

// Multiple independent conversations: each one owns a hax_core module instance
// (slot 0 = the original hax_core.dll, parallel slots load isolated copies).
#define AGENT_MAX_CONVERSATIONS	8
struct AgentNotifyCtx {
	HWND hwnd = nullptr;
	int slot = -1;
};
struct Conversation {
	bool used = false;
	HaxApi hax;
	bool inited = false;
	bool initFailed = false;
	bool busy = false;
	bool canResume = false;
	bool autoRestored = false;
	std::wstring model;
	std::wstring status;
	std::vector<Entry> entries;
	bool stickBottom = true;
	int scrollY = 0;
	int contentH = 0;
	std::wstring draft;
	std::vector<std::wstring> attachments;	// pasted images attached to the next message
	std::string sessionPath;
	std::vector<std::string> models;	// current provider's model ids (HAX_EV_MODELS result)
	std::string modelsFor;				// provider id the cached model list belongs to
	AgentNotifyCtx notify;
};
static Conversation g_convs[AGENT_MAX_CONVERSATIONS];
static int g_activeConv = 0;
// One pending WM_AGENT_WAKE per conversation: the handler drains every queued
// event anyway, so posting a wake for each single event floods the message
// queue (restoring a big history used to post ~10 000 of them on startup).
static volatile LONG g_wakePending[AGENT_MAX_CONVERSATIONS] = {};

#define g_hax			(g_convs[g_activeConv].hax)
#define g_inited		(g_convs[g_activeConv].inited)
#define g_initFailed	(g_convs[g_activeConv].initFailed)
#define g_busy			(g_convs[g_activeConv].busy)
#define g_canResume		(g_convs[g_activeConv].canResume)
#define g_autoRestored	(g_convs[g_activeConv].autoRestored)
#define g_model			(g_convs[g_activeConv].model)
#define g_status		(g_convs[g_activeConv].status)
#define g_entries		(g_convs[g_activeConv].entries)
#define g_stickBottom	(g_convs[g_activeConv].stickBottom)
#define g_scrollY		(g_convs[g_activeConv].scrollY)
#define g_contentH		(g_convs[g_activeConv].contentH)
#define g_attachments	(g_convs[g_activeConv].attachments)
#define g_models		(g_convs[g_activeConv].models)
#define g_modelsFor		(g_convs[g_activeConv].modelsFor)

static Fonts g_fonts;
static HDC g_layoutDC = nullptr;
static HBRUSH g_brEdit = nullptr;
static bool g_brEditDark = false;

static bool g_needLayout = true;
static bool g_resizePending = false;
static int g_lastBusyDots = -1;
static int g_lastContentW = -1;
static HDC g_paintDC = nullptr;
static HBITMAP g_paintBmp = nullptr;
static int g_paintW = 0;
static int g_paintH = 0;
static int g_viewH = 0;
static int g_editH = 40;
static bool g_editHasText = false;
static int g_busyY = 0;

struct SelPos {
	int entry = -1;
	int line = 0;
	int ch = 0;
};

static bool g_hasSelection = false;
static SelPos g_selAnchor;
static SelPos g_selFocus;
static bool g_mouseSelecting = false;

// hit rectangles (computed in paint/layout)
static RECT g_rcNew = { 0, 0, 0, 0 };
static RECT g_rcResume = { 0, 0, 0, 0 };
static RECT g_rcHistory = { 0, 0, 0, 0 };
static RECT g_rcMore = { 0, 0, 0, 0 };
static RECT g_rcSend = { 0, 0, 0, 0 };
static RECT g_rcHeader = { 0, 0, 0, 0 };
static RECT g_rcComposer = { 0, 0, 0, 0 };
static RECT g_rcModel = { 0, 0, 0, 0 };
// Model list requested by a user click: open the picker when HAX_EV_MODELS lands.
static bool g_waitingModelMenu = false;

// Pasted images are folded into thumbnail chips between the edit and the
// footer; this computes their rectangles for painting and hit testing.
struct AttachChipGeom {
	size_t index = 0;
	RECT chip = { 0, 0, 0, 0 };
	RECT close = { 0, 0, 0, 0 };
};

static void ComputeAttachChips(int w, int compTop, std::vector<AttachChipGeom> &out) noexcept {
	out.clear();
	if (g_attachments.empty()) return;
	const int pad = NcScale(10);
	const int top = compTop + NcScale(8) + g_editH + NcScale(6);
	const int side = NcScale(38);
	const int gap = NcScale(6);
	const int badge = NcScale(15);
	const int avail = w - 2 * pad;
	int x = pad;
	for (size_t i = 0; i < g_attachments.size(); ++i) {
		const int reserve = (i + 1 < g_attachments.size()) ? NcScale(40) : 0;
		if (x + side > pad + avail - reserve) break;
		AttachChipGeom geom;
		geom.index = i;
		geom.chip = { x, top, x + side, top + side };
		geom.close = { geom.chip.right - badge, geom.chip.top, geom.chip.right, geom.chip.top + badge };
		out.push_back(geom);
		x += side + gap;
	}
}

static LRESULT CALLBACK AgentWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept;
static LRESULT CALLBACK AgentEditProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept;
static void AdjustEditHeight() noexcept;
static void PositionEdit() noexcept;
static void SyncEditPlaceholder() noexcept;
static void UpdateScrollBar() noexcept;
static int AllocFreshConversationSlot() noexcept;
static void ActivateConversation(int slot, bool saveDraft) noexcept;

//----------------------------------------------------------------------
// fonts
//----------------------------------------------------------------------


// Fonts are owned and invalidated by UiTheme; the panel only caches
// pointers and measured heights.
static void DestroyFonts() noexcept {
	g_fonts = Fonts();
}

static void EnsureFonts() noexcept {
	const UINT gen = UiTheme_FontRevision();
	if (g_fonts.ui != nullptr && g_fonts.dpi == g_uCurrentDPI && g_fonts.gen == gen) return;
	DestroyFonts();
	if (g_layoutDC == nullptr) {
		g_layoutDC = CreateCompatibleDC(nullptr);
	}
	g_fonts.ui = UiTheme_Font(UiFont_Body);
	g_fonts.bold = UiTheme_Font(UiFont_BodyBold);
	g_fonts.smallFont = UiTheme_Font(UiFont_Small);
	g_fonts.mono = UiTheme_Font(UiFont_Mono);
	g_fonts.title = UiTheme_Font(UiFont_SmallBold);
	g_fonts.heading = UiTheme_Font(UiFont_Headline);
	g_fonts.icon = UiTheme_Font(UiFont_Icon);
	g_fonts.send = UiTheme_Font(UiFont_BodyBold);
	g_fonts.uiItalic = UiTheme_Font(UiFont_BodyItalic);
	g_fonts.boldItalic = UiTheme_Font(UiFont_BodyBoldItalic);
	g_fonts.dpi = g_uCurrentDPI;
	g_fonts.gen = gen;
	g_fonts.hUI = MeasureFontHeight(g_layoutDC, g_fonts.ui);
	g_fonts.hSmall = MeasureFontHeight(g_layoutDC, g_fonts.smallFont);
	g_fonts.hMono = MeasureFontHeight(g_layoutDC, g_fonts.mono);
	g_fonts.hHeading = MeasureFontHeight(g_layoutDC, g_fonts.heading);
	if (g_hwndEdit != nullptr) {
		SendMessageW(g_hwndEdit, WM_SETFONT, reinterpret_cast<WPARAM>(g_fonts.ui), TRUE);
	}
}

static HFONT FontForStyle(const Fonts &f, int style, int *height = nullptr) noexcept {
	HFONT font = f.ui;
	int h = f.hUI;
	switch (style) {
	case ST_HEADING: font = f.heading; h = f.hHeading; break;
	case ST_CODE:
	case ST_CODE_PAD:
	case ST_TOOLOUT:
	case ST_INLINECODE:
	case ST_DIFF_ADD:
	case ST_DIFF_DEL:
	case ST_DIFF_HUNK:
	case ST_DIFF_META: font = f.mono; h = f.hMono; break;
	case ST_MUTED: font = f.smallFont; h = f.hSmall; break;
	case ST_ERROR: font = f.ui; h = f.hUI; break;
	case ST_BOLD: font = f.bold; h = f.hUI; break;
	case ST_ITALIC: font = f.uiItalic; h = f.hUI; break;
	case ST_BOLDITALIC: font = f.boldItalic; h = f.hUI; break;
	case ST_TABLE_RULE: font = f.ui; h = f.hUI; break;
	default: break;
	}
	if (height != nullptr) *height = h;
	return font;
}

//----------------------------------------------------------------------
// text wrapping
//----------------------------------------------------------------------

static void WrapWide(HDC dc, HFONT font, const std::wstring &text, int maxWidth,
	std::vector<std::wstring> &outLines) noexcept {
	const HGDIOBJ old = SelectObject(dc, font);
	const int maxW = maxWidth > 20 ? maxWidth : 20;

	// split into logical lines first
	size_t start = 0;
	while (start <= text.size()) {
		size_t end = text.find(L'\n', start);
		if (end == std::wstring::npos) end = text.size();
		std::wstring line = text.substr(start, end - start);
		if (!line.empty() && line.back() == L'\r') line.pop_back();
		start = end + 1;

		if (line.empty()) {
			outLines.push_back(std::wstring());
			if (end == text.size()) break;
			continue;
		}

		std::wstring buf;
		size_t lastSpace = std::wstring::npos;
		for (size_t i = 0; i < line.size(); ++i) {
			const WCHAR ch = line[i] == L'\t' ? L' ' : line[i];
			std::wstring cand = buf;
			cand.push_back(ch);
			SIZE sz;
			GetTextExtentPoint32W(dc, cand.c_str(), static_cast<int>(cand.size()), &sz);
			if (sz.cx > maxW && !buf.empty()) {
				if (lastSpace != std::wstring::npos && lastSpace > 0 && ch != L' ') {
					outLines.push_back(buf.substr(0, lastSpace));
					buf = buf.substr(lastSpace + 1);
					buf.push_back(ch);
				} else {
					outLines.push_back(buf);
					buf.clear();
					if (ch != L' ') buf.push_back(ch);
				}
				lastSpace = std::wstring::npos;
				continue;
			}
			if (ch == L' ') lastSpace = buf.size();
			buf.push_back(ch);
		}
		if (!buf.empty()) outLines.push_back(buf);
		if (end == text.size()) break;
	}
	SelectObject(dc, old);
}

//----------------------------------------------------------------------
// images: pasted attachments and tool-result screenshots
//----------------------------------------------------------------------


// %LOCALAPPDATA%\NotaCode\<leaf> (falls back to %TEMP%)
static std::wstring AgentDataDir(const WCHAR *leaf) noexcept {
	WCHAR base[MAX_PATH];
	if (GetEnvironmentVariableW(L"LOCALAPPDATA", base, COUNTOF(base)) == 0) {
		if (GetEnvironmentVariableW(L"TEMP", base, COUNTOF(base)) == 0) return std::wstring();
	}
	WCHAR dir[MAX_PATH];
	PathCombineW(dir, base, L"NotaCode");
	CreateDirectoryW(dir, nullptr);
	WCHAR sub[MAX_PATH];
	PathCombineW(sub, dir, leaf);
	CreateDirectoryW(sub, nullptr);
	if (GetFileAttributesW(sub) == INVALID_FILE_ATTRIBUTES) return std::wstring();
	return sub;
}

static bool WriteBytesToFile(const std::wstring &path, const void *data, size_t len) noexcept {
	if (path.empty()) return false;
	if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
	HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
		FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) return false;
	const BYTE *p = static_cast<const BYTE *>(data);
	size_t written = 0;
	bool ok = true;
	while (written < len) {
		const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - written, 1u << 20));
		DWORD did = 0;
		if (!WriteFile(h, p + written, chunk, &did, nullptr) || did == 0) {
			ok = false;
			break;
		}
		written += did;
	}
	CloseHandle(h);
	if (!ok) DeleteFileW(path.c_str());
	return ok;
}



static unsigned long long Fnv1a64(const void *data, size_t len) noexcept {
	const unsigned char *p = static_cast<const unsigned char *>(data);
	unsigned long long h = 1469598103934665603ULL;
	for (size_t i = 0; i < len; ++i) {
		h ^= p[i];
		h *= 1099511628211ULL;
	}
	return h;
}

static const WCHAR *ImageExtensionForMime(const char *mime) noexcept {
	if (mime != nullptr) {
		if (lstrcmpiA(mime, "image/jpeg") == 0) return L".jpg";
		if (lstrcmpiA(mime, "image/gif") == 0) return L".gif";
		if (lstrcmpiA(mime, "image/webp") == 0) return L".webp";
	}
	return L".png";
}

// Persists a base64 image payload (tool result / history replay) under
// %LOCALAPPDATA%\NotaCode\agent_images, keyed by content hash so a replayed
// session reuses the same file. Returns the file path, or empty on failure.
static std::wstring StoreAgentImage(const char *b64, int b64Len, const char *mime) noexcept {
	const std::string bytes = Base64Decode(b64, b64Len);
	if (bytes.empty()) return std::wstring();
	const std::wstring dir = AgentDataDir(L"agent_images");
	if (dir.empty()) return std::wstring();
	WCHAR name[64];
	swprintf_s(name, COUNTOF(name), L"img_%016llX%s",
		Fnv1a64(bytes.data(), bytes.size()), ImageExtensionForMime(mime));
	std::wstring path = dir;
	path.push_back(L'\\');
	path += name;
	if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return path;
	if (!WriteBytesToFile(path, bytes.data(), bytes.size())) return std::wstring();
	return path;
}

// Strips "[pasted image: <path>]" markers from a user message and collects the
// paths, so the bubble shows the image inline instead of the raw marker.
static std::wstring ExtractPastedImages(const std::wstring &text, std::vector<std::wstring> &paths) noexcept {
	static const std::wstring kTag = L"[pasted image: ";
	std::wstring out;
	size_t i = 0;
	while (i < text.size()) {
		const size_t pos = text.find(kTag, i);
		if (pos == std::wstring::npos) {
			out.append(text, i, std::wstring::npos);
			break;
		}
		out.append(text, i, pos - i);
		const size_t from = pos + kTag.size();
		const size_t close = text.find(L']', from);
		const size_t nl = text.find(L'\n', from);
		if (close == std::wstring::npos || (nl != std::wstring::npos && nl < close)) {
			out.append(text, pos, kTag.size());
			i = from;
			continue;
		}
		std::wstring path = text.substr(from, close - from);
		while (!path.empty() && (path.front() == L' ' || path.front() == L'\t')) path.erase(0, 1);
		while (!path.empty() && (path.back() == L' ' || path.back() == L'\t' || path.back() == L'\r')) path.pop_back();
		if (!path.empty()) paths.push_back(path);
		i = close + 1;
		if (i < text.size() && text[i] == L' ') ++i;	// the marker carries a trailing space
	}
	while (!out.empty() && (out.back() == L'\n' || out.back() == L'\r' || out.back() == L' ' || out.back() == L'\t')) {
		out.pop_back();
	}
	return out;
}

// Thumbnail pixel size: keep the aspect ratio, shrink into maxW x maxH, never upscale.
static void ThumbSize(const std::wstring &path, int maxW, int maxH, int &outW, int &outH) noexcept {
	int iw = 0, ih = 0;
	void *image = ImageLoadCached(path, &iw, &ih);
	if (image == nullptr || iw <= 0 || ih <= 0) {
		outW = std::min(maxW, NcScale(220));
		outH = std::min(maxH, NcScale(110));
		return;
	}
	const double s = std::min(1.0, std::min(static_cast<double>(maxW) / iw, static_cast<double>(maxH) / ih));
	outW = std::max(1, static_cast<int>(iw * s));
	outH = std::max(1, static_cast<int>(ih * s));
}

// Attachments change the composer height: move the edit, relayout and repaint.
static void AttachmentsChanged() noexcept {
	g_needLayout = true;
	if (g_hwnd != nullptr) {
		PositionEdit();
		UpdateScrollBar();
		InvalidateRect(g_hwnd, nullptr, FALSE);
	}
}

// Clipboard images -> local files (pasted alongside the composer). The paths
// are folded into chips in the UI and turned into hax "[pasted image: <path>]"
// markers when the message is sent.
static bool ClipboardImagesToPaths(std::vector<std::wstring> &paths) noexcept {
	const std::wstring dir = AgentDataDir(L"pasted");
	if (dir.empty()) return false;

	// 1) image files copied in Explorer
	if (IsClipboardFormatAvailable(CF_HDROP)) {
		const HANDLE h = GetClipboardData(CF_HDROP);
		if (h != nullptr) {
			const HDROP drop = static_cast<HDROP>(h);
			const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
			for (UINT i = 0; i < count; ++i) {
				const UINT len = DragQueryFileW(drop, i, nullptr, 0);
				if (len == 0) continue;
				std::wstring path(static_cast<size_t>(len) + 1, L'\0');
				if (DragQueryFileW(drop, i, &path[0], len + 1) == 0) continue;
				path.resize(len);
				const size_t dot = path.find_last_of(L'.');
				if (dot == std::wstring::npos) continue;
				const std::wstring ext = path.substr(dot);
				if (_wcsicmp(ext.c_str(), L".png") != 0 && _wcsicmp(ext.c_str(), L".jpg") != 0
					&& _wcsicmp(ext.c_str(), L".jpeg") != 0 && _wcsicmp(ext.c_str(), L".gif") != 0
					&& _wcsicmp(ext.c_str(), L".webp") != 0) {
					continue;
				}
				paths.push_back(path);
			}
		}
		if (!paths.empty()) return true;
	}

	WCHAR name[64];
	swprintf_s(name, COUNTOF(name), L"paste-%llu.png", static_cast<unsigned long long>(GetTickCount64()));
	std::wstring path = dir;
	path.push_back(L'\\');
	path += name;

	// 2) raw PNG bytes (browsers, Snipping Tool)
	const UINT fmtPng = RegisterClipboardFormatW(L"PNG");
	if (fmtPng != 0 && IsClipboardFormatAvailable(fmtPng)) {
		const HANDLE h = GetClipboardData(fmtPng);
		if (h != nullptr) {
			const SIZE_T size = GlobalSize(h);
			const void *data = GlobalLock(h);
			if (data != nullptr && size >= 8) {
				static const BYTE kSig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
				if (memcmp(data, kSig, 8) == 0 && WriteBytesToFile(path, data, size)) {
					paths.push_back(path);
				}
			}
			if (data != nullptr) GlobalUnlock(h);
		}
		if (!paths.empty()) return true;
	}

	// 3) CF_DIB (any screen capture): encode through GDI+
	if (IsClipboardFormatAvailable(CF_DIB)) {
		const HANDLE h = GetClipboardData(CF_DIB);
		if (h != nullptr) {
			const SIZE_T size = GlobalSize(h);
			const void *data = GlobalLock(h);
			if (data != nullptr && size > 0 && ImageWriteDibAsPng(data, size, path)) {
				paths.push_back(path);
			}
			if (data != nullptr) GlobalUnlock(h);
		}
		if (!paths.empty()) return true;
	}

	// 4) CF_BITMAP (apps that only expose a GDI bitmap, e.g. .NET Clipboard.SetImage)
	if (IsClipboardFormatAvailable(CF_BITMAP)) {
		const HANDLE h = GetClipboardData(CF_BITMAP);
		if (h != nullptr && ImageWriteHbitmapAsPng(static_cast<HBITMAP>(h), path)) {
			paths.push_back(path);
		}
	}
	return !paths.empty();
}

static bool PasteClipboardToComposer() noexcept {
	if (g_hwndEdit == nullptr) return false;
	std::vector<std::wstring> paths;
	if (!OpenClipboard(g_hwndEdit)) return false;
	const bool ok = ClipboardImagesToPaths(paths);
	CloseClipboard();
	if (!ok || paths.empty()) return false;
	bool added = false;
	for (std::wstring &path : paths) {
		if (std::find(g_attachments.begin(), g_attachments.end(), path) != g_attachments.end()) continue;
		g_attachments.push_back(std::move(path));
		added = true;
	}
	if (added) AttachmentsChanged();
	SetFocus(g_hwndEdit);
	return true;	// consume the paste either way (already attached or just added)
}

//----------------------------------------------------------------------
// entry building
//----------------------------------------------------------------------

static Entry &AddEntry(int kind) noexcept {
	g_entries.emplace_back();
	Entry &e = g_entries.back();
	e.kind = kind;
	e.dirty = true;
	g_needLayout = true;
	return e;
}

static void AppendUtf8(std::string &dst, const char *src, int len) noexcept {
	if (src == nullptr || len == 0) return;
	if (len < 0) len = static_cast<int>(lstrlenA(src));
	if (len <= 0) return;
	dst.append(src, static_cast<size_t>(len));
}

static Entry *LastOfKind(int kind) noexcept {
	if (g_entries.empty()) return nullptr;
	Entry &e = g_entries.back();
	return e.kind == kind ? &e : nullptr;
}

static Entry *ActiveTool() noexcept {
	for (int i = static_cast<int>(g_entries.size()) - 1; i >= 0; --i) {
		Entry &e = g_entries[static_cast<size_t>(i)];
		if (e.kind == K_Tool && e.active) return &e;
	}
	return nullptr;
}

// Tool results (and any images they carry) arrive in call order: attach them
// to the oldest still-active card so a batched tool call pairs correctly.
static Entry *EarliestActiveTool() noexcept {
	for (Entry &e : g_entries) {
		if (e.kind == K_Tool && e.active) return &e;
	}
	return nullptr;
}

static void FindPathInArgs(const std::string &args, std::wstring &out) noexcept {
	size_t pos = args.find("\"path\"");
	if (pos == std::string::npos) return;
	pos = args.find(':', pos + 6);
	if (pos == std::string::npos) return;
	++pos;
	while (pos < args.size() && (args[pos] == ' ' || args[pos] == '\t')) ++pos;
	if (pos >= args.size() || args[pos] != '"') return;
	++pos;
	std::string path;
	while (pos < args.size() && args[pos] != '"') {
		if (args[pos] == '\\' && pos + 1 < args.size()) {
			++pos;
			char c = args[pos];
			if (c == 'n') c = '\n';
			else if (c == 't') c = '\t';
			path.push_back(c);
		} else {
			path.push_back(args[pos]);
		}
		++pos;
	}
	if (!path.empty()) out = Utf8ToWide(path);
}

static std::wstring OutcomeText(int sub) noexcept {
	switch (sub) {
	case HAX_OUTCOME_COMPLETE: return U(L"completed", L"完成");
	case HAX_OUTCOME_PROVIDER_ERROR: return U(L"provider error", L"Provider 错误");
	case HAX_OUTCOME_INTERRUPTED: return U(L"cancelled", L"已取消");
	case HAX_OUTCOME_PAUSED: return U(L"paused", L"已暂停");
	case HAX_OUTCOME_MAX_TURNS: return U(L"max turns reached", L"达到最大轮数");
	default: return U(L"failed", L"失败");
	}
}

static void AddNoteText(const std::wstring &text, bool error) noexcept {
	Entry &e = AddEntry(error ? K_Error : K_Note);
	e.text = WideToUtf8(text);
	e.dirty = true;
}

static std::wstring StatusFromHax() noexcept {
	if (!g_inited || g_hax.provider_name == nullptr) return std::wstring();
	std::wstring provider = Utf8ToWide(g_hax.provider_name());
	std::wstring model = g_hax.model_name ? Utf8ToWide(g_hax.model_name()) : std::wstring();
	if (provider.empty()) provider = L"hax_core";
	if (model.empty()) model = U(L"(no model)", L"(未选择模型)");
	return provider + L"  ·  " + model;
}

static void RefreshModelLabel() noexcept {
	if (g_inited) {
		g_model = StatusFromHax();
	} else if (g_initFailed) {
		g_model = U(L"hax_core · not configured", L"hax_core · 未配置");
	} else {
		g_model = L"hax_core";
	}
}

static void HaxNotify(void *user) noexcept {
	AgentNotifyCtx *ctx = static_cast<AgentNotifyCtx *>(user);
	if (ctx == nullptr || ctx->hwnd == nullptr) {
		return;
	}
	const int slot = (ctx->slot >= 0 && ctx->slot < AGENT_MAX_CONVERSATIONS) ? ctx->slot : 0;
	if (InterlockedExchange(&g_wakePending[slot], 1) == 0) {
		PostMessageW(ctx->hwnd, WM_AGENT_WAKE, static_cast<WPARAM>(ctx->slot), 0);
	}
}

static void BindNotify() noexcept {
	Conversation &c = g_convs[g_activeConv];
	c.notify.hwnd = g_hwnd;
	c.notify.slot = g_activeConv;
	if (c.inited && c.hax.set_notify) {
		c.hax.set_notify(HaxNotify, &c.notify);
	}
}

// The remote page lists the folder's history sessions. hax__session_info()
// rescans the sessions folder and parses every session file on each call, so
// keep the rendered JSON and rebuild it only when the live session changes.
static std::string g_remoteHistoryJson;
static std::vector<std::string> g_remoteHistoryPaths;
static std::wstring g_remoteHistoryWs;
static bool g_remoteHistoryValid = false;

static void InvalidateRemoteHistory() noexcept {
	g_remoteHistoryValid = false;
}

static void UpdateSessionPath() noexcept {
	if (!g_inited || g_hax.session_path == nullptr) return;
	const char *p = g_hax.session_path();
	if (p != nullptr && *p != '\0') {
		if (g_convs[g_activeConv].sessionPath != p) InvalidateRemoteHistory();
		g_convs[g_activeConv].sessionPath = p;
	}
}

// Refresh a conversation's cached busy flag from its own hax instance.
static bool ConversationBusy(int slot) noexcept {
	if (slot < 0 || slot >= AGENT_MAX_CONVERSATIONS) return false;
	Conversation &c = g_convs[slot];
	if (!c.used) return false;
	if (c.inited && c.hax.busy != nullptr) {
		c.busy = c.hax.busy() != 0;
	}
	return c.busy;
}

// Parallel conversations get their own loaded copy of hax_core.dll so each
// module instance keeps an isolated hax_host, worker thread and event queue.
static bool PrepareInstanceDll(int slot, WCHAR *outPath, int cch) noexcept {
	WCHAR exeDir[MAX_PATH];
	GetModuleFileNameW(nullptr, exeDir, COUNTOF(exeDir));
	PathRemoveFileSpecW(exeDir);
	WCHAR src[MAX_PATH];
	PathCombineW(src, exeDir, L"hax_core.dll");
	if (slot <= 0) {
		if (GetFileAttributesW(src) != INVALID_FILE_ATTRIBUTES) {
			lstrcpynW(outPath, src, cch);
		} else {
			outPath[0] = L'\0';
		}
		return true;
	}
	WCHAR local[MAX_PATH];
	if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, COUNTOF(local)) == 0) return false;
	WCHAR parent[MAX_PATH];
	PathCombineW(parent, local, L"NotaCode");
	CreateDirectoryW(parent, nullptr);
	WCHAR dir[MAX_PATH];
	PathCombineW(dir, parent, L"agent_instances");
	if (!CreateDirectoryW(dir, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
		if (GetFileAttributesW(dir) == INVALID_FILE_ATTRIBUTES) return false;
	}
	WCHAR caSrc[MAX_PATH], caDst[MAX_PATH];
	PathCombineW(caSrc, exeDir, L"cacert.pem");
	PathCombineW(caDst, dir, L"cacert.pem");
	if (GetFileAttributesW(caSrc) != INVALID_FILE_ATTRIBUTES
		&& GetFileAttributesW(caDst) == INVALID_FILE_ATTRIBUTES) {
		CopyFileW(caSrc, caDst, FALSE);
	}
	WCHAR dst[MAX_PATH];
	swprintf_s(dst, COUNTOF(dst), L"%s\\hax_core_inst%d.dll", dir, slot);
	bool needCopy = true;
	WIN32_FILE_ATTRIBUTE_DATA sa, da;
	if (GetFileAttributesExW(dst, GetFileExInfoStandard, &da)
		&& GetFileAttributesExW(src, GetFileExInfoStandard, &sa)) {
		needCopy = sa.nFileSizeLow != da.nFileSizeLow || sa.nFileSizeHigh != da.nFileSizeHigh
			|| CompareFileTime(&sa.ftLastWriteTime, &da.ftLastWriteTime) != 0;
	}
	if (needCopy) {
		if (!CopyFileW(src, dst, FALSE)) {
			swprintf_s(dst, COUNTOF(dst), L"%s\\hax_core_inst%d_%lu.dll", dir, slot, GetTickCount());
			if (!CopyFileW(src, dst, TRUE)) return false;
		}
	}
	lstrcpynW(outPath, dst, cch);
	return true;
}

static void ShutdownConversationBackend(int slot) noexcept {
	if (slot < 0 || slot >= AGENT_MAX_CONVERSATIONS) return;
	Conversation &c = g_convs[slot];
	if (c.inited && c.hax.shutdown) {
		c.hax.shutdown();
	}
	if (c.hax.hMod != nullptr) {
		FreeLibrary(c.hax.hMod);
	}
	c.hax = HaxApi();
	c.inited = false;
	c.initFailed = false;
	c.busy = false;
	c.canResume = false;
	c.autoRestored = false;
	c.model.clear();
	c.status.clear();
	c.entries.clear();
	c.stickBottom = true;
	c.scrollY = 0;
	c.contentH = 0;
	c.draft.clear();
	c.attachments.clear();
	c.sessionPath.clear();
	c.models.clear();
	c.modelsFor.clear();
	c.used = false;
}

static void ResetAllConversations() noexcept {
	InvalidateRemoteHistory();
	for (int i = 0; i < AGENT_MAX_CONVERSATIONS; i++) {
		ShutdownConversationBackend(i);
	}
	g_activeConv = 0;
	g_convs[0] = Conversation();
	g_convs[0].used = true;
	g_convs[0].notify.slot = 0;
}

static void EnsureActiveConversation() noexcept {
	if (g_activeConv < 0 || g_activeConv >= AGENT_MAX_CONVERSATIONS) g_activeConv = 0;
	if (!g_convs[g_activeConv].used) {
		g_convs[g_activeConv] = Conversation();
		g_convs[g_activeConv].used = true;
		g_convs[g_activeConv].notify.slot = g_activeConv;
	}
}

static std::wstring g_agentCwd;

//----------------------------------------------------------------------
// SSH environment for hax_core: remote read/write through Remote.cpp plus
// password-free bash via ssh.exe (its askpass env is set by the ssh session)
//----------------------------------------------------------------------

static char *AgentDupUtf8(const std::wstring &text) noexcept {
	const std::string u = WideToUtf8(text);
	char *p = static_cast<char *>(malloc(u.size() + 1));
	if (p != nullptr) {
		memcpy(p, u.data(), u.size());
		p[u.size()] = '\0';
	}
	return p;
}

static bool AgentSshTarget(const char *path, RemoteTarget &t, std::wstring &uri) noexcept {
	LPCWSTR ws = WorkspaceGetFolder();
	if (ws == nullptr || !RemoteParseUri(ws, t)) {
		return false;
	}
	std::wstring p = (path != nullptr) ? Utf8ToWide(path) : std::wstring();
	for (WCHAR &ch : p) {
		if (ch == L'\\') ch = L'/';
	}
	if (p.empty() || p[0] != L'/') {
		p = L"/" + p;
	}
	t.path = p;
	uri = RemoteMakeUri(t);
	return true;
}

static int AgentSshReadFile(const char *path, char **data, size_t *len, char **err, void *user) noexcept {
	UNREFERENCED_PARAMETER(user);
	if (data != nullptr) *data = nullptr;
	if (len != nullptr) *len = 0;
	if (err != nullptr) *err = nullptr;
	RemoteTarget t;
	std::wstring uri;
	if (path == nullptr || !AgentSshTarget(path, t, uri)) {
		if (err != nullptr) *err = AgentDupUtf8(L"invalid remote path");
		return -1;
	}
	// guard: the read tool is for source-sized files; bigger files go through bash
	{
		std::string sizeOut;
		DWORD rc = 0;
		std::wstring cmdErr;
		const std::wstring cmd = L"wc -c < " + RemoteQuoteWord(t.path.c_str());
		if (RemoteRunCommand(uri.c_str(), cmd.c_str(), sizeOut, rc, 15000, cmdErr) && rc == 0) {
			const long long size = _strtoi64(sizeOut.c_str(), nullptr, 10);
			if (size > 8LL * 1024 * 1024) {
				if (err != nullptr) {
					*err = AgentDupUtf8(L"the remote file is larger than 8 MB; use bash (grep/head/tail) to read parts of it");
				}
				return -1;
			}
		}
	}
	std::string content;
	std::wstring werr;
	if (!RemoteReadFile(uri.c_str(), content, werr)) {
		if (err != nullptr) {
			*err = AgentDupUtf8(werr.empty() ? std::wstring(L"cannot read the remote file") : werr);
		}
		return -1;
	}
	char *copy = static_cast<char *>(malloc(content.size() + 1));
	if (copy == nullptr) {
		if (err != nullptr) *err = AgentDupUtf8(L"out of memory");
		return -1;
	}
	if (!content.empty()) memcpy(copy, content.data(), content.size());
	copy[content.size()] = '\0';
	if (data != nullptr) {
		*data = copy;
	} else {
		free(copy);
	}
	if (len != nullptr) *len = content.size();
	return 0;
}

static int AgentSshWriteFile(const char *path, const char *data, size_t len, int *created, char **err, void *user) noexcept {
	UNREFERENCED_PARAMETER(user);
	if (created != nullptr) *created = 0;
	if (err != nullptr) *err = nullptr;
	RemoteTarget t;
	std::wstring uri;
	if (path == nullptr || !AgentSshTarget(path, t, uri)) {
		if (err != nullptr) *err = AgentDupUtf8(L"invalid remote path");
		return -1;
	}
	// parent directories are created automatically (like the local write tool)
	std::wstring parent;
	const size_t slash = t.path.rfind(L'/');
	if (slash != std::wstring::npos && slash > 0) {
		parent = t.path.substr(0, slash);
	}
	if (!parent.empty()) {
		std::string mkOut;
		DWORD rc = 0;
		std::wstring mkErr;
		const std::wstring cmd = L"mkdir -p " + RemoteQuoteWord(parent.c_str());
		if (!RemoteRunCommand(uri.c_str(), cmd.c_str(), mkOut, rc, 15000, mkErr) || rc != 0) {
			if (err != nullptr) {
				*err = AgentDupUtf8(mkErr.empty() ? std::wstring(L"cannot create the remote folder") : mkErr);
			}
			return -1;
		}
	}
	const bool existed = RemoteFileExists(uri.c_str());
	std::wstring werr;
	if (!RemoteWriteFile(uri.c_str(), data, len, werr)) {
		if (err != nullptr) {
			*err = AgentDupUtf8(werr.empty() ? std::wstring(L"cannot write the remote file") : werr);
		}
		return -1;
	}
	if (created != nullptr) *created = existed ? 0 : 1;
	return 0;
}

static void AgentSshFreeBuf(void *ptr, void *user) noexcept {
	UNREFERENCED_PARAMETER(user);
	free(ptr);
}

static hax_ssh_io g_sshIo = { AgentSshReadFile, AgentSshWriteFile, AgentSshFreeBuf, nullptr };

static void EnsureInit() noexcept {
	if (g_hax.tried) return;
	WCHAR dllPath[MAX_PATH];
	dllPath[0] = L'\0';
	const bool haveDll = PrepareInstanceDll(g_activeConv, dllPath, COUNTOF(dllPath));
	if (!haveDll || !g_hax.EnsureLoaded(dllPath[0] != L'\0' ? dllPath : nullptr)) {
		g_initFailed = true;
		AddNoteText(U(L"hax_core.dll was not found next to NotaCode.exe. Build it with build\\hax\\build_hax_core.ps1 and copy it (with cacert.pem) beside the exe.",
			L"未找到 hax_core.dll。请运行 build\\hax\\build_hax_core.ps1 生成，并和 cacert.pem 一起放到 NotaCode.exe 同目录。"), true);
		RefreshModelLabel();
		return;
	}
	if (g_inited || g_initFailed) return;

	WCHAR dir[MAX_PATH];
	LPCWSTR ws = WorkspaceGetFolder();
	const bool bRemote = (ws != nullptr && RemoteIsPath(ws));
	if (ws != nullptr && *ws != L'\0' && !bRemote) {
		lstrcpynW(dir, ws, COUNTOF(dir));
	} else {
		GetCurrentDirectoryW(COUNTOF(dir), dir);
	}
	const std::string cwd = WideToUtf8(dir);
	// compare by workspace (a remote workspace has no local cwd of its own)
	g_agentCwd = (ws != nullptr && *ws != L'\0') ? ws : dir;
	if (bRemote) {
		// SSH workspace: the agent works on the remote host — bash via ssh.exe and
		// read/write/edit through this process's ssh session (Remote.cpp callbacks)
		if (g_hax.set_wsl_env != nullptr) {
			g_hax.set_wsl_env(nullptr, nullptr);
		}
		RemoteTarget target;
		if (g_hax.set_ssh_env != nullptr && RemoteParseUri(ws, target)) {
			std::wstring remoteHome;
			RemoteHomeDir(ws, remoteHome);
			const std::string userU = WideToUtf8(target.user);
			const std::string hostU = WideToUtf8(target.host);
			const std::string cwdU = WideToUtf8(target.path);
			const std::string homeU = WideToUtf8(remoteHome);
			g_hax.set_ssh_env(userU.c_str(), hostU.c_str(), target.port, cwdU.c_str(), homeU.c_str(), &g_sshIo);
		}
	} else {
		if (g_hax.set_ssh_env != nullptr) {
			g_hax.set_ssh_env(nullptr, nullptr, 0, nullptr, nullptr, nullptr);
		}
		// Terminal environment (WSL vs Windows): the agent's tools follow the shell
		// environment (WSL paths + wsl.exe bash instead of Windows paths + cmd)
		if (g_hax.set_wsl_env != nullptr) {
			WCHAR wslDistro[128] = L"";
			WCHAR wslCwd[MAX_PATH] = L"";
			if (TerminalCurrentWslDistroName(wslDistro, COUNTOF(wslDistro))
				&& WslPathFromWinPath(dir, wslCwd, COUNTOF(wslCwd))) {
				const std::string distroUtf8 = WideToUtf8(wslDistro);
				const std::string wslCwdUtf8 = WideToUtf8(wslCwd);
				g_hax.set_wsl_env(distroUtf8.c_str(), wslCwdUtf8.c_str());
			} else {
				g_hax.set_wsl_env(nullptr, nullptr);
			}
		}
	}
	const int initRc = g_hax.init(cwd.c_str());
	if (initRc != 0) {
		g_initFailed = true;
		const std::wstring err = g_hax.last_error ? Utf8ToWide(g_hax.last_error()) : U(L"unknown error", L"未知错误");
		AddNoteText(err, true);
		AddNoteText(U(
			L"Set HAX_PROVIDER / HAX_API_KEY / HAX_MODEL or configure %APPDATA%\\hax\\config.json, then reopen this panel.",
			L"请设置环境变量 HAX_PROVIDER / HAX_API_KEY / HAX_MODEL，或编辑 %APPDATA%\\hax\\config.json 后重新打开面板。"), false);
		RefreshModelLabel();
		g_status.clear();
		return;
	}
	g_inited = true;
	g_initFailed = false;
	BindNotify();
	if (g_hax.has_previous_session) {
		g_canResume = g_hax.has_previous_session() != 0;
	}
	UpdateSessionPath();
	RefreshModelLabel();
	g_status = U(L"ready", L"就绪");
	g_needLayout = true;
}

static void FoldFinishedTurn() noexcept;
static void FoldAllTurns() noexcept;

static void HandleEvent(hax_event &ev) noexcept {
	switch (ev.kind) {
	case HAX_EV_USER: {
		Entry &e = AddEntry(K_User);
		AppendUtf8(e.text, ev.text, ev.text_len);
		break;
	}
	case HAX_EV_TEXT: {
		if (ev.text == nullptr || ev.text_len <= 0) break;
		Entry *e = LastOfKind(K_Assistant);
		if (e == nullptr) e = &AddEntry(K_Assistant);
		AppendUtf8(e->text, ev.text, ev.text_len);
		e->dirty = true;
		break;
	}
	case HAX_EV_REASONING: {
		if (ev.text == nullptr || ev.text_len <= 0) break;
		Entry *e = LastOfKind(K_Reasoning);
		if (e == nullptr) e = &AddEntry(K_Reasoning);
		AppendUtf8(e->text, ev.text, ev.text_len);
		e->dirty = true;
		break;
	}
	case HAX_EV_TOOL_START: {
		Entry &e = AddEntry(K_Tool);
		e.name = ev.text ? std::string(ev.text, ev.text_len > 0 ? ev.text_len : lstrlenA(ev.text)) : std::string("tool");
		e.callId = ev.text2 ? std::string(ev.text2) : std::string();
		e.active = true;
		break;
	}
	case HAX_EV_TOOL_SEEN: {
		Entry *e = ActiveTool();
		if (e != nullptr && ev.text2 != nullptr) {
			e->args.assign(ev.text2, ev.text2_len > 0 ? static_cast<size_t>(ev.text2_len) : strlen(ev.text2));
			if (e->expanded) e->dirty = true;
		}
		break;
	}
	case HAX_EV_TOOL_DISPLAY: {
		Entry *e = ActiveTool();
		if (e != nullptr && ev.text != nullptr && ev.text_len > 0) {
			AppendUtf8(e->output, ev.text, ev.text_len);
			if (e->expanded) e->dirty = true;
		}
		break;
	}
	case HAX_EV_TOOL_IMAGE: {
		Entry *e = EarliestActiveTool();
		if (e != nullptr && ev.text != nullptr && ev.text_len > 0) {
			const char *mime = ev.text2 != nullptr ? ev.text2 : "image/png";
			std::wstring path = StoreAgentImage(ev.text, ev.text_len, mime);
			if (!path.empty()) {
				e->images.push_back(std::move(path));
				e->dirty = true;
				g_needLayout = true;
			}
		}
		break;
	}
	case HAX_EV_TOOL_END: {
		Entry *e = nullptr;
		for (int i = static_cast<int>(g_entries.size()) - 1; i >= 0; --i) {
			Entry &c = g_entries[static_cast<size_t>(i)];
			if (c.kind != K_Tool || !c.active) continue;
			if (ev.text2 != nullptr && (!c.callId.empty()) && c.callId == ev.text2) { e = &c; break; }
			if (e == nullptr) e = &c;
		}
		if (e == nullptr) e = ActiveTool();
		if (e != nullptr) {
			e->active = false;
			e->action = static_cast<int>(ev.v1);
			e->dirty = true;
		}
		// write/edit modified a workspace file: let the main window reload it if open
		if (e != nullptr && e->action == 0 && ev.d1 == 0.0) {
			if (e->name == "write" || e->name == "edit") {
				std::wstring path;
				FindPathInArgs(e->args, path);
				if (!path.empty() && g_hwndMain != nullptr) {
					// custom main-window message handled in NotaCode.cpp (WM_COPYDATA-free)
					PostMessageW(g_hwndMain, WM_APP + 0x52, 0, reinterpret_cast<LPARAM>(new std::wstring(path)));
				}
			}
			// bash or a write/edit tool may have created or renamed workspace files
			if (e->name == "write" || e->name == "edit" || e->name == "bash" || e->name == "task_wait") {
				FileTreeNotifyChanged();
			}
		}
		break;
	}
	case HAX_EV_MODELS: {
		const char *text = ev.text != nullptr ? ev.text : "";
		const int len = ev.text_len > 0 ? ev.text_len : static_cast<int>(strlen(text));
		if (ev.sub == 0) {
			g_models.clear();
			int start = 0;
			for (int i = 0; i <= len; ++i) {
				if (i == len || text[i] == '\n') {
					if (i > start) g_models.emplace_back(text + start, static_cast<size_t>(i - start));
					start = i + 1;
				}
			}
			const char *pn = (g_hax.provider_name != nullptr) ? g_hax.provider_name() : "";
			g_modelsFor = (pn != nullptr) ? pn : "";
			g_status = U(L"ready", L"就绪");
			if (g_waitingModelMenu && g_hwnd != nullptr) {
				g_waitingModelMenu = false;
				PostMessageW(g_hwnd, WM_AGENT_MODELS, 0, 0);
			}
		} else {
			g_waitingModelMenu = false;
			AddNoteText(U(L"Could not list models: ", L"获取模型列表失败：") + Utf8ToWide(text, len), true);
			g_status = U(L"ready", L"就绪");
		}
		break;
	}
	case HAX_EV_RETRY:
	case HAX_EV_NOTE: {
		if (ev.text != nullptr && *ev.text) {
			Entry &e = AddEntry(K_Note);
			AppendUtf8(e.text, ev.text, ev.text_len);
		}
		break;
	}
	case HAX_EV_DIAG: {
		if (ev.text != nullptr && *ev.text) {
			Entry &e = AddEntry(ev.sub == 1 ? K_Error : K_Note);
			AppendUtf8(e.text, ev.text, ev.text_len);
		}
		break;
	}
	case HAX_EV_ERROR: {
		Entry &e = AddEntry(K_Error);
		AppendUtf8(e.text, ev.text, ev.text_len);
		g_status = U(L"error", L"出错");
		break;
	}
	case HAX_EV_PROGRESS: {
		WCHAR buf[128];
		swprintf_s(buf, COUNTOF(buf), U(L"prefilling context %lld / %lld", L"预填充上下文 %lld / %lld").c_str(), ev.v1, ev.v2);
		g_status = buf;
		break;
	}
	case HAX_EV_STATE: {
		const bool busy = ev.v1 != 0;
		if (busy != g_busy) {
			g_busy = busy;
			if (g_busy) {
				SetTimer(g_hwnd, IDT_AGENT_POLL, 80, nullptr);
				g_status = U(L"thinking…", L"思考中…");
			} else {
				KillTimer(g_hwnd, IDT_AGENT_POLL);
			}
			g_needLayout = true;
		}
		break;
	}
	case HAX_EV_DONE: {
		g_busy = false;
		KillTimer(g_hwnd, IDT_AGENT_POLL);
		// fold the thinking process and tool calls of the finished turn away;
		// only the reply stays visible until the toggle row is expanded
		FoldFinishedTurn();
		if (ev.sub == HAX_OUTCOME_COMPLETE) {
			WCHAR buf[256];
			swprintf_s(buf, COUNTOF(buf), L"✔ %s · %lld %s · %lld tokens · $%.4f",
				OutcomeText(ev.sub).c_str(), ev.v1,
				U(L"turns", L"轮").c_str(),
				ev.v2 < 0 ? 0LL : ev.v2, ev.d1);
			Entry &e = AddEntry(K_Done);
			e.text = WideToUtf8(buf);
			WCHAR st[128];
			swprintf_s(st, COUNTOF(st), U(L"done · %lld turns", L"完成 · %lld 轮").c_str(), ev.v1);
			g_status = st;
		} else {
			const std::wstring outcome = OutcomeText(ev.sub);
			WCHAR buf[256];
			swprintf_s(buf, COUNTOF(buf), L"■ %s · %lld %s", outcome.c_str(), ev.v1, U(L"turns", L"轮").c_str());
			Entry &e = AddEntry(K_Done);
			e.text = WideToUtf8(buf);
			g_status = outcome;
			if (ev.text != nullptr && *ev.text) {
				Entry &ee = AddEntry(K_Error);
				AppendUtf8(ee.text, ev.text, ev.text_len);
			}
		}
		FileTreeNotifyChanged();
		g_needLayout = true;
		break;
	}
	default:
		break;
	}
}

static bool DrainEvents() noexcept {
	if (!g_inited || g_hax.poll == nullptr) return false;
	hax_event ev;
	bool changed = false;
	while (g_hax.poll(&ev)) {
		HandleEvent(ev);
		g_hax.event_free(&ev);
		changed = true;
	}
	if (changed) {
		UpdateSessionPath();
		RefreshModelLabel();
		g_needLayout = true;
		// While the agent is running, WM_TIMER (80 ms) coalesces repaints.
		if (!g_busy && g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
	}
	return changed;
}

//----------------------------------------------------------------------
// action helpers
//----------------------------------------------------------------------

static void ClearEntries() noexcept {
	g_entries.clear();
	g_scrollY = 0;
	g_contentH = 0;
	g_stickBottom = true;
	g_needLayout = true;
	g_hasSelection = false;
	g_mouseSelecting = false;
}

// Fold the reasoning blocks and tool calls of the turn that starts at the
// user bubble `userIndex` (entries up to `endIndex`, exclusive) behind one
// toggle row inserted right after the bubble. The final assistant text and
// notes stay visible; hidden entries keep their place in the list.
static int g_foldSeq = 0;

static void FoldTurnRange(int userIndex, int endIndex) noexcept {
	if (userIndex < 0 || userIndex >= static_cast<int>(g_entries.size())) return;
	if (endIndex > static_cast<int>(g_entries.size())) endIndex = static_cast<int>(g_entries.size());
	int toolCount = 0;
	int reasoningCount = 0;
	for (int i = userIndex + 1; i < endIndex; ++i) {
		const Entry &e = g_entries[static_cast<size_t>(i)];
		if (e.foldTurn != 0) continue;
		if (e.kind == K_Tool) ++toolCount;
		else if (e.kind == K_Reasoning) ++reasoningCount;
	}
	if (toolCount == 0 && reasoningCount == 0) return;

	const int foldId = ++g_foldSeq;
	Entry fold;
	fold.kind = K_Fold;
	fold.foldTurn = foldId;
	fold.toolCount = toolCount;
	fold.reasoningCount = reasoningCount;
	fold.expanded = false;
	fold.dirty = true;
	g_entries.insert(g_entries.begin() + (userIndex + 1), std::move(fold));
	// the insert shifted everything after the bubble by one
	for (int i = userIndex + 2; i <= endIndex && i < static_cast<int>(g_entries.size()); ++i) {
		Entry &e = g_entries[static_cast<size_t>(i)];
		if (e.foldTurn != 0) continue;
		if (e.kind != K_Tool && e.kind != K_Reasoning) continue;
		e.foldTurn = foldId;
		e.hidden = true;
		e.dirty = true;
		if (e.kind == K_Reasoning) e.collapsed = true;
		if (!e.vis.empty()) std::vector<VisLine>().swap(e.vis);
		if (!e.imageBoxes.empty()) std::vector<VisImage>().swap(e.imageBoxes);
	}
	g_needLayout = true;
}

// A live turn just finished: fold everything after the last user bubble.
static void FoldFinishedTurn() noexcept {
	for (int i = static_cast<int>(g_entries.size()) - 1; i >= 0; --i) {
		if (g_entries[static_cast<size_t>(i)].kind == K_User) {
			FoldTurnRange(i, static_cast<int>(g_entries.size()));
			return;
		}
	}
}

// Restored history: fold every completed turn (each user bubble starts one).
static void FoldAllTurns() noexcept {
	std::vector<int> users;
	for (int i = 0; i < static_cast<int>(g_entries.size()); ++i) {
		if (g_entries[static_cast<size_t>(i)].kind == K_User) users.push_back(i);
	}
	for (int k = static_cast<int>(users.size()) - 1; k >= 0; --k) {
		const int begin = users[static_cast<size_t>(k)];
		const int end = (k + 1 < static_cast<int>(users.size()))
			? users[static_cast<size_t>(k + 1)]
			: static_cast<int>(g_entries.size());
		FoldTurnRange(begin, end);
	}
	for (Entry &re : g_entries) {
		if (re.kind == K_Reasoning && !re.collapsed) {
			re.collapsed = true;
			re.dirty = true;
		}
	}
	g_needLayout = true;
}

static void AgentCancelInternal() noexcept {
	if (g_inited && g_busy && g_hax.cancel != nullptr) {
		g_hax.cancel();
		g_status = U(L"cancelling…", L"正在取消…");
		InvalidateRect(g_hwnd, nullptr, FALSE);
	}
}

void AgentPanelCancel() noexcept {
	AgentCancelInternal();
}

// Adds a file/folder mention to the chat composer (file tree context menu).
void AgentPanelAddContextPath(LPCWSTR path, int line, int endLine) noexcept {
	if (path == nullptr || *path == L'\0' || g_hwnd == nullptr) return;
	if (!PanelIsVisible(PanelSlot_Chat) && g_hwndMain != nullptr) {
		SendMessageW(g_hwndMain, WM_COMMAND, MAKEWPARAM(IDM_VIEW_CHAT, 0), 0);
	}
	if (g_hwndEdit == nullptr) return;
	std::wstring rel;
	LPCWSTR ws = WorkspaceGetFolder();
	if (ws != nullptr && *ws != L'\0') {
		const size_t wsLen = lstrlenW(ws);
		if (_wcsnicmp(ws, path, wsLen) == 0 && (path[wsLen] == L'\\' || path[wsLen] == L'/')) {
			rel = path + wsLen + 1;
		}
	}
	if (rel.empty()) rel = path;
	for (WCHAR &ch : rel) {
		if (ch == L'\\') ch = L'/';
	}
	const DWORD attr = GetFileAttributesW(path);
	const bool isDir = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
	if (isDir) {
		if (!rel.empty() && rel.back() != L'/') rel.push_back(L'/');
	}
	std::wstring suffix;
	if (!isDir && line > 0) {
		suffix = L":" + std::to_wstring(line);
		if (endLine > line) suffix += L"-" + std::to_wstring(endLine);
	}
	const std::wstring insertion = L"@" + rel + suffix + L" ";
	const int len = GetWindowTextLengthW(g_hwndEdit);
	SendMessageW(g_hwndEdit, EM_SETSEL, len, len);
	SendMessageW(g_hwndEdit, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(insertion.c_str()));
	SetFocus(g_hwndEdit);
}

// Sends a message to the active conversation: starts a turn when idle, or queues
// it as supplemental input while the agent is running. `fromComposer` also clears
// the composer text / attachment chips on success.
static bool SubmitMessageUtf8(const std::string &utf8, bool fromComposer) noexcept {
	if (utf8.empty()) return false;
	if (!g_inited) {
		EnsureInit();
		if (!g_inited) return false;
	}
	if (g_busy) {
		// running: queue the input; the agent sees it before its next model request
		if (g_hax.inject_input == nullptr || g_hax.inject_input(utf8.c_str()) != 0) {
			AddNoteText(U(L"Agent is busy: could not queue the supplemental input.",
				L"Agent 正在运行：补充输入入队失败。"), true);
			if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
			return false;
		}
		Entry &eu = AddEntry(K_User);
		eu.text = utf8;
		eu.dirty = true;
		g_stickBottom = true;
		g_hasSelection = false;
		g_mouseSelecting = false;
		if (fromComposer) {
			g_attachments.clear();
			if (g_hwndEdit != nullptr) SetWindowTextW(g_hwndEdit, L"");
			if (g_hwnd != nullptr) PositionEdit();
		}
		g_status = U(L"supplemental input queued", L"补充输入已插入");
		g_needLayout = true;
		if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
		return true;
	}
	if (g_hax.send(utf8.c_str()) != 0) {
		const std::wstring err = g_hax.last_error ? Utf8ToWide(g_hax.last_error()) : std::wstring();
		AddNoteText(U(L"Send failed: ", L"发送失败：") + err, true);
		if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
		return false;
	}
	Entry &e = AddEntry(K_User);
	e.text = utf8;
	e.dirty = true;
	g_stickBottom = true;
	g_hasSelection = false;
	g_mouseSelecting = false;
	if (fromComposer) {
		g_attachments.clear();
		if (g_hwndEdit != nullptr) SetWindowTextW(g_hwndEdit, L"");
		if (g_hwnd != nullptr) PositionEdit();
	}
	g_busy = true;
	g_status = U(L"thinking…", L"思考中…");
	if (g_hwnd != nullptr) SetTimer(g_hwnd, IDT_AGENT_POLL, 80, nullptr);
	g_needLayout = true;
	if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
	return true;
}

static void SendFromComposer() noexcept {
	if (g_hwndEdit == nullptr) return;
	if (!g_inited) {
		EnsureInit();
		if (!g_inited) return;
	}
	const int len = GetWindowTextLengthW(g_hwndEdit);
	std::wstring text;
	if (len > 0) {
		text.assign(static_cast<size_t>(len) + 1, L'\0');
		GetWindowTextW(g_hwndEdit, &text[0], len + 1);
		text.resize(static_cast<size_t>(len));
		// trim trailing whitespace
		while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ' || text.back() == L'\t')) {
			text.pop_back();
		}
	}
	if (text.empty() && g_attachments.empty()) return;

	// attached images live as compact chips in the composer; the model still
	// gets the hax "[pasted image: <path>]" markers in front of the message
	std::wstring message;
	for (const std::wstring &path : g_attachments) {
		message += L"[pasted image: ";
		message += path;
		message += L"] ";
	}
	message += text;
	const std::string utf8 = WideToUtf8(message);
	SubmitMessageUtf8(utf8, true);
}

void AgentPanelNewSession() noexcept {
	if (!g_inited) return;
	if (g_busy) {
		// The current agent keeps running in the background: open a fresh
		// conversation backed by its own hax_core instance.
		const int slot = AllocFreshConversationSlot();
		if (slot < 0) {
			AddNoteText(U(L"Too many parallel agents are running. Wait for one to finish first.",
				L"并行运行中的 Agent 已达上限，请等待其中一个完成。"), false);
			InvalidateRect(g_hwnd, nullptr, FALSE);
			return;
		}
		ActivateConversation(slot, true);
		EnsureInit();
		if (!g_inited) {
			InvalidateRect(g_hwnd, nullptr, FALSE);
			return;
		}
		g_autoRestored = true;
		UpdateSessionPath();
		g_status = U(L"new session", L"新会话");
		if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
		return;
	}
	if (g_hax.session_new && g_hax.session_new() != 0) {
		const std::wstring err = g_hax.last_error ? Utf8ToWide(g_hax.last_error()) : std::wstring();
		AddNoteText(err, true);
		InvalidateRect(g_hwnd, nullptr, FALSE);
		return;
	}
	ClearEntries();
	UpdateSessionPath();
	if (g_hax.has_previous_session) g_canResume = g_hax.has_previous_session() != 0;
	g_status = U(L"new session", L"新会话");
	InvalidateRect(g_hwnd, nullptr, FALSE);
}

//----------------------------------------------------------------------
// remote control (LAN web UI): state snapshot + commands, run on the UI thread
//----------------------------------------------------------------------

static void AppendJsonString(std::string &out, const std::string &s) noexcept {
	out.push_back('"');
	for (unsigned char c : s) {
		switch (c) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20) {
				WCHAR esc[8];
				swprintf_s(esc, COUNTOF(esc), L"\\u%04x", static_cast<unsigned>(c));
				out += WideToUtf8(esc);
			} else {
				out.push_back(static_cast<char>(c));
			}
			break;
		}
	}
	out.push_back('"');
}

static std::string EncodeBase64(const std::string &bytes) noexcept {
	static const char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve((bytes.size() + 2) / 3 * 4);
	size_t i = 0;
	while (i + 3 <= bytes.size()) {
		const unsigned v = (static_cast<unsigned char>(bytes[i]) << 16)
			| (static_cast<unsigned char>(bytes[i + 1]) << 8)
			| static_cast<unsigned char>(bytes[i + 2]);
		out.push_back(kTable[(v >> 18) & 63]);
		out.push_back(kTable[(v >> 12) & 63]);
		out.push_back(kTable[(v >> 6) & 63]);
		out.push_back(kTable[v & 63]);
		i += 3;
	}
	const size_t rem = bytes.size() - i;
	if (rem == 1) {
		const unsigned v = static_cast<unsigned char>(bytes[i]) << 16;
		out.push_back(kTable[(v >> 18) & 63]);
		out.push_back(kTable[(v >> 12) & 63]);
		out += "==";
	} else if (rem == 2) {
		const unsigned v = (static_cast<unsigned char>(bytes[i]) << 16)
			| (static_cast<unsigned char>(bytes[i + 1]) << 8);
		out.push_back(kTable[(v >> 18) & 63]);
		out.push_back(kTable[(v >> 12) & 63]);
		out.push_back(kTable[(v >> 6) & 63]);
		out.push_back('=');
	}
	return out;
}

static bool ReadRemoteImageFile(const std::wstring &path, std::string &bytes, size_t maxBytes) noexcept {
	bytes.clear();
	if (path.empty()) return false;
	HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) return false;
	LARGE_INTEGER size;
	size.QuadPart = 0;
	if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0
		|| static_cast<unsigned long long>(size.QuadPart) > maxBytes) {
		CloseHandle(h);
		return false;
	}
	bytes.resize(static_cast<size_t>(size.QuadPart));
	DWORD got = 0;
	const BOOL ok = ReadFile(h, &bytes[0], static_cast<DWORD>(bytes.size()), &got, nullptr);
	CloseHandle(h);
	if (!ok || got == 0) {
		bytes.clear();
		return false;
	}
	bytes.resize(got);
	return true;
}

static std::string RemoteMimeFromPath(const std::wstring &path) noexcept {
	const size_t dot = path.find_last_of(L'.');
	const std::wstring ext = (dot == std::wstring::npos) ? std::wstring() : path.substr(dot + 1);
	if (_wcsicmp(ext.c_str(), L"jpg") == 0 || _wcsicmp(ext.c_str(), L"jpeg") == 0) return "image/jpeg";
	if (_wcsicmp(ext.c_str(), L"gif") == 0) return "image/gif";
	if (_wcsicmp(ext.c_str(), L"webp") == 0) return "image/webp";
	return "image/png";
}

static void AppendRemoteImages(std::string &out, const std::vector<std::wstring> &paths, size_t &budget) noexcept {
	out += "[";
	bool first = true;
	for (const std::wstring &path : paths) {
		if (budget == 0) break;
		if (!first) out += ",";
		std::string bytes;
		const size_t cap = std::min<size_t>(budget, 1500000);
		if (!ReadRemoteImageFile(path, bytes, cap)) {
			out += "null";
		} else {
			budget -= bytes.size();
			out += "\"data:";
			out += RemoteMimeFromPath(path);
			out += ";base64,";
			out += EncodeBase64(bytes);
			out += "\"";
		}
		first = false;
	}
	out += "]";
}

static std::string TruncateUtf8(const std::string &s, size_t maxBytes) noexcept {
	if (s.size() <= maxBytes) return s;
	size_t n = maxBytes;
	while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
	std::string out = s.substr(0, n);
	out += "\n[...]";
	return out;
}

static std::wstring RemoteConversationTitle(int slot) noexcept {
	for (const Entry &e : g_convs[slot].entries) {
		if (e.kind != K_User) continue;
		std::vector<std::wstring> ignored;
		const std::wstring text = ExtractPastedImages(Utf8ToWide(e.text), ignored);
		std::wstring title;
		for (WCHAR ch : text) {
			if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
			title.push_back(ch);
			if (title.size() >= 48) {
				title += L"\u2026";
				break;
			}
		}
		while (!title.empty() && title.front() == L' ') title.erase(title.begin());
		while (!title.empty() && title.back() == L' ') title.pop_back();
		if (!title.empty()) return title;
		if (!ignored.empty()) return U(L"Image", L"图片");
		return U(L"New conversation", L"新会话");
	}
	return U(L"New conversation", L"新会话");
}

// What the desktop header shows so the user can tell which chat is on screen.
// With a single live conversation the title is enough; with parallel chats the
// slot number keeps them apart.
static std::wstring HeaderConversationLabel() noexcept {
	int live = 0;
	for (int i = 0; i < AGENT_MAX_CONVERSATIONS; ++i) {
		if (g_convs[i].used) ++live;
	}
	std::wstring label = RemoteConversationTitle(g_activeConv);
	if (live > 1) label = L"#" + std::to_wstring(g_activeConv + 1) + L"  " + label;
	if (g_busy) label += U(L"  · running", L"  · 运行中");
	return label;
}

static bool OpenHistorySessionPath(const char *path) noexcept;
static int FindLiveConversationByPath(const char *path) noexcept;

static void AppendRemoteHistory(std::string &out, const std::wstring &ws) noexcept {
	if (!g_remoteHistoryValid || g_remoteHistoryWs != ws) {
		std::string json;
		json += ",\"history\":[";
		g_remoteHistoryPaths.clear();
		bool firstHist = true;
		const int count = (g_hax.session_count && g_hax.session_info) ? g_hax.session_count() : 0;
		for (int i = 0; i < count && i < 8; ++i) {
			char title[512] = { 0 };
			char path[1024] = { 0 };
			long long mtime = 0;
			if (g_hax.session_info(i, title, static_cast<int>(sizeof(title)), path,
				static_cast<int>(sizeof(path)), &mtime) != 0) {
				continue;
			}
			if (FindLiveConversationByPath(path) >= 0) continue;
			if (!firstHist) json += ",";
			firstHist = false;
			g_remoteHistoryPaths.push_back(path);
			json += "{\"path\":";
			AppendJsonString(json, path);
			json += ",\"title\":";
			AppendJsonString(json, title);
			WCHAR date[32] = L"";
			const time_t tt = static_cast<time_t>(mtime);
			struct tm lt;
			if (localtime_s(&lt, &tt) == 0) {
				swprintf_s(date, COUNTOF(date), L"%02d-%02d %02d:%02d", lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min);
			}
			json += ",\"date\":";
			AppendJsonString(json, WideToUtf8(date));
			json += "}";
		}
		json += "]";
		g_remoteHistoryJson = json;
		g_remoteHistoryWs = ws;
		g_remoteHistoryValid = true;
	}
	out += g_remoteHistoryJson;
}

static void RemoteBuildStateJson(std::string &out, bool includeImages) noexcept {
	out.clear();
	std::wstring ws;
	LPCWSTR folder = WorkspaceGetFolder();
	if (folder != nullptr && *folder != L'\0') {
		ws = folder;
	} else if (!g_agentCwd.empty()) {
		ws = g_agentCwd;
	}
	const std::string wsUtf8 = WideToUtf8(ws);
	const std::wstring wsName = FileNameOf(ws);

	out += "{";
	out += "\"workspace\":";
	AppendJsonString(out, wsUtf8);
	out += ",\"workspaceName\":";
	AppendJsonString(out, WideToUtf8(wsName));
	out += ",\"busy\":";
	out += g_busy ? "true" : "false";
	out += ",\"status\":";
	AppendJsonString(out, WideToUtf8(g_status));
	out += ",\"model\":";
	AppendJsonString(out, WideToUtf8(g_model));
	out += ",\"provider\":";
	AppendJsonString(out, (g_hax.provider_name != nullptr) ? std::string(g_hax.provider_name()) : std::string());
	out += ",\"activeConv\":";
	out += std::to_string(g_activeConv);
	out += ",\"conversations\":[";
	bool firstConv = true;
	for (int i = 0; i < AGENT_MAX_CONVERSATIONS; ++i) {
		if (!g_convs[i].used) continue;
		if (!firstConv) out += ",";
		firstConv = false;
		out += "{\"id\":";
		out += std::to_string(i);
		out += ",\"title\":";
		AppendJsonString(out, WideToUtf8(RemoteConversationTitle(i)));
		out += ",\"busy\":";
		out += g_convs[i].busy ? "true" : "false";
		out += ",\"active\":";
		out += (i == g_activeConv) ? "true" : "false";
		out += "}";
	}
	out += "]";
	AppendRemoteHistory(out, ws);
	out += ",\"canSend\":";
	out += g_inited ? "true" : "false";
	size_t imgSig = 0;
	for (const Entry &e : g_entries) {
		// reasoning and tool entries stay visible on the remote page even when the
		// desktop chat folds them away at the end of a turn
		if (e.kind == K_Fold) continue;
		if (e.hidden && e.kind != K_Tool && e.kind != K_Reasoning) continue;
		if (e.kind == K_Tool) {
			imgSig += e.images.size();
		} else if (e.kind == K_User) {
			std::vector<std::wstring> paths;
			ExtractPastedImages(Utf8ToWide(e.text), paths);
			imgSig += paths.size();
		}
	}
	out += ",\"imgSig\":";
	out += std::to_string(imgSig);
	out += ",\"entries\":[";
	size_t imageBudget = 4u << 20;
	bool firstEntry = true;
	for (const Entry &e : g_entries) {
		if (e.kind == K_Fold) continue;
		if (e.hidden && e.kind != K_Tool && e.kind != K_Reasoning) continue;
		const char *kind = nullptr;
		switch (e.kind) {
		case K_User: kind = "user"; break;
		case K_Assistant: kind = "assistant"; break;
		case K_Tool: kind = "tool"; break;
		case K_Reasoning: kind = "reasoning"; break;
		case K_Note: kind = "note"; break;
		case K_Error: kind = "error"; break;
		case K_Done: kind = "done"; break;
		default: continue;
		}
		if (!firstEntry) out += ",";
		firstEntry = false;
		out += "{\"kind\":";
		AppendJsonString(out, kind);
		if (e.kind == K_User) {
			std::vector<std::wstring> paths;
			const std::wstring text = ExtractPastedImages(Utf8ToWide(e.text), paths);
			out += ",\"text\":";
			AppendJsonString(out, WideToUtf8(text));
			out += ",\"images\":";
			if (includeImages) {
				AppendRemoteImages(out, paths, imageBudget);
			} else {
				out += "null";
			}
		} else if (e.kind == K_Tool) {
			out += ",\"name\":";
			AppendJsonString(out, e.name);
			const char *status = e.active ? "running"
				: (e.action == 1 ? "denied" : (e.action == 2 ? "skipped" : "done"));
			out += ",\"status\":";
			AppendJsonString(out, status);
			if (!e.output.empty()) {
				out += ",\"output\":";
				AppendJsonString(out, TruncateUtf8(e.output, 4000));
			}
			out += ",\"images\":";
			if (includeImages) {
				AppendRemoteImages(out, e.images, imageBudget);
			} else {
				out += "null";
			}
		} else {
			out += ",\"text\":";
			AppendJsonString(out, TruncateUtf8(e.text, 60000));
		}
		out += "}";
	}
	out += "]}";
}

static void AgentRemoteHandle(AgentRemoteRequest &req) noexcept {
	req.result = -1;
	switch (req.type) {
	case 1:
		if (g_hwndMain != nullptr) AgentPanelShow(g_hwndMain);
		RemoteBuildStateJson(req.output, false);
		req.result = 0;
		break;
	case 5:
		if (g_hwndMain != nullptr) AgentPanelShow(g_hwndMain);
		RemoteBuildStateJson(req.output, true);
		req.result = 0;
		break;
	case 2:
		if (g_hwndMain != nullptr) AgentPanelShow(g_hwndMain);
		req.result = SubmitMessageUtf8(req.input, false) ? 0 : -1;
		break;
	case 3:
		if (g_inited && g_busy) {
			AgentCancelInternal();
			req.result = 0;
		}
		break;
	case 4:
		if (g_hwndMain != nullptr) AgentPanelShow(g_hwndMain);
		AgentPanelNewSession();
		req.result = 0;
		break;
	case 6: {
		char *end = nullptr;
		const long slot = strtol(req.input.c_str(), &end, 10);
		if (end == req.input.c_str() || slot < 0 || slot >= AGENT_MAX_CONVERSATIONS || !g_convs[slot].used) {
			break;
		}
		const int target = static_cast<int>(slot);
		if (target != g_activeConv) {
			if (g_hwndMain != nullptr) AgentPanelShow(g_hwndMain);
			ActivateConversation(target, true);
		}
		req.result = 0;
		break;
	}
	case 7: {
		// only paths the page was just offered as history may be opened
		const std::string path(req.input);
		bool listed = false;
		if (g_remoteHistoryValid) {
			for (const std::string &histPath : g_remoteHistoryPaths) {
				if (histPath == path) {
					listed = true;
					break;
				}
			}
		}
		if (!listed) break;
		if (g_hwndMain != nullptr) AgentPanelShow(g_hwndMain);
		if (OpenHistorySessionPath(path.c_str())) {
			InvalidateRemoteHistory();
			req.result = 0;
		}
		break;
	}
	default:
		break;
	}
}

static void OpenHaxConfig() noexcept {
	WCHAR appData[MAX_PATH];
	if (GetEnvironmentVariableW(L"APPDATA", appData, COUNTOF(appData)) == 0) return;
	WCHAR dir[MAX_PATH];
	PathCombineW(dir, appData, L"hax");
	CreateDirectoryW(dir, nullptr);
	WCHAR cfg[MAX_PATH];
	PathCombineW(cfg, dir, L"config.json");
	if (GetFileAttributesW(cfg) == INVALID_FILE_ATTRIBUTES) {
		const char *sample =
			"{\r\n"
			"  \"provider\": \"openai-compatible\",\r\n"
			"  \"model\": \"deepseek-chat\",\r\n"
			"  \"providers\": {\r\n"
			"    \"openai-compatible\": {\r\n"
			"      \"base_url\": \"https://api.deepseek.com/v1\",\r\n"
			"      \"api_key\": \"sk-REPLACE_ME\"\r\n"
			"    }\r\n"
			"  }\r\n"
			"}\r\n";
		HANDLE h = CreateFileW(cfg, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (h != INVALID_HANDLE_VALUE) {
			DWORD written = 0;
			WriteFile(h, sample, static_cast<DWORD>(strlen(sample)), &written, nullptr);
			CloseHandle(h);
		}
	}
	WCHAR args[MAX_PATH * 2];
	wsprintfW(args, L"\"%s\"", cfg);
	ShellExecuteW(g_hwnd, L"open", L"notepad.exe", args, nullptr, SW_SHOWNORMAL);
}

static void ReloadAgentConnection() noexcept;
static void OpenModelMenu() noexcept;

static void ShowMoreMenu() noexcept {
	HMENU menu = CreatePopupMenu();
	if (menu == nullptr) return;
	const std::wstring modelLabel = U(L"Select model…", L"选择模型…");
	const std::wstring openLabel = U(L"Open hax config (config.json)", L"打开 hax 配置文件 (config.json)");
	const std::wstring reloadLabel = U(L"Reload agent config", L"重新加载 Agent 配置");
	AppendMenuW(menu, MF_STRING, 3, modelLabel.c_str());
	AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
	AppendMenuW(menu, MF_STRING, 1, openLabel.c_str());
	AppendMenuW(menu, MF_STRING, 2, reloadLabel.c_str());
	POINT pt;
	GetCursorPos(&pt);
	const int cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, g_hwnd, nullptr);
	DestroyMenu(menu);
	if (cmd == 3) OpenModelMenu();
	else if (cmd == 1) OpenHaxConfig();
	else if (cmd == 2) ReloadAgentConnection();
}

static void RestoreLatestSession() noexcept {
	if (!g_inited || g_busy || g_hax.resume_last == nullptr) return;
	if (g_hax.has_previous_session && !g_hax.has_previous_session()) return;
	if (g_hax.resume_last() != 0) {
		const std::wstring err = g_hax.last_error ? Utf8ToWide(g_hax.last_error()) : std::wstring();
		if (!err.empty() && g_entries.empty()) {
			AddNoteText(err, true);
		}
		InvalidateRect(g_hwnd, nullptr, FALSE);
		return;
	}
	ClearEntries();
	UpdateSessionPath();
	if (g_hax.has_previous_session) g_canResume = g_hax.has_previous_session() != 0;
	g_status = U(L"restored last session", L"已恢复上次会话");
	DrainEvents();
	FoldAllTurns();
	g_needLayout = true;
	InvalidateRect(g_hwnd, nullptr, FALSE);
}

static void ResumeLastSession() noexcept {
	if (!g_inited || g_busy || g_hax.resume_last == nullptr) return;
	RestoreLatestSession();
}

static void LoadHistorySession(const char *path) noexcept {
	if (!g_inited || g_busy || path == nullptr || *path == '\0') return;
	if (g_hax.resume_session == nullptr) return;
	if (g_hax.resume_session(path) != 0) {
		const std::wstring err = g_hax.last_error ? Utf8ToWide(g_hax.last_error()) : std::wstring();
		AddNoteText(err, true);
		InvalidateRect(g_hwnd, nullptr, FALSE);
		return;
	}
	ClearEntries();
	g_convs[g_activeConv].sessionPath = path;
	InvalidateRemoteHistory();
	g_autoRestored = true;
	if (g_hax.has_previous_session) g_canResume = g_hax.has_previous_session() != 0;
	g_status = U(L"restored history session", L"已恢复历史会话");
	DrainEvents();
	FoldAllTurns();
	g_needLayout = true;
	InvalidateRect(g_hwnd, nullptr, FALSE);
}

// Opens a disk history session the way the conversation menu does: into the
// active conversation when idle, or into a fresh slot when the active agent is
// still running in the background.
static bool OpenHistorySessionPath(const char *path) noexcept {
	if (!g_inited || path == nullptr || *path == '\0') return false;
	if (g_busy) {
		const int slot = AllocFreshConversationSlot();
		if (slot < 0) {
			AddNoteText(U(L"Too many parallel agents are running. Wait for one to finish first.",
				L"并行运行中的 Agent 已达上限，请等待其中一个完成。"), false);
			if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
			return false;
		}
		ActivateConversation(slot, true);
		EnsureInit();
		if (!g_inited) {
			if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
			return false;
		}
		g_autoRestored = true;
	}
	LoadHistorySession(path);
	return true;
}

static std::wstring EscapeMenuText(const std::wstring &s, size_t maxLen = 64) noexcept {
	std::wstring out;
	out.reserve(s.size());
	for (WCHAR ch : s) {
		if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
		if (ch == L'&') out += L"&&";
		else out.push_back(ch);
	}
	if (out.size() > maxLen) {
		out.resize(maxLen > 1 ? maxLen - 1 : maxLen);
		if (maxLen > 1) out += L"…";
	}
	return out;
}

//----------------------------------------------------------------------
// model selection (multi-model: pick any model of the current provider)
//   hax_request_models() -> HAX_EV_MODELS event -> picker; picking calls
//   hax_set_selection(provider, model), which keeps the conversation history
//   and remembers the choice in state.json.
//----------------------------------------------------------------------

static std::string CurrentProviderId() noexcept {
	return (g_inited && g_hax.provider_name != nullptr) ? std::string(g_hax.provider_name()) : std::string();
}

static std::string CurrentModelId() noexcept {
	return (g_inited && g_hax.model_name != nullptr) ? std::string(g_hax.model_name()) : std::string();
}

static void RequestModelList() noexcept {
	if (!g_inited) EnsureInit();
	if (!g_inited) {
		const std::wstring err = (g_hax.last_error != nullptr) ? Utf8ToWide(g_hax.last_error()) : std::wstring();
		if (!err.empty()) AddNoteText(err, true);
		if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
		return;
	}
	if (g_hax.request_models == nullptr) {
		AddNoteText(U(L"hax_core.dll is too old for model switching — rebuild it with build\\hax\\build_hax_core.ps1.",
			L"hax_core.dll 版本过旧，无法切换模型：请用 build\\hax\\build_hax_core.ps1 重新构建。"), true);
		if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
		return;
	}
	if (g_hax.request_models() != 0) {
		const std::wstring err = g_hax.last_error ? Utf8ToWide(g_hax.last_error()) : std::wstring();
		AddNoteText(U(L"Could not list models: ", L"获取模型列表失败：") + err, true);
		if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
		return;
	}
	g_waitingModelMenu = true;
	g_status = U(L"fetching models…", L"正在获取模型列表…");
	if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
}

static void SwitchModel(const std::string &model) noexcept {
	if (!g_inited || model.empty()) return;
	if (g_busy) {
		AddNoteText(U(L"Agent is running: wait for it to finish (or stop it) before switching models.",
			L"Agent 正在运行：请等它结束或先停止，再切换模型。"), false);
		if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
		return;
	}
	if (g_hax.set_selection == nullptr) {
		AddNoteText(U(L"hax_core.dll is too old for model switching — rebuild it with build\\hax\\build_hax_core.ps1.",
			L"hax_core.dll 版本过旧，无法切换模型：请用 build\\hax\\build_hax_core.ps1 重新构建。"), true);
		return;
	}
	const std::string provider = CurrentProviderId();
	const int rc = g_hax.set_selection(provider.empty() ? nullptr : provider.c_str(), model.c_str());
	if (rc != 0) {
		const std::wstring err = g_hax.last_error ? Utf8ToWide(g_hax.last_error()) : std::wstring();
		AddNoteText(U(L"Could not switch model: ", L"切换模型失败：") + err, true);
		g_status = U(L"error", L"出错");
	} else {
		RefreshModelLabel();
		g_status = U(L"model switched", L"已切换模型");
		AddNoteText(U(L"Model switched to ", L"已切换模型为 ") + Utf8ToWide(model), false);
	}
	g_needLayout = true;
	if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
}

static void ShowModelMenu() noexcept {
	if (g_hwnd == nullptr) return;
	if (!g_inited) EnsureInit();
	if (!g_inited) return;
	g_waitingModelMenu = false;
	const std::string provider = CurrentProviderId();
	const std::string model = CurrentModelId();
	const bool haveModels = !g_models.empty() && g_modelsFor == provider;

	HMENU menu = CreatePopupMenu();
	if (menu == nullptr) return;
	std::vector<std::string> shown;
	if (haveModels) {
		for (const std::string &id : g_models) {
			std::wstring label = EscapeMenuText(Utf8ToWide(id), 96);
			UINT flags = MF_STRING;
			if (id == model) flags |= MF_CHECKED;
			AppendMenuW(menu, flags, static_cast<UINT>(1 + shown.size()), label.c_str());
			shown.push_back(id);
		}
	} else {
		AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, U(L"(no model list yet)", L"（尚未获取模型列表）").c_str());
	}
	AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
	AppendMenuW(menu, MF_STRING, 900, U(L"Fetch / refresh model list", L"获取 / 刷新模型列表").c_str());
	AppendMenuW(menu, MF_STRING, 901, U(L"Open hax config (config.json)", L"打开 hax 配置文件 (config.json)").c_str());
	AppendMenuW(menu, MF_STRING, 902, U(L"Reload agent config", L"重新加载 Agent 配置").c_str());

	POINT pt;
	GetCursorPos(&pt);
	const int cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, g_hwnd, nullptr);
	DestroyMenu(menu);
	if (cmd >= 1 && static_cast<size_t>(cmd - 1) < shown.size()) {
		SwitchModel(shown[static_cast<size_t>(cmd - 1)]);
	} else if (cmd == 900) {
		RequestModelList();
	} else if (cmd == 901) {
		OpenHaxConfig();
	} else if (cmd == 902) {
		ReloadAgentConnection();
	}
}

static void OpenModelMenu() noexcept {
	if (!g_inited) EnsureInit();
	if (!g_inited) return;
	const std::string provider = CurrentProviderId();
	if (!g_models.empty() && g_modelsFor == provider) {
		ShowModelMenu();
	} else {
		RequestModelList();
	}
}

static int FindLiveConversationByPath(const char *path) noexcept {
	if (path == nullptr || *path == '\0') return -1;
	for (int i = 0; i < AGENT_MAX_CONVERSATIONS; i++) {
		if (g_convs[i].used && !g_convs[i].sessionPath.empty() && g_convs[i].sessionPath == path) {
			return i;
		}
	}
	return -1;
}

static std::wstring ConversationMenuTitle(int slot) noexcept {
	for (const Entry &e : g_convs[slot].entries) {
		if (e.kind == K_User) {
			std::vector<std::wstring> ignored;
			const std::wstring text = ExtractPastedImages(Utf8ToWide(e.text), ignored);
			if (text.empty()) {
				return EscapeMenuText(ignored.empty() ? U(L"New conversation", L"新会话") : U(L"Image", L"图片"), 48);
			}
			return EscapeMenuText(text, 48);
		}
	}
	return EscapeMenuText(U(L"New conversation", L"新会话"), 48);
}

static void ShowHistoryMenu() noexcept {
	if (!g_inited || g_hwnd == nullptr) return;
	HMENU menu = CreatePopupMenu();
	if (menu == nullptr) return;
	struct MenuTarget {
		int conv; // >= 0: live conversation slot; -1: session file path
		std::string path;
	};
	std::vector<MenuTarget> targets;

	// Live conversations first (including agents still running in the background).
	int liveCount = 0;
	for (int i = 0; i < AGENT_MAX_CONVERSATIONS; i++) {
		if (!g_convs[i].used) continue;
		std::wstring label = ConversationMenuTitle(i);
		if (i == g_activeConv) label += U(L"  (current)", L"  (当前)");
		else if (ConversationBusy(i)) label += U(L"  (running)", L"  (运行中)");
		AppendMenuW(menu, MF_STRING, 100 + static_cast<UINT>(targets.size()), label.c_str());
		targets.push_back({ i, std::string() });
		liveCount++;
	}
	if (liveCount > 0) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

	int diskCount = 0;
	const int count = (g_hax.session_count && g_hax.session_info) ? g_hax.session_count() : 0;
	const int maxItems = 20;
	for (int i = 0; i < count && i < maxItems; ++i) {
		char title[512] = { 0 };
		char path[1024] = { 0 };
		long long mtime = 0;
		if (g_hax.session_info(i, title, static_cast<int>(sizeof(title)), path,
			static_cast<int>(sizeof(path)), &mtime) != 0) {
			continue;
		}
		if (FindLiveConversationByPath(path) >= 0) continue; // already listed above
		WCHAR date[32] = L"";
		const time_t tt = static_cast<time_t>(mtime);
		struct tm lt;
		if (localtime_s(&lt, &tt) == 0) {
			swprintf_s(date, COUNTOF(date), L"%02d-%02d %02d:%02d", lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min);
		}
		std::wstring label = date;
		if (!label.empty()) label += L"  ";
		label += EscapeMenuText(Utf8ToWide(title));
		AppendMenuW(menu, MF_STRING, 100 + static_cast<UINT>(targets.size()), label.c_str());
		targets.push_back({ -1, std::string(path) });
		diskCount++;
	}
	if (diskCount == 0) {
		const std::wstring none = U(L"(No history in this folder)", L"（当前目录还没有历史会话）");
		AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, none.c_str());
	}
	POINT pt;
	GetCursorPos(&pt);
	const int cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, g_hwnd, nullptr);
	DestroyMenu(menu);
	if (cmd < 100) return;
	const size_t idx = static_cast<size_t>(cmd - 100);
	if (idx >= targets.size()) return;
	const MenuTarget &t = targets[idx];
	if (t.conv >= 0) {
		ActivateConversation(t.conv, true);
		return;
	}
	OpenHistorySessionPath(t.path.c_str());
}

//----------------------------------------------------------------------
// layout helpers
//----------------------------------------------------------------------

static int HeaderHeight() noexcept {
	return NcScale(52);
}

static int AttachStripHeight() noexcept {
	return g_attachments.empty() ? 0 : NcScale(44);
}

// Single-row composer: top padding + input row + bottom padding (+ attachment strip).
static int ComposerHeight(int h) noexcept {
	UNREFERENCED_PARAMETER(h);
	return g_editH + NcScale(16) + AttachStripHeight();
}

// Width reserved inside the input box at the right end for the send arrow.
static int SendAreaWidth() noexcept {
	return NcScale(34);
}

static int ComposerTop(int h) noexcept {
	return h - ComposerHeight(h);
}

static void UpdateScrollBar() noexcept {
	if (g_hwnd == nullptr) return;
	SCROLLINFO si;
	memset(&si, 0, sizeof(si));
	si.cbSize = sizeof(si);
	si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
	si.nMin = 0;
	si.nMax = g_contentH > 0 ? g_contentH : 1;
	si.nPage = static_cast<UINT>(g_viewH > 0 ? g_viewH : 1);
	si.nPos = g_scrollY;
	SetScrollInfo(g_hwnd, SB_VERT, &si, TRUE);
}

static int EditPadX() noexcept {
	return NcScale(8);
}

static int EditPadY() noexcept {
	return NcScale(5);
}

static int EditLineHeight() noexcept {
	return g_fonts.hUI > 0 ? g_fonts.hUI : NcScale(16);
}

static void AdjustEditHeight() noexcept {
	if (g_hwndEdit == nullptr) return;
	int lines = static_cast<int>(SendMessageW(g_hwndEdit, EM_GETLINECOUNT, 0, 0));
	if (lines < 1) lines = 1;
	if (lines > 5) lines = 5;
	const int lineH = EditLineHeight();
	g_editH = lines * lineH + 2 * EditPadY();
}

// Inner text margins of the edit (EM_SETRECTNP) so typed text and the
// placeholder share the same origin and padding.
static void UpdateEditRect() noexcept {
	if (g_hwndEdit == nullptr) return;
	RECT rc;
	GetClientRect(g_hwndEdit, &rc);
	RECT fr = { EditPadX(), EditPadY(), rc.right - EditPadX(), rc.bottom - EditPadY() };
	if (fr.right < fr.left + NcScale(16)) fr.right = fr.left + NcScale(16);
	if (fr.bottom <= fr.top) fr.bottom = fr.top + 1;
	SendMessageW(g_hwndEdit, EM_SETRECTNP, 0, reinterpret_cast<LPARAM>(&fr));
}

static void PositionEdit() noexcept {
	if (g_hwnd == nullptr || g_hwndEdit == nullptr) return;
	RECT rc;
	GetClientRect(g_hwnd, &rc);
	const int pad = NcScale(10);
	const int compTop = ComposerTop(rc.bottom);
	AdjustEditHeight();
	int editW = rc.right - 2 * pad - SendAreaWidth();
	if (editW < NcScale(24)) editW = NcScale(24);
	MoveWindow(g_hwndEdit, pad, compTop + NcScale(8), editW, g_editH, TRUE);
	UpdateEditRect();
}

// The placeholder is painted over the edit by the subclass; the edit only
// repaints the region it thinks changed, so force a full repaint whenever the
// composer switches between empty and non-empty.
static void SyncEditPlaceholder() noexcept {
	if (g_hwndEdit == nullptr) return;
	const bool hasText = GetWindowTextLengthW(g_hwndEdit) > 0;
	if (hasText == g_editHasText) return;
	g_editHasText = hasText;
	InvalidateRect(g_hwndEdit, nullptr, TRUE);
}

// Allocate a clean conversation slot. Unused slots are preferred; when all are
// in use, an idle conversation (other than the active one) can be recycled
// (its session file stays on disk and can still be reopened from history).
static int AllocFreshConversationSlot() noexcept {
	for (int i = 0; i < AGENT_MAX_CONVERSATIONS; i++) {
		if (!g_convs[i].used) {
			g_convs[i] = Conversation();
			g_convs[i].used = true;
			g_convs[i].notify.slot = i;
			return i;
		}
	}
	for (int i = 0; i < AGENT_MAX_CONVERSATIONS; i++) {
		if (i == g_activeConv) continue;
		if (!ConversationBusy(i)) {
			ShutdownConversationBackend(i);
			g_convs[i] = Conversation();
			g_convs[i].used = true;
			g_convs[i].notify.slot = i;
			return i;
		}
	}
	return -1;
}

static void ActivateConversation(int slot, bool saveDraft) noexcept {
	if (slot < 0 || slot >= AGENT_MAX_CONVERSATIONS || slot == g_activeConv || !g_convs[slot].used) return;
	if (saveDraft && g_hwndEdit != nullptr) {
		Conversation &old = g_convs[g_activeConv];
		const int len = GetWindowTextLengthW(g_hwndEdit);
		old.draft.assign(static_cast<size_t>(len) + 1, L'\0');
		if (len > 0) GetWindowTextW(g_hwndEdit, &old.draft[0], len + 1);
		old.draft.resize(static_cast<size_t>(len));
	}
	if (g_hwnd != nullptr) KillTimer(g_hwnd, IDT_AGENT_POLL);
	g_activeConv = slot;
	g_waitingModelMenu = false;
	g_hasSelection = false;
	g_mouseSelecting = false;
	g_needLayout = true;
	Conversation &cur = g_convs[slot];
	if (g_hwndEdit != nullptr) {
		SetWindowTextW(g_hwndEdit, cur.draft.c_str());
	}
	if (g_hwnd != nullptr) {
		AdjustEditHeight();
		PositionEdit();
	}
	BindNotify();
	if (cur.inited && cur.hax.busy) {
		cur.busy = cur.hax.busy() != 0;
	}
	DrainEvents();
	if (cur.inited && cur.hax.busy) {
		cur.busy = cur.hax.busy() != 0;
	}
	if (cur.busy && g_hwnd != nullptr) {
		SetTimer(g_hwnd, IDT_AGENT_POLL, 80, nullptr);
	}
	UpdateSessionPath();
	if (g_hwnd != nullptr) {
		UpdateScrollBar();
		InvalidateRect(g_hwnd, nullptr, FALSE);
	}
}

//----------------------------------------------------------------------
// building visual lines
//----------------------------------------------------------------------

static void AddWrappedLines(std::vector<VisLine> &vis, const std::wstring &text, int style,
	int maxWidth) noexcept {
	if (text.empty()) return;
	HFONT font = FontForStyle(g_fonts, style);
	std::vector<std::wstring> lines;
	WrapWide(g_layoutDC, font, text, maxWidth, lines);
	for (const std::wstring &line : lines) {
		VisLine vl;
		vl.text = line;
		vl.style = style;
		vis.push_back(std::move(vl));
	}
}

//----------------------------------------------------------------------
// markdown rendering through hax's built-in renderer
//   hax_md_render() returns ANSI SGR text (fixed "dark" theme):
//     heading = bold + fg 38, inline code = fg 38, code block = fg 31,
//     link = underline + fg 31, list/quote/hr = dim, **x** = bold, *x* = italic
//   It is parsed back into styled runs, then wrapped with our own fonts.
//----------------------------------------------------------------------

static int MdStyleFor(bool bold, bool dim, bool italic, bool underline, int fg) noexcept {
	if (underline) return ST_LINK;
	if (fg == 38) return bold ? ST_HEADING : ST_INLINECODE;
	if (fg == 31) return ST_CODE;		// fenced code block
	if (dim) return ST_MUTED;
	if (bold && italic) return ST_BOLDITALIC;
	if (bold) return ST_BOLD;
	if (italic) return ST_ITALIC;
	return ST_BODY;
}

struct MdSgr {
	bool bold = false;
	bool dim = false;
	bool italic = false;
	bool underline = false;
	int fg = 0;		// 0 = default, otherwise SGR color number

	int Style() const noexcept {
		return MdStyleFor(bold, dim, italic, underline, fg);
	}
	void Reset() noexcept {
		bold = dim = italic = underline = false;
		fg = 0;
	}
};

struct MdLine {
	std::vector<VisRun> runs;
	int blankStyle = ST_BODY;	// style of an empty line (e.g. blank line inside a code fence)
};

static void MdAppendRun(std::vector<VisRun> &runs, const WCHAR *text, int len, int style,
	const std::wstring &url = std::wstring(), int dx = 0) noexcept {
	if (len <= 0) return;
	if (dx == 0 && !runs.empty() && runs.back().style == style && runs.back().url == url) {
		runs.back().text.append(text, static_cast<size_t>(len));
	} else {
		VisRun run;
		run.text.assign(text, static_cast<size_t>(len));
		run.style = style;
		run.dx = dx;
		run.url = url;
		runs.push_back(std::move(run));
	}
}

static void MdTrimRuns(std::vector<VisRun> &runs) noexcept {
	while (!runs.empty()) {
		std::wstring &t = runs.back().text;
		size_t k = t.size();
		while (k > 0 && (t[k - 1] == L' ' || t[k - 1] == L'\t')) --k;
		t.resize(k);
		if (!t.empty()) break;
		runs.pop_back();
	}
}

static void MdApplySgr(MdSgr &sgr, const int *params, int count) noexcept {
	for (int i = 0; i < count; ++i) {
		const int p = params[i];
		switch (p) {
		case 0: sgr.Reset(); break;
		case 1: sgr.bold = true; break;
		case 2: sgr.dim = true; break;
		case 3: sgr.italic = true; break;
		case 4: sgr.underline = true; break;
		case 22: sgr.bold = false; sgr.dim = false; break;
		case 23: sgr.italic = false; break;
		case 24: sgr.underline = false; break;
		case 39: sgr.fg = 0; break;
		case 38:
			if (i + 2 < count && params[i + 1] == 5) {
				sgr.fg = params[i + 2];
				i += 2;
			}
			break;
		default:
			if ((p >= 30 && p <= 37) || (p >= 90 && p <= 97)) sgr.fg = p;
			break;
		}
	}
}

static void MdParseAnsi(const std::string &ansi, std::vector<MdLine> &lines) noexcept {
	MdSgr sgr;
	MdLine cur;
	std::wstring linkUrl;
	const size_t n = ansi.size();
	size_t i = 0;

	auto flushLine = [&]() {
		MdTrimRuns(cur.runs);
		cur.blankStyle = sgr.Style();
		lines.push_back(std::move(cur));
		cur = MdLine();
	};

	while (i < n) {
		const unsigned char b = static_cast<unsigned char>(ansi[i]);
		if (b == 0x1b) {
			if (i + 1 < n && ansi[i + 1] == '[') {
				// CSI: collect numeric parameters up to the final byte
				int params[16];
				int count = 0;
				int val = -1;
				size_t j = i + 2;
				while (j < n) {
					const char c = ansi[j];
					if (c >= '0' && c <= '9') {
						if (val < 0) val = 0;
						val = val * 10 + (c - '0');
					} else if (c == ';') {
						if (count < 16) params[count++] = val < 0 ? 0 : val;
						val = -1;
					} else {
						break;
					}
					++j;
				}
				if (val >= 0 && count < 16) params[count++] = val;
				if (j < n && ansi[j] == 'm') MdApplySgr(sgr, params, count);
				i = j + 1;
				continue;
			}
			if (i + 1 < n && ansi[i + 1] == ']') {
				// OSC 8 hyperlink: ESC ] 8 ; params ; URI (BEL or ST); empty URI ends it
				size_t j = i + 2;
				while (j < n) {
					if (ansi[j] == '\x07') { ++j; break; }
					if (ansi[j] == '\x1b' && j + 1 < n && ansi[j + 1] == '\\') { j += 2; break; }
					++j;
				}
				if (i + 4 <= n && ansi.compare(i + 2, 2, "8;") == 0) {
					const size_t semi = ansi.find(';', i + 4);
					if (semi != std::string::npos && semi < j) {
						size_t end = j;
						if (end > semi + 1 && ansi[end - 1] == '\x07') --end;
						else if (end >= semi + 3 && ansi[end - 2] == '\x1b' && ansi[end - 1] == '\\') end -= 2;
						linkUrl = end > semi + 1
							? Utf8ToWide(ansi.substr(semi + 1, end - (semi + 1)))
							: std::wstring();
					}
				}
				i = j;
				continue;
			}
			i += 2;
			continue;
		}
		if (b == '\n') {
			flushLine();
			++i;
			continue;
		}
		if (b == '\r') {
			++i;
			continue;
		}
		// decode one UTF-8 code point
		int len = 1;
		if (b >= 0xF0) len = 4;
		else if (b >= 0xE0) len = 3;
		else if (b >= 0xC0) len = 2;
		if (i + static_cast<size_t>(len) > n) len = static_cast<int>(n - i);
		WCHAR wbuf[4] = {};
		const int wlen = MultiByteToWideChar(CP_UTF8, 0, ansi.data() + i, len, wbuf, COUNTOF(wbuf));
		if (wlen > 0) MdAppendRun(cur.runs, wbuf, wlen, linkUrl.empty() ? sgr.Style() : ST_LINK, linkUrl);
		i += static_cast<size_t>(len);
	}
	if (!cur.runs.empty()) flushLine();
}

static int MdTextWidth(HDC dc, const WCHAR *text, int len, int style) noexcept {
	const HGDIOBJ old = SelectObject(dc, FontForStyle(g_fonts, style));
	SIZE sz = { 0, 0 };
	GetTextExtentPoint32W(dc, text, len, &sz);
	SelectObject(dc, old);
	return sz.cx;
}

static int MdRunWidth(const VisRun &run) noexcept {
	return MdTextWidth(g_layoutDC, run.text.c_str(), static_cast<int>(run.text.size()), run.style);
}

static void MdAppendRuns(std::vector<VisRun> &dst, const std::vector<VisRun> &src) noexcept {
	for (const VisRun &r : src) {
		MdAppendRun(dst, r.text.c_str(), static_cast<int>(r.text.size()), r.style, r.url, r.dx);
	}
}

// Fills in the plain text and the line style (the tallest run decides the row height).
static void MdFinishLine(VisLine &vl, bool isCode = false) noexcept {
	vl.style = isCode ? ST_CODE : ST_BODY;
	int bestH = g_fonts.hUI;
	for (const VisRun &r : vl.runs) {
		vl.text += r.text;
		if (isCode) continue;
		int h = 0;
		FontForStyle(g_fonts, r.style, &h);
		if (h > bestH) {
			bestH = h;
			vl.style = r.style;
		}
	}
}

static void MdWrapLine(const std::vector<VisRun> &runs, int maxW, bool isCode, std::vector<VisLine> &out) noexcept {
	struct MdChar {
		WCHAR ch;
		int style;
		const std::wstring *url;
	};
	std::vector<MdChar> chars;
	for (const VisRun &r : runs) {
		for (WCHAR ch : r.text) chars.push_back(MdChar{ ch, r.style, &r.url });
	}

	auto emitLine = [&](size_t from, size_t to) {
		VisLine vl;
		for (size_t k = from; k < to; ++k) MdAppendRun(vl.runs, &chars[k].ch, 1, chars[k].style, *chars[k].url);
		MdTrimRuns(vl.runs);
		MdFinishLine(vl, isCode);
		out.push_back(std::move(vl));
	};

	if (chars.empty()) {
		emitLine(0, 0);
		return;
	}

	const int limit = maxW > NcScale(40) ? maxW : NcScale(40);
	size_t lineStart = 0, lastSpace = 0;
	bool hasSpace = false;
	int x = 0;
	for (size_t i = 0; i < chars.size();) {
		const int cw = MdTextWidth(g_layoutDC, &chars[i].ch, 1, chars[i].style);
		if (x + cw > limit && i > lineStart) {
			const bool atSpace = hasSpace && lastSpace > lineStart;
			emitLine(lineStart, atSpace ? lastSpace : i);
			lineStart = atSpace ? lastSpace + 1 : i;
			hasSpace = false;
			lastSpace = 0;
			x = 0;
			i = lineStart;
			continue;
		}
		if (chars[i].ch == L' ') {
			lastSpace = i;
			hasSpace = true;
		}
		x += cw;
		++i;
	}
	emitLine(lineStart, chars.size());
}

//----------------------------------------------------------------------
// markdown tables: hax pads its grid with terminal columns, which do not
// line up in a proportional font. Re-lay the rows here: split the cells,
// measure them with our fonts and draw every column at its own offset.
//----------------------------------------------------------------------

typedef std::vector<VisRun> MdCell;
typedef std::vector<MdCell> MdRow;

static bool MdLineIsCode(const MdLine &l) noexcept {
	if (l.blankStyle == ST_CODE) return true;
	for (const VisRun &r : l.runs) {
		if (r.style == ST_CODE) return true;
	}
	return false;
}

static bool MdLineIsTableRow(const MdLine &l) noexcept {
	for (const VisRun &r : l.runs) {
		if (r.text.find(L'│') != std::wstring::npos) return true;
	}
	return false;
}

static bool MdLineIsTableRule(const MdLine &l) noexcept {
	bool hasRule = false;
	for (const VisRun &r : l.runs) {
		for (WCHAR ch : r.text) {
			if (ch == L'─' || ch == L'┼') {
				hasRule = true;
			} else if (ch != L' ' && ch != L'│' && ch != L'┬' && ch != L'┴' &&
					ch != L'┌' && ch != L'┐' && ch != L'└' && ch != L'┘') {
				return false;
			}
		}
	}
	return hasRule;
}

static void MdSplitCells(const MdLine &line, MdRow &cells) noexcept {
	cells.clear();
	std::vector<VisRun> cur;
	auto pushCell = [&]() {
		MdTrimRuns(cur);
		if (!cur.empty()) {
			std::wstring &t = cur.front().text;
			size_t k = 0;
			while (k < t.size() && (t[k] == L' ' || t[k] == L'\t')) ++k;
			if (k > 0) t.erase(0, k);
			if (t.empty()) cur.erase(cur.begin());
		}
		cells.push_back(std::move(cur));
		cur.clear();
	};
	for (const VisRun &r : line.runs) {
		for (WCHAR ch : r.text) {
			if (ch == L'│') {
				pushCell();
				continue;
			}
			MdAppendRun(cur, &ch, 1, r.style, r.url);
		}
	}
	pushCell();
	if (cells.size() > 1 && cells.front().empty()) cells.erase(cells.begin());
	if (cells.size() > 1 && cells.back().empty()) cells.pop_back();
}

// Narrow panels: reflow body rows into bulleted "label: value" records, the same
// fallback hax uses for a table wider than the terminal.
static void MdBuildTableRecords(const std::vector<MdRow> &rows, int availW, std::vector<VisLine> &out) noexcept {
	if (rows.size() < 2) return;
	const MdRow &header = rows[0];
	for (size_t ri = 1; ri < rows.size(); ++ri) {
		const MdRow &row = rows[ri];
		bool first = true;
		for (size_t c = 0; c < row.size(); ++c) {
			if (row[c].empty()) continue;	// an empty value leaves out its line
			std::vector<VisRun> runs;
			MdAppendRun(runs, first ? L"• " : L"  ", 2, first ? ST_MUTED : ST_BODY);
			first = false;
			if (c < header.size() && !header[c].empty()) {
				MdAppendRuns(runs, header[c]);
				MdAppendRun(runs, L": ", 2, ST_MUTED);
			}
			MdAppendRuns(runs, row[c]);
			MdWrapLine(runs, availW, false, out);
		}
	}
}

static void MdBuildTable(const std::vector<MdRow> &rows, int availW, std::vector<VisLine> &out) noexcept {
	if (rows.empty()) return;
	size_t cols = 0;
	for (const MdRow &r : rows) cols = std::max(cols, r.size());
	if (cols == 0) return;

	const int minCol = NcScale(20);
	const int minReadable = NcScale(80);
	const int gap = NcScale(18);
	std::vector<int> colW(cols, minCol);
	std::vector<int> colTotal(cols, 0);
	for (const MdRow &r : rows) {
		for (size_t c = 0; c < r.size(); ++c) {
			int w = 0;
			for (const VisRun &run : r[c]) w += MdRunWidth(run);
			if (w > colW[c]) colW[c] = w;
			colTotal[c] += w;
		}
	}
	int total = 0;
	for (size_t c = 0; c < cols; ++c) total += colW[c];
	const int avail = std::max(availW - gap * static_cast<int>(cols - 1), static_cast<int>(cols) * minCol);
	if (total > avail) {
		// Columns narrower than a fair share keep their natural width; the wide ones share
		// the rest by text volume, so the long prose column gets the room it needs.
		std::vector<char> fixed(cols, 0);
		int used = 0, freeCols = static_cast<int>(cols);
		for (bool changed = true; changed && freeCols > 0;) {
			changed = false;
			const int share = (avail - used) / freeCols;
			for (size_t c = 0; c < cols; ++c) {
				if (!fixed[c] && colW[c] <= share) {
					fixed[c] = 1;
					used += colW[c];
					--freeCols;
					changed = true;
				}
			}
		}
		int weights = 0;
		for (size_t c = 0; c < cols; ++c) {
			if (!fixed[c]) weights += std::max(colTotal[c], 1);
		}
		for (size_t c = 0; c < cols; ++c) {
			if (!fixed[c]) colW[c] = std::max(minCol, (avail - used) * std::max(colTotal[c], 1) / std::max(weights, 1));
		}
		// min-width clamping / rounding can overshoot: trim the widest free column(s)
		for (;;) {
			int sum = 0;
			for (size_t c = 0; c < cols; ++c) sum += colW[c];
			if (sum <= avail) break;
			int widest = -1;
			for (size_t c = 0; c < cols; ++c) {
				if (!fixed[c] && colW[c] > minCol && (widest < 0 || colW[c] > colW[widest])) widest = static_cast<int>(c);
			}
			if (widest < 0) break;
			--colW[widest];
		}
		// a column squeezed below the readable minimum: switch to record lines instead
		if (rows.size() >= 2) {
			for (size_t c = 0; c < cols; ++c) {
				if (!fixed[c] && colW[c] < minReadable) {
					MdBuildTableRecords(rows, availW, out);
					return;
				}
			}
		}
	}

	// Fixed start offset of every column: rows align pixel-exactly by jumping to these
	// offsets (VisRun::dx) instead of padding with spaces.
	const int spaceW = MdTextWidth(g_layoutDC, L" ", 1, ST_BODY);
	std::vector<int> startX(cols, 0);
	for (int acc = 0, c = 0; c < static_cast<int>(cols); ++c) {
		startX[c] = acc;
		acc += colW[c] + gap;
	}
	for (size_t ri = 0; ri < rows.size(); ++ri) {
		const MdRow &row = rows[ri];
		// wrap each cell inside its column; a row is as tall as its tallest cell
		std::vector<std::vector<VisLine>> cells(cols);
		size_t maxLines = 1;
		for (size_t c = 0; c < cols; ++c) {
			if (c < row.size()) MdWrapLine(row[c], colW[c], false, cells[c]);
			if (cells[c].empty()) cells[c].emplace_back();
			maxLines = std::max(maxLines, cells[c].size());
		}
		const int tableBg = (ri == 0) ? 1 : ((ri & 1) ? 2 : 0);
		for (size_t k = 0; k < maxLines; ++k) {
			VisLine vl;
			vl.tableBg = tableBg;
			int actualX = 0;
			for (size_t c = 0; c < cols; ++c) {
				if (k < cells[c].size()) {
					const std::vector<VisRun> &runs = cells[c][k].runs;
					for (const VisRun &run : runs) {
						MdAppendRun(vl.runs, run.text.c_str(), static_cast<int>(run.text.size()),
							run.style, run.url, run.dx);
						actualX += run.dx + MdRunWidth(run);
					}
				}
				if (c + 1 < cols) {
					// one real space keeps copied text readable; dx puts the next column at startX[c+1]
					VisRun sp;
					sp.text = L" ";
					sp.dx = std::max(0, startX[c + 1] - actualX - spaceW);
					vl.runs.push_back(std::move(sp));
					actualX = startX[c + 1];
				}
			}
			MdFinishLine(vl);
			out.push_back(std::move(vl));
		}
		if (ri == 0) {
			VisLine rule;
			rule.style = ST_TABLE_RULE;
			out.push_back(std::move(rule));
		}
	}
}

// Renders the assistant markdown with the built-in hax renderer; returns false when the
// loaded hax_core.dll has no markdown export, so the caller can fall back to plain text.
static bool BuildAssistantVisMarkdown(Entry &e, int contentW) noexcept {
	if (g_hax.md_render == nullptr || g_hax.md_free == nullptr) return false;
	char *rendered = g_hax.md_render(e.text.c_str(), static_cast<int>(e.text.size()), 0);
	if (rendered == nullptr) return false;
	std::string ansi(rendered);
	g_hax.md_free(rendered);

	std::vector<MdLine> mdLines;
	MdParseAnsi(ansi, mdLines);
	auto isBlank = [](const MdLine &l) { return l.runs.empty() && l.blankStyle != ST_CODE; };
	while (!mdLines.empty() && isBlank(mdLines.front())) mdLines.erase(mdLines.begin());
	while (!mdLines.empty() && isBlank(mdLines.back())) mdLines.pop_back();
	if (mdLines.empty()) return false;

	const int codeMaxW = contentW - NcScale(14);
	bool inCode = false;
	auto codePad = [&](bool on) {
		if (on == inCode) return;
		VisLine pad;
		pad.style = ST_CODE_PAD;
		e.vis.push_back(std::move(pad));
		inCode = on;
	};
	for (size_t mi = 0; mi < mdLines.size();) {
		const MdLine &ml = mdLines[mi];
		const bool isCode = MdLineIsCode(ml);
		if (!isCode && MdLineIsTableRow(ml)) {
			// consume the whole table block: rows with │ plus the ─┼─ divider row
			std::vector<MdRow> rows;
			size_t mj = mi;
			for (; mj < mdLines.size(); ++mj) {
				const MdLine &t = mdLines[mj];
				if (MdLineIsCode(t)) break;
				if (MdLineIsTableRow(t)) {
					MdRow row;
					MdSplitCells(t, row);
					if (!row.empty()) rows.push_back(std::move(row));
				} else if (!MdLineIsTableRule(t)) {
					break;
				}
			}
			if (!rows.empty()) {
				codePad(false);
				MdBuildTable(rows, contentW, e.vis);
				mi = mj;
				continue;
			}
		}
		codePad(isCode);
		MdWrapLine(ml.runs, isCode ? codeMaxW : contentW, isCode, e.vis);
		++mi;
	}
	codePad(false);
	return true;
}

static void BuildAssistantVis(Entry &e, int contentW) noexcept {
	if (!BuildAssistantVisMarkdown(e, contentW)) {
		// older hax_core.dll without the markdown export: show the raw text
		AddWrappedLines(e.vis, Utf8ToWide(e.text), ST_BODY, contentW);
	}
	if (e.vis.empty()) {
		VisLine vl;
		e.vis.push_back(vl);
	}
}

// Tool output as colored lines: unified-diff lines from write/edit results get
// add/remove/hunk colors so agent file edits can be reviewed in the chat.
static void AddToolOutputLines(std::vector<VisLine> &vis, const std::wstring &text, int maxW) noexcept {
	size_t start = 0;
	while (start <= text.size()) {
		size_t end = text.find(L'\n', start);
		if (end == std::wstring::npos) end = text.size();
		std::wstring line = text.substr(start, end - start);
		if (!line.empty() && line.back() == L'\r') line.pop_back();
		int style = ST_TOOLOUT;
		if (line.rfind(L"diff --git", 0) == 0 || line.rfind(L"index ", 0) == 0
			|| line.rfind(L"new file", 0) == 0 || line.rfind(L"deleted file", 0) == 0
			|| line.rfind(L"old mode", 0) == 0 || line.rfind(L"new mode", 0) == 0
			|| line.rfind(L"similarity index", 0) == 0 || line.rfind(L"rename ", 0) == 0
			|| line.rfind(L"Binary files", 0) == 0
			|| line.rfind(L"+++", 0) == 0 || line.rfind(L"---", 0) == 0) {
			style = ST_DIFF_META;
		} else if (line.rfind(L"@@", 0) == 0) {
			style = ST_DIFF_HUNK;
		} else if (!line.empty() && line[0] == L'+') {
			style = ST_DIFF_ADD;
		} else if (!line.empty() && line[0] == L'-') {
			style = ST_DIFF_DEL;
		}
		if (line.empty()) {
			VisLine blank;
			blank.style = ST_TOOLOUT;
			vis.push_back(blank);
		} else {
			AddWrappedLines(vis, line, style, maxW);
		}
		if (end == text.size()) break;
		start = end + 1;
	}
}

static void BuildVis(Entry &e, int contentW) noexcept {
	e.vis.clear();
	const int bodyMaxW = contentW;
	switch (e.kind) {
	case K_User: {
		const int maxBubble = contentW * 88 / 100;
		const int inner = maxBubble - NcScale(24);
		e.images.clear();
		std::wstring wide = ExtractPastedImages(Utf8ToWide(e.text), e.images);
		AddWrappedLines(e.vis, wide, ST_BODY, inner > 40 ? inner : 40);
		break;
	}
	case K_Assistant:
		BuildAssistantVis(e, contentW);
		break;
	case K_Reasoning: {
		VisLine header;
		header.text = (e.collapsed ? L"▸ " : L"▾ ");
		header.text += U(L"Reasoning", L"思考过程");
		header.style = ST_MUTED;
		e.vis.push_back(header);
		if (!e.collapsed) {
			std::wstring wide = Utf8ToWide(e.text);
			AddWrappedLines(e.vis, wide, ST_MUTED, bodyMaxW);
		}
		break;
	}
	case K_Note:
	case K_Done: {
		std::wstring wide = Utf8ToWide(e.text);
		AddWrappedLines(e.vis, wide, ST_MUTED, bodyMaxW);
		break;
	}
	case K_Error: {
		std::wstring wide = Utf8ToWide(e.text);
		AddWrappedLines(e.vis, wide, ST_ERROR, bodyMaxW);
		break;
	}
	case K_Fold: {
		std::wstring line = e.expanded ? L"▾ " : L"▸ ";
		line += e.expanded
			? U(L"Collapse thinking process & tool calls", L"收起思考过程与工具调用")
			: U(L"Expand thinking process & tool calls", L"展开思考过程与工具调用");
		WCHAR detail[128];
		detail[0] = L'\0';
		if (e.toolCount > 0 && e.reasoningCount > 0) {
			swprintf_s(detail, COUNTOF(detail),
				U(L"%d tool calls · %d thinking blocks", L"%d 次工具调用 · %d 段思考").c_str(),
				e.toolCount, e.reasoningCount);
		} else if (e.toolCount > 0) {
			swprintf_s(detail, COUNTOF(detail), U(L"%d tool calls", L"%d 次工具调用").c_str(), e.toolCount);
		} else if (e.reasoningCount > 0) {
			swprintf_s(detail, COUNTOF(detail), U(L"%d thinking blocks", L"%d 段思考").c_str(), e.reasoningCount);
		}
		if (detail[0] != L'\0') {
			line += U(L" (", L"（");
			line += detail;
			line += U(L")", L"）");
		}
		VisLine vl;
		vl.text = line;
		vl.style = ST_MUTED;
		e.vis.push_back(std::move(vl));
		break;
	}
	case K_Tool: {
		if (e.expanded) {
			const int maxW = contentW - NcScale(20);
			if (!e.args.empty()) {
				AddWrappedLines(e.vis, Utf8ToWide(e.args), ST_TOOLOUT, maxW);
			}
			if (!e.output.empty()) {
				if (!e.vis.empty()) {
					VisLine blank;
					blank.style = ST_CODE_PAD;
					e.vis.push_back(blank);
				}
				AddToolOutputLines(e.vis, Utf8ToWide(e.output), maxW);
			}
		}
		break;
	}
	default:
		break;
	}
}

static void RebuildLayout() noexcept {
	EnsureFonts();
	if (g_hwnd == nullptr) return;
	RECT rc;
	GetClientRect(g_hwnd, &rc);
	const int w = rc.right;
	const int h = rc.bottom;
	const int headerH = HeaderHeight();
	const int compTop = ComposerTop(h);
	g_viewH = compTop - headerH;
	if (g_viewH < 1) g_viewH = 1;

	const int margin = NcScale(14);
	const int contentW = clamp(w - 2 * margin, 80, 4000);
	if (contentW != g_lastContentW) {
		g_lastContentW = contentW;
		for (int ci = 0; ci < AGENT_MAX_CONVERSATIONS; ci++) {
			for (Entry &e : g_convs[ci].entries) e.dirty = true;
		}
	}
	int y = NcScale(10);

	for (Entry &e : g_entries) {
		if (e.hidden) {
			e.top = y;
			e.height = 0;
			if (!e.imageBoxes.empty()) std::vector<VisImage>().swap(e.imageBoxes);
			if (!e.vis.empty()) std::vector<VisLine>().swap(e.vis);
			continue;
		}
		const bool rebuild = e.dirty;
		if (rebuild) {
			BuildVis(e, contentW);
			e.dirty = false;
			// Lines and image boxes are stored relative to the entry top so that
			// unchanged entries only need their top updated when scrolling/streaming.
			if (e.kind == K_User) {
				int textW = 0;
				const HGDIOBJ oldFont = SelectObject(g_layoutDC, g_fonts.ui);
				for (const VisLine &vl : e.vis) {
					SIZE sz;
					GetTextExtentPoint32W(g_layoutDC, vl.text.c_str(), static_cast<int>(vl.text.size()), &sz);
					if (sz.cx > textW) textW = sz.cx;
				}
				SelectObject(g_layoutDC, oldFont);
				// inline thumbnails (pasted images); they may be wider than the 88% text cap
				struct Thumb { int w, h; };
				std::vector<Thumb> thumbs;
				int maxImgW = 0;
				int imagesH = 0;
				const int imgMaxW = std::max(contentW - NcScale(24), NcScale(64));
				const int imgMaxH = NcScale(200);
				for (const std::wstring &imgPath : e.images) {
					Thumb t = { 0, 0 };
					ThumbSize(imgPath, imgMaxW, imgMaxH, t.w, t.h);
					if (!thumbs.empty()) imagesH += NcScale(6);
					thumbs.push_back(t);
					if (t.w > maxImgW) maxImgW = t.w;
					imagesH += t.h;
				}
				int lineCount = static_cast<int>(e.vis.size());
				if (lineCount == 0 && thumbs.empty()) lineCount = 1;
				const int textH = lineCount * g_fonts.hUI;
				const int gap = (textH > 0 && !thumbs.empty()) ? NcScale(6) : 0;
				const int bubbleW = clamp(std::max(textW, maxImgW) + NcScale(24), NcScale(40), contentW);
				const int bubbleH = textH + gap + imagesH + NcScale(16);
				e.bubble.left = w - margin - bubbleW;
				e.bubble.top = 0;
				e.bubble.right = w - margin;
				e.bubble.bottom = bubbleH;
				for (size_t i = 0; i < e.vis.size(); ++i) {
					VisLine &vl = e.vis[i];
					vl.x = e.bubble.left + NcScale(12);
					vl.y = NcScale(8) + static_cast<int>(i) * g_fonts.hUI;
					vl.w = bubbleW - NcScale(24);
					vl.h = g_fonts.hUI;
				}
				e.imageBoxes.clear();
				int iy = NcScale(8) + textH + gap;
				for (size_t i = 0; i < thumbs.size(); ++i) {
					VisImage box;
					box.index = static_cast<int>(i);
					box.x = e.bubble.left + NcScale(12);
					box.y = iy;
					box.w = thumbs[i].w;
					box.h = thumbs[i].h;
					e.imageBoxes.push_back(box);
					iy += thumbs[i].h + NcScale(6);
				}
				e.height = bubbleH;
			} else if (e.kind == K_Tool) {
				const int headH = NcScale(30);
				int cur = headH;
				// tool-result images (screenshots read by the agent) stay visible
				// even when the card is collapsed: they are the card's result
				e.imageBoxes.clear();
				const int imgMaxW = std::max(contentW - NcScale(24), NcScale(64));
				const int imgMaxH = NcScale(240);
				for (size_t i = 0; i < e.images.size(); ++i) {
					int tw = 0, th = 0;
					ThumbSize(e.images[i], imgMaxW, imgMaxH, tw, th);
					VisImage box;
					box.index = static_cast<int>(i);
					box.x = margin + NcScale(10);
					box.y = cur;
					box.w = tw;
					box.h = th;
					e.imageBoxes.push_back(box);
					cur += th + NcScale(8);
				}
				for (VisLine &vl : e.vis) {
					int lh = g_fonts.hUI;
					FontForStyle(g_fonts, vl.style, &lh);
					if (vl.style == ST_CODE_PAD) lh = NcScale(4);
					vl.x = margin + NcScale(10);
					vl.y = cur;
					vl.w = contentW - NcScale(20);
					vl.h = lh;
					cur += lh;
				}
				e.height = cur + ((e.expanded || !e.images.empty()) ? NcScale(8) : 0);
			} else {
				int cur = 0;
				for (VisLine &vl : e.vis) {
					int lh = g_fonts.hUI;
					FontForStyle(g_fonts, vl.style, &lh);
					// breathing room between wrapped lines so prose does not look cramped
					if (vl.style == ST_CODE_PAD) {
						lh = NcScale(6);
					} else if (vl.style == ST_TABLE_RULE) {
						lh = NcScale(9);
					} else if (vl.tableBg != 0) {
						lh += NcScale(2);
					} else if (vl.style == ST_CODE) {
						lh += NcScale(3);
					} else if (vl.style == ST_HEADING) {
						lh += NcScale(8);
					} else {
						lh += NcScale(5);
					}
					vl.x = margin + ((vl.style == ST_CODE && vl.text.empty() == false) ? NcScale(8) : 0);
					vl.y = cur;
					vl.w = contentW - NcScale(8);
					vl.h = lh;
					cur += lh;
				}
				e.height = cur;
				if (e.height <= 0) e.height = NcScale(6);
			}
		}
		e.top = y;
		y += e.height + NcScale(8);
	}

	if (g_busy) {
		g_busyY = y;
		y += NcScale(26);
	} else {
		g_busyY = y;
	}
	g_contentH = y + NcScale(10);

	const int maxScroll = g_contentH > g_viewH ? g_contentH - g_viewH : 0;
	if (g_stickBottom) g_scrollY = maxScroll;
	g_scrollY = clamp(g_scrollY, 0, maxScroll);
	UpdateScrollBar();
}

//----------------------------------------------------------------------
// painting
//----------------------------------------------------------------------

static void FillRoundRect(HDC dc, const RECT &r, int radius, COLORREF fill, COLORREF border, bool drawBorder) noexcept {
	const HBRUSH br = CreateSolidBrush(fill);
	const HPEN pen = drawBorder ? CreatePen(PS_SOLID, 1, border) : CreatePen(PS_NULL, 0, fill);
	const HGDIOBJ oldBr = SelectObject(dc, br);
	const HGDIOBJ oldPen = SelectObject(dc, pen);
	RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
	SelectObject(dc, oldPen);
	SelectObject(dc, oldBr);
	DeleteObject(pen);
	DeleteObject(br);
}

static void DrawLineText(HDC dc, HFONT font, COLORREF color, const RECT &clip, int x, int y,
	const std::wstring &text, UINT flags = 0) noexcept {
	const HGDIOBJ oldFont = SelectObject(dc, font);
	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, color);
	RECT r = clip;
	r.left = x;
	r.top = y;
	DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &r,
		flags | DT_LEFT | DT_TOP | DT_SINGLELINE);
	SelectObject(dc, oldFont);
}

static void DrawCenteredText(HDC dc, HFONT font, COLORREF color, const RECT &r, const std::wstring &text) noexcept {
	const HGDIOBJ oldFont = SelectObject(dc, font);
	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, color);
	RECT rr = r;
	DrawTextW(dc, text.c_str(), static_cast<int>(text.size()), &rr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
	SelectObject(dc, oldFont);
}

// Draws one inline thumbnail: the image fitted into the box, a corner hint
// chip (clicking opens the full-size viewer) and a 1px frame.
static void DrawThumbnail(HDC dc, const std::wstring &path, const RECT &box, const Palette &pal, bool withHint) noexcept {
	const HBRUSH brBg = CreateSolidBrush(pal.codeBg);
	FillRect(dc, &box, brBg);
	DeleteObject(brBg);
	void *image = ImageLoadCached(path, nullptr, nullptr);
	if (image != nullptr) {
		ImageDrawScaled(dc, image, box);
	} else {
		RECT inner = box;
		DrawCenteredText(dc, g_fonts.smallFont, pal.muted, inner, U(L"Image unavailable", L"图片无法显示"));
	}
	const int bw = box.right - box.left;
	const int bh = box.bottom - box.top;
	if (withHint && bw >= NcScale(120) && bh >= NcScale(56)) {
		const std::wstring hint = U(L"Click to view", L"点击查看");
		const HGDIOBJ oldFont = SelectObject(dc, g_fonts.smallFont);
		SIZE sz = { 0, 0 };
		GetTextExtentPoint32W(dc, hint.c_str(), static_cast<int>(hint.size()), &sz);
		SelectObject(dc, oldFont);
		RECT hr = { box.right - sz.cx - NcScale(12), box.bottom - NcScale(24),
			box.right - NcScale(2), box.bottom - NcScale(2) };
		const HBRUSH brHint = CreateSolidBrush(pal.codeBg);
		FillRect(dc, &hr, brHint);
		DeleteObject(brHint);
		DrawCenteredText(dc, g_fonts.smallFont, pal.muted, hr, hint);
	}
	const HBRUSH brBorder = CreateSolidBrush(pal.border);
	FrameRect(dc, &box, brBorder);
	DeleteObject(brBorder);
}

// Pasted images folded into compact thumbnail chips: click a chip to open the
// full-size viewer, click its close badge to drop the attachment.
static void DrawAttachChips(HDC dc, int w, int compTop, const Palette &pal) noexcept {
	if (g_attachments.empty()) return;
	std::vector<AttachChipGeom> chips;
	ComputeAttachChips(w, compTop, chips);
	for (const AttachChipGeom &g : chips) {
		if (g.index >= g_attachments.size()) continue;
		const RECT &box = g.chip;
		FillRoundRect(dc, box, NcScale(6), pal.cardBg, pal.border, true);
		const int inset = NcScale(4);
		RECT inner = { box.left + inset, box.top + inset, box.right - inset, box.bottom - inset };
		const std::wstring &path = g_attachments[g.index];
		void *image = ImageLoadCached(path, nullptr, nullptr);
		if (image != nullptr) {
			const int iw = inner.right - inner.left;
			const int ih = inner.bottom - inner.top;
			int tw = 0, th = 0;
			ThumbSize(path, iw, ih, tw, th);
			RECT dst = { inner.left + (iw - tw) / 2, inner.top + (ih - th) / 2,
				inner.left + (iw - tw) / 2 + tw, inner.top + (ih - th) / 2 + th };
			ImageDrawScaled(dc, image, dst);
		} else {
			DrawCenteredText(dc, g_fonts.smallFont, pal.muted, inner, L"?");
		}
		FillRoundRect(dc, g.close, NcScale(7), pal.accent, pal.accent, false);
		DrawCenteredText(dc, g_fonts.smallFont, pal.accentText, g.close, L"×");
	}
	if (!chips.empty() && chips.size() < g_attachments.size()) {
		WCHAR more[32];
		swprintf_s(more, COUNTOF(more), L"+%d", static_cast<int>(g_attachments.size() - chips.size()));
		const RECT &last = chips.back().chip;
		RECT mr = { last.right + NcScale(4), last.top, last.right + NcScale(48), last.bottom };
		const HGDIOBJ oldFont = SelectObject(dc, g_fonts.smallFont);
		SetBkMode(dc, TRANSPARENT);
		SetTextColor(dc, pal.muted);
		DrawTextW(dc, more, -1, &mr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		SelectObject(dc, oldFont);
	}
}

//----------------------------------------------------------------------
// text selection / copy
//----------------------------------------------------------------------

static int SelPosCompare(const SelPos &a, const SelPos &b) noexcept {
	if (a.entry != b.entry) return a.entry < b.entry ? -1 : 1;
	if (a.line != b.line) return a.line < b.line ? -1 : 1;
	if (a.ch != b.ch) return a.ch < b.ch ? -1 : 1;
	return 0;
}

static void SelectionOrdered(SelPos &a, SelPos &b) noexcept {
	a = g_selAnchor;
	b = g_selFocus;
	if (SelPosCompare(a, b) > 0) {
		const SelPos tmp = a;
		a = b;
		b = tmp;
	}
}

// Intersect the current selection with one visual line. Returns false when
// the line is not selected; otherwise [startCh, endCh) are byte-safe indices.
static bool SelectionRangeForLine(int ei, int li, int len, int &startCh, int &endCh) noexcept {
	if (!g_hasSelection) return false;
	SelPos s, t;
	SelectionOrdered(s, t);
	if (s.entry < 0 || t.entry < 0) return false;
	if (ei < s.entry || ei > t.entry) return false;
	if (s.entry == t.entry) {
		if (li < s.line || li > t.line) return false;
		startCh = (li == s.line) ? s.ch : 0;
		endCh = (li == t.line) ? t.ch : len;
	} else if (ei == s.entry) {
		if (li < s.line) return false;
		startCh = (li == s.line) ? s.ch : 0;
		endCh = len;
	} else if (ei == t.entry) {
		if (li > t.line) return false;
		startCh = 0;
		endCh = (li == t.line) ? t.ch : len;
	} else {
		startCh = 0;
		endCh = len;
	}
	if (startCh < 0) startCh = 0;
	if (endCh > len) endCh = len;
	return startCh < endCh;
}

// Pixel width of the first `chars` characters of a visual line, honouring per-run fonts.
static int LinePrefixWidth(HDC dc, const VisLine &vl, int chars) noexcept {
	if (chars <= 0) return 0;
	if (vl.runs.empty()) return MdTextWidth(dc, vl.text.c_str(), chars, vl.style);
	int total = 0;
	for (const VisRun &run : vl.runs) {
		if (chars <= 0) break;
		total += run.dx;
		const int take = std::min(chars, static_cast<int>(run.text.size()));
		total += MdTextWidth(dc, run.text.c_str(), take, run.style);
		chars -= take;
	}
	return total;
}

static void DrawSelectionForLine(HDC dc, int ei, int li, const VisLine &vl, int oy, COLORREF color) noexcept {
	if (!g_hasSelection || vl.text.empty()) return;
	int a = 0, b = 0;
	const int len = static_cast<int>(vl.text.size());
	if (!SelectionRangeForLine(ei, li, len, a, b)) return;
	const int w0 = LinePrefixWidth(dc, vl, a);
	const int w1 = LinePrefixWidth(dc, vl, b);
	RECT r = { vl.x + w0, oy + vl.y, vl.x + w1, oy + vl.y + (vl.h > 0 ? vl.h : g_fonts.hUI) };
	const HBRUSH br = CreateSolidBrush(color);
	FillRect(dc, &r, br);
	DeleteObject(br);
}

static std::wstring BuildSelectedText(bool all) noexcept {
	SelPos s, t;
	if (all) {
		s = { -1, 0, 0 };
		t = { -1, 0, 0 };
		for (int ei = 0; ei < static_cast<int>(g_entries.size()); ++ei) {
			const Entry &e = g_entries[static_cast<size_t>(ei)];
			if (e.hidden || e.vis.empty()) continue;
			if (s.entry < 0) s = { ei, 0, 0 };
			const int last = static_cast<int>(e.vis.size()) - 1;
			t = { ei, last, static_cast<int>(e.vis[static_cast<size_t>(last)].text.size()) };
		}
		if (s.entry < 0) return std::wstring();
	} else {
		if (!g_hasSelection) return std::wstring();
		SelectionOrdered(s, t);
	}

	std::wstring out;
	bool firstLine = true;
	for (int ei = s.entry; ei <= t.entry && ei < static_cast<int>(g_entries.size()); ++ei) {
		const Entry &e = g_entries[static_cast<size_t>(ei)];
		if (e.hidden) continue;
		for (int li = 0; li < static_cast<int>(e.vis.size()); ++li) {
			const VisLine &vl = e.vis[static_cast<size_t>(li)];
			const int len = static_cast<int>(vl.text.size());
			int a = 0, b = len;
			if (!all && !SelectionRangeForLine(ei, li, len, a, b)) continue;
			if (!firstLine) out += L"\r\n";
			out += vl.text.substr(static_cast<size_t>(a), static_cast<size_t>(b - a));
			firstLine = false;
		}
	}
	return out;
}


static void CopySelection(bool all) noexcept {
	const std::wstring text = BuildSelectedText(all);
	if (!text.empty()) {
		SetClipboardText(g_hwnd, text);
	}
}

static void SelectAllText() noexcept {
	g_hasSelection = false;
	for (int ei = 0; ei < static_cast<int>(g_entries.size()); ++ei) {
		const Entry &e = g_entries[static_cast<size_t>(ei)];
		if (e.hidden || e.vis.empty()) continue;
		if (!g_hasSelection) {
			g_selAnchor = { ei, 0, 0 };
			g_hasSelection = true;
		}
		const int last = static_cast<int>(e.vis.size()) - 1;
		g_selFocus = { ei, last, static_cast<int>(e.vis[static_cast<size_t>(last)].text.size()) };
	}
	if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
}

static bool HitTestText(int x, int yClient, SelPos &out) noexcept {
	if (g_hwnd == nullptr) return false;
	RECT rc;
	GetClientRect(g_hwnd, &rc);
	const int headerH = HeaderHeight();
	const int compTop = ComposerTop(rc.bottom);
	if (yClient < headerH || yClient >= compTop) return false;
	const int cy = yClient - headerH + g_scrollY;
	EnsureFonts();

	int firstEntry = -1, firstLine = -1;
	int lastEntry = -1, lastLine = -1;
	for (int ei = 0; ei < static_cast<int>(g_entries.size()); ++ei) {
		const Entry &e = g_entries[static_cast<size_t>(ei)];
		if (e.hidden) continue;
		for (int li = 0; li < static_cast<int>(e.vis.size()); ++li) {
			if (firstEntry < 0) { firstEntry = ei; firstLine = li; }
			lastEntry = ei;
			lastLine = li;
		}
		const int bottom = e.top + e.height;
		if (cy >= e.top && cy < bottom && !e.vis.empty()) {
			int bestLine = 0;
			int bestDist = 0x7FFFFFFF;
			for (int li = 0; li < static_cast<int>(e.vis.size()); ++li) {
				const VisLine &vl = e.vis[static_cast<size_t>(li)];
				const int lh = vl.h > 0 ? vl.h : g_fonts.hUI;
				const int ly = e.top + vl.y;
			if (cy >= ly && cy < ly + lh) { bestLine = li; bestDist = 0; break; }
				const int dist = cy < ly ? ly - cy : cy - (ly + lh);
				if (dist < bestDist) { bestDist = dist; bestLine = li; }
			}
			const VisLine &vl = e.vis[static_cast<size_t>(bestLine)];
			const int len = static_cast<int>(vl.text.size());
			// Prefix widths are monotonic, so binary-search the character under x
			// instead of measuring every prefix from the start of the line.
			int lo = 0, hi = len;
			while (lo < hi) {
				const int idx = lo + (hi - lo) / 2;
				const int mid = vl.x + (LinePrefixWidth(g_layoutDC, vl, idx) + LinePrefixWidth(g_layoutDC, vl, idx + 1)) / 2;
				if (x < mid) hi = idx;
				else lo = idx + 1;
			}
			out = { ei, bestLine, lo };
			return true;
		}
	}
	// click above/below the messages: clamp to the document start/end so drags work
	if (firstEntry < 0) return false;
	if (cy < g_entries[static_cast<size_t>(firstEntry)].top) {
		out = { firstEntry, firstLine < 0 ? 0 : firstLine, 0 };
	} else {
		const int len = static_cast<int>(g_entries[static_cast<size_t>(lastEntry)].vis[static_cast<size_t>(lastLine)].text.size());
		out = { lastEntry, lastLine, len };
	}
	return true;
}

// True when yClient is over the toggle row of a finished turn.
static bool HitTestFoldRow(int yClient) noexcept {
	if (g_hwnd == nullptr) return false;
	RECT rc;
	GetClientRect(g_hwnd, &rc);
	const int headerH = HeaderHeight();
	const int compTop = ComposerTop(rc.bottom);
	if (yClient < headerH || yClient >= compTop) return false;
	const int cy = yClient - headerH + g_scrollY;
	for (const Entry &e : g_entries) {
		if (e.hidden || e.kind != K_Fold) continue;
		if (cy >= e.top && cy < e.top + e.height) return true;
	}
	return false;
}

// True when (x, y) lands on an attachment chip in the composer.
static bool HitTestAttach(int x, int y, size_t &index, bool &onClose) noexcept {
	if (g_attachments.empty() || g_hwnd == nullptr) return false;
	RECT rc;
	GetClientRect(g_hwnd, &rc);
	const int compTop = ComposerTop(rc.bottom);
	std::vector<AttachChipGeom> chips;
	ComputeAttachChips(rc.right, compTop, chips);
	const POINT pt = { x, y };
	for (const AttachChipGeom &g : chips) {
		if (g.index >= g_attachments.size()) continue;
		if (PtInRect(&g.close, pt)) {
			index = g.index;
			onClose = true;
			return true;
		}
		if (PtInRect(&g.chip, pt)) {
			index = g.index;
			onClose = false;
			return true;
		}
	}
	return false;
}

// True when (x, yClient) lands on an OSC 8 hyperlink run; `url` receives its target.
static bool HitTestLinkAt(int x, int yClient, std::wstring &url) noexcept {
	if (g_hwnd == nullptr) return false;
	RECT rc;
	GetClientRect(g_hwnd, &rc);
	const int headerH = HeaderHeight();
	const int compTop = ComposerTop(rc.bottom);
	if (yClient < headerH || yClient >= compTop) return false;
	const int cy = yClient - headerH + g_scrollY;
	EnsureFonts();
	for (int ei = static_cast<int>(g_entries.size()) - 1; ei >= 0; --ei) {
		const Entry &e = g_entries[static_cast<size_t>(ei)];
		if (e.hidden) continue;
		if (cy < e.top || cy >= e.top + e.height) continue;
		for (const VisLine &vl : e.vis) {
			const int lh = vl.h > 0 ? vl.h : g_fonts.hUI;
			const int ly = e.top + vl.y;
			if (cy < ly || cy >= ly + lh) continue;
			int rx = vl.x;
			for (const VisRun &run : vl.runs) {
				rx += run.dx;
				const int w = MdTextWidth(g_layoutDC, run.text.c_str(), static_cast<int>(run.text.size()), run.style);
				if (x >= rx && x < rx + w && !run.url.empty()) {
					url = run.url;
					return true;
				}
				rx += w;
			}
		}
	}
	return false;
}

// True when (x, yClient) lands on an inline thumbnail; `path` receives its file.
static bool HitTestImage(int x, int yClient, std::wstring &path) noexcept {
	if (g_hwnd == nullptr) return false;
	RECT rc;
	GetClientRect(g_hwnd, &rc);
	const int headerH = HeaderHeight();
	const int compTop = ComposerTop(rc.bottom);
	if (yClient < headerH || yClient >= compTop) return false;
	const int cy = yClient - headerH + g_scrollY;
	for (int ei = static_cast<int>(g_entries.size()) - 1; ei >= 0; --ei) {
		const Entry &e = g_entries[static_cast<size_t>(ei)];
		for (const VisImage &box : e.imageBoxes) {
			const int by = e.top + box.y;
			if (x >= box.x && x < box.x + box.w && cy >= by && cy < by + box.h
				&& box.index >= 0 && box.index < static_cast<int>(e.images.size())) {
				path = e.images[static_cast<size_t>(box.index)];
				return true;
			}
		}
	}
	return false;
}

// Draws a markdown visual line: inline-code backgrounds, selection highlight, then each
// styled run with its own font and color (links are underlined in the accent color).
static void DrawRichLine(HDC dc, const VisLine &vl, const Palette &pal, const RECT &clip, int oy,
	int ei, int li, COLORREF selColor) noexcept {
	if (vl.runs.empty()) return;
	std::vector<int> xs, ws;
	xs.reserve(vl.runs.size());
	ws.reserve(vl.runs.size());
	int x = vl.x;
	for (const VisRun &run : vl.runs) {
		x += run.dx;
		const int w = MdTextWidth(dc, run.text.c_str(), static_cast<int>(run.text.size()), run.style);
		xs.push_back(x);
		ws.push_back(w);
		x += w;
	}
	const int y = oy + vl.y;
	const int lh = vl.h > 0 ? vl.h : g_fonts.hUI;
	// inline code background
	for (size_t i = 0; i < vl.runs.size(); ++i) {
		if (vl.runs[i].style != ST_INLINECODE) continue;
		RECT br = { xs[i] - NcScale(2), y, xs[i] + ws[i] + NcScale(2), y + lh };
		const HBRUSH brCode = CreateSolidBrush(pal.codeBg);
		FillRect(dc, &br, brCode);
		DeleteObject(brCode);
	}
	// selection highlight (covers the code background, sits under the glyphs)
	if (g_hasSelection) {
		int a = 0, b = 0;
		const int len = static_cast<int>(vl.text.size());
		if (SelectionRangeForLine(ei, li, len, a, b)) {
			RECT sr = { vl.x + LinePrefixWidth(dc, vl, a), y,
				vl.x + LinePrefixWidth(dc, vl, b), y + lh };
			const HBRUSH br = CreateSolidBrush(selColor);
			FillRect(dc, &sr, br);
			DeleteObject(br);
		}
	}
	// glyphs
	for (size_t i = 0; i < vl.runs.size(); ++i) {
		const VisRun &run = vl.runs[i];
		if (run.text.empty()) continue;
		COLORREF color = pal.text;
		switch (run.style) {
		case ST_MUTED: color = pal.muted; break;
		case ST_LINK: color = pal.accent; break;
		case ST_INLINECODE:
		case ST_CODE: color = pal.codeText; break;
		default: break;
		}
		const HGDIOBJ oldFont = SelectObject(dc, FontForStyle(g_fonts, run.style));
		SetBkMode(dc, TRANSPARENT);
		SetTextColor(dc, color);
		RECT r = clip;
		r.left = xs[i];
		r.top = y;
		r.bottom = y + lh;
		DrawTextW(dc, run.text.c_str(), static_cast<int>(run.text.size()), &r,
			DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
		if (run.style == ST_LINK) {
			const HPEN pen = CreatePen(PS_SOLID, 1, color);
			const HGDIOBJ oldPen = SelectObject(dc, pen);
			const int uy = y + lh - NcScale(2);
			MoveToEx(dc, xs[i], uy, nullptr);
			LineTo(dc, xs[i] + ws[i], uy);
			SelectObject(dc, oldPen);
			DeleteObject(pen);
		}
		SelectObject(dc, oldFont);
	}
}

static HDC EnsurePaintBuffer(HDC hdc, int w, int h) noexcept {
	if (w <= 0 || h <= 0) return nullptr;
	if (g_paintDC == nullptr) {
		g_paintDC = CreateCompatibleDC(hdc);
		if (g_paintDC == nullptr) return nullptr;
	}
	if (g_paintBmp == nullptr || g_paintW != w || g_paintH != h) {
		HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
		if (bmp == nullptr) return nullptr;
		if (g_paintBmp != nullptr) DeleteObject(g_paintBmp);
		g_paintBmp = bmp;
		g_paintW = w;
		g_paintH = h;
	}
	return g_paintDC;
}

static void PaintAgent(HDC hdc) noexcept {
	EnsureFonts();
	if (g_needLayout && !g_resizePending) {
		RebuildLayout();
		g_needLayout = false;
	}
	RECT rc;
	GetClientRect(g_hwnd, &rc);
	const int w = rc.right;
	const int h = rc.bottom;
	const Palette pal = GetPalette();

	HDC mem = EnsurePaintBuffer(hdc, w, h);
	if (mem == nullptr) return;
	const HGDIOBJ oldBitmap = SelectObject(mem, g_paintBmp);

	const HBRUSH brBg = CreateSolidBrush(pal.bg);
	FillRect(mem, &rc, brBg);
	DeleteObject(brBg);

	const int headerH = HeaderHeight();
	const int compTop = ComposerTop(h);
	const int pad = NcScale(11);

	// ---------------- header ----------------
	g_rcHeader = { 0, 0, w, headerH };
	{
		const HBRUSH brHeader = CreateSolidBrush(pal.header);
		RECT hr = { 0, 0, w, headerH };
		FillRect(mem, &hr, brHeader);
		DeleteObject(brHeader);
		const int lineY = headerH - NcScale(3);
		const HBRUSH brLine = CreateSolidBrush(pal.border);
		RECT lr = { 0, lineY, w, lineY + 1 };
		FillRect(mem, &lr, brLine);
		DeleteObject(brLine);

		const int btn = NcScale(28);
		int right = w - pad;
		g_rcNew = { right - btn, NcScale(12), right, NcScale(12) + btn };
		right -= btn + NcScale(6);
		g_rcResume = { 0, 0, 0, 0 };
		if (g_canResume && !g_busy) {
			g_rcResume = { right - btn, NcScale(12), right, NcScale(12) + btn };
			right -= btn + NcScale(6);
		}
		g_rcHistory = { right - btn, NcScale(12), right, NcScale(12) + btn };
		right -= btn + NcScale(6);
		g_rcMore = { right - btn, NcScale(12), right, NcScale(12) + btn };
		right -= btn + NcScale(6);

		// title
		{
			const HGDIOBJ oldFont = SelectObject(mem, g_fonts.title);
			SetBkMode(mem, TRANSPARENT);
			SetTextColor(mem, pal.text);
			RECT tr = { pad, NcScale(6), g_rcMore.left - NcScale(6), NcScale(26) };
			DrawTextW(mem, L"CHAT", -1, &tr, DT_LEFT | DT_TOP | DT_SINGLELINE);
			// current conversation title after "CHAT" so parallel chats are told apart
			SIZE chatSize = { 0, 0 };
			GetTextExtentPoint32W(mem, L"CHAT", 4, &chatSize);
			SelectObject(mem, g_fonts.smallFont);
			SetTextColor(mem, pal.muted);
			const std::wstring convLabel = HeaderConversationLabel();
			RECT cr = { pad + chatSize.cx + NcScale(8), NcScale(8), g_rcMore.left - NcScale(6), NcScale(26) };
			DrawTextW(mem, convLabel.c_str(), -1, &cr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
			SelectObject(mem, oldFont);
		}
		// model / status line (click to pick another model of the provider)
		{
			const HGDIOBJ oldFont = SelectObject(mem, g_fonts.smallFont);
			SetBkMode(mem, TRANSPARENT);
			SetTextColor(mem, pal.muted);
			RECT mr = { pad, NcScale(26), g_rcMore.left - NcScale(6), headerH - NcScale(4) };
			g_rcModel = g_inited ? mr : RECT{ 0, 0, 0, 0 };
			const bool arrow = g_inited && (mr.right - mr.left) > NcScale(40);
			RECT tr = mr;
			if (arrow) tr.right -= NcScale(16);
			DrawTextW(mem, g_model.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
			if (arrow) {
				RECT cr = mr;
				cr.left = cr.right - NcScale(14);
				DrawTextW(mem, L"▾", -1, &cr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
			}
			SelectObject(mem, oldFont);
		}
		// buttons
		auto drawHeaderBtn = [&](const RECT &r, const WCHAR *glyph) {
			FillRoundRect(mem, r, NcScale(6), pal.cardBg, pal.border, true);
			DrawCenteredText(mem, g_fonts.bold, pal.text, r, glyph);
		};
		drawHeaderBtn(g_rcNew, L"+");
		if (g_rcResume.left != 0) drawHeaderBtn(g_rcResume, L"↺");
		drawHeaderBtn(g_rcHistory, L"☰");
		drawHeaderBtn(g_rcMore, L"⋯");
	}

	// ---------------- messages ----------------
	RECT view = { 0, headerH, w, compTop };
	SaveDC(mem);
	IntersectClipRect(mem, 0, headerH, w, compTop);

	if (g_entries.empty() && !g_busy) {
		// empty state
		int cy = headerH + (compTop - headerH) / 2 - NcScale(30);
		RECT titleR = { NcScale(20), cy, w - NcScale(20), cy + NcScale(26) };
		DrawCenteredText(mem, g_fonts.heading, pal.text, titleR, U(L"What can I help you with?", L"有什么可以帮你的？"));
		std::wstring sub = g_initFailed
			? U(L"hax_core is not ready. See the note below.", L"hax_core 尚未就绪，请查看下方提示。")
			: U(L"Describe a task — the agent can read and edit workspace files and run commands.",
				L"用自然语言描述任务，Agent 会读取/修改工作区文件并运行命令。");
		RECT subR = { NcScale(24), cy + NcScale(32), w - NcScale(24), cy + NcScale(120) };
		const HGDIOBJ oldFont = SelectObject(mem, g_fonts.smallFont);
		SetBkMode(mem, TRANSPARENT);
		SetTextColor(mem, pal.muted);
		DrawTextW(mem, sub.c_str(), -1, &subR, DT_CENTER | DT_TOP | DT_WORDBREAK);
		SelectObject(mem, oldFont);
	}

	const int oy = headerH - g_scrollY;
	const COLORREF selColor = DarkMode_IsActive() ? RGB(58, 94, 140) : RGB(190, 215, 255);

	for (int ei = 0; ei < static_cast<int>(g_entries.size()); ++ei) {
		const Entry &e = g_entries[static_cast<size_t>(ei)];
		if (e.hidden) continue;
		const int top = oy + e.top;
		const int bottom = top + e.height;
		if (bottom < headerH - 2 || top > compTop + 2) continue;

		const int entryOy = oy + e.top;
		if (e.kind == K_User) {
			RECT br = e.bubble;
			OffsetRect(&br, 0, entryOy);
			FillRoundRect(mem, br, NcScale(10), pal.bubbleBg, pal.bubbleBg, false);
			for (size_t li = 0; li < e.vis.size(); ++li) {
				const VisLine &vl = e.vis[li];
				DrawSelectionForLine(mem, ei, static_cast<int>(li), vl, entryOy, selColor);
				DrawLineText(mem, FontForStyle(g_fonts, ST_BODY), pal.bubbleText, view,
					vl.x, entryOy + vl.y, vl.text, DT_END_ELLIPSIS);
			}
			for (const VisImage &box : e.imageBoxes) {
				if (box.index < 0 || box.index >= static_cast<int>(e.images.size())) continue;
				RECT ir = { box.x, entryOy + box.y, box.x + box.w, entryOy + box.y + box.h };
				DrawThumbnail(mem, e.images[static_cast<size_t>(box.index)], ir, pal, true);
			}
		} else if (e.kind == K_Tool) {
			RECT card = { NcScale(10), top, w - NcScale(10), top + e.height };
			FillRoundRect(mem, card, NcScale(8), pal.cardBg, pal.border, true);
			// arrow
			const std::wstring arrow = e.expanded ? L"▾" : L"▸";
			DrawLineText(mem, g_fonts.smallFont, pal.muted, view, NcScale(16), top + NcScale(6), arrow);
			// tool name
			const std::wstring name = Utf8ToWide(e.name.empty() ? std::string("tool") : e.name);
			DrawLineText(mem, g_fonts.mono, pal.text, view, NcScale(32), top + NcScale(6), name, DT_END_ELLIPSIS);
			// status on the right
			std::wstring st;
			COLORREF stColor = pal.success;
			if (e.active) { st = U(L"running…", L"运行中…"); stColor = pal.accent; }
			else if (e.action == 1) { st = U(L"denied", L"已拒绝"); stColor = pal.warn; }
			else if (e.action == 2) { st = U(L"skipped", L"已跳过"); stColor = pal.muted; }
			else { st = U(L"done", L"完成"); stColor = pal.success; }
			const HGDIOBJ oldFont = SelectObject(mem, g_fonts.smallFont);
			SIZE sz;
			GetTextExtentPoint32W(mem, st.c_str(), static_cast<int>(st.size()), &sz);
			SelectObject(mem, oldFont);
			DrawLineText(mem, g_fonts.smallFont, stColor, view, w - NcScale(14) - sz.cx, top + NcScale(7), st);
			// inline screenshots / images returned by the tool
			for (const VisImage &box : e.imageBoxes) {
				if (box.index < 0 || box.index >= static_cast<int>(e.images.size())) continue;
				RECT ir = { box.x, entryOy + box.y, box.x + box.w, entryOy + box.y + box.h };
				DrawThumbnail(mem, e.images[static_cast<size_t>(box.index)], ir, pal, true);
			}
			// expanded details
			for (size_t li = 0; li < e.vis.size(); ++li) {
				const VisLine &vl = e.vis[li];
				if (vl.style == ST_CODE_PAD) continue;
				DrawSelectionForLine(mem, ei, static_cast<int>(li), vl, entryOy, selColor);
				COLORREF col = pal.text;
				if (vl.style == ST_TOOLOUT || vl.style == ST_DIFF_META) col = pal.muted;
				else if (vl.style == ST_DIFF_ADD) col = pal.success;
				else if (vl.style == ST_DIFF_DEL) col = pal.error;
				else if (vl.style == ST_DIFF_HUNK) col = pal.accent;
				DrawLineText(mem, FontForStyle(g_fonts, vl.style), col, view, vl.x, entryOy + vl.y, vl.text, DT_END_ELLIPSIS);
			}
		} else {
			for (size_t li = 0; li < e.vis.size(); ++li) {
				const VisLine &vl = e.vis[li];
				if (vl.style == ST_TABLE_RULE) {
					const int ry = entryOy + vl.y + vl.h / 2;
					RECT lr = { NcScale(14), ry, w - NcScale(14), ry + 1 };
					const HBRUSH brRule = CreateSolidBrush(pal.border);
					FillRect(mem, &lr, brRule);
					DeleteObject(brRule);
					continue;
				}
				if (vl.tableBg != 0) {
					RECT br = { vl.x, entryOy + vl.y, vl.x + vl.w, entryOy + vl.y + vl.h };
					const HBRUSH brRowBg = CreateSolidBrush(vl.tableBg == 1 ? pal.tableHeaderBg : pal.tableAltBg);
					FillRect(mem, &br, brRowBg);
					DeleteObject(brRowBg);
				}
				if (vl.style == ST_CODE || vl.style == ST_CODE_PAD) {
					RECT cr = { NcScale(10), entryOy + vl.y, w - NcScale(10), entryOy + vl.y + vl.h };
					const HBRUSH brCode = CreateSolidBrush(pal.codeBg);
					FillRect(mem, &cr, brCode);
					DeleteObject(brCode);
				}
				if (vl.text.empty()) continue;
				if (!vl.runs.empty()) {
					DrawRichLine(mem, vl, pal, view, entryOy, ei, static_cast<int>(li), selColor);
					continue;
				}
				DrawSelectionForLine(mem, ei, static_cast<int>(li), vl, entryOy, selColor);
				HFONT font = FontForStyle(g_fonts, vl.style);
				COLORREF color = pal.text;
				if (vl.style == ST_MUTED) color = pal.muted;
				else if (vl.style == ST_ERROR) color = pal.error;
				else if (vl.style == ST_CODE || vl.style == ST_TOOLOUT) color = pal.codeText;
				DrawLineText(mem, font, color, view, vl.x, entryOy + vl.y, vl.text, DT_END_ELLIPSIS);
			}
		}
	}

	if (g_busy) {
		const int y = oy + g_busyY;
		const DWORD tick = GetTickCount();
		const int dots = static_cast<int>((tick / 350) % 4);
		std::wstring txt = U(L"Thinking", L"正在思考");
		for (int i = 0; i < dots; ++i) txt.push_back(L'•');
		DrawLineText(mem, g_fonts.smallFont, pal.muted, view, NcScale(14), y, txt);
	}

	RestoreDC(mem, -1);

	// ---------------- composer ----------------
	g_rcComposer = { 0, compTop, w, h };
	{
		const HBRUSH brBdr = CreateSolidBrush(pal.border);
		RECT lr = { 0, compTop, w, compTop + 1 };
		FillRect(mem, &lr, brBdr);
		const HBRUSH brComp = CreateSolidBrush(pal.bg);
		RECT cr = { 0, compTop + 1, w, h };
		FillRect(mem, &cr, brComp);
		DeleteObject(brComp);
		DeleteObject(brBdr);
	}
	// input row: border around edit + inline send arrow area
	const int editTop = compTop + NcScale(8);
	const int editW = (w - 2 * pad) - SendAreaWidth() > NcScale(24) ? (w - 2 * pad) - SendAreaWidth() : NcScale(24);
	{
		// arrow area background (the edit control only covers its own narrower rect)
		RECT ar = { pad + editW, editTop, w - pad, editTop + g_editH };
		const HBRUSH brEditBg = CreateSolidBrush(pal.editBg);
		FillRect(mem, &ar, brEditBg);
		DeleteObject(brEditBg);
		RECT er = { pad - 1, editTop - 1, w - pad + 1, editTop + g_editH + 1 };
		const HBRUSH brBdr = CreateSolidBrush(pal.border);
		FrameRect(mem, &er, brBdr);
		DeleteObject(brBdr);
	}
	// attachment chips (pasted images folded into thumbnails)
	DrawAttachChips(mem, w, compTop, pal);
	// inline send arrow at the end (bottom-right) of the input box (no circle background)
	{
		const int arrowH = NcScale(26);
		g_rcSend = { w - pad - NcScale(30), editTop + g_editH - arrowH - NcScale(2),
			w - pad - NcScale(2), editTop + g_editH - NcScale(2) };
		const bool hasText = (g_hwndEdit != nullptr && GetWindowTextLengthW(g_hwndEdit) > 0) || !g_attachments.empty();
		const COLORREF arrowColor = g_busy ? pal.warn : ((g_inited && hasText) ? pal.accent : pal.muted);
		DrawCenteredText(mem, g_fonts.send, arrowColor, g_rcSend, g_busy ? L"■" : L"↑");
	}

	BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
	SelectObject(mem, oldBitmap);


}

//----------------------------------------------------------------------
// mouse / keyboard handling
//----------------------------------------------------------------------

static void ScrollBy(int delta) noexcept {
	const int maxScroll = g_contentH > g_viewH ? g_contentH - g_viewH : 0;
	const int next = clamp(g_scrollY + delta, 0, maxScroll);
	if (next != g_scrollY) {
		g_scrollY = next;
		g_stickBottom = (g_scrollY >= maxScroll);
		UpdateScrollBar();
		InvalidateRect(g_hwnd, nullptr, FALSE);
	}
}

// Toggle a tool card header or a reasoning block header. Returns true when
// the click was consumed (so it does not start a text selection).
static bool ToggleHeaderAt(int mouseY) noexcept {
	if (g_hwnd == nullptr) return false;
	RECT rc;
	GetClientRect(g_hwnd, &rc);
	const int yClient = mouseY;
	const int y = yClient - HeaderHeight() + g_scrollY;
	for (int i = static_cast<int>(g_entries.size()) - 1; i >= 0; --i) {
		Entry &e = g_entries[static_cast<size_t>(i)];
		if (e.hidden) continue;
		if (e.kind == K_Fold) {
			if (y >= e.top && y < e.top + e.height) {
				const int foldId = e.foldTurn;
				e.expanded = !e.expanded;
				e.dirty = true;
				const bool show = e.expanded;
				for (Entry &other : g_entries) {
					if (other.foldTurn == foldId && other.kind != K_Fold) {
						other.hidden = !show;
						other.dirty = true;
					}
				}
				g_needLayout = true;
				g_hasSelection = false;
				InvalidateRect(g_hwnd, nullptr, FALSE);
				return true;
			}
		} else if (e.kind == K_Tool) {
			if (y >= e.top && y < e.top + NcScale(30)) {
				e.expanded = !e.expanded;
				e.dirty = true;
				g_needLayout = true;
				g_hasSelection = false;
				InvalidateRect(g_hwnd, nullptr, FALSE);
				return true;
			}
		} else if (e.kind == K_Reasoning) {
			const int headH = e.vis.empty() ? e.height : (e.vis[0].h > 0 ? e.vis[0].h : NcScale(18));
			if (y >= e.top && y < e.top + headH) {
				e.collapsed = !e.collapsed;
				e.dirty = true;
				g_needLayout = true;
				g_hasSelection = false;
				InvalidateRect(g_hwnd, nullptr, FALSE);
				return true;
			}
		}
	}
	UNREFERENCED_PARAMETER(rc);
	return false;
}

//----------------------------------------------------------------------
// edit subclass
//----------------------------------------------------------------------

static void PaintEditPlaceholder(HWND hwnd) noexcept {
	if (GetWindowTextLengthW(hwnd) > 0) return;
	const Palette pal = GetPalette();
	const std::wstring hint = U(
		L"Ask NotaCode to build, fix or explain…",
		L"描述你要做的修改，例如：帮我给这个项目加个功能…");
	RECT cr;
	GetClientRect(hwnd, &cr);
	HDC dc = GetDC(hwnd);
	if (dc != nullptr) {
		const HGDIOBJ oldFont = SelectObject(dc, g_fonts.ui);
		SetBkMode(dc, TRANSPARENT);
		SetTextColor(dc, pal.muted);
		RECT rc = { EditPadX(), EditPadY(), cr.right - EditPadX(), cr.bottom - EditPadY() };
		DrawTextW(dc, hint.c_str(), -1, &rc, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
		SelectObject(dc, oldFont);
		ReleaseDC(hwnd, dc);
	}
}

static LRESULT CALLBACK AgentEditProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	switch (umsg) {
	case WM_KEYDOWN:
		if (wParam == VK_RETURN) {
			const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
			if (!shift) {
				SendFromComposer();
				return 0;
			}
		} else if (wParam == VK_ESCAPE) {
			if (g_busy) AgentCancelInternal();
			return 0;
		} else if (wParam == 'A' && (GetKeyState(VK_CONTROL) & 0x8000) != 0 &&
				(GetKeyState(VK_MENU) & 0x8000) == 0) {
			// plain EDIT has no built-in Ctrl+A
			SendMessageW(hwnd, EM_SETSEL, 0, -1);
			return 0;
		}
		break;
	case WM_CHAR:
		if (wParam == L'\r') {
			const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
			if (!shift) return 0;
		}
		break;
	case WM_PASTE:
		// an image on the clipboard becomes a "[pasted image: …]" attachment marker;
		// plain text falls through to the edit control
		if (PasteClipboardToComposer()) return 0;
		break;
	case WM_SETTEXT: {
		const LRESULT r = CallWindowProcW(g_editOldProc, hwnd, umsg, wParam, lParam);
		SyncEditPlaceholder();
		if (g_hwnd != nullptr) {
			// programmatic text changes (send / draft switch) may not send EN_CHANGE
			const int oldH = g_editH;
			AdjustEditHeight();
			if (oldH != g_editH) PositionEdit();
		}
		return r;
	}
	case WM_PAINT: {
		const LRESULT r = CallWindowProcW(g_editOldProc, hwnd, umsg, wParam, lParam);
		PaintEditPlaceholder(hwnd);
		return r;
	}
	default:
		break;
	}
	return CallWindowProcW(g_editOldProc, hwnd, umsg, wParam, lParam);
}

//----------------------------------------------------------------------
// window procedure
//----------------------------------------------------------------------

static LRESULT CALLBACK AgentWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	if (umsg == UiTheme_Message()) {
		EnsureFonts();
		for (int ci = 0; ci < AGENT_MAX_CONVERSATIONS; ci++) {
			for (Entry &e : g_convs[ci].entries) e.dirty = true;
		}
		if (g_brEdit != nullptr) {
			DeleteObject(g_brEdit);
			g_brEdit = nullptr;
		}
		AdjustEditHeight();
		PositionEdit();
		g_needLayout = true;
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}
	switch (umsg) {
	case WM_CREATE: {
		EnsureFonts();
		g_hwndEdit = CreateWindowExW(0, L"EDIT", L"",
			WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | ES_NOHIDESEL,
			0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_AGENT_EDIT)),
			GetModuleHandleW(nullptr), nullptr);
		if (g_hwndEdit != nullptr) {
			g_editOldProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(g_hwndEdit, GWLP_WNDPROC,
				reinterpret_cast<LONG_PTR>(AgentEditProc)));
			SendMessageW(g_hwndEdit, WM_SETFONT, reinterpret_cast<WPARAM>(g_fonts.ui), TRUE);
			SendMessageW(g_hwndEdit, EM_SETLIMITTEXT, 32000, 0);
			g_editHasText = false;
		}
		AdjustEditHeight();
		PositionEdit();
		EnsureInit();
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}

	case WM_SIZE: {
		RECT rc;
		GetClientRect(hwnd, &rc);
		AdjustEditHeight();
		PositionEdit();
		g_needLayout = true;
		const int contentW = clamp(static_cast<int>(rc.right) - 2 * NcScale(14), 80, 4000);
		if (g_lastContentW >= 0 && contentW != g_lastContentW) {
			// splitter drags produce a WM_SIZE per pixel: defer the expensive
			// full width re-layout until resizing pauses
			g_resizePending = true;
			SetTimer(hwnd, IDT_AGENT_RESIZE, 90, nullptr);
		}
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}

	case WM_SETCURSOR:
		if (LOWORD(lParam) == HTCLIENT && reinterpret_cast<HWND>(wParam) == hwnd) {
			POINT pt;
			GetCursorPos(&pt);
			ScreenToClient(hwnd, &pt);
			if (g_rcModel.left < g_rcModel.right && PtInRect(&g_rcModel, pt)) {
				SetCursor(LoadCursorW(nullptr, IDC_HAND));
				return TRUE;
			}
			std::wstring imgPath;
			if (HitTestImage(pt.x, pt.y, imgPath)) {
				SetCursor(LoadCursorW(nullptr, IDC_HAND));
				return TRUE;
			}
			size_t attachIdx = 0;
			bool attachClose = false;
			if (HitTestAttach(pt.x, pt.y, attachIdx, attachClose)) {
				SetCursor(LoadCursorW(nullptr, IDC_HAND));
				return TRUE;
			}
			if (HitTestFoldRow(pt.y)) {
				SetCursor(LoadCursorW(nullptr, IDC_HAND));
				return TRUE;
			}
			if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
				std::wstring linkUrl;
				if (HitTestLinkAt(pt.x, pt.y, linkUrl)) {
					SetCursor(LoadCursorW(nullptr, IDC_HAND));
					return TRUE;
				}
			}
		}
		break;

	case WM_ERASEBKGND:
		return 1;

	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC hdc = BeginPaint(hwnd, &ps);
		if (hdc != nullptr) PaintAgent(hdc);
		EndPaint(hwnd, &ps);
		return 0;
	}

	case WM_PRINT:
	case WM_PRINTCLIENT: {
		HDC hdc = reinterpret_cast<HDC>(wParam);
		if (hdc != nullptr) PaintAgent(hdc);
		return 0;
	}

	case WM_CTLCOLOREDIT: {
		const bool dark = DarkMode_IsActive() != 0;
		if (g_brEdit == nullptr || g_brEditDark != dark) {
			if (g_brEdit != nullptr) DeleteObject(g_brEdit);
			const Palette pal = GetPalette();
			g_brEdit = CreateSolidBrush(pal.editBg);
			g_brEditDark = dark;
		}
		const Palette pal = GetPalette();
		HDC dc = reinterpret_cast<HDC>(wParam);
		SetTextColor(dc, pal.text);
		SetBkColor(dc, pal.editBg);
		return reinterpret_cast<LRESULT>(g_brEdit);
	}

	case WM_COMMAND:
		if (LOWORD(wParam) == IDC_AGENT_EDIT && HIWORD(wParam) == EN_CHANGE) {
			const int oldH = g_editH;
			const bool hadText = g_editHasText;
			AdjustEditHeight();
			if (oldH != g_editH) {
				PositionEdit();
				g_needLayout = true;
				InvalidateRect(hwnd, nullptr, FALSE);
			} else {
				SyncEditPlaceholder();
				if (hadText != g_editHasText) {
					RECT rc;
					GetClientRect(hwnd, &rc);
					RECT footer = { 0, ComposerTop(rc.bottom), rc.right, rc.bottom };
					InvalidateRect(hwnd, &footer, FALSE);
				}
			}
			return 0;
		}
		break;

	case WM_TIMER:
		if (wParam == IDT_AGENT_RESIZE) {
			KillTimer(hwnd, IDT_AGENT_RESIZE);
			g_resizePending = false;
			g_needLayout = true;
			InvalidateRect(hwnd, nullptr, FALSE);
			return 0;
		}
		if (wParam == IDT_AGENT_POLL) {
			const bool changed = DrainEvents();
			InterlockedExchange(&g_wakePending[g_activeConv], 0);
			const int dots = static_cast<int>((GetTickCount() / 350) % 4);
			if (changed || (g_busy && dots != g_lastBusyDots)) {
				g_lastBusyDots = dots;
				InvalidateRect(hwnd, nullptr, FALSE);
			}
			return 0;
		}
		break;

	case WM_AGENT_REMOTE: {
		AgentRemoteRequest *req = reinterpret_cast<AgentRemoteRequest *>(lParam);
		if (req == nullptr) return 0;
		AgentRemoteHandle(*req);
		return 1;
	}

	case WM_AGENT_MODELS:
		ShowModelMenu();
		return 0;

	case WM_AGENT_WAKE:
	{
		const int wakeSlot = static_cast<int>(wParam);
		if (wakeSlot == g_activeConv) {
			if (g_busy) {
				// Leave the pending flag set: the 80 ms poll timer drains the queue,
				// so streaming text does not force a full layout+paint per event batch.
				SetTimer(hwnd, IDT_AGENT_POLL, 80, nullptr);
				return 0;
			}
			InterlockedExchange(&g_wakePending[wakeSlot], 0);
			DrainEvents();
		} else if (wakeSlot >= 0 && wakeSlot < AGENT_MAX_CONVERSATIONS) {
			// Background conversations keep their events queued in their own DLL
			// instance until the user switches back to them.
			InterlockedExchange(&g_wakePending[wakeSlot], 0);
		}
		return 0;
	}

	case WM_VSCROLL: {
		SCROLLINFO si;
		memset(&si, 0, sizeof(si));
		si.cbSize = sizeof(si);
		si.fMask = SIF_ALL;
		GetScrollInfo(hwnd, SB_VERT, &si);
		int pos = g_scrollY;
		switch (LOWORD(wParam)) {
		case SB_LINEUP: pos -= NcScale(24); break;
		case SB_LINEDOWN: pos += NcScale(24); break;
		case SB_PAGEUP: pos -= g_viewH; break;
		case SB_PAGEDOWN: pos += g_viewH; break;
		case SB_THUMBTRACK:
		case SB_THUMBPOSITION: pos = si.nTrackPos; break;
		case SB_TOP: pos = 0; break;
		case SB_BOTTOM: pos = g_contentH; break;
		default: break;
		}
		ScrollBy(pos - g_scrollY);
		return 0;
	}

	case WM_MOUSEWHEEL: {
		const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
		ScrollBy(-(delta / WHEEL_DELTA) * NcScale(24) * 3);
		return 0;
	}

	case WM_LBUTTONDOWN: {
		const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
		if (PtInRect(&g_rcNew, pt)) {
			AgentPanelNewSession();
			return 0;
		}
		if (g_rcResume.left != 0 && PtInRect(&g_rcResume, pt)) {
			ResumeLastSession();
			return 0;
		}
		if (PtInRect(&g_rcHistory, pt)) {
			ShowHistoryMenu();
			return 0;
		}
		if (g_rcModel.left < g_rcModel.right && PtInRect(&g_rcModel, pt)) {
			OpenModelMenu();
			return 0;
		}
		if (PtInRect(&g_rcMore, pt)) {
			ShowMoreMenu();
			return 0;
		}
		if (PtInRect(&g_rcSend, pt)) {
			if (g_busy) {
				AgentCancelInternal();
			} else {
				SendFromComposer();
			}
			return 0;
		}
		RECT rc;
		GetClientRect(hwnd, &rc);
		const int headerH = HeaderHeight();
		const int compTop = ComposerTop(rc.bottom);
		if (pt.y >= headerH && pt.y < compTop) {
			SetFocus(hwnd);
			if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
				std::wstring linkUrl;
				if (HitTestLinkAt(pt.x, pt.y, linkUrl)) {
					FollowLinkTarget(linkUrl);
					return 0;
				}
			}
			std::wstring imgPath;
			if (HitTestImage(pt.x, pt.y, imgPath)) {
				ImageViewerShow(g_hwndMain != nullptr ? g_hwndMain : hwnd, imgPath, FileNameOf(imgPath));
				return 0;
			}
			if (ToggleHeaderAt(pt.y)) return 0;
			SelPos pos;
			if (HitTestText(pt.x, pt.y, pos)) {
				g_selAnchor = pos;
				g_selFocus = pos;
				g_hasSelection = true;
				g_mouseSelecting = true;
				SetCapture(hwnd);
			} else {
				g_hasSelection = false;
				g_mouseSelecting = false;
			}
			InvalidateRect(hwnd, nullptr, FALSE);
			return 0;
		}
		size_t attachIdx = 0;
		bool attachClose = false;
		if (HitTestAttach(pt.x, pt.y, attachIdx, attachClose)) {
			if (attachClose) {
				if (attachIdx < g_attachments.size()) {
					g_attachments.erase(g_attachments.begin() + static_cast<ptrdiff_t>(attachIdx));
					AttachmentsChanged();
				}
				if (g_hwndEdit != nullptr) SetFocus(g_hwndEdit);
			} else if (attachIdx < g_attachments.size()) {
				ImageViewerShow(g_hwndMain != nullptr ? g_hwndMain : hwnd,
					g_attachments[attachIdx], FileNameOf(g_attachments[attachIdx]));
			}
			return 0;
		}
		if (g_hwndEdit != nullptr) SetFocus(g_hwndEdit);
		return 0;
	}

	case WM_MOUSEMOVE: {
		if (!g_mouseSelecting) break;
		RECT rc;
		GetClientRect(hwnd, &rc);
		const int headerH = HeaderHeight();
		const int compTop = ComposerTop(rc.bottom);
		const int x = GET_X_LPARAM(lParam);
		const int y = GET_Y_LPARAM(lParam);
		const int yClamped = clamp(y, headerH, compTop - 1);
		SelPos pos;
		if (HitTestText(x, yClamped, pos) && SelPosCompare(pos, g_selFocus) != 0) {
			g_selFocus = pos;
			g_stickBottom = false;
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		if (y < headerH + NcScale(14)) {
			ScrollBy(-NcScale(22));
		} else if (y > compTop - NcScale(14)) {
			ScrollBy(NcScale(22));
		}
		return 0;
	}

	case WM_LBUTTONUP:
		if (g_mouseSelecting) {
			g_mouseSelecting = false;
			ReleaseCapture();
		}
		return 0;

	case WM_CAPTURECHANGED:
		g_mouseSelecting = false;
		return 0;

	case WM_KEYDOWN:
		if (GetKeyState(VK_CONTROL) & 0x8000) {
			if (wParam == 'C') {
				CopySelection(false);
				return 0;
			}
			if (wParam == 'A') {
				SelectAllText();
				return 0;
			}
			if (wParam == 'V' && g_hwndEdit != nullptr) {
				SetFocus(g_hwndEdit);
				SendMessageW(g_hwndEdit, WM_PASTE, 0, 0);
				return 0;
			}
		}
		break;

	case WM_COPY:
		CopySelection(false);
		return 0;

	case WM_RBUTTONUP: {
		HMENU menu = CreatePopupMenu();
		if (menu == nullptr) return 0;
		const std::wstring copyLabel = U(L"Copy", L"复制");
		const std::wstring copyAllLabel = U(L"Copy All", L"复制全部");
		const std::wstring selectAllLabel = U(L"Select All", L"全选");
		AppendMenuW(menu, MF_STRING | (g_hasSelection ? 0U : MF_GRAYED), 1, copyLabel.c_str());
		AppendMenuW(menu, MF_STRING, 2, copyAllLabel.c_str());
		AppendMenuW(menu, MF_STRING, 3, selectAllLabel.c_str());
		POINT pt;
		GetCursorPos(&pt);
		const int cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, hwnd, nullptr);
		DestroyMenu(menu);
		if (cmd == 1) CopySelection(false);
		else if (cmd == 2) CopySelection(true);
		else if (cmd == 3) SelectAllText();
		return 0;
	}

	case WM_CHAR:
		// when the panel itself has focus, typing jumps to the composer
		if (g_hwndEdit != nullptr && wParam >= L' ') {
			SetFocus(g_hwndEdit);
			SendMessageW(g_hwndEdit, WM_CHAR, wParam, lParam);
			return 0;
		}
		break;

	case WM_DESTROY:
		KillTimer(hwnd, IDT_AGENT_POLL);
		KillTimer(hwnd, IDT_AGENT_RESIZE);
		return 0;

	default:
		break;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

//----------------------------------------------------------------------
// public entry points
//----------------------------------------------------------------------

bool AgentPanelEatsKey(const MSG *msg) noexcept {
	if (g_hwnd == nullptr || msg == nullptr) return false;
	if (msg->hwnd != g_hwnd && msg->hwnd != g_hwndEdit) return false;
	if (msg->message != WM_KEYDOWN && msg->message != WM_SYSKEYDOWN && msg->message != WM_CHAR) {
		return false;
	}
	const bool bCtrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
	const bool bAlt = (GetKeyState(VK_MENU) & 0x8000) != 0;
	const bool bShift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
	const UINT vk = static_cast<UINT>(msg->wParam);
	// main-window toggles still work while the composer has the focus
	if (bCtrl && bAlt && !bShift && (vk == 'A' || vk == 'L' || vk == 'P')) return false;	// chat / next terminal / quick open
	if (bCtrl && !bAlt && !bShift && vk == VK_OEM_3) return false;							// bottom panel
	if (bShift && bAlt && !bCtrl && vk == 'E') return false;								// sidebar
	if (!bCtrl && !bAlt && !bShift && (vk == VK_F1 || vk == VK_F11)) return false;		// help / fullscreen
	// every text-editing key (Ctrl+C/V/X/A/Z, Shift+Insert, ...) belongs to the composer
	return true;
}

void AgentPanelCreate(HWND hwndMain) noexcept {
	g_hwndMain = hwndMain;
	if (g_hwnd != nullptr) return;
	EnsureActiveConversation();

	HWND hSlot = PanelGetSlotWindow(PanelSlot_Chat);
	if (hSlot == nullptr) return;

	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = AgentWndProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpszClassName = AGENT_CLASS_NAME;
	RegisterClassExW(&wc);

	g_hwnd = CreateWindowExW(0, AGENT_CLASS_NAME, nullptr,
		WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN | WS_VSCROLL,
		0, 0, 0, 0, hSlot, nullptr, GetModuleHandleW(nullptr), nullptr);
	if (g_hwnd == nullptr) return;
	DarkMode_ApplyScrollBarTheme(g_hwnd);
	PanelSetSlotContent(PanelSlot_Chat, g_hwnd);
}

void AgentPanelRefreshTheme() noexcept {
	DarkMode_ApplyScrollBarTheme(g_hwnd);
	if (g_hwnd != nullptr) InvalidateRect(g_hwnd, nullptr, FALSE);
}

HWND AgentPanelGetHwnd() noexcept {
	return g_hwnd;
}

void AgentPanelShow(HWND hwndMain) noexcept {
	AgentPanelCreate(hwndMain);
	if (g_hwnd == nullptr) return;
	EnsureInit();
	BindNotify();
	if (!g_autoRestored && g_inited && !g_busy && g_entries.empty()) {
		g_autoRestored = true;
		RestoreLatestSession();
	}
	PositionEdit();
	g_needLayout = true;
	InvalidateRect(g_hwnd, nullptr, FALSE);
}

static void ReloadAgentConnection() noexcept {
	if (g_hwnd == nullptr) return;
	if (g_busy) {
		AddNoteText(U(L"Agent is busy: wait or stop first.", L"Agent 正在运行：请等它结束或先停止。"), false);
		InvalidateRect(g_hwnd, nullptr, FALSE);
		return;
	}
	KillTimer(g_hwnd, IDT_AGENT_POLL);
	ResetAllConversations();
	g_agentCwd.clear();
	if (g_hwndEdit != nullptr) SetWindowTextW(g_hwndEdit, L"");
	EnsureInit();
	BindNotify();
	if (g_inited) {
		g_status = U(L"config reloaded", L"配置已重新加载");
	}
	g_needLayout = true;
	InvalidateRect(g_hwnd, nullptr, FALSE);
}

// The status bar terminal environment switch changed (cmd/powershell <-> WSL):
// WSL paths and wsl.exe bash differ from Windows ones, so restart the agent
// connections with the new environment and restore the latest session.
void AgentPanelOnEnvironmentChanged() noexcept {
	if (g_hwnd == nullptr) return;
	if (!g_hax.tried) {
		// not initialised yet: will pick up the environment on first open
		return;
	}
	bool anyBusy = false;
	for (int i = 0; i < AGENT_MAX_CONVERSATIONS; i++) {
		if (g_convs[i].used && ConversationBusy(i)) anyBusy = true;
	}
	if (anyBusy) {
		AddNoteText(U(L"Terminal environment changed — wait for running agents to finish, then reload the agent.",
			L"终端环境已切换：请等待运行中的 Agent 结束后重新加载 Agent。"), false);
		InvalidateRect(g_hwnd, nullptr, FALSE);
		return;
	}
	KillTimer(g_hwnd, IDT_AGENT_POLL);
	ResetAllConversations();
	g_agentCwd.clear();
	if (g_hwndEdit != nullptr) SetWindowTextW(g_hwndEdit, L"");
	EnsureInit();
	BindNotify();
	if (g_inited) {
		if (!g_busy && g_entries.empty()) {
			g_autoRestored = true;
			RestoreLatestSession();
		}
		g_status = U(L"environment changed", L"终端环境已切换");
	}
	g_needLayout = true;
	InvalidateRect(g_hwnd, nullptr, FALSE);
}

void AgentPanelOnWorkspaceChanged() noexcept {
	if (g_hwnd == nullptr) return;
	if (!g_hax.tried) {
		// not initialised yet: will use the new folder on first open
		return;
	}
	LPCWSTR ws = WorkspaceGetFolder();
	if (ws != nullptr && g_agentCwd == ws) {
		return;
	}
	bool anyBusy = false;
	for (int i = 0; i < AGENT_MAX_CONVERSATIONS; i++) {
		if (g_convs[i].used && ConversationBusy(i)) anyBusy = true;
	}
	if (anyBusy) {
		AddNoteText(U(L"Workspace changed — wait for running agents to finish before switching folders.",
			L"工作区已切换：请等待运行中的 Agent 结束后再切换目录，或先停止它们。"), false);
		InvalidateRect(g_hwnd, nullptr, FALSE);
		return;
	}
	KillTimer(g_hwnd, IDT_AGENT_POLL);
	ResetAllConversations();
	g_agentCwd.clear();
	if (g_hwndEdit != nullptr) SetWindowTextW(g_hwndEdit, L"");
	EnsureInit();
	BindNotify();
	if (g_inited) {
		if (!g_busy && g_entries.empty()) {
			g_autoRestored = true;
			RestoreLatestSession();
		}
	}
	g_needLayout = true;
	InvalidateRect(g_hwnd, nullptr, FALSE);
}

void AgentPanelDestroy() noexcept {
	ImageViewerClose();
	if (g_hwnd != nullptr) {
		KillTimer(g_hwnd, IDT_AGENT_POLL);
		KillTimer(g_hwnd, IDT_AGENT_RESIZE);
	}
	for (int i = 0; i < AGENT_MAX_CONVERSATIONS; i++) {
		ShutdownConversationBackend(i);
	}
	g_activeConv = 0;
	g_hwndEdit = nullptr;
	g_editOldProc = nullptr;
	if (g_brEdit != nullptr) {
		DeleteObject(g_brEdit);
		g_brEdit = nullptr;
	}
	DestroyFonts();
	if (g_layoutDC != nullptr) {
		DeleteDC(g_layoutDC);
		g_layoutDC = nullptr;
	}
	if (g_paintBmp != nullptr) {
		DeleteObject(g_paintBmp);
		g_paintBmp = nullptr;
		g_paintW = 0;
		g_paintH = 0;
	}
	if (g_paintDC != nullptr) {
		DeleteDC(g_paintDC);
		g_paintDC = nullptr;
	}
	if (g_hwnd != nullptr) {
		HWND h = g_hwnd;
		g_hwnd = nullptr;
		DestroyWindow(h);
	}
	ImageCacheClear();
}

#ifdef _MSC_VER
#pragma warning(pop)
#endif
