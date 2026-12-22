// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// RemoteControl.h - control the agent panel from a phone on the LAN
//
// An embedded HTTP server bound to 0.0.0.0 serves a mobile web UI and a
// small JSON API (state / send / cancel / new session). Every API call
// requires the access token (X-Token header or ?token=). The dialog shows
// the current workspace, the URL and the token; the PC side starts / stops
// the server (status bar "Remote" button).
//======================================================================
#pragma once

#include <windows.h>
#include <string>

void RemoteControlInit(HWND hwndMain) noexcept;
void RemoteControlDestroy() noexcept;

bool RemoteControlIsRunning() noexcept;
bool RemoteControlStart(std::wstring *error = nullptr) noexcept;
void RemoteControlStop() noexcept;

const std::wstring &RemoteControlGetToken() noexcept;
void RemoteControlRegenerateToken() noexcept;

// http://<lan-ip>:<port>/?token=<token>
std::wstring RemoteControlBuildUrl() noexcept;

// PC-side switch dialog: start / stop, copy URL, reset token, workspace info.
void RemoteControlShowDialog(HWND owner) noexcept;
