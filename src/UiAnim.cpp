// This file is part of NotaCode.
// See License.txt for details about distribution and modification.
//======================================================================
// UiAnim.cpp - shared animation switch (system "show animations" + ini)
//======================================================================
#include <windows.h>
#include "UiTheme.h"
#include "UiAnim.h"

bool UiAnim_Enabled() noexcept {
	BOOL systemEnabled = FALSE;
	if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &systemEnabled, 0) && !systemEnabled) {
		return false;
	}
	const LPCWSTR path = UiTheme_ActiveThemeFilePath();
	if (path != nullptr && path[0] != L'\0') {
		if (GetPrivateProfileIntW(L"UiTheme", L"animations", 1, path) == 0) {
			return false;
		}
	}
	return true;
}
