/* SPDX-License-Identifier: MIT */
#include "system/wsl.h"

#include <stddef.h>

#ifdef _WIN32

#include "wsl_win.h"

int wsl_env_active(void)
{
    return hax_wsl_active();
}

const char *wsl_env_cwd(void)
{
    return hax_wsl_cwd();
}

const char *wsl_env_home(void)
{
    return hax_wsl_home();
}

const char *wsl_env_distro(void)
{
    return hax_wsl_distro();
}

char *wsl_env_shell_label(void)
{
    return hax_wsl_shell_label();
}

char *wsl_path_to_local(const char *path)
{
    return hax_wsl_to_win_path(path);
}

char *wsl_path_from_local(const char *path)
{
    return hax_wsl_from_win_path(path);
}

char *wsl_env_bash_cmdline(const char *command)
{
    return hax_wsl_bash_cmdline(command);
}

#else

int wsl_env_active(void)
{
    return 0;
}

const char *wsl_env_cwd(void)
{
    return NULL;
}

const char *wsl_env_home(void)
{
    return NULL;
}

const char *wsl_env_distro(void)
{
    return NULL;
}

char *wsl_env_shell_label(void)
{
    return NULL;
}

char *wsl_path_to_local(const char *path)
{
    (void)path;
    return NULL;
}

char *wsl_path_from_local(const char *path)
{
    (void)path;
    return NULL;
}

char *wsl_env_bash_cmdline(const char *command)
{
    (void)command;
    return NULL;
}

#endif
