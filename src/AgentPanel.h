// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// AgentPanel.h - Copilot-style AI chat panel (right side slot)
//
// Hosts the vendored hax agent core (hax_core.dll, built from 3rd/hax)
// and renders its event stream as a chat: user bubbles, assistant
// replies (with code blocks), tool cards and a composer.
//======================================================================
#pragma once

#include <windows.h>
#include <string>

// posted by AgentPanel after a write/edit tool modified a file (lParam = std::wstring*)
#define WM_AGENT_FILE_CHANGED	(WM_APP + 0x52)

// Remote control (LAN HTTP server) dispatches requests to the chat panel through
// this message on the UI thread; lParam = AgentRemoteRequest*.
#define WM_AGENT_REMOTE			(WM_APP + 0x53)
struct AgentRemoteRequest {
	int type = 0;			// 1 = state JSON, 2 = send text, 3 = cancel, 4 = new session,
							// 5 = state JSON including inline images, 6 = select conversation
	std::string input;		// send text (UTF-8)
	std::string output;		// state JSON (filled for type 1)
	int result = 0;			// 0 = ok, < 0 = failed
};

// Creates the chat panel window inside PanelSlot_Chat (idempotent).
void AgentPanelCreate(HWND hwndMain) noexcept;
HWND AgentPanelGetHwnd() noexcept;

// True when a key message aimed at the chat panel/composer must skip the main
// window accelerator table (Ctrl+C/V/X/A/Z etc. belong to the composer edit).
bool AgentPanelEatsKey(const MSG *msg) noexcept;

// Called when the chat panel becomes visible: lazily connects hax_core.dll.
void AgentPanelShow(HWND hwndMain) noexcept;

// File tree "Add to Chat": shows the chat panel and appends a @path mention to
// the composer (workspace-relative when possible; directories end with '/').
void AgentPanelAddContextPath(LPCWSTR path, int line = 0, int endLine = 0) noexcept;

// Re-initialises the agent for the new workspace folder.
void AgentPanelOnWorkspaceChanged() noexcept;

// Re-initialises the agent for the new terminal environment (cmd/pwsh <-> WSL),
// so its tools follow the environment's path conventions and shell.
void AgentPanelOnEnvironmentChanged() noexcept;

// Cancels a running turn / starts a new session.
void AgentPanelCancel() noexcept;
void AgentPanelNewSession() noexcept;

void AgentPanelDestroy() noexcept;
void AgentPanelRefreshTheme() noexcept;
