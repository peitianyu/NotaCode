/* SPDX-License-Identifier: MIT */
#include "system/browser.h"

#include <stddef.h>

#include "system/spawn.h"

#ifdef _WIN32
#include <windows.h>

void browser_open_url(const char *url)
{
    if (!url) return;
    wchar_t wide[2048];
    if (MultiByteToWideChar(CP_UTF8, 0, url, -1, wide, (int)(sizeof wide / sizeof wide[0])) == 0)
        return;
    /* 用 ShellExecuteW 打开默认浏览器，避免依赖 xdg-open 那样的外部程序。 */
    ShellExecuteW(NULL, L"open", wide, NULL, NULL, SW_SHOWNORMAL);
}
#else
void browser_open_url(const char *url)
{
    /* xdg-open's generic fallback execs the browser directly and lives as long as it, which is
     * why the spawn must be detached rather than waited on or killed. */
#ifdef __APPLE__
    const char *argv[] = {"open", url, NULL};
#else
    const char *argv[] = {"xdg-open", url, NULL};
#endif
    spawn_detached(argv);
}
#endif
