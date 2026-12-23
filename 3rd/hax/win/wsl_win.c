/* wsl_win.c —— Windows 下的 WSL 环境适配。
 *
 * 当 NotaCode 的终端环境切到 WSL 时，agent 的工具也按 WSL 语义运行：
 *   - bash 工具：`wsl.exe -d <distro> --cd <wsl_cwd> -- bash -lc <command>`
 *   - read / write / edit：模型给出的 POSIX 路径（/mnt/<drive>/...、/home/...、
 *     ~/...）换算成 Windows 路径再做文件 I/O；结果显示里保留原写法
 *   - 系统提示（agent_env.c）：显示 WSL 的工作目录、$HOME 与 shell
 * 本文件不套 hax_win_compat.h 的宏，直接用 Win32 / CRT。 */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#include <windows.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wsl_win.h"

#define HAX_WSL_PATH_CAP 4096

static int g_active;
static char g_distro[128];
static char g_wslcwd[HAX_WSL_PATH_CAP];

static void copy_str(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* ------------------------------------------------------------ 配置 */

void hax_wsl_configure(const char *distro, const char *wsl_cwd)
{
    if (!distro || !*distro) {
        g_active = 0;
        g_distro[0] = '\0';
        g_wslcwd[0] = '\0';
        return;
    }
    g_active = 1;
    copy_str(g_distro, sizeof g_distro, distro);
    if (wsl_cwd && wsl_cwd[0] == '/') {
        copy_str(g_wslcwd, sizeof g_wslcwd, wsl_cwd);
        /* 去掉多余的结尾斜杠（根目录除外） */
        size_t len = strlen(g_wslcwd);
        while (len > 1 && g_wslcwd[len - 1] == '/') g_wslcwd[--len] = '\0';
    } else {
        g_wslcwd[0] = '\0';
    }
}

int hax_wsl_active(void)
{
    return g_active;
}

const char *hax_wsl_distro(void)
{
    return g_active ? g_distro : NULL;
}

const char *hax_wsl_cwd(void)
{
    return (g_active && g_wslcwd[0]) ? g_wslcwd : NULL;
}

/* 不去启动 wsl.exe 探测 $HOME（可能卡住调用线程，尤其是 UI 线程）；
 * 所以 ~/... 无法换算，返回 NULL 让工具给出明确的路径提示。 */
const char *hax_wsl_home(void)
{
    return NULL;
}

/* ------------------------------------------------------------ 路径换算 */

char *hax_wsl_to_win_path(const char *path)
{
    if (!g_active || !path || !*path) return NULL;

    /* ~/... 无法在不启动 wsl.exe 的情况下换算成 Windows 路径（见 hax_wsl_home） */
    if (path[0] == '~' && (path[1] == '/' || path[1] == '\0')) return NULL;

    char *out = NULL;
    if (strncmp(path, "/mnt/", 5) == 0 && isalpha((unsigned char)path[5]) &&
        (path[6] == '/' || path[6] == '\0')) {
        /* /mnt/c/foo -> C:\foo */
        const char drive = (char)toupper((unsigned char)path[5]);
        const char *p = path + 6;
        while (*p == '/') p++;
        out = malloc(strlen(p) + 8);
        if (out) {
            size_t o = 0;
            out[o++] = drive;
            out[o++] = ':';
            out[o++] = '\\';
            for (; *p; p++) out[o++] = (*p == '/') ? '\\' : *p;
            out[o] = '\0';
        }
    } else if (path[0] == '/') {
        /* other absolute Linux path -> \\wsl.localhost\<distro>\... */
        if (!g_distro[0]) return NULL;
        size_t need = strlen(path) + strlen(g_distro) + 32;
        out = malloc(need);
        if (out) {
            snprintf(out, need, "\\\\wsl.localhost\\%s", g_distro);
            size_t o = strlen(out);
            out[o++] = '\\';
            for (const char *p = path + 1; *p; p++) out[o++] = (*p == '/') ? '\\' : *p;
            out[o] = '\0';
        }
    }
    /* 相对路径 / Windows 路径：调用方原样使用 */
    return out;
}

char *hax_wsl_from_win_path(const char *win_path)
{
    if (!g_active || !win_path || !*win_path) return NULL;

    /* D:\work\x -> /mnt/d/work/x */
    if (isalpha((unsigned char)win_path[0]) && win_path[1] == ':' &&
        (win_path[2] == '\\' || win_path[2] == '/')) {
        const char drive = (char)tolower((unsigned char)win_path[0]);
        const char *p = win_path + 2;
        while (*p == '\\' || *p == '/') p++;
        char *out = malloc(strlen(p) + 16);
        if (!out) return NULL;
        size_t o = 0;
        out[o++] = '/';
        out[o++] = 'm';
        out[o++] = 'n';
        out[o++] = 't';
        out[o++] = '/';
        out[o++] = drive;
        if (*p) {
            out[o++] = '/';
            for (; *p; p++) out[o++] = (*p == '\\') ? '/' : *p;
        }
        out[o] = '\0';
        return out;
    }

    /* \\wsl.localhost\<distro>\home\x -> /home/x (same for \\wsl$\...) */
    static const char PREFIX_LOCALHOST[] = "\\\\wsl.localhost\\";
    static const char PREFIX_DOLLAR[] = "\\\\wsl$\\";
    const char *rest = NULL;
    if (_strnicmp(win_path, PREFIX_LOCALHOST, sizeof PREFIX_LOCALHOST - 1) == 0)
        rest = win_path + sizeof PREFIX_LOCALHOST - 1;
    else if (_strnicmp(win_path, PREFIX_DOLLAR, sizeof PREFIX_DOLLAR - 1) == 0)
        rest = win_path + sizeof PREFIX_DOLLAR - 1;
    if (rest) {
        const char *slash = strchr(rest, '\\');
        if (!slash) return NULL;
        const char *p = slash + 1;
        char *out = malloc(strlen(p) + 2);
        if (!out) return NULL;
        size_t o = 0;
        out[o++] = '/';
        for (; *p; p++) out[o++] = (*p == '\\') ? '/' : *p;
        out[o] = '\0';
        return out;
    }
    return NULL;
}

/* ------------------------------------------------------------ shell */

char *hax_wsl_shell_label(void)
{
    if (!g_active || !g_distro[0]) return NULL;
    size_t need = strlen(g_distro) + 48;
    char *out = malloc(need);
    if (!out) return NULL;
    snprintf(out, need, "bash via wsl.exe -d %s", g_distro);
    return out;
}

struct sbuf {
    char *data;
    size_t len;
    size_t cap;
};

static void sb_append(struct sbuf *b, const char *s, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 128;
        while (cap < b->len + n + 1) cap *= 2;
        char *grown = realloc(b->data, cap);
        if (!grown) return;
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
static void sb_append_quoted(struct sbuf *b, const char *arg)
{
    sb_append_str(b, "\"");
    size_t backslashes = 0;
    for (const char *p = arg ? arg : ""; *p; p++) {
        if (*p == '\\') {
            backslashes++;
            continue;
        }
        if (*p == '"') {
            for (size_t i = 0; i < backslashes * 2 + 1; i++) sb_append_str(b, "\\");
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
    for (size_t i = 0; i < backslashes * 2; i++) sb_append_str(b, "\\");
    sb_append_str(b, "\"");
}

/* wsl.exe 会把带引号的简单分发名当成字面量（`wsl -d "u20"` 报 WSL_E_DISTRO_NOT_FOUND），
 * 所以只在名字里确实有空白或引号时才加引号。 */
static int distro_needs_quotes(const char *s)
{
    for (; *s; s++) {
        if (*s == ' ' || *s == '\t' || *s == '"') return 1;
    }
    return 0;
}

char *hax_wsl_bash_cmdline(const char *command)
{
    if (!g_active || !g_distro[0] || !command) return NULL;
    struct sbuf b = {0};
    sb_append_str(&b, "wsl.exe -d ");
    if (distro_needs_quotes(g_distro)) {
        sb_append_quoted(&b, g_distro);
    } else {
        sb_append_str(&b, g_distro);
    }
    if (g_wslcwd[0]) {
        sb_append_str(&b, " --cd ");
        sb_append_quoted(&b, g_wslcwd);
    }
    sb_append_str(&b, " -- bash -lc ");
    sb_append_quoted(&b, command);
    return b.data;
}
