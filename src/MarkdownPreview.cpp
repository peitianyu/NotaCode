// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// MarkdownPreview.cpp - rendered Markdown preview over the editor area
//
//  - a child window laid out over the Scintilla control (see MsgSize) that
//    renders the active document's editor text (including unsaved edits)
//  - block level: ATX headings, fenced code blocks, block quotes, ordered /
//    nested lists, tables (monospace column alignment), horizontal rules and
//    paragraphs
//  - inline: **bold**, *italic*, ***bold italic***, `code`, ~~strike~~,
//    [links](url) and ![images](src) (shown as the alt text)
//  - wheel / scrollbar / PgUp/PgDn/Home/End scroll; Esc closes the preview
//======================================================================
#include <windows.h>
#include <windowsx.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "SciCall.h"
#include "config.h"
#include "Helpers.h"
#include "NotaUtil.h"
#include "DarkMode.h"
#include "MarkdownPreview.h"
#include "ImageViewer.h"

extern HWND hwndEdit;
extern HWND hwndMain;
LPCWSTR TabBridgeCurrentFile() noexcept;
void TabsRefresh() noexcept;
void NotaCodeOpenDocument(LPCWSTR path) noexcept;

namespace {

const WCHAR *const kMdClass = L"NP4MarkdownPreview";
const UINT kMsgRefresh = WM_APP + 0x71;



int CountLeadingSpaces(const std::wstring &s) noexcept {
	int n = 0;
	for (WCHAR c : s) {
		if (c == L' ') ++n;
		else if (c == L'\t') n += 4;
		else break;
	}
	return n;
}

//----------------------------------------------------------------------
// model
//----------------------------------------------------------------------

enum MdStyle {
	MK_BODY = 0,
	MK_H1,
	MK_H2,
	MK_H3,
	MK_H4,
	MK_BOLD,
	MK_ITALIC,
	MK_BOLDITALIC,
	MK_INLINECODE,
	MK_CODEBLOCK,
	MK_LINK,
	MK_QUOTE,
	MK_BULLET,
	MK_MUTED,
	MK_TABLE,
	MK_TABLEHDR,
	MK_HR,
	MK_IMAGE,
};

struct MdRun {
	std::wstring text;
	int style = MK_BODY;
	int dx = 0;				// extra pixels before this run (table column alignment)
	std::wstring link;		// hyperlink target (MK_LINK runs)
};

// A parsed table: cells already have inline markup / HTML stripped.
struct MdTable {
	std::vector<std::vector<std::wstring>> rows;
};

struct MdLogical {
	std::vector<MdRun> runs;
	int style = MK_BODY;	// MK_BODY / MK_H1.. / MK_CODEBLOCK / MK_TABLE / MK_HR
	int indent = 0;			// list nesting level
	int gapAfter = 0;		// extra pixels after the block
	int tableIndex = -1;	// index into g_tables for MK_TABLE
	std::wstring imagePath;	// MK_IMAGE: resolved local image path
	std::wstring imageAlt;	// MK_IMAGE: alt text (fallback when loading fails)
};

struct MdVisLine {
	std::vector<MdRun> runs;
	std::wstring text;
	std::wstring imagePath;	// MK_IMAGE lines
	int style = MK_BODY;
	int tableBg = 0;		// 0 = none, 1 = table header, 2 = alternating table row
	bool tableLastLine = false;
	int x = 0, y = 0, w = 0, h = 0;
};

HWND g_hwnd = nullptr;
HWND g_sb = nullptr;
bool g_on = false;			// preview toggle
bool g_showing = false;		// overlay visible for the active document
std::wstring g_text;		// markdown source (wide)
std::vector<MdLogical> g_logical;
std::vector<MdTable> g_tables;
std::vector<MdVisLine> g_vis;
int g_contentH = 0;
int g_viewH = 0;
int g_scroll = 0;
int g_lastW = -1;
bool g_dirty = true;

//----------------------------------------------------------------------
// fonts / palette
//----------------------------------------------------------------------

struct MdFonts {
	UINT dpi = 0;
	HFONT ui = nullptr, bold = nullptr, italic = nullptr, boldItalic = nullptr, mono = nullptr;
	HFONT monoBold = nullptr;
	HFONT h1 = nullptr, h2 = nullptr, h3 = nullptr, h4 = nullptr;
	int hUI = 14, hMono = 13, hH1 = 26, hH2 = 22, hH3 = 18, hH4 = 15;
};

MdFonts g_fonts;
HDC g_measure = nullptr;

HFONT MakeFont(int px, bool bold, const WCHAR *face, bool italic = false) noexcept {
	return CreateFontW(-NcScale(px), 0, 0, 0, bold ? FW_SEMIBOLD : FW_NORMAL, italic ? TRUE : FALSE,
		FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
		DEFAULT_PITCH | FF_DONTCARE, face);
}

int FontHeight(HDC dc, HFONT font) noexcept {
	const HGDIOBJ old = SelectObject(dc, font);
	TEXTMETRICW tm;
	GetTextMetricsW(dc, &tm);
	SelectObject(dc, old);
	return tm.tmHeight + tm.tmExternalLeading;
}

void DestroyFonts() noexcept {
	for (HFONT *f : { &g_fonts.ui, &g_fonts.bold, &g_fonts.italic, &g_fonts.boldItalic, &g_fonts.mono,
		&g_fonts.monoBold, &g_fonts.h1, &g_fonts.h2, &g_fonts.h3, &g_fonts.h4 }) {
		if (*f != nullptr) {
			DeleteObject(*f);
			*f = nullptr;
		}
	}
	g_fonts.dpi = 0;
}

void EnsureFonts() noexcept {
	if (g_fonts.ui != nullptr && g_fonts.dpi == g_uCurrentDPI) return;
	DestroyFonts();
	if (g_measure == nullptr) g_measure = CreateCompatibleDC(nullptr);
	g_fonts.ui = MakeFont(13, false, L"Segoe UI");
	g_fonts.bold = MakeFont(13, true, L"Segoe UI");
	g_fonts.italic = MakeFont(13, false, L"Segoe UI", true);
	g_fonts.boldItalic = MakeFont(13, true, L"Segoe UI", true);
	g_fonts.mono = MakeFont(12, false, L"Consolas");
	g_fonts.monoBold = MakeFont(12, true, L"Consolas");
	g_fonts.h1 = MakeFont(24, true, L"Segoe UI");
	g_fonts.h2 = MakeFont(20, true, L"Segoe UI");
	g_fonts.h3 = MakeFont(16, true, L"Segoe UI");
	g_fonts.h4 = MakeFont(14, true, L"Segoe UI");
	g_fonts.dpi = g_uCurrentDPI;
	g_fonts.hUI = FontHeight(g_measure, g_fonts.ui);
	g_fonts.hMono = FontHeight(g_measure, g_fonts.mono);
	g_fonts.hH1 = FontHeight(g_measure, g_fonts.h1);
	g_fonts.hH2 = FontHeight(g_measure, g_fonts.h2);
	g_fonts.hH3 = FontHeight(g_measure, g_fonts.h3);
	g_fonts.hH4 = FontHeight(g_measure, g_fonts.h4);
}

HFONT FontForStyle(const MdFonts &f, int style, int *height = nullptr) noexcept {
	HFONT font = f.ui;
	int h = f.hUI;
	switch (style) {
	case MK_H1: font = f.h1; h = f.hH1; break;
	case MK_H2: font = f.h2; h = f.hH2; break;
	case MK_H3: font = f.h3; h = f.hH3; break;
	case MK_H4: font = f.h4; h = f.hH4; break;
	case MK_BOLD: font = f.bold; break;
	case MK_ITALIC: font = f.italic; break;
	case MK_BOLDITALIC: font = f.boldItalic; break;
	case MK_INLINECODE:
	case MK_CODEBLOCK:
	case MK_TABLE: font = f.mono; h = f.hMono; break;
	case MK_TABLEHDR: font = f.monoBold; h = f.hMono; break;
	case MK_LINK:
	case MK_QUOTE:
	case MK_BULLET:
	default: break;
	}
	if (height != nullptr) *height = h;
	return font;
}

struct MdPal {
	COLORREF bg, text, muted, accent, heading, codeBg, codeText, border, link;
	COLORREF tableHeaderBg, tableAltBg;
};

MdPal GetPal() noexcept {
	MdPal p = {};
	if (DarkMode_IsActive() != 0) {
		p.bg = RGB(30, 30, 32);
		p.text = RGB(220, 220, 224);
		p.muted = RGB(145, 145, 152);
		p.accent = RGB(64, 140, 220);
		p.heading = RGB(124, 182, 242);
		p.codeBg = RGB(44, 44, 48);
		p.codeText = RGB(214, 200, 170);
		p.border = RGB(70, 70, 76);
		p.link = RGB(96, 160, 235);
		p.tableHeaderBg = RGB(45, 45, 50);
		p.tableAltBg = RGB(37, 37, 41);
	} else {
		p.bg = RGB(255, 255, 255);
		p.text = RGB(32, 32, 36);
		p.muted = RGB(115, 115, 120);
		p.accent = RGB(0, 122, 204);
		p.heading = RGB(20, 70, 130);
		p.codeBg = RGB(244, 244, 247);
		p.codeText = RGB(150, 70, 20);
		p.border = RGB(214, 214, 218);
		p.link = RGB(0, 100, 190);
		p.tableHeaderBg = RGB(238, 241, 245);
		p.tableAltBg = RGB(247, 248, 250);
	}
	return p;
}

//----------------------------------------------------------------------
// markdown parsing
//----------------------------------------------------------------------

// Directory of the current document (image / link targets resolve against it).
std::wstring GetDocumentDir() noexcept {
	LPCWSTR cur = TabBridgeCurrentFile();
	if (cur == nullptr || *cur == L'\0') return std::wstring();
	return DirNameOf(std::wstring(cur));
}

std::wstring DecodePercentEscapes(const std::wstring &s) noexcept {
	std::wstring out;
	out.reserve(s.size());
	auto hex = [](WCHAR c) -> int {
		if (c >= L'0' && c <= L'9') return c - L'0';
		if (c >= L'a' && c <= L'f') return c - L'a' + 10;
		if (c >= L'A' && c <= L'F') return c - L'A' + 10;
		return -1;
	};
	for (size_t i = 0; i < s.size(); ++i) {
		if (s[i] == L'%' && i + 2 < s.size()) {
			const int hi = hex(s[i + 1]);
			const int lo = hex(s[i + 2]);
			if (hi >= 0 && lo >= 0) {
				out.push_back(static_cast<WCHAR>((hi << 4) | lo));
				i += 2;
				continue;
			}
		}
		out.push_back(s[i]);
	}
	return out;
}

// Resolves a Markdown link / image target relative to the document folder.
// Returns empty for remote URLs (http/https/mailto/data) or empty input.
std::wstring ResolveDocumentPath(const std::wstring &target) noexcept {
	std::wstring t = TrimW(target);
	if (t.empty()) return std::wstring();
	if (t.rfind(L"http://", 0) == 0 || t.rfind(L"https://", 0) == 0
		|| t.rfind(L"mailto:", 0) == 0 || t.rfind(L"data:", 0) == 0) {
		return std::wstring();
	}
	if (t.rfind(L"file:///", 0) == 0) t = t.substr(8);
	else if (t.rfind(L"file://", 0) == 0) t = t.substr(7);
	t = DecodePercentEscapes(t);
	for (WCHAR &ch : t) {
		if (ch == L'/') ch = L'\\';
	}
	// strip fragment identifier
	const size_t hash = t.find(L'#');
	if (hash != std::wstring::npos) t = t.substr(0, hash);
	if (t.empty()) return std::wstring();
	const bool absolute = (t.size() >= 3 && iswalpha(t[0]) && t[1] == L':' && (t[2] == L'\\' || t[2] == L'/'));
	if (!absolute && t[0] != L'\\') {
		const std::wstring dir = GetDocumentDir();
		if (!dir.empty()) {
			if (!dir.empty() && dir.back() != L'\\') t = dir + L"\\" + t;
			else t = dir + t;
		}
	}
	return t;
}

// Value of `name="value"` / `name='value'` inside an HTML tag body.
std::wstring ExtractAttr(const std::wstring &tag, const WCHAR *name) noexcept {
	const size_t nameLen = wcslen(name);
	size_t pos = 0;
	while ((pos = tag.find(name, pos)) != std::wstring::npos) {
		const bool boundary = (pos == 0 || tag[pos - 1] == L' ' || tag[pos - 1] == L'\t'
			|| tag[pos - 1] == L'\n' || tag[pos - 1] == L'\r');
		size_t p = pos + nameLen;
		while (p < tag.size() && (tag[p] == L' ' || tag[p] == L'\t')) ++p;
		if (boundary && p < tag.size() && tag[p] == L'=') {
			++p;
			while (p < tag.size() && (tag[p] == L' ' || tag[p] == L'\t')) ++p;
			if (p < tag.size() && (tag[p] == L'"' || tag[p] == L'\'')) {
				const WCHAR quote = tag[p++];
				const size_t end = tag.find(quote, p);
				if (end != std::wstring::npos) return tag.substr(p, end - p);
			}
		}
		pos += nameLen;
	}
	return std::wstring();
}

int InlineStyleFor(int base, bool bold, bool italic) noexcept {
	if (base == MK_H1 || base == MK_H2 || base == MK_H3 || base == MK_H4) return base;
	if (base == MK_QUOTE) return MK_QUOTE;
	if (bold && italic) return MK_BOLDITALIC;
	if (bold) return MK_BOLD;
	if (italic) return MK_ITALIC;
	return base;
}

void InlineParse(const std::wstring &src, int baseStyle, std::vector<MdRun> &out) noexcept {
	bool bold = false, italic = false;
	std::wstring buf;
	auto push = [&](const std::wstring &t, int style, const std::wstring &link = std::wstring()) {
		if (t.empty()) return;
		if (!out.empty() && out.back().style == style && out.back().link == link) {
			out.back().text += t;
		} else {
			MdRun run;
			run.text = t;
			run.style = style;
			run.link = link;
			out.push_back(std::move(run));
		}
	};
	auto flush = [&]() {
		if (!buf.empty()) {
			push(buf, InlineStyleFor(baseStyle, bold, italic));
			buf.clear();
		}
	};
	size_t i = 0;
	while (i < src.size()) {
		const WCHAR c = src[i];
		if (c == L'\\' && i + 1 < src.size()) {
			buf.push_back(src[i + 1]);
			i += 2;
			continue;
		}
		// common HTML entities
		if (c == L'&') {
			const size_t semi = src.find(L';', i + 1);
			if (semi != std::wstring::npos && semi - i <= 8) {
				const std::wstring ent = src.substr(i + 1, semi - i - 1);
				WCHAR decoded = 0;
				bool known = true;
				if (ent == L"amp") decoded = L'&';
				else if (ent == L"lt") decoded = L'<';
				else if (ent == L"gt") decoded = L'>';
				else if (ent == L"quot") decoded = L'"';
				else if (ent == L"apos" || ent == L"#39") decoded = L'\'';
				else if (ent == L"nbsp") decoded = L' ';
				else known = false;
				if (known) {
					buf.push_back(decoded);
					i = semi + 1;
					continue;
				}
			}
		}
		// inline HTML: <kbd> etc. are stripped (text kept), <br> becomes a space,
		// <img> shows its alt text
		if (c == L'<') {
			const size_t gt = src.find(L'>', i + 1);
			if (gt != std::wstring::npos && gt - i <= 200) {
				const std::wstring tag = src.substr(i + 1, gt - i - 1);
				if (tag.rfind(L"http://", 0) == 0 || tag.rfind(L"https://", 0) == 0
					|| tag.rfind(L"mailto:", 0) == 0) {
					flush();
					push(tag, MK_LINK, tag);
					i = gt + 1;
					continue;
				}
				if (!tag.empty() && (iswalpha(tag[0]) || tag[0] == L'/' || tag[0] == L'!')) {
					std::wstring name;
					for (WCHAR tc : tag) {
						if (tc == L' ' || tc == L'\t' || tc == L'/' || tc == L'\r' || tc == L'\n') break;
						name.push_back(static_cast<WCHAR>(towlower(tc)));
					}
					if (name == L"br") {
						buf.push_back(L' ');
						i = gt + 1;
						continue;
					}
					if (name == L"img") {
						const std::wstring alt = ExtractAttr(tag, L"alt");
						flush();
						if (!alt.empty()) push(L"[" + alt + L"]", MK_MUTED);
						i = gt + 1;
						continue;
					}
					i = gt + 1;
					continue;
				}
			}
		}
		if (c == L'`') {
			const size_t end = src.find(L'`', i + 1);
			if (end != std::wstring::npos) {
				flush();
				push(src.substr(i + 1, end - i - 1), MK_INLINECODE);
				i = end + 1;
				continue;
			}
		}
		if (c == L'*' || c == L'_') {
			size_t run = 1;
			while (i + run < src.size() && src[i + run] == c) ++run;
			flush();
			if (run >= 3) {
				bold = !bold;
				italic = !italic;
				i += 3;
			} else if (run == 2) {
				bold = !bold;
				i += 2;
			} else {
				italic = !italic;
				i += 1;
			}
			continue;
		}
		if (c == L'~' && i + 1 < src.size() && src[i + 1] == L'~') {
			const size_t end = src.find(L"~~", i + 2);
			if (end != std::wstring::npos) {
				flush();
				push(src.substr(i + 2, end - i - 2), MK_MUTED);
				i = end + 2;
				continue;
			}
		}
		if (c == L'!' && i + 1 < src.size() && src[i + 1] == L'[') {
			const size_t rb = src.find(L']', i + 2);
			if (rb != std::wstring::npos && rb + 1 < src.size() && src[rb + 1] == L'(') {
				const size_t rp = src.find(L')', rb + 2);
				if (rp != std::wstring::npos) {
					flush();
					const std::wstring alt = src.substr(i + 2, rb - i - 2);
					if (!alt.empty()) push(L"[" + alt + L"]", MK_MUTED);
					i = rp + 1;
					continue;
				}
			}
		}
		if (c == L'[') {
			const size_t rb = src.find(L']', i + 1);
			if (rb != std::wstring::npos && rb + 1 < src.size() && src[rb + 1] == L'(') {
				const size_t rp = src.find(L')', rb + 2);
				if (rp != std::wstring::npos) {
					flush();
					std::wstring target = TrimW(src.substr(rb + 2, rp - rb - 2));
					if (!target.empty() && target[0] == L'<' ) {
						const size_t closeAngle = target.find(L'>');
						if (closeAngle != std::wstring::npos) target = target.substr(1, closeAngle - 1);
					} else {
						// strip optional title: [text](url "title")
						const size_t sp = target.find_first_of(L" \t");
						if (sp != std::wstring::npos) target = target.substr(0, sp);
					}
					push(src.substr(i + 1, rb - i - 1), MK_LINK, target);
					i = rp + 1;
					continue;
				}
			}
		}
		buf.push_back(c);
		++i;
	}
	flush();
}

int MeasureWidth(const std::wstring &text, int style) noexcept;

std::wstring InlinePlainText(const std::wstring &src, int baseStyle) noexcept {
	std::vector<MdRun> runs;
	InlineParse(src, baseStyle, runs);
	std::wstring out;
	for (const MdRun &r : runs) out += r.text;
	return out;
}

void FinishLogical(MdLogical &bl) noexcept {
	if (bl.runs.empty() && bl.style != MK_HR) {
		MdRun run;
		run.text = L"";
		run.style = MK_BODY;
		bl.runs.push_back(std::move(run));
	}
}

bool IsHrLine(const std::wstring &trimmed) noexcept {
	if (trimmed.size() < 3) return false;
	const WCHAR c = trimmed[0];
	if (c != L'-' && c != L'*' && c != L'_') return false;
	int count = 0;
	for (WCHAR ch : trimmed) {
		if (ch == c) ++count;
		else if (ch != L' ' && ch != L'\t') return false;
	}
	return count >= 3;
}

bool IsTableSeparator(const std::wstring &line) noexcept {
	const std::wstring t = TrimW(line);
	if (t.find(L'-') == std::wstring::npos) return false;
	for (WCHAR ch : t) {
		if (ch != L'-' && ch != L':' && ch != L'|' && ch != L' ' && ch != L'\t') return false;
	}
	return true;
}

std::vector<std::wstring> SplitCells(const std::wstring &line) noexcept {
	std::wstring t = TrimW(line);
	if (!t.empty() && t.front() == L'|') t.erase(0, 1);
	if (!t.empty() && t.back() == L'|') t.pop_back();
	std::vector<std::wstring> cells;
	std::wstring cur;
	for (WCHAR ch : t) {
		if (ch == L'|') {
			cells.push_back(TrimW(cur));
			cur.clear();
		} else {
			cur.push_back(ch);
		}
	}
	cells.push_back(TrimW(cur));
	return cells;
}

void AppendPlainRun(MdLogical &bl, const std::wstring &text, int style) noexcept {
	MdRun run;
	run.text = text;
	run.style = style;
	bl.runs.push_back(std::move(run));
}

void ParseMarkdown(const std::wstring &text) noexcept {
	g_logical.clear();
	g_tables.clear();
	std::vector<std::wstring> lines;
	{
		size_t start = 0;
		while (start <= text.size()) {
			size_t end = text.find(L'\n', start);
			if (end == std::wstring::npos) end = text.size();
			std::wstring line = text.substr(start, end - start);
			if (!line.empty() && line.back() == L'\r') line.pop_back();
			lines.push_back(std::move(line));
			if (end == text.size()) break;
			start = end + 1;
		}
	}

	std::wstring para;
	auto flushPara = [&]() {
		if (para.empty()) return;
		MdLogical bl;
		bl.style = MK_BODY;
		bl.gapAfter = NcScale(8);
		InlineParse(para, MK_BODY, bl.runs);
		FinishLogical(bl);
		g_logical.push_back(std::move(bl));
		para.clear();
	};
	auto isCjk = [](WCHAR c) { return c >= 0x2E80; };
	auto appendPara = [&](const std::wstring &t) {
		if (t.empty()) return;
		if (para.empty()) {
			para = t;
			return;
		}
		const WCHAR last = para.back();
		const WCHAR first = t.front();
		if (!isCjk(last) && !isCjk(first) && last != L' ' && first != L' ') para.push_back(L' ');
		para += t;
	};

	bool inFence = false;
	WCHAR fenceChar = 0;
	int fenceLen = 0;
	for (size_t i = 0; i < lines.size(); ++i) {
		std::wstring line = TrimRightW(lines[i]);
		const std::wstring tr = TrimLeftW(line);

		// fenced code block delimiter
		{
			size_t ticks = 0;
			while (ticks < tr.size() && (tr[ticks] == L'`' || tr[ticks] == L'~')) ++ticks;
			if (ticks >= 3) {
				flushPara();
				if (!inFence) {
					inFence = true;
					fenceChar = tr[0];
					fenceLen = static_cast<int>(ticks);
				} else if (tr[0] == fenceChar && ticks >= static_cast<size_t>(fenceLen)) {
					inFence = false;
					if (!g_logical.empty()) g_logical.back().gapAfter = NcScale(8);
				}
				continue;
			}
		}
		if (inFence) {
			MdLogical bl;
			bl.style = MK_CODEBLOCK;
			AppendPlainRun(bl, line, MK_CODEBLOCK);
			FinishLogical(bl);
			g_logical.push_back(std::move(bl));
			continue;
		}

		if (line.empty()) {
			flushPara();
			continue;
		}

		// standalone image block: ![alt](src) / ![](src)
		if (tr.size() >= 4 && tr[0] == L'!' && tr[1] == L'[') {
			const size_t rb = tr.find(L"](", 2);
			if (rb != std::wstring::npos && tr.back() == L')') {
				std::wstring alt = tr.substr(2, rb - 2);
				std::wstring src = TrimW(tr.substr(rb + 2, tr.size() - rb - 3));
				if (!src.empty() && src[0] == L'<') {
					const size_t closeAngle = src.find(L'>');
					if (closeAngle != std::wstring::npos) src = src.substr(1, closeAngle - 1);
				} else {
					const size_t sp = src.find_first_of(L" \t");
					if (sp != std::wstring::npos) src = src.substr(0, sp);
				}
				flushPara();
				MdLogical bl;
				bl.style = MK_IMAGE;
				bl.imagePath = ResolveDocumentPath(src);
				bl.imageAlt = alt;
				bl.gapAfter = NcScale(10);
				g_logical.push_back(std::move(bl));
				continue;
			}
		}
		// standalone HTML image: <img src="..." alt="...">
		if (tr.size() >= 5 && towlower(tr[0]) == L'<' && (tr[1] == L'i' || tr[1] == L'I')
			&& (tr[2] == L'm' || tr[2] == L'M') && (tr[3] == L'g' || tr[3] == L'G') && tr.back() == L'>') {
			const std::wstring body = tr.substr(1, tr.size() - 2);
			const std::wstring src = ExtractAttr(body, L"src");
			if (!src.empty()) {
				const std::wstring alt = ExtractAttr(body, L"alt");
				flushPara();
				MdLogical bl;
				bl.style = MK_IMAGE;
				bl.imagePath = ResolveDocumentPath(src);
				bl.imageAlt = alt;
				bl.gapAfter = NcScale(10);
				g_logical.push_back(std::move(bl));
				continue;
			}
		}

		// ATX heading
		{
			size_t h = 0;
			while (h < tr.size() && tr[h] == L'#' && h < 6) ++h;
			if (h >= 1 && (h == tr.size() || tr[h] == L' ' || tr[h] == L'\t')) {
				flushPara();
				std::wstring content = TrimRightW(TrimLeftW(tr.substr(h)));
				while (!content.empty() && content.back() == L'#') content.pop_back();
				content = TrimRightW(content);
				MdLogical bl;
				bl.style = (h == 1) ? MK_H1 : (h == 2 ? MK_H2 : (h == 3 ? MK_H3 : MK_H4));
				bl.gapAfter = (h <= 2) ? NcScale(10) : NcScale(6);
				InlineParse(content, bl.style, bl.runs);
				FinishLogical(bl);
				g_logical.push_back(std::move(bl));
				continue;
			}
		}

		// horizontal rule
		if (IsHrLine(tr)) {
			flushPara();
			MdLogical bl;
			bl.style = MK_HR;
			bl.gapAfter = NcScale(8);
			g_logical.push_back(std::move(bl));
			continue;
		}

		// block quote
		if (!tr.empty() && tr[0] == L'>') {
			flushPara();
			std::wstring content = tr;
			while (!content.empty() && content[0] == L'>') content = TrimLeftW(content.substr(1));
			MdLogical bl;
			bl.style = MK_QUOTE;
			bl.gapAfter = NcScale(4);
			InlineParse(content, MK_QUOTE, bl.runs);
			FinishLogical(bl);
			g_logical.push_back(std::move(bl));
			continue;
		}

		// lists
		{
			const int indentSpaces = CountLeadingSpaces(line);
			bool isItem = false;
			std::wstring marker;
			std::wstring content;
			if (tr.size() >= 2 && (tr[0] == L'-' || tr[0] == L'*' || tr[0] == L'+')
				&& (tr[1] == L' ' || tr[1] == L'\t')) {
				isItem = true;
				marker = L"• ";
				content = TrimLeftW(tr.substr(2));
			} else {
				size_t d = 0;
				while (d < tr.size() && iswdigit(tr[d])) ++d;
				if (d > 0 && d < tr.size() && tr[d] == L'.' && d + 1 < tr.size()
					&& (tr[d + 1] == L' ' || tr[d + 1] == L'\t')) {
					isItem = true;
					marker = tr.substr(0, d) + L". ";
					content = TrimLeftW(tr.substr(d + 2));
				}
			}
			// task list checkbox
			if (isItem && content.size() >= 3 && content[0] == L'[' && content[2] == L']'
				&& (content[1] == L' ' || content[1] == L'x' || content[1] == L'X')) {
				marker += (content[1] == L' ') ? L"☐ " : L"☑ ";
				content = TrimLeftW(content.substr(3));
			}
			if (isItem) {
				flushPara();
				MdLogical bl;
				bl.style = MK_BODY;
				bl.indent = std::min(indentSpaces / 2, 8);
				bl.gapAfter = NcScale(2);
				AppendPlainRun(bl, marker, MK_BULLET);
				InlineParse(content, MK_BODY, bl.runs);
				FinishLogical(bl);
				g_logical.push_back(std::move(bl));
				continue;
			}
		}

		// table
		if (line.find(L'|') != std::wstring::npos && i + 1 < lines.size()
			&& IsTableSeparator(lines[i + 1])) {
			flushPara();
			std::vector<std::vector<std::wstring>> rows;
			std::vector<bool> header;
			rows.push_back(SplitCells(line));
			header.push_back(true);
			size_t j = i + 2;
			for (; j < lines.size(); ++j) {
				std::wstring l2 = TrimRightW(lines[j]);
				if (l2.empty() || l2.find(L'|') == std::wstring::npos) break;
				rows.push_back(SplitCells(l2));
				header.push_back(false);
			}
			(void)header;
			// Strip inline markdown / HTML from each cell; layout happens in RebuildLayout
			MdTable table;
			table.rows = std::move(rows);
			for (auto &row : table.rows) {
				for (auto &cell : row) cell = InlinePlainText(cell, MK_BODY);
			}
			g_tables.push_back(std::move(table));
			MdLogical bl;
			bl.style = MK_TABLE;
			bl.tableIndex = static_cast<int>(g_tables.size()) - 1;
			bl.gapAfter = NcScale(10);
			g_logical.push_back(std::move(bl));
			i = j - 1;
			continue;
		}

		// paragraph text
		appendPara(tr);
	}
	flushPara();
}

//----------------------------------------------------------------------
// wrapping / layout
//----------------------------------------------------------------------

int MeasureWidth(const std::wstring &text, int style) noexcept {
	if (text.empty()) return 0;
	const HGDIOBJ old = SelectObject(g_measure, FontForStyle(g_fonts, style));
	SIZE sz = { 0, 0 };
	GetTextExtentPoint32W(g_measure, text.c_str(), static_cast<int>(text.size()), &sz);
	SelectObject(g_measure, old);
	return sz.cx;
}

int MeasureChar(WCHAR ch, int style) noexcept {
	const HGDIOBJ old = SelectObject(g_measure, FontForStyle(g_fonts, style));
	SIZE sz = { 0, 0 };
	GetTextExtentPoint32W(g_measure, &ch, 1, &sz);
	SelectObject(g_measure, old);
	return sz.cx;
}

// Wraps plain cell text into lines no wider than maxW (table mono font).
void WrapCellText(const std::wstring &text, int maxW, int style, std::vector<std::wstring> &out) noexcept {
	out.clear();
	if (text.empty()) {
		out.push_back(std::wstring());
		return;
	}
	const int limit = std::max(NcScale(24), maxW);
	std::wstring cur;
	int cx = 0;
	for (WCHAR ch : text) {
		const int cw = MeasureChar(ch, style);
		if (cx + cw > limit && !cur.empty()) {
			out.push_back(cur);
			cur.clear();
			cx = 0;
		}
		cur.push_back(ch);
		cx += cw;
	}
	if (!cur.empty() || out.empty()) out.push_back(cur);
}

void AppendRunTo(std::vector<MdRun> &runs, const std::wstring &text, int style,
	const std::wstring &link = std::wstring()) noexcept {
	if (text.empty()) return;
	if (!runs.empty() && runs.back().style == style && runs.back().link == link) {
		runs.back().text += text;
	} else {
		MdRun run;
		run.text = text;
		run.style = style;
		run.link = link;
		runs.push_back(std::move(run));
	}
}

// Wraps one logical block's runs into visual lines of at most maxW pixels.
void WrapRuns(const MdLogical &bl, int maxW, int lineStyle, int x, int &y,
	std::vector<MdVisLine> &vis, int gapAfter) noexcept {
	std::vector<WCHAR> chars;
	std::vector<int> styles;
	std::vector<std::wstring> links;
	for (const MdRun &run : bl.runs) {
		for (WCHAR ch : run.text) {
			chars.push_back(ch);
			styles.push_back(run.style);
			links.push_back(run.link);
		}
	}
	if (chars.empty()) {
		MdVisLine vl;
		vl.style = lineStyle;
		vl.x = x;
		vl.y = y;
		vl.w = maxW;
		int emptyH = g_fonts.hUI;
		FontForStyle(g_fonts, lineStyle, &emptyH);
		vl.h = emptyH;
		vis.push_back(std::move(vl));
		y += vis.back().h + gapAfter;
		return;
	}
	const int limit = std::max(NcScale(80), maxW);
	size_t lineStart = 0;
	size_t lastSpace = 0;
	bool hasSpace = false;
	int cx = 0;
	auto emit = [&](size_t from, size_t to) {
		MdVisLine vl;
		vl.style = lineStyle;
		for (size_t k = from; k < to; ++k) {
			AppendRunTo(vl.runs, std::wstring(1, chars[k]), styles[k], links[k]);
		}
		while (!vl.runs.empty()) {
			std::wstring &t = vl.runs.back().text;
			size_t n = t.size();
			while (n > 0 && (t[n - 1] == L' ' || t[n - 1] == L'\t')) --n;
			t.resize(n);
			if (!t.empty()) break;
			vl.runs.pop_back();
		}
		int lineH = g_fonts.hUI;
		FontForStyle(g_fonts, lineStyle, &lineH);
		for (const MdRun &r : vl.runs) {
			vl.text += r.text;
			int h = g_fonts.hUI;
			FontForStyle(g_fonts, r.style, &h);
			if (h > lineH) lineH = h;
		}
		vl.x = x;
		vl.y = y;
		vl.w = maxW;
		vl.h = lineH;
		vis.push_back(std::move(vl));
		y += lineH;
	};
	for (size_t i = 0; i < chars.size();) {
		const int cw = MeasureChar(chars[i], styles[i]);
		if (cx + cw > limit && i > lineStart) {
			const bool atSpace = hasSpace && lastSpace > lineStart;
			emit(lineStart, atSpace ? lastSpace : i);
			lineStart = atSpace ? lastSpace + 1 : i;
			hasSpace = false;
			lastSpace = 0;
			cx = 0;
			i = lineStart;
			continue;
		}
		if (chars[i] == L' ') {
			lastSpace = i;
			hasSpace = true;
		}
		cx += cw;
		++i;
	}
	emit(lineStart, chars.size());
	y += gapAfter;
}

void RebuildLayout() noexcept {
	EnsureFonts();
	if (g_hwnd == nullptr) return;
	RECT rc;
	GetClientRect(g_hwnd, &rc);
	const int sbW = GetSystemMetrics(SM_CXVSCROLL);
	const int viewW = std::max(NcScale(160), static_cast<int>(rc.right) - sbW);
	g_viewH = rc.bottom;
	if (g_dirty || viewW != g_lastW) {
		g_dirty = false;
		g_lastW = viewW;
		g_vis.clear();
		const int marginX = NcScale(20);
		const int textW = std::max(NcScale(120), viewW - marginX * 2);
		int y = NcScale(12);
		for (const MdLogical &bl : g_logical) {
			if (bl.style == MK_HR) {
				MdVisLine vl;
				vl.style = MK_HR;
				vl.x = marginX;
				vl.y = y;
				vl.w = textW;
				vl.h = NcScale(14);
				g_vis.push_back(std::move(vl));
				y += NcScale(14) + bl.gapAfter;
				continue;
			}
			if (bl.style == MK_IMAGE) {
				int iw = 0, ih = 0;
				void *img = bl.imagePath.empty() ? nullptr : ImageLoadCached(bl.imagePath, &iw, &ih);
				if (img == nullptr || iw <= 0 || ih <= 0) {
					std::wstring alt = bl.imageAlt.empty() ? bl.imagePath : bl.imageAlt;
					if (alt.empty()) alt = L"image";
					MdVisLine vl;
					vl.style = MK_MUTED;
					MdRun run;
					run.text = L"[" + alt + L"]";
					run.style = MK_MUTED;
					vl.runs.push_back(std::move(run));
					vl.text = vl.runs[0].text;
					vl.x = marginX;
					vl.y = y;
					vl.w = textW;
					vl.h = g_fonts.hUI;
					g_vis.push_back(std::move(vl));
					y += g_fonts.hUI + bl.gapAfter;
					continue;
				}
				const int maxH = NcScale(460);
				const double s = std::min(1.0,
					std::min(static_cast<double>(textW) / iw, static_cast<double>(maxH) / ih));
				const int dw = std::max(1, static_cast<int>(iw * s));
				const int dh = std::max(1, static_cast<int>(ih * s));
				MdVisLine vl;
				vl.style = MK_IMAGE;
				vl.imagePath = bl.imagePath;
				vl.x = marginX + std::max(0, (textW - dw) / 2);
				vl.y = y;
				vl.w = dw;
				vl.h = dh;
				g_vis.push_back(std::move(vl));
				y += dh + bl.gapAfter;
				continue;
			}
			if (bl.style == MK_TABLE && bl.tableIndex >= 0
				&& bl.tableIndex < static_cast<int>(g_tables.size())) {
				const MdTable &table = g_tables[static_cast<size_t>(bl.tableIndex)];
				size_t cols = 0;
				for (const auto &row : table.rows) cols = std::max(cols, row.size());
				if (cols == 0) continue;
				std::vector<int> colW(cols, NcScale(40));
				for (size_t r = 0; r < table.rows.size(); ++r) {
					const auto &row = table.rows[r];
					const int measureStyle = (r == 0) ? MK_TABLEHDR : MK_TABLE;
					for (size_t c = 0; c < row.size() && c < cols; ++c) {
						colW[c] = std::max(colW[c], MeasureWidth(row[c], measureStyle));
					}
				}
				const int gap = NcScale(18);
				int total = 0;
				for (size_t c = 0; c < cols; ++c) total += colW[c];
				total += gap * (static_cast<int>(cols) - 1);
				if (total > textW) {
					int overflow = total - textW;
					const int minW = NcScale(64);
					for (int guard = 0; guard < 4096 && overflow > 0; ++guard) {
						int widest = -1;
						for (size_t c = 0; c < cols; ++c) {
							if (colW[c] > minW && (widest < 0 || colW[c] > colW[static_cast<size_t>(widest)])) {
								widest = static_cast<int>(c);
							}
						}
						if (widest < 0) break;
						--colW[static_cast<size_t>(widest)];
						--overflow;
					}
				}
				std::vector<int> colX(cols, marginX);
				int cxp = marginX;
				for (size_t c = 0; c < cols; ++c) {
					colX[c] = cxp;
					cxp += colW[c] + gap;
				}
				const int tableRight = std::min(viewW - NcScale(16), cxp - gap);
				const int lineH = g_fonts.hMono;
				for (size_t r = 0; r < table.rows.size(); ++r) {
					const std::vector<std::wstring> &row = table.rows[r];
					const int style = (r == 0) ? MK_TABLEHDR : MK_TABLE;
					const int tableBg = (r == 0) ? 1 : ((r & 1) ? 2 : 0);
					std::vector<std::vector<std::wstring>> wrapped(cols);
					size_t maxLines = 1;
					for (size_t c = 0; c < cols; ++c) {
						const std::wstring cell = (c < row.size()) ? row[c] : std::wstring();
						WrapCellText(cell, colW[c], style, wrapped[c]);
						maxLines = std::max(maxLines, wrapped[c].size());
					}
					for (size_t k = 0; k < maxLines; ++k) {
						MdVisLine vl;
						vl.style = style;
						vl.tableBg = tableBg;
						vl.tableLastLine = (k + 1 == maxLines);
						vl.x = marginX;
						vl.y = y;
						vl.w = std::max(0, tableRight - marginX);
						vl.h = lineH;
						int prevEnd = marginX;
						for (size_t c = 0; c < cols; ++c) {
							if (k >= wrapped[c].size() || wrapped[c][k].empty()) continue;
							const std::wstring &txt = wrapped[c][k];
							MdRun run;
							run.text = txt;
							run.style = style;
							run.dx = colX[c] - prevEnd;
							prevEnd = colX[c] + MeasureWidth(txt, style);
							vl.runs.push_back(std::move(run));
							if (!vl.text.empty()) vl.text.push_back(L' ');
							vl.text += txt;
						}
						g_vis.push_back(std::move(vl));
						y += lineH;
					}
					y += NcScale(4);
					if (r == 0) {
						MdVisLine rule;
						rule.style = MK_HR;
						rule.x = marginX;
						rule.y = y;
						rule.w = std::max(NcScale(40), tableRight - marginX);
						rule.h = NcScale(8);
						g_vis.push_back(std::move(rule));
						y += NcScale(8);
					}
				}
				y += bl.gapAfter;
				continue;
			}
			if (bl.style == MK_CODEBLOCK) {
				// code block lines: mono font, indented, no wrapping beyond the width
				int cx = marginX + NcScale(10);
				const int cy = y;
				int lineH = g_fonts.hMono;
				for (const MdRun &run : bl.runs) {
					MdVisLine vl;
					vl.style = MK_CODEBLOCK;
					vl.runs.push_back(run);
					vl.text = run.text;
					vl.x = cx;
					vl.y = y;
					vl.w = viewW - cx - NcScale(10);
					vl.h = lineH;
					g_vis.push_back(std::move(vl));
					y += lineH;
				}
				(void)cy;
				y += bl.gapAfter;
				continue;
			}
			const int indentPx = bl.indent * NcScale(18);
			int x = marginX + indentPx;
			int maxW = textW - indentPx;
			if (bl.style == MK_QUOTE) {
				x += NcScale(12);
				maxW -= NcScale(12);
			}
			WrapRuns(bl, maxW, bl.style, x, y, g_vis, bl.gapAfter);
		}
		g_contentH = y + NcScale(20);
	}
	g_scroll = std::max(0, std::min(g_scroll, std::max(0, g_contentH - g_viewH)));
	SCROLLINFO si;
	memset(&si, 0, sizeof(si));
	si.cbSize = sizeof(si);
	si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
	si.nMin = 0;
	si.nMax = std::max(1, g_contentH);
	si.nPage = static_cast<UINT>(std::max(1, g_viewH));
	si.nPos = g_scroll;
	SetScrollInfo(g_sb, SB_CTL, &si, TRUE);
}

//----------------------------------------------------------------------
// painting
//----------------------------------------------------------------------

void FillRectColor(HDC dc, const RECT &r, COLORREF color) noexcept {
	const HBRUSH br = CreateSolidBrush(color);
	FillRect(dc, &r, br);
	DeleteObject(br);
}

void Paint(HDC hdc) noexcept {
	EnsureFonts();
	RECT rc;
	GetClientRect(g_hwnd, &rc);
	const int w = rc.right;
	const int h = rc.bottom;
	const MdPal pal = GetPal();

	HDC mem = CreateCompatibleDC(hdc);
	HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
	const HGDIOBJ oldBmp = SelectObject(mem, bmp);
	FillRectColor(mem, rc, pal.bg);

	const int oy = -g_scroll;
	for (const MdVisLine &vl : g_vis) {
		const int top = oy + vl.y;
		if (top + vl.h < 0 || top > h) continue;
		if (vl.style == MK_HR) {
			RECT lr = { vl.x, top + vl.h / 2, std::min(w - NcScale(16), vl.x + vl.w), top + vl.h / 2 + 1 };
			if (lr.right > lr.left) FillRectColor(mem, lr, pal.border);
			continue;
		}
		if (vl.style == MK_IMAGE) {
			RECT box = { vl.x, top, vl.x + vl.w, top + vl.h };
			void *img = vl.imagePath.empty() ? nullptr : ImageLoadCached(vl.imagePath, nullptr, nullptr);
			if (img != nullptr) {
				ImageDrawScaled(mem, img, box);
			}
			const HBRUSH br = CreateSolidBrush(pal.border);
			FrameRect(mem, &box, br);
			DeleteObject(br);
			continue;
		}
		if (vl.style == MK_CODEBLOCK) {
			RECT bg = { NcScale(14), top, w - NcScale(18), top + vl.h };
			if (bg.right > bg.left) FillRectColor(mem, bg, pal.codeBg);
		}
		if (vl.style == MK_QUOTE) {
			RECT bar = { NcScale(16), top, NcScale(16) + NcScale(3), top + vl.h };
			FillRectColor(mem, bar, pal.border);
		}
		if (vl.tableBg != 0) {
			RECT bg = { vl.x, top, vl.x + vl.w, top + vl.h + (vl.tableLastLine ? NcScale(4) : 0) };
			if (bg.right > bg.left) {
				FillRectColor(mem, bg, vl.tableBg == 1 ? pal.tableHeaderBg : pal.tableAltBg);
			}
		}
		// draw runs
		int x = vl.x;
		const HGDIOBJ oldFont0 = SelectObject(mem, g_fonts.ui);
		SetBkMode(mem, TRANSPARENT);
		for (const MdRun &run : vl.runs) {
			x += run.dx;
			if (run.text.empty()) continue;
			HFONT font = FontForStyle(g_fonts, run.style);
			const HGDIOBJ oldFont = SelectObject(mem, font);
			COLORREF color = pal.text;
			switch (run.style) {
			case MK_H1:
			case MK_H2:
			case MK_H3:
			case MK_H4: color = pal.heading; break;
			case MK_INLINECODE: color = pal.codeText; break;
			case MK_CODEBLOCK: color = pal.codeText; break;
			case MK_LINK: color = pal.link; break;
			case MK_QUOTE: color = pal.muted; break;
			case MK_BULLET: color = pal.muted; break;
			case MK_MUTED: color = pal.muted; break;
			case MK_TABLE: color = pal.text; break;
			case MK_TABLEHDR: color = pal.text; break;
			default: break;
			}
			const int runW = MeasureWidth(run.text, run.style);
			if (run.style == MK_INLINECODE) {
				RECT bg = { x - NcScale(2), top, x + runW + NcScale(2), top + vl.h };
				FillRectColor(mem, bg, pal.codeBg);
			}
			SetTextColor(mem, color);
			RECT tr = { x, top, w, top + vl.h };
			DrawTextW(mem, run.text.c_str(), static_cast<int>(run.text.size()), &tr,
				DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
			if (run.style == MK_LINK) {
				const HPEN pen = CreatePen(PS_SOLID, 1, color);
				const HGDIOBJ oldPen = SelectObject(mem, pen);
				const int uy = top + vl.h - NcScale(2);
				MoveToEx(mem, x, uy, nullptr);
				LineTo(mem, x + runW, uy);
				SelectObject(mem, oldPen);
				DeleteObject(pen);
			}
			SelectObject(mem, oldFont);
			x += runW;
		}
		SelectObject(mem, oldFont0);
	}

	if (g_logical.empty()) {
		RECT r = rc;
		const std::wstring hint = UiText(L"Nothing to preview", L"没有可预览的内容");
		const HGDIOBJ oldFont = SelectObject(mem, g_fonts.ui);
		SetBkMode(mem, TRANSPARENT);
		SetTextColor(mem, pal.muted);
		DrawTextW(mem, hint.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		SelectObject(mem, oldFont);
	}

	BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
	SelectObject(mem, oldBmp);
	DeleteObject(bmp);
	DeleteDC(mem);
}

//----------------------------------------------------------------------
// window / lifecycle
//----------------------------------------------------------------------

// Ctrl+click targets: returns the link target of a visited run, or the image
// path of a visited image line.
bool HitTestLinkAt(POINT pt, std::wstring &target, std::wstring &imagePath) noexcept {
	EnsureFonts();
	const int cy = pt.y + g_scroll;
	for (const MdVisLine &vl : g_vis) {
		if (cy < vl.y || cy >= vl.y + vl.h) continue;
		if (vl.style == MK_IMAGE) {
			if (pt.x >= vl.x && pt.x <= vl.x + vl.w && !vl.imagePath.empty()) {
				imagePath = vl.imagePath;
				return true;
			}
			continue;
		}
		int x = vl.x;
		for (const MdRun &run : vl.runs) {
			x += run.dx;
			const int rw = MeasureWidth(run.text, run.style);
			if (pt.x >= x && pt.x < x + rw && !run.link.empty()) {
				target = run.link;
				return true;
			}
			x += rw;
		}
	}
	return false;
}

void FollowLinkTargetInternal(const std::wstring &target) noexcept {
	const std::wstring t = TrimW(target);
	if (t.empty()) return;
	if (t.rfind(L"http://", 0) == 0 || t.rfind(L"https://", 0) == 0
		|| t.rfind(L"mailto:", 0) == 0) {
		ShellExecuteW(nullptr, L"open", t.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
		return;
	}
	const std::wstring path = ResolveDocumentPath(t);
	if (path.empty()) return;
	if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
		NotaCodeOpenDocument(path.c_str());
	}
}

void PositionOverEdit() noexcept {
	if (g_hwnd == nullptr) return;
	RECT er = { 0, 0, 0, 0 };
	if (hwndEdit != nullptr && IsWindow(hwndEdit)) {
		GetWindowRect(hwndEdit, &er);
		HWND parent = GetParent(g_hwnd);
		POINT pts[2] = { { er.left, er.top }, { er.right, er.bottom } };
		MapWindowPoints(HWND_DESKTOP, parent, pts, 2);
		er.left = pts[0].x;
		er.top = pts[0].y;
		er.right = pts[1].x;
		er.bottom = pts[1].y;
	}
	SetWindowPos(g_hwnd, HWND_TOP, er.left, er.top, er.right - er.left, er.bottom - er.top, SWP_NOACTIVATE);
}

void LoadEditorText() noexcept {
	g_text.clear();
	if (hwndEdit == nullptr) return;
	const Sci_Position len = SciCall_GetLength();
	if (len <= 0) return;
	std::string buf(static_cast<size_t>(len) + 1, '\0');
	SciCall_GetText(len + 1, &buf[0]);
	buf.resize(static_cast<size_t>(len));
	g_text = Utf8ToWide(buf);
	g_dirty = true;
}

void RenderNow() noexcept {
	EnsureFonts();
	ParseMarkdown(g_text);
	g_dirty = true;
	RebuildLayout();
}

void ScrollBy(int delta) noexcept {
	const int maxScroll = std::max(0, g_contentH - g_viewH);
	const int next = std::max(0, std::min(g_scroll + delta, maxScroll));
	if (next != g_scroll) {
		g_scroll = next;
		SCROLLINFO si;
		memset(&si, 0, sizeof(si));
		si.cbSize = sizeof(si);
		si.fMask = SIF_POS;
		si.nPos = g_scroll;
		SetScrollInfo(g_sb, SB_CTL, &si, TRUE);
		InvalidateRect(g_hwnd, nullptr, FALSE);
	}
}

LRESULT CALLBACK MdWndProc(HWND hwnd, UINT umsg, WPARAM wParam, LPARAM lParam) noexcept {
	switch (umsg) {
	case WM_CREATE:
		g_hwnd = hwnd;
		EnsureFonts();
		g_sb = CreateWindowExW(0, L"SCROLLBAR", nullptr, WS_CHILD | WS_VISIBLE | SBS_VERT,
			0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(0x7B41)),
			GetModuleHandleW(nullptr), nullptr);
		DarkMode_ApplyScrollBarTheme(g_sb);
		return 0;
	case WM_SIZE: {
		RECT rc;
		GetClientRect(hwnd, &rc);
		const int sbW = GetSystemMetrics(SM_CXVSCROLL);
		if (g_sb != nullptr) {
			SetWindowPos(g_sb, nullptr, rc.right - sbW, 0, sbW, rc.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
		}
		RebuildLayout();
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	}
	case WM_ERASEBKGND:
		return 1;
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC hdc = BeginPaint(hwnd, &ps);
		if (hdc != nullptr) Paint(hdc);
		EndPaint(hwnd, &ps);
		return 0;
	}
	case WM_VSCROLL: {
		SCROLLINFO si;
		memset(&si, 0, sizeof(si));
		si.cbSize = sizeof(si);
		si.fMask = SIF_ALL;
		GetScrollInfo(g_sb, SB_CTL, &si);
		int pos = g_scroll;
		switch (LOWORD(wParam)) {
		case SB_LINEUP: pos -= NcScale(48); break;
		case SB_LINEDOWN: pos += NcScale(48); break;
		case SB_PAGEUP: pos -= g_viewH; break;
		case SB_PAGEDOWN: pos += g_viewH; break;
		case SB_THUMBTRACK:
		case SB_THUMBPOSITION: pos = si.nTrackPos; break;
		case SB_TOP: pos = 0; break;
		case SB_BOTTOM: pos = g_contentH; break;
		default: break;
		}
		ScrollBy(pos - g_scroll);
		return 0;
	}
	case WM_MOUSEWHEEL: {
		const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
		ScrollBy(-(delta / WHEEL_DELTA) * NcScale(48) * 2);
		return 0;
	}
	case WM_LBUTTONDOWN: {
		if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
			const POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
			std::wstring target;
			std::wstring imagePath;
			if (HitTestLinkAt(pt, target, imagePath)) {
				if (!target.empty()) {
					FollowLinkTargetInternal(target);
				} else if (!imagePath.empty()) {
					if (GetFileAttributesW(imagePath.c_str()) != INVALID_FILE_ATTRIBUTES) {
						NotaCodeOpenDocument(imagePath.c_str());
					}
				}
				return 0;
			}
		}
		SetFocus(hwnd);
		return 0;
	}
	case WM_SETCURSOR:
		if (LOWORD(lParam) == HTCLIENT && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
			POINT pt;
			if (GetCursorPos(&pt) && g_hwnd != nullptr) {
				ScreenToClient(g_hwnd, &pt);
				std::wstring target;
				std::wstring imagePath;
				if (HitTestLinkAt(pt, target, imagePath)) {
					SetCursor(LoadCursorW(nullptr, IDC_HAND));
					return TRUE;
				}
			}
		}
		break;
	case WM_KEYDOWN:
		switch (wParam) {
		case VK_ESCAPE:
		case VK_F4:
			MarkdownPreviewToggle();
			return 0;
		case VK_PRIOR: ScrollBy(-std::max(NcScale(48), g_viewH - NcScale(48))); return 0;
		case VK_NEXT: ScrollBy(std::max(NcScale(48), g_viewH - NcScale(48))); return 0;
		case VK_UP: ScrollBy(-NcScale(48)); return 0;
		case VK_DOWN: ScrollBy(NcScale(48)); return 0;
		case VK_HOME: ScrollBy(-g_contentH); return 0;
		case VK_END: ScrollBy(g_contentH); return 0;
		default: break;
		}
		break;
	case WM_THEMECHANGED:
	case WM_SYSCOLORCHANGE:
		DarkMode_ApplyScrollBarTheme(g_sb);
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;
	case kMsgRefresh:
		if (g_showing) {
			LoadEditorText();
			RenderNow();
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		return 0;
	case WM_DESTROY:
		if (g_measure != nullptr) {
			DeleteDC(g_measure);
			g_measure = nullptr;
		}
		DestroyFonts();
		g_hwnd = nullptr;
		g_sb = nullptr;
		g_showing = false;
		return 0;
	default:
		break;
	}
	return DefWindowProcW(hwnd, umsg, wParam, lParam);
}

} // namespace

//----------------------------------------------------------------------
// public interface
//----------------------------------------------------------------------

void FollowLinkTarget(const std::wstring &target) noexcept {
	FollowLinkTargetInternal(target);
}

bool MarkdownPreviewIsMarkdownFile(LPCWSTR path) noexcept {
	if (path == nullptr || *path == L'\0') return false;
	LPCWSTR ext = PathFindExtensionW(path);
	if (ext == nullptr || *ext == L'\0') return false;
	static const WCHAR *const kExts[] = {
		L".md", L".markdown", L".mdown", L".mkd", L".mkdn", L".mdwn", L".mdx", L".rmd",
	};
	for (const WCHAR *candidate : kExts) {
		if (_wcsicmp(ext, candidate) == 0) return true;
	}
	return false;
}

void MarkdownPreviewInit(HWND hwndParent) noexcept {
	if (g_hwnd != nullptr) return;
	WNDCLASSEXW wc;
	memset(&wc, 0, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = MdWndProc;
	wc.hInstance = GetModuleHandleW(nullptr);
	wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	wc.lpszClassName = kMdClass;
	RegisterClassExW(&wc);
	g_hwnd = CreateWindowExW(0, kMdClass, nullptr, WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 0, 0,
		hwndParent, nullptr, GetModuleHandleW(nullptr), nullptr);
}

void MarkdownPreviewDestroy() noexcept {
	g_on = false;
	g_showing = false;
	if (g_hwnd != nullptr) {
		HWND h = g_hwnd;
		g_hwnd = nullptr;
		if (IsWindow(h)) DestroyWindow(h);
	}
}

bool MarkdownPreviewIsOn() noexcept {
	return g_on;
}

void MarkdownPreviewSync(LPCWSTR path) noexcept {
	if (g_hwnd == nullptr) return;
	const bool isMd = path != nullptr && MarkdownPreviewIsMarkdownFile(path);
	const bool show = g_on && isMd;
	if (!show) {
		if (g_showing) {
			g_showing = false;
			ShowWindow(g_hwnd, SW_HIDE);
			if (GetFocus() == g_hwnd && hwndEdit != nullptr) SetFocus(hwndEdit);
		}
		return;
	}
	LoadEditorText();
	RenderNow();
	g_showing = true;
	PositionOverEdit();
	ShowWindow(g_hwnd, SW_SHOWNA);
	InvalidateRect(g_hwnd, nullptr, FALSE);
	if (GetFocus() == hwndEdit) SetFocus(g_hwnd);
}

void MarkdownPreviewContentChanged() noexcept {
	if (g_hwnd == nullptr || !g_showing) return;
	PostMessageW(g_hwnd, kMsgRefresh, 0, 0);
}

void MarkdownPreviewToggle() noexcept {
	g_on = !g_on;
	LPCWSTR cur = TabBridgeCurrentFile();
	std::wstring path = (cur != nullptr) ? cur : L"";
	MarkdownPreviewSync(path.c_str());
	if (g_hwnd != nullptr && GetFocus() != g_hwnd && hwndEdit != nullptr && !g_showing) {
		SetFocus(hwndEdit);
	}
	TabsRefresh();
}

void MarkdownPreviewLayout(int x, int y, int cx, int cy) noexcept {
	if (g_hwnd == nullptr) return;
	if (g_showing) {
		SetWindowPos(g_hwnd, HWND_TOP, x, y, cx, cy, SWP_NOACTIVATE);
		RebuildLayout();
		InvalidateRect(g_hwnd, nullptr, FALSE);
	} else {
		SetWindowPos(g_hwnd, nullptr, x, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE);
	}
}
