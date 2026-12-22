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

// posted by AgentPanel after a write/edit tool modified a file (lParam = std::wstring*)
#define WM_AGENT_FILE_CHANGED	(WM_APP + 0x52)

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
void AgentPanelAddContextPath(LPCWSTR path) noexcept;

// Re-initialises the agent for the new workspace folder.
void AgentPanelOnWorkspaceChanged() noexcept;

// Re-initialises the agent for the new terminal environment (cmd/pwsh <-> WSL),
// so its tools follow the environment's path conventions and shell.
void AgentPanelOnEnvironmentChanged() noexcept;

// Cancels a running turn / starts a new session.
void AgentPanelCancel() noexcept;
void AgentPanelNewSession() noexcept;

void AgentPanelDestroy() noexcept;
