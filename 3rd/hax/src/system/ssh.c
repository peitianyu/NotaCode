/* SPDX-License-Identifier: MIT */
#include "system/ssh.h"

#include <stddef.h>

#ifdef _WIN32

#include "ssh_win.h"

int ssh_env_active(void)
{
    return hax_ssh_active();
}

const char *ssh_env_user(void)
{
    return hax_ssh_user();
}

const char *ssh_env_host(void)
{
    return hax_ssh_host();
}

int ssh_env_port(void)
{
    return hax_ssh_port();
}

const char *ssh_env_cwd(void)
{
    return hax_ssh_cwd();
}

const char *ssh_env_home(void)
{
    return hax_ssh_home();
}

char *ssh_env_session_cwd(void)
{
    return hax_ssh_session_cwd();
}

char *ssh_env_shell_label(void)
{
    return hax_ssh_shell_label();
}

char *ssh_env_bash_cmdline(const char *command)
{
    return hax_ssh_bash_cmdline(command);
}

char *ssh_env_expand_path(const char *path)
{
    return hax_ssh_expand_path(path);
}

int ssh_env_read_file(const char *path, char **data, size_t *len, char **err)
{
    return hax_ssh_read_file(path, data, len, err);
}

int ssh_env_write_file(const char *path, const char *data, size_t len, int *created, char **err)
{
    return hax_ssh_write_file(path, data, len, created, err);
}

char *ssh_env_stage_temp(const char *data, size_t len)
{
    return hax_ssh_stage_temp(data, len);
}

void ssh_env_unlink_temp(const char *path)
{
    hax_ssh_unlink_temp(path);
}

#else

int ssh_env_active(void)
{
    return 0;
}

const char *ssh_env_user(void)
{
    return NULL;
}

const char *ssh_env_host(void)
{
    return NULL;
}

int ssh_env_port(void)
{
    return 0;
}

const char *ssh_env_cwd(void)
{
    return NULL;
}

const char *ssh_env_home(void)
{
    return NULL;
}

char *ssh_env_session_cwd(void)
{
    return NULL;
}

char *ssh_env_shell_label(void)
{
    return NULL;
}

char *ssh_env_bash_cmdline(const char *command)
{
    (void)command;
    return NULL;
}

char *ssh_env_expand_path(const char *path)
{
    (void)path;
    return NULL;
}

int ssh_env_read_file(const char *path, char **data, size_t *len, char **err)
{
    (void)path;
    if (data)
        *data = NULL;
    if (len)
        *len = 0;
    if (err)
        *err = NULL;
    return -1;
}

int ssh_env_write_file(const char *path, const char *data, size_t len, int *created, char **err)
{
    (void)path;
    (void)data;
    (void)len;
    if (created)
        *created = 0;
    if (err)
        *err = NULL;
    return -1;
}

char *ssh_env_stage_temp(const char *data, size_t len)
{
    (void)data;
    (void)len;
    return NULL;
}

void ssh_env_unlink_temp(const char *path)
{
    (void)path;
}

#endif
