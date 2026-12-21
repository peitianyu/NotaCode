/* keepawake_win.c —— Windows 上的「阻止系统休眠」（替代 system/keepawake.c 的
 * caffeinate / systemd-inhibit 子进程方案）。用 SetThreadExecutionState 即可。 */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#include <windows.h>

#include "system/keepawake.h"

void keepawake_acquire(void)
{
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
}

void keepawake_release(void)
{
    SetThreadExecutionState(ES_CONTINUOUS);
}
