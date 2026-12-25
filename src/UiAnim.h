// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// UiAnim.h - shared animation switch (system "show animations" + ini)
//======================================================================
#pragma once

// True when the system animation setting is enabled and the active theme
// file does not disable animations ([UiTheme] animations=0).
bool UiAnim_Enabled() noexcept;
