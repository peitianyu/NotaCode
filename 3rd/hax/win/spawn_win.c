/* spawn_win.c —— system/spawn.h 的 Windows 实现（CreateProcessW + 匿名管道）。
 * 替代 POSIX 版 spawn.c（fork/execv/poll/waitpid）。语义尽量贴近上游：
 *   - 退出码直接当作 wait status 返回（sys/wait.h shim 按「直接是退出码」解释）
 *   - shell 命令走 %ComSpec% /d /s /c
 *   - 仍提供 spawn_pipe_* 给需要流式读写的调用方（git/browser 等只用 wait/capture/detached）。 */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#include <windows.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "buf.h"
#include "system/clock.h"
#include "system/spawn.h"
#include "xalloc.h"

/* 本文件里不套 hax_win_compat.h 的 open/fopen 宏（Win32 API 直接操作句柄） */

/* ------------------------------------------------------------ UTF-8 → UTF-16 */

static wchar_t *wdup(const char *utf8)
{
    if (!utf8) return NULL;
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *out = xmalloc((size_t)n * sizeof(wchar_t));
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, n);
    return out;
}

/* ------------------------------------------------------------ 进程表 */

struct proc_slot {
    pid_t pid;
    HANDLE handle;
};

static struct proc_slot procs[128];
static SRWLOCK procs_lock = SRWLOCK_INIT;

static void proc_add(pid_t pid, HANDLE handle)
{
    AcquireSRWLockExclusive(&procs_lock);
    for (size_t i = 0; i < sizeof(procs) / sizeof(procs[0]); i++) {
        if (!procs[i].handle) {
            procs[i].pid = pid;
            procs[i].handle = handle;
            ReleaseSRWLockExclusive(&procs_lock);
            return;
        }
    }
    ReleaseSRWLockExclusive(&procs_lock);
    if (handle) CloseHandle(handle);
}

static HANDLE proc_take(pid_t pid)
{
    HANDLE found = NULL;
    AcquireSRWLockExclusive(&procs_lock);
    for (size_t i = 0; i < sizeof(procs) / sizeof(procs[0]); i++) {
        if (procs[i].handle && procs[i].pid == pid) {
            found = procs[i].handle;
            procs[i].handle = NULL;
            procs[i].pid = 0;
            break;
        }
    }
    ReleaseSRWLockExclusive(&procs_lock);
    return found;
}

static HANDLE proc_peek(pid_t pid)
{
    HANDLE found = NULL;
    AcquireSRWLockShared(&procs_lock);
    for (size_t i = 0; i < sizeof(procs) / sizeof(procs[0]); i++) {
        if (procs[i].handle && procs[i].pid == pid) {
            found = procs[i].handle;
            break;
        }
    }
    ReleaseSRWLockShared(&procs_lock);
    return found;
}

/* ------------------------------------------------------------ 命令行拼装 */

struct cmdline_buf {
    char *data;
    size_t len, cap;
};

static void cmd_push(struct cmdline_buf *b, const char *text)
{
    size_t n = strlen(text);
    if (b->len + n + 1 > b->cap) {
        b->cap = (b->len + n + 64) * 2;
        b->data = xrealloc(b->data, b->cap);
    }
    memcpy(b->data + b->len, text, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void cmd_push_quoted(struct cmdline_buf *b, const char *arg)
{
    cmd_push(b, "\"");
    for (const char *p = arg; *p; p++) {
        if (*p == '"') cmd_push(b, "\\\"");
        else if (*p == '\\') cmd_push(b, "\\\\");
        else {
            char one[2] = {*p, 0};
            cmd_push(b, one);
        }
    }
    cmd_push(b, "\"");
}

static char *argv_to_cmdline(const char *const *argv)
{
    struct cmdline_buf b = {0};
    cmd_push(&b, "");
    for (size_t i = 0; argv[i]; i++) {
        if (i) cmd_push(&b, " ");
        cmd_push_quoted(&b, argv[i]);
    }
    return b.data;
}

static const char *comspec(void)
{
    const char *spec = getenv("ComSpec");
    return (spec && *spec) ? spec : "cmd.exe";
}

static char *shell_cmdline(const char *shell_cmd)
{
    struct cmdline_buf b = {0};
    cmd_push(&b, "\"");
    cmd_push(&b, comspec());
    cmd_push(&b, "\" /d /s /c \"");
    cmd_push(&b, shell_cmd);
    cmd_push(&b, "\"");
    return b.data;
}

/* ------------------------------------------------------------ 创建进程 */

struct win_child {
    HANDLE process;
    DWORD pid;
};

static int create_child(const wchar_t *cmdline, HANDLE stdin_handle, HANDLE stdout_handle,
                        HANDLE stderr_handle, DWORD flags, struct win_child *out)
{
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    if (stdin_handle || stdout_handle || stderr_handle) {
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        si.hStdInput = stdin_handle ? stdin_handle : GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = stdout_handle ? stdout_handle : GetStdHandle(STD_OUTPUT_HANDLE);
        si.hStdError = stderr_handle ? stderr_handle : GetStdHandle(STD_ERROR_HANDLE);
    }
    wchar_t *mutable_cmd = _wcsdup(cmdline);
    BOOL ok = CreateProcessW(NULL, mutable_cmd, NULL, NULL, TRUE, flags, NULL, NULL, &si, &pi);
    free(mutable_cmd);
    if (!ok) {
        errno = EINVAL;
        return -1;
    }
    out->process = pi.hProcess;
    out->pid = pi.dwProcessId;
    CloseHandle(pi.hThread);
    return 0;
}

/* ------------------------------------------------------------ spawn.h 接口 */

void spawn_parent_ignore_signals(struct spawn_signal_state *state)
{
    if (state) memset(state, 0, sizeof *state);
}

void spawn_parent_restore_signals(const struct spawn_signal_state *state)
{
    (void)state;
}

void spawn_child_reset_signals(void)
{
}

void spawn_child_redirect_stdio_to_null(void)
{
}

void spawn_child_die_with_parent(pid_t parent_pid, int signal_number)
{
    (void)parent_pid;
    (void)signal_number;
}

pid_t spawn_fork(void)
{
    errno = ENOSYS;
    return -1;
}

char *spawn_shell_cmd_force_utf8(char *shell_cmd)
{
    return shell_cmd;
}

int spawn_wait_child(pid_t pid)
{
    HANDLE h = proc_take(pid);
    if (!h) {
        errno = ECHILD;
        return -1;
    }
    WaitForSingleObject(h, INFINITE);
    DWORD code = 0;
    if (!GetExitCodeProcess(h, &code)) {
        CloseHandle(h);
        return -1;
    }
    CloseHandle(h);
    return (int)code;
}

int spawn_wait_child_timeout(pid_t pid, int timeout_ms)
{
    HANDLE h = proc_peek(pid);
    if (!h) {
        errno = ECHILD;
        return -1;
    }
    DWORD waited = WaitForSingleObject(h, timeout_ms > 0 ? (DWORD)timeout_ms : 0);
    if (waited != WAIT_OBJECT_0) TerminateProcess(h, 1);
    return spawn_wait_child(pid);
}

int spawn_reap_if_exited(pid_t pid)
{
    HANDLE h = proc_take(pid);
    if (!h) return 0;
    DWORD waited = WaitForSingleObject(h, 0);
    if (waited == WAIT_OBJECT_0) {
        CloseHandle(h);
        return 1;
    }
    proc_add(pid, h);
    return 0;
}

int spawn_shell_wait(const char *shell_cmd)
{
    if (!shell_cmd) {
        errno = EINVAL;
        return -1;
    }
    char *cmdline_utf8 = shell_cmdline(shell_cmd);
    wchar_t *cmdline = wdup(cmdline_utf8);
    free(cmdline_utf8);
    if (!cmdline) return -1;
    struct win_child child;
    if (create_child(cmdline, NULL, NULL, NULL, CREATE_NO_WINDOW, &child) != 0) {
        free(cmdline);
        return -1;
    }
    free(cmdline);
    proc_add((pid_t)child.pid, child.process);
    return spawn_wait_child((pid_t)child.pid);
}

int spawn_detached(const char *const *argv)
{
    if (!argv || !argv[0]) {
        errno = EINVAL;
        return -1;
    }
    char *cmdline_utf8 = argv_to_cmdline(argv);
    wchar_t *cmdline = wdup(cmdline_utf8);
    free(cmdline_utf8);
    if (!cmdline) return -1;
    struct win_child child;
    int rc = create_child(cmdline, NULL, NULL, NULL, CREATE_NO_WINDOW | DETACHED_PROCESS, &child);
    free(cmdline);
    if (rc != 0) return -1;
    CloseHandle(child.process);
    return 0;
}

char *spawn_capture_stdout(const char *const *argv, size_t max_bytes, int timeout_ms,
                           size_t *out_len)
{
    if (!argv || !argv[0] || !out_len || timeout_ms <= 0) {
        errno = EINVAL;
        return NULL;
    }
    char *cmdline_utf8 = argv_to_cmdline(argv);
    wchar_t *cmdline = wdup(cmdline_utf8);
    free(cmdline_utf8);
    if (!cmdline) return NULL;

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        free(cmdline);
        return NULL;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);

    struct win_child child;
    int rc = create_child(cmdline, nul, wr, nul, CREATE_NO_WINDOW, &child);
    CloseHandle(wr);
    free(cmdline);
    if (rc != 0) {
        CloseHandle(rd);
        if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        return NULL;
    }

    struct buf output;
    buf_init(&output);
    long deadline_ms = monotonic_ms() + timeout_ms;
    int failed = 0;
    char chunk[8192];
    for (;;) {
        DWORD available = 0;
        if (!PeekNamedPipe(rd, NULL, 0, NULL, &available, NULL)) break; /* 写端关闭 */
        if (available == 0) {
            if (WaitForSingleObject(child.process, 0) == WAIT_OBJECT_0) {
                if (!PeekNamedPipe(rd, NULL, 0, NULL, &available, NULL) || available == 0) break;
            } else {
                long remaining = deadline_ms - monotonic_ms();
                if (remaining <= 0) {
                    failed = 1;
                    break;
                }
                Sleep((DWORD)(remaining < 10 ? remaining : 10));
                continue;
            }
        }
        DWORD want = available < sizeof chunk ? available : (DWORD)sizeof chunk;
        DWORD got = 0;
        if (!ReadFile(rd, chunk, want, &got, NULL) || got == 0) break;
        if ((size_t)got > max_bytes - output.len) {
            failed = 1;
            break;
        }
        buf_append(&output, chunk, (size_t)got);
    }
    CloseHandle(rd);
    if (failed) TerminateProcess(child.process, 1);
    WaitForSingleObject(child.process, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(child.process, &code);
    CloseHandle(child.process);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);

    if (failed || (int)code != 0 || output.len == 0) {
        buf_free(&output);
        return NULL;
    }
    *out_len = output.len;
    return buf_steal(&output);
}

/* ------------------------------------------------------------ spawn_pipe_* */

static int spawn_pipe_open_mode(struct spawn_pipe *result, const char *shell_cmd, int for_read)
{
    if (!result || !shell_cmd) {
        if (result) memset(result, 0, sizeof *result);
        errno = EINVAL;
        return -1;
    }
    memset(result, 0, sizeof *result);

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;

    HANDLE child_handle = for_read ? wr : rd;
    HANDLE parent_handle = for_read ? rd : wr;
    SetHandleInformation(parent_handle, HANDLE_FLAG_INHERIT, 0);

    char *cmdline_utf8 = shell_cmdline(shell_cmd);
    wchar_t *cmdline = wdup(cmdline_utf8);
    free(cmdline_utf8);
    if (!cmdline) {
        CloseHandle(rd);
        CloseHandle(wr);
        return -1;
    }
    struct win_child child;
    int rc = for_read ? create_child(cmdline, NULL, child_handle, NULL, CREATE_NO_WINDOW, &child)
                      : create_child(cmdline, child_handle, NULL, NULL, CREATE_NO_WINDOW, &child);
    free(cmdline);
    CloseHandle(child_handle);
    if (rc != 0) {
        CloseHandle(parent_handle);
        return -1;
    }
    int fd = _open_osfhandle((intptr_t)parent_handle, for_read ? _O_RDONLY : _O_WRONLY);
    if (fd < 0) {
        CloseHandle(parent_handle);
        TerminateProcess(child.process, 1);
        CloseHandle(child.process);
        return -1;
    }
    FILE *stream = _fdopen(fd, for_read ? "rb" : "wb");
    if (!stream) {
        _close(fd);
        TerminateProcess(child.process, 1);
        CloseHandle(child.process);
        return -1;
    }
    proc_add((pid_t)child.pid, child.process);
    result->stream = stream;
    result->pid = (pid_t)child.pid;
    return 0;
}

int spawn_pipe_open_read(struct spawn_pipe *pipe, const char *shell_cmd)
{
    return spawn_pipe_open_mode(pipe, shell_cmd, 1);
}

int spawn_pipe_open_write(struct spawn_pipe *pipe, const char *shell_cmd)
{
    return spawn_pipe_open_mode(pipe, shell_cmd, 0);
}

int spawn_pipe_close(struct spawn_pipe *pipe)
{
    if (!pipe || !pipe->stream) return 0;
    fclose(pipe->stream);
    pipe->stream = NULL;
    int status = spawn_wait_child(pipe->pid);
    pipe->pid = 0;
    return status;
}
