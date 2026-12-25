/* ssh_win.c —— Windows 下的 SSH 环境适配（见 ssh_win.h）。
 * 本文件不套 hax_win_compat.h 的宏，直接用 Win32 / CRT。 */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ssh_win.h"

#define HAX_SSH_PATH_CAP 4096

static int g_active;
static char g_user[128];
static char g_host[256];
static int g_port = 22;
static char g_cwd[HAX_SSH_PATH_CAP];
static char g_home[HAX_SSH_PATH_CAP];
static hax_ssh_io g_io;

static void copy_str(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0)
        return;
    if (!src)
        src = "";
    size_t n = strlen(src);
    if (n >= cap)
        n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void copy_trimmed_dir(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0)
        return;
    dst[0] = '\0';
    if (!src || src[0] != '/')
        return;
    copy_str(dst, cap, src);
    size_t len = strlen(dst);
    while (len > 1 && dst[len - 1] == '/')
        dst[--len] = '\0';
}

/* ------------------------------------------------------------ 配置 */

void hax_ssh_configure(const char *user, const char *host, int port, const char *cwd,
                       const char *home)
{
    if (!host || !*host) {
        g_active = 0;
        g_user[0] = '\0';
        g_host[0] = '\0';
        g_cwd[0] = '\0';
        g_home[0] = '\0';
        return;
    }
    g_active = 1;
    copy_str(g_user, sizeof g_user, user);
    copy_str(g_host, sizeof g_host, host);
    g_port = (port > 0 && port <= 65535) ? port : 22;
    copy_trimmed_dir(g_cwd, sizeof g_cwd, cwd);
    copy_trimmed_dir(g_home, sizeof g_home, home);
}

void hax_ssh_set_io(const hax_ssh_io *io)
{
    if (io) {
        g_io = *io;
    } else {
        memset(&g_io, 0, sizeof g_io);
    }
}

int hax_ssh_active(void)
{
    return g_active;
}

const char *hax_ssh_user(void)
{
    return (g_active && g_user[0]) ? g_user : NULL;
}

const char *hax_ssh_host(void)
{
    return g_active ? g_host : NULL;
}

int hax_ssh_port(void)
{
    return g_port;
}

const char *hax_ssh_cwd(void)
{
    return (g_active && g_cwd[0]) ? g_cwd : NULL;
}

const char *hax_ssh_home(void)
{
    return (g_active && g_home[0]) ? g_home : NULL;
}

char *hax_ssh_session_cwd(void)
{
    if (!g_active || !g_host[0])
        return NULL;
    const char *path = g_cwd[0] ? g_cwd : (g_home[0] ? g_home : "/");
    const int has_port = (g_port > 0 && g_port != 22);
    size_t need = 8 + strlen(g_user) + strlen(g_host) + (has_port ? 16 : 0) + strlen(path) + 3;
    char *out = malloc(need);
    if (!out)
        return NULL;
    char port[16];
    port[0] = '\0';
    if (has_port)
        snprintf(port, sizeof port, ":%d", g_port);
    if (g_user[0])
        snprintf(out, need, "ssh://%s@%s%s%s", g_user, g_host, port, path);
    else
        snprintf(out, need, "ssh://%s%s%s", g_host, port, path);
    return out;
}

/* ------------------------------------------------------------ 通用缓冲 */

struct sbuf {
    char *data;
    size_t len;
    size_t cap;
};

static void sb_append(struct sbuf *b, const char *s, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 128;
        while (cap < b->len + n + 1)
            cap *= 2;
        char *grown = realloc(b->data, cap);
        if (!grown)
            return;
        b->data = grown;
        b->cap = cap;
    }
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void sb_append_str(struct sbuf *b, const char *s)
{
    sb_append(b, s, strlen(s));
}

/* Windows 命令行引号规则（CommandLineToArgvW / MSVCRT）。 */
static void sb_append_win_quoted(struct sbuf *b, const char *arg)
{
    sb_append_str(b, "\"");
    size_t backslashes = 0;
    for (const char *p = arg ? arg : ""; *p; p++) {
        if (*p == '\\') {
            backslashes++;
            continue;
        }
        if (*p == '"') {
            for (size_t i = 0; i < backslashes * 2 + 1; i++)
                sb_append_str(b, "\\");
            backslashes = 0;
            sb_append_str(b, "\"");
            continue;
        }
        while (backslashes > 0) {
            sb_append_str(b, "\\");
            backslashes--;
        }
        sb_append(b, p, 1);
    }
    for (size_t i = 0; i < backslashes * 2; i++)
        sb_append_str(b, "\\");
    sb_append_str(b, "\"");
}

/* POSIX 单引号（远端 shell 用）：' -> '\'' */
static void sb_append_posix_quoted(struct sbuf *b, const char *arg)
{
    sb_append_str(b, "'");
    for (const char *p = arg ? arg : ""; *p; p++) {
        if (*p == '\'') {
            sb_append_str(b, "'\\''");
        } else {
            sb_append(b, p, 1);
        }
    }
    sb_append_str(b, "'");
}

/* ------------------------------------------------------------ shell */

char *hax_ssh_shell_label(void)
{
    if (!g_active || !g_host[0])
        return NULL;
    size_t need = strlen(g_user) + strlen(g_host) + 64;
    char *out = malloc(need);
    if (!out)
        return NULL;
    if (g_user[0]) {
        snprintf(out, need, "bash via ssh %s@%s", g_user, g_host);
    } else {
        snprintf(out, need, "bash via ssh %s", g_host);
    }
    return out;
}

/* 和 NotaCode 的 Remote.cpp 一致：NOTACODE_SSH_CMD 覆盖（测试用），否则系统 OpenSSH */
static const char *ssh_program(void)
{
    static char prog[MAX_PATH];
    static int queried;
    if (queried)
        return prog[0] ? prog : "ssh.exe";
    queried = 1;
    const DWORD n = GetEnvironmentVariableA("NOTACODE_SSH_CMD", prog, sizeof prog);
    if (n > 0 && n < sizeof prog)
        return prog;
    char sys[MAX_PATH];
    sys[0] = '\0';
    GetSystemDirectoryA(sys, sizeof sys);
    if (sys[0]) {
        char full[MAX_PATH];
        snprintf(full, sizeof full, "%s\\OpenSSH\\ssh.exe", sys);
        if (GetFileAttributesA(full) != INVALID_FILE_ATTRIBUTES) {
            copy_str(prog, sizeof prog, full);
            return prog;
        }
    }
    prog[0] = '\0';
    return "ssh.exe";
}

char *hax_ssh_bash_cmdline(const char *command)
{
    if (!g_active || !g_host[0] || !command)
        return NULL;

    /* 远端命令：cd '<cwd>' 2>/dev/null; bash -lc '<command>' */
    struct sbuf remote = {0};
    if (g_cwd[0]) {
        sb_append_str(&remote, "cd ");
        sb_append_posix_quoted(&remote, g_cwd);
        sb_append_str(&remote, " 2>/dev/null; ");
    }
    sb_append_str(&remote, "bash -lc ");
    sb_append_posix_quoted(&remote, command);

    struct sbuf b = {0};
    sb_append_str(&b, ssh_program());
    sb_append_str(&b, " -T -p ");
    char port[16];
    snprintf(port, sizeof port, "%d", g_port > 0 ? g_port : 22);
    sb_append_str(&b, port);
    if (g_user[0]) {
        sb_append_str(&b, " -l ");
        sb_append_win_quoted(&b, g_user);
    }
    sb_append_str(&b, " ");
    sb_append_win_quoted(&b, g_host);
    sb_append_str(&b, " ");
    sb_append_win_quoted(&b, remote.data ? remote.data : "");
    free(remote.data);
    return b.data;
}

/* ------------------------------------------------------------ paths */

char *hax_ssh_expand_path(const char *path)
{
    if (!g_active || !path || !*path)
        return NULL;

    /* ~/... or ~ */
    if (path[0] == '~' && (path[1] == '/' || path[1] == '\0')) {
        if (!g_home[0])
            return NULL;
        const char *rest = path + 1;
        if (*rest == '/' && g_home[1] != '\0' && strcmp(g_home, "/") == 0)
            rest++; /* avoid //x at the root */
        size_t need = strlen(g_home) + strlen(rest) + 2;
        char *out = malloc(need);
        if (!out)
            return NULL;
        snprintf(out, need, "%s%s", g_home, rest);
        return out;
    }
    if (path[0] == '/') {
        char *out = malloc(strlen(path) + 1);
        if (out)
            strcpy(out, path);
        return out;
    }
    /* relative: resolve against the remote working directory */
    if (!g_cwd[0])
        return NULL;
    size_t need = strlen(g_cwd) + strlen(path) + 3;
    char *out = malloc(need);
    if (!out)
        return NULL;
    if (strcmp(g_cwd, "/") == 0) {
        snprintf(out, need, "/%s", path);
    } else {
        snprintf(out, need, "%s/%s", g_cwd, path);
    }
    return out;
}

/* ------------------------------------------------------------ remote file I/O */

int hax_ssh_read_file(const char *path, char **data, size_t *len, char **err)
{
    if (data)
        *data = NULL;
    if (len)
        *len = 0;
    if (err)
        *err = NULL;
    if (!g_active)
        return -1;
    if (!g_io.read_file || !g_io.free_buf) {
        if (err) {
            const char *msg = "remote file access is not available (no SSH host callbacks)";
            *err = malloc(strlen(msg) + 1);
            if (*err)
                strcpy(*err, msg);
        }
        return -1;
    }
    char *host_data = NULL;
    char *host_err = NULL;
    size_t host_len = 0;
    if (g_io.read_file(path, &host_data, &host_len, &host_err, g_io.user) != 0) {
        if (err && host_err) {
            *err = malloc(strlen(host_err) + 1);
            if (*err)
                strcpy(*err, host_err);
        }
        if (host_err)
            g_io.free_buf(host_err, g_io.user);
        if (host_data)
            g_io.free_buf(host_data, g_io.user);
        return -1;
    }
    if (host_err)
        g_io.free_buf(host_err, g_io.user);
    /* copy into this DLL's heap so the caller can free() it uniformly */
    char *copy = malloc(host_len + 1);
    if (!copy) {
        if (host_data)
            g_io.free_buf(host_data, g_io.user);
        if (err) {
            const char *msg = "out of memory";
            *err = malloc(strlen(msg) + 1);
            if (*err)
                strcpy(*err, msg);
        }
        return -1;
    }
    if (host_data && host_len > 0)
        memcpy(copy, host_data, host_len);
    copy[host_len] = '\0';
    if (host_data)
        g_io.free_buf(host_data, g_io.user);
    if (data)
        *data = copy;
    else
        free(copy);
    if (len)
        *len = host_len;
    return 0;
}

int hax_ssh_write_file(const char *path, const char *data, size_t len, int *created, char **err)
{
    if (created)
        *created = 0;
    if (err)
        *err = NULL;
    if (!g_active)
        return -1;
    if (!g_io.write_file || !g_io.free_buf) {
        if (err) {
            const char *msg = "remote file access is not available (no SSH host callbacks)";
            *err = malloc(strlen(msg) + 1);
            if (*err)
                strcpy(*err, msg);
        }
        return -1;
    }
    char *host_err = NULL;
    int host_created = 0;
    if (g_io.write_file(path, data, len, &host_created, &host_err, g_io.user) != 0) {
        if (err && host_err) {
            *err = malloc(strlen(host_err) + 1);
            if (*err)
                strcpy(*err, host_err);
        }
        if (host_err)
            g_io.free_buf(host_err, g_io.user);
        return -1;
    }
    if (host_err)
        g_io.free_buf(host_err, g_io.user);
    if (created)
        *created = host_created;
    return 0;
}

/* ------------------------------------------------------------ temp staging (read tool) */

char *hax_ssh_stage_temp(const char *data, size_t len)
{
    char dir[MAX_PATH];
    dir[0] = '\0';
    if (GetTempPathA(sizeof dir, dir) == 0)
        return NULL;
    char path[MAX_PATH];
    if (GetTempFileNameA(dir, "hax", 0, path) == 0)
        return NULL;
    FILE *f = fopen(path, "wb");
    if (!f) {
        DeleteFileA(path);
        return NULL;
    }
    if (len > 0 && fwrite(data, 1, len, f) != len) {
        fclose(f);
        DeleteFileA(path);
        return NULL;
    }
    fclose(f);
    char *out = malloc(strlen(path) + 1);
    if (!out) {
        DeleteFileA(path);
        return NULL;
    }
    strcpy(out, path);
    return out;
}

void hax_ssh_unlink_temp(const char *path)
{
    if (path && *path)
        DeleteFileA(path);
}
