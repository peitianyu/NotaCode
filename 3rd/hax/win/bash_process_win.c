/* bash_process_win.c —— tools/bash_process.h 的 Windows 实现。
 *
 * 上游靠 fork/setsid/进程组/waitid 做的那些事，这里换成：
 *   - CreateProcessW（cmd.exe /d /s /c 或 PATH 里的 bash.exe -c）
 *   - stdout+stderr 合并到一条匿名管道，PeekNamedPipe + Sleep(10) 轮询
 *   - Job Object（KILL_ON_JOB_CLOSE）保证取消/超时时整棵进程树一起结束
 *   - 不做后台任务接管（task_registry_win.c 的 task_adopt 恒返回 NULL），所以 background
 *     退化为同步执行，永远走超时路径。
 */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include "buf.h"
#include "config.h"
#include "tool.h"
#include "xalloc.h"
#include "system/clock.h"
#include "terminal/interrupt.h"
#include "tools/bash_output.h"
#include "tools/bash_process.h"
#include "tools/bash_shell.h"
#include "tools/output_cap.h"
#include "system/wsl.h"
#include "system/ssh.h"

static wchar_t *wdup_utf8(const char *utf8)
{
    if (!utf8) return NULL;
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *out = xmalloc((size_t)n * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, n);
    return out;
}

static const char *base_name_of(const char *path)
{
    const char *slash = strrchr(path, '\\');
    const char *fwd = strrchr(path, '/');
    if (fwd > slash) slash = fwd;
    return slash ? slash + 1 : path;
}

/* 拼出 shell 命令行：bash.exe 用 `-c cmd`，cmd.exe 用 `/d /s /c "chcp 65001>nul & cmd"`。
 * 先切到 UTF-8 代码页，避免中文 Windows 上 cmd 内置命令的输出是 GBK 被 hax 当 UTF-8 读成乱码。 */
static char *build_shell_cmdline(const char *shell, const char *command)
{
    size_t cap = strlen(shell) + strlen(command) + 96;
    char *out = xmalloc(cap);
    const char *base = base_name_of(shell);
    if (_stricmp(base, "bash.exe") == 0 || _stricmp(base, "sh.exe") == 0) {
        snprintf(out, cap, "\"%s\" -c \"%s\"", shell, command);
    } else {
        snprintf(out, cap, "\"%s\" /d /s /c \"chcp 65001 >nul & %s\"", shell, command);
    }
    return out;
}

static const char *fallback_shell(void)
{
    const char *spec = getenv("ComSpec");
    return (spec && *spec) ? spec : "cmd.exe";
}

/* 把非 UTF-8 的输出转成 UTF-8：中文 Windows 上 cmd 内建命令（ver/系统错误等）会吐 OEM 代码页
 * 字节，hax 一侧一律按 UTF-8 处理。已经是合法 UTF-8 的只做拷贝。返回 malloc 的串。 */
static char *ensure_utf8(const char *data, int n, int *out_len)
{
    if (out_len) *out_len = n > 0 ? n : 0;
    if (!data || n <= 0) return NULL;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, n, NULL, 0) == 0) {
        UINT cp = GetOEMCP();
        if (cp == CP_UTF8) cp = GetACP();
        int wn = MultiByteToWideChar(cp, 0, data, n, NULL, 0);
        if (wn <= 0) {
            cp = GetACP();
            wn = MultiByteToWideChar(cp, 0, data, n, NULL, 0);
        }
        if (wn > 0) {
            wchar_t *w = malloc((size_t)(wn + 1) * sizeof(wchar_t));
            if (w) {
                MultiByteToWideChar(cp, 0, data, n, w, wn);
                int un = WideCharToMultiByte(CP_UTF8, 0, w, wn, NULL, 0, NULL, NULL);
                if (un > 0) {
                    char *out = malloc((size_t)un + 1);
                    if (out) {
                        WideCharToMultiByte(CP_UTF8, 0, w, wn, out, un, NULL, NULL);
                        out[un] = '\0';
                        free(w);
                        if (out_len) *out_len = un;
                        return out;
                    }
                }
                free(w);
            }
        }
    }
    char *copy = malloc((size_t)n + 1);
    if (!copy) return NULL;
    memcpy(copy, data, (size_t)n);
    copy[n] = '\0';
    return copy;
}

void bash_signal_process_tree(pid_t pid, int signal_number)
{
    (void)signal_number;
    HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, (DWORD)pid);
    if (process) {
        TerminateProcess(process, 1);
        CloseHandle(process);
    }
}

int bash_process_exit_seen(pid_t pid, int *exit_seen)
{
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!process) {
        *exit_seen = 1;
        return -1;
    }
    if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0) *exit_seen = 1;
    CloseHandle(process);
    return 0;
}

/* 致命信号清理登记表：Windows 上没有 fork 后的信号竞争，保留空实现即可。 */
void bash_shell_pgid_publish(pid_t pid)
{
    (void)pid;
}

void bash_shell_pgid_retract(pid_t pid)
{
    (void)pid;
}

void bash_shell_pgids_kill(void)
{
}

static void display_suffix(tool_display_fn display, void *display_data, size_t total_bytes,
                           int binary, int displayed_body, enum bash_stop_reason reason,
                           long timeout_ms, int wait_status)
{
    char *suffix = bash_output_format_suffix(total_bytes, binary, displayed_body, reason,
                                             timeout_ms, wait_status);
    if (binary && displayed_body) display("\n", 1, display_data);
    if (*suffix) display(suffix, strlen(suffix), display_data);
    free(suffix);
}

char *bash_run_command(const char *command, long timeout_ms, int background, const char *name,
                       struct tool_run_ctx *ctx)
{
    (void)background; /* 后台任务在 Windows 上退化成同步执行 */
    (void)name;
    tool_display_fn display = ctx ? ctx->display : NULL;
    void *display_data = ctx ? ctx->display_data : NULL;

    /* WSL / SSH 环境：命令交给 wsl.exe 或 ssh.exe 里的 bash 执行；否则退回本机 shell */
    char *cmdline_utf8 = wsl_env_bash_cmdline(command);
    if (!cmdline_utf8)
        cmdline_utf8 = ssh_env_bash_cmdline(command);
    if (!cmdline_utf8) {
        char *shell = bash_resolve_shell();
        if (!shell || !*shell) {
            free(shell);
            shell = xstrdup(fallback_shell());
        }
        cmdline_utf8 = build_shell_cmdline(shell, command);
        free(shell);
    }
    wchar_t *cmdline = wdup_utf8(cmdline_utf8);
    free(cmdline_utf8);
    if (!cmdline) return xstrdup("failed to build command line");

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;

    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        free(cmdline);
        return xstrdup("CreatePipe failed");
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = nul;
    si.hStdOutput = wr;
    si.hStdError = wr;

    wchar_t *mutable_cmd = _wcsdup(cmdline);
    free(cmdline);
    BOOL ok = CreateProcessW(NULL, mutable_cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si,
                             &pi);
    free(mutable_cmd);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        return xstrdup("failed to start shell process");
    }
    CloseHandle(pi.hThread);

    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
        memset(&limits, 0, sizeof limits);
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
        AssignProcessToJobObject(job, pi.hProcess);
    }

    long started_ms = monotonic_ms();
    long deadline = (timeout_ms > 0 && timeout_ms <= LONG_MAX - started_ms) ? started_ms + timeout_ms
                                                                            : 0;
    enum bash_stop_reason stop_reason = BASH_STOP_NONE;
    int binary = 0;
    int displayed_body = 0;
    int wait_status = 0;
    struct bash_output *output = bash_output_create((size_t)output_cap_bytes());
    char chunk[4096];

    for (;;) {
        DWORD available = 0;
        if (PeekNamedPipe(rd, NULL, 0, NULL, &available, NULL) && available > 0) {
            DWORD want = available < sizeof chunk ? available : (DWORD)sizeof chunk;
            DWORD got = 0;
            if (ReadFile(rd, chunk, want, &got, NULL) && got > 0) {
                if (!binary && memchr(chunk, '\0', got)) binary = 1;
                if (display && !binary) {
                    int cn = 0;
                    char *u = ensure_utf8(chunk, (int)got, &cn);
                    if (u)
                        display(u, (size_t)cn, display_data);
                    else
                        display(chunk, got, display_data);
                    free(u);
                    displayed_body = 1;
                }
                bash_output_append(output, chunk, got);
                if (bash_output_size(output) >= (size_t)BASH_OUTPUT_DRAIN_LIMIT) {
                    stop_reason = BASH_STOP_TIMEOUT;
                    break;
                }
                continue;
            }
        }

        if (interrupt_abort_requested()) {
            stop_reason = BASH_STOP_INTERRUPT;
            break;
        }
        if (stop_reason == BASH_STOP_NONE && deadline > 0 && monotonic_ms() >= deadline) {
            stop_reason = BASH_STOP_TIMEOUT;
            break;
        }
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) {
            /* 进程已退出：再给管道一次机会读干净（Peek 上面已经做过一次，这里直接收尾） */
            break;
        }
        Sleep(10);
    }

    if (stop_reason != BASH_STOP_NONE && job)
        TerminateJobObject(job, 1);
    WaitForSingleObject(pi.hProcess, 5000);
    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    wait_status = (int)exit_code;

    CloseHandle(rd);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (job) CloseHandle(job);
    CloseHandle(pi.hProcess);

    if (display)
        display_suffix(display, display_data, bash_output_size(output), binary, displayed_body,
                       stop_reason, timeout_ms, wait_status);
    if (ctx && stop_reason == BASH_STOP_INTERRUPT) ctx->interrupted = 1;
    char *result = bash_output_finish(output, binary, stop_reason, timeout_ms, wait_status);
    bash_output_destroy(output);
    if (result) {
        int rn = 0;
        char *u = ensure_utf8(result, (int)strlen(result), &rn);
        if (u) {
            free(result);
            result = u;
        }
    }
    return result;
}
