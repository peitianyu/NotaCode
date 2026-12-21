/* hax_win_compat.c —— hax_win_compat.h 里那些 POSIX 名字的 Windows 实现。
 * 注意：本文件自己不用 -include（不能包含 hax_win_compat.h 的宏），只实现真实符号。 */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#include <windows.h>

#include <ctype.h>
#include <direct.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <locale.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <wchar.h>

/* ---- 头里声明的接口（避免引入 hax_win_compat.h 的宏） ---- */
int hax_win_open(const char *path, int flags, ...);
FILE *hax_win_fopen(const char *path, const char *mode);
int hax_win_mkdir(const char *path, int mode);
int hax_win_access(const char *path, int mode);
int hax_win_flock(int fd, int operation);
int hax_win_fchmod(int fd, int mode);
int hax_win_fsync(int fd);
ssize_t hax_win_readlink(const char *path, char *buf, size_t bufsize);
int hax_win_mkstemp(char *template_name);
char *hax_win_mkdtemp(char *template_name);
ssize_t hax_win_pread(int fd, void *buf, size_t count, long long offset);
ssize_t hax_win_getline(char **lineptr, size_t *n, FILE *stream);
int hax_win_setenv(const char *name, const char *value, int overwrite);
char *hax_win_setlocale(int category, const char *locale);
int hax_win_sleep(unsigned seconds);
int hax_win_usleep(unsigned usec);
int hax_win_wcwidth(wint_t wc);
int hax_win_nanosleep(const struct timespec *req, struct timespec *rem);
long hax_win_getpid(void);
char *hax_win_realpath(const char *path, char *resolved);

/* shim 头里的接口 */
struct hax_pollfd_compat {
    int fd;
    short events;
    short revents;
};
int hax_win_poll(struct hax_pollfd_compat *fds, unsigned long nfds, int timeout_ms);
int hax_win_fnmatch(const char *pattern, const char *string, int flags);
const char *hax_win_nl_langinfo(int item);
int hax_win_uname(void *name);
int hax_win_ioctl(int fd, unsigned long request, ...);

/* ------------------------------------------------------------ 文件 */

int hax_win_open(const char *path, int flags, ...)
{
    int mode = 0;
    if (flags & _O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    return _open(path, flags | _O_BINARY, mode);
}

FILE *hax_win_fopen(const char *path, const char *mode)
{
    char binary_mode[16];
    size_t i = 0;
    for (const char *p = mode; p && *p && i + 2 < sizeof binary_mode; p++) binary_mode[i++] = *p;
    if (i == 0) return NULL;
    bool has_b = strchr(mode, 'b') != NULL;
    if (!has_b && i + 1 < sizeof binary_mode) binary_mode[i++] = 'b';
    binary_mode[i] = '\0';
    return fopen(path, binary_mode);
}

int hax_win_mkdir(const char *path, int mode)
{
    (void)mode;
    if (_mkdir(path) == 0) return 0;
    if (errno == EEXIST) {
        struct _stat st;
        if (_stat(path, &st) == 0)
            errno = (st.st_mode & _S_IFDIR) ? EEXIST : ENOTDIR;
        else
            errno = EEXIST;
    }
    return -1;
}

int hax_win_access(const char *path, int mode)
{
    (void)mode;
    return _access(path, 0) == 0 ? 0 : -1;
}

int hax_win_flock(int fd, int operation)
{
    (void)fd;
    (void)operation;
    return 0; /* Windows 上没有 flock 对等物；单进程内用，失败关闭语义在 hax 里已经容错 */
}

int hax_win_fchmod(int fd, int mode)
{
    (void)fd;
    (void)mode;
    return 0;
}

int hax_win_fsync(int fd)
{
    return _commit(fd);
}

ssize_t hax_win_readlink(const char *path, char *buf, size_t bufsize)
{
    (void)path;
    (void)buf;
    (void)bufsize;
    errno = EINVAL;
    return -1;
}

static unsigned compat_seed_state = 0x9e3779b9u;

static unsigned compat_next_rand(void)
{
    unsigned x = compat_seed_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    compat_seed_state = x;
    return x;
}

int hax_win_mkstemp(char *template_name)
{
    size_t len = strlen(template_name);
    if (len < 6 || strcmp(template_name + len - 6, "XXXXXX") != 0) {
        errno = EINVAL;
        return -1;
    }
    if (compat_seed_state == 0x9e3779b9u)
        compat_seed_state ^= (unsigned)GetTickCount() ^ ((unsigned)GetCurrentProcessId() << 16) ^
                             (unsigned)time(NULL);

    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    for (int attempt = 0; attempt < 200; attempt++) {
        char suffix[7];
        unsigned r = compat_next_rand();
        for (int k = 0; k < 6; k++) {
            suffix[k] = alphabet[(r >> (k * 5)) % 36];
        }
        suffix[6] = '\0';
        memcpy(template_name + len - 6, suffix, 6);
        int fd = _open(template_name, _O_CREAT | _O_EXCL | _O_RDWR | _O_BINARY, _S_IREAD | _S_IWRITE);
        if (fd >= 0) return fd;
        if (errno != EEXIST) return -1;
    }
    errno = EEXIST;
    return -1;
}

char *hax_win_mkdtemp(char *template_name)
{
    size_t len = strlen(template_name);
    if (len < 6 || strcmp(template_name + len - 6, "XXXXXX") != 0) {
        errno = EINVAL;
        return NULL;
    }
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    for (int attempt = 0; attempt < 200; attempt++) {
        char suffix[7];
        unsigned r = compat_next_rand();
        for (int k = 0; k < 6; k++) suffix[k] = alphabet[(r >> (k * 5)) % 36];
        suffix[6] = '\0';
        memcpy(template_name + len - 6, suffix, 6);
        if (_mkdir(template_name) == 0) return template_name;
        if (errno != EEXIST) return NULL;
    }
    errno = EEXIST;
    return NULL;
}

ssize_t hax_win_pread(int fd, void *buf, size_t count, long long offset)
{
    long long saved = _lseeki64(fd, 0, SEEK_CUR);
    if (saved < 0) return -1;
    if (_lseeki64(fd, offset, SEEK_SET) < 0) return -1;
    ssize_t got = _read(fd, buf, count > 0x7fffffffu ? 0x7fffffffu : (unsigned)count);
    int saved_errno = errno;
    _lseeki64(fd, saved, SEEK_SET);
    errno = saved_errno;
    return got;
}

ssize_t hax_win_getline(char **lineptr, size_t *n, FILE *stream)
{
    if (!lineptr || !n || !stream) {
        errno = EINVAL;
        return -1;
    }
    if (!*lineptr || *n == 0) {
        size_t cap = 128;
        char *buf = malloc(cap);
        if (!buf) return -1;
        *lineptr = buf;
        *n = cap;
    }
    size_t len = 0;
    for (;;) {
        int ch = fgetc(stream);
        if (ch == EOF) {
            if (len == 0) return -1;
            break;
        }
        if (len + 2 > *n) {
            size_t cap = (*n) * 2;
            char *grown = realloc(*lineptr, cap);
            if (!grown) return -1;
            *lineptr = grown;
            *n = cap;
        }
        (*lineptr)[len++] = (char)ch;
        if (ch == '\n') break;
    }
    (*lineptr)[len] = '\0';
    return (ssize_t)len;
}

/* ------------------------------------------------------------ 环境 / locale */

int hax_win_setenv(const char *name, const char *value, int overwrite)
{
    (void)overwrite;
    if (!name) return -1;
    return _putenv_s(name, value ? value : "");
}

char *hax_win_setlocale(int category, const char *locale)
{
    if (!locale) return setlocale(category, NULL);
    if (*locale == '\0') {
        char *r = setlocale(category, ".UTF8");
        if (r) return r;
        return setlocale(category, "C");
    }
    /* 上游会在 glibc/BSD 上试 C.UTF-8 / C.utf8 / UTF-8 / en_US.UTF-8；Windows CRT 认 .UTF8 */
    if (strcmp(locale, "C.UTF-8") == 0 || strcmp(locale, "C.utf8") == 0 ||
        strcmp(locale, "UTF-8") == 0 || strstr(locale, ".UTF-8") || strstr(locale, ".utf8"))
        return setlocale(category, ".UTF8");
    return setlocale(category, locale);
}

const char *hax_win_nl_langinfo(int item)
{
    (void)item;
    return "UTF-8";
}

/* ------------------------------------------------------------ 时间 / 杂项 */

int hax_win_sleep(unsigned seconds)
{
    Sleep(seconds * 1000u);
    return 0;
}

int hax_win_usleep(unsigned usec)
{
    Sleep(usec / 1000u);
    return 0;
}

int hax_win_nanosleep(const struct timespec *req, struct timespec *rem)
{
    (void)rem;
    if (!req) return -1;
    long long ms = (long long)req->tv_sec * 1000 + req->tv_nsec / 1000000;
    if (ms > 0) Sleep((DWORD)ms);
    return 0;
}

struct tm *hax_win_gmtime_r(const time_t *timer, struct tm *out)
{
    if (!timer || !out) return NULL;
#ifdef _USE_32BIT_TIME_T
    return _gmtime32_s(out, timer) == 0 ? out : NULL;
#else
    return _gmtime64_s(out, timer) == 0 ? out : NULL;
#endif
}

int hax_win_futimens(int fd, const struct timespec times[2])
{
    (void)fd;
    (void)times;
    return 0; /* 只能 best-effort：session_touch 只拿它刷新 mtime，失败也容忍 */
}

int hax_win_rename(const char *from, const char *to)
{
    if (!from || !to) {
        errno = EINVAL;
        return -1;
    }
    if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) return 0;
    /* 映射常见 Win32 错误到 errno，让上层报错可读 */
    DWORD err = GetLastError();
    switch (err) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND: errno = ENOENT; break;
    case ERROR_ACCESS_DENIED: errno = EACCES; break;
    case ERROR_SHARING_VIOLATION: errno = EACCES; break;
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS: errno = EEXIST; break;
    default: errno = EIO; break;
    }
    return -1;
}

char *hax_win_realpath(const char *path, char *resolved)
{
    char *out = resolved;
    if (!out) {
        out = malloc(_MAX_PATH);
        if (!out) return NULL;
    }
    if (!_fullpath(out, path, _MAX_PATH)) {
        if (!resolved) free(out);
        return NULL;
    }
    return out;
}

/* ------------------------------------------------------------ 字符宽度 */

int hax_win_wcwidth(wint_t wc)
{
    if (wc == 0) return 0;
    if (wc < 32 || (wc >= 0x7f && wc < 0xa0)) return -1;
    if ((wc >= 0x0300 && wc <= 0x036f) || (wc >= 0x200b && wc <= 0x200f) || wc == 0xfeff) return 0;
    if ((wc >= 0x1100 && wc <= 0x115f) || (wc >= 0x2e80 && wc <= 0xa4cf) ||
        (wc >= 0xac00 && wc <= 0xd7a3) || (wc >= 0xf900 && wc <= 0xfaff) ||
        (wc >= 0xfe30 && wc <= 0xfe6f) || (wc >= 0xff00 && wc <= 0xff60) ||
        (wc >= 0xffe0 && wc <= 0xffe6) || (wc >= 0x1f300 && wc <= 0x1faff) ||
        (wc >= 0x20000 && wc <= 0x3fffd))
        return 2;
    return 1;
}

/* ------------------------------------------------------------ poll */

int hax_win_poll(struct hax_pollfd_compat *fds, unsigned long nfds, int timeout_ms)
{
    enum { MAX_FDS = 64 };
    HANDLE handles[MAX_FDS];
    unsigned long index_of[MAX_FDS];
    unsigned long nh = 0;
    int ready = 0;
    if (nfds > MAX_FDS) {
        errno = EINVAL;
        return -1;
    }
    for (unsigned long i = 0; i < nfds; i++) {
        fds[i].revents = 0;
        if (fds[i].fd < 0) continue;
        intptr_t os_handle = _get_osfhandle(fds[i].fd);
        if (os_handle == -1) {
            fds[i].revents = 0x0020; /* POLLNVAL */
            ready++;
            continue;
        }
        if (fds[i].events & 0x0004) { /* POLLOUT：管道几乎总是可写，乐观报告 */
            fds[i].revents |= 0x0004;
            ready++;
        }
        if (fds[i].events & 0x0001) { /* POLLIN */
            handles[nh] = (HANDLE)os_handle;
            index_of[nh] = i;
            nh++;
        }
    }
    if (ready > 0) return ready;
    if (nh == 0) {
        if (timeout_ms > 0) Sleep((DWORD)timeout_ms);
        return 0;
    }
    DWORD wait = timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms;
    DWORD result = WaitForMultipleObjects(nh, handles, FALSE, wait);
    if (result == WAIT_TIMEOUT) return 0;
    if (result == WAIT_FAILED) {
        errno = EINVAL;
        return -1;
    }
    if (result >= WAIT_OBJECT_0 && result < WAIT_OBJECT_0 + nh) {
        unsigned long slot = result - WAIT_OBJECT_0;
        fds[index_of[slot]].revents |= 0x0001;
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------ uname / ioctl */

struct hax_utsname_compat {
    char sysname[65];
    char nodename[257];
    char release[65];
    char version[257];
    char machine[65];
};

typedef struct hax_os_version_info_w {
    ULONG dwOSVersionInfoSize;
    ULONG dwMajorVersion;
    ULONG dwMinorVersion;
    ULONG dwBuildNumber;
    ULONG dwPlatformId;
    WCHAR szCSDVersion[128];
} hax_os_version_info_w;

int hax_win_uname(void *out)
{
    struct hax_utsname_compat *u = out;
    DWORD dwMajor = 10, dwMinor = 0, dwBuild = 0;
    memset(u, 0, sizeof *u);
    strcpy(u->sysname, "Windows_NT");
    DWORD size = sizeof u->nodename;
    if (GetComputerNameA(u->nodename, &size) == 0) strcpy(u->nodename, "windows");
    /* GetVersionEx 在 manifest 下会撒谎，用 RtlGetVersion 取真实版本 */
    typedef LONG(WINAPI * rtl_get_version_fn)(hax_os_version_info_w *);
    rtl_get_version_fn get_version =
        (rtl_get_version_fn)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetVersion");
    hax_os_version_info_w info;
    memset(&info, 0, sizeof info);
    info.dwOSVersionInfoSize = sizeof info;
    if (get_version && get_version(&info) == 0) {
        dwMajor = info.dwMajorVersion;
        dwMinor = info.dwMinorVersion;
        dwBuild = info.dwBuildNumber;
    }
    snprintf(u->release, sizeof u->release, "%lu.%lu.%lu", (unsigned long)dwMajor,
             (unsigned long)dwMinor, (unsigned long)dwBuild);
    strcpy(u->version, u->release);
    SYSTEM_INFO sysinfo;
    GetNativeSystemInfo(&sysinfo);
    const char *arch = "x64";
    switch (sysinfo.wProcessorArchitecture) {
    case PROCESSOR_ARCHITECTURE_AMD64: arch = "x86_64"; break;
    case PROCESSOR_ARCHITECTURE_INTEL: arch = "x86"; break;
    case PROCESSOR_ARCHITECTURE_ARM64: arch = "aarch64"; break;
    default: break;
    }
    snprintf(u->machine, sizeof u->machine, "%s", arch);
    return 0;
}

/* sys/utsname.h 里声明的是 uname() 本身 */
int uname(void *name)
{
    return hax_win_uname(name);
}

int hax_win_ioctl(int fd, unsigned long request, ...)
{
    (void)request;
    va_list ap;
    va_start(ap, request);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if (!arg) return -1;
    struct {
        unsigned short ws_row, ws_col, ws_xpixel, ws_ypixel;
    } *ws = arg;
    ws->ws_row = 25;
    ws->ws_col = 80;
    ws->ws_xpixel = 0;
    ws->ws_ypixel = 0;
    HANDLE handle = (HANDLE)_get_osfhandle(fd);
    if (handle == INVALID_HANDLE_VALUE) handle = GetStdHandle(STD_OUTPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (handle && GetConsoleScreenBufferInfo(handle, &info)) {
        ws->ws_col = (unsigned short)(info.srWindow.Right - info.srWindow.Left + 1);
        ws->ws_row = (unsigned short)(info.srWindow.Bottom - info.srWindow.Top + 1);
    } else {
        const char *cols = getenv("COLUMNS");
        if (cols && atoi(cols) > 0) ws->ws_col = (unsigned short)atoi(cols);
    }
    return 0;
}

/* ------------------------------------------------------------ fnmatch */

static int fnmatch_impl(const char *pat, const char *str, int flags)
{
    int casefold = (flags & (1 << 4)) != 0;
    while (*pat) {
        if (*pat == '*') {
            while (*pat == '*') pat++;
            if (!*pat) return 0;
            for (; *str; str++) {
                if (fnmatch_impl(pat, str, flags) == 0) return 0;
            }
            return fnmatch_impl(pat, str, flags);
        }
        if (!*str) return 1;
        if (*pat == '?') {
            pat++;
            str++;
            continue;
        }
        if (*pat == '[') {
            const char *p = pat + 1;
            int negate = 0, matched = 0;
            if (*p == '!' || *p == '^') {
                negate = 1;
                p++;
            }
            char c = *str;
            if (casefold) c = (char)tolower((unsigned char)c);
            while (*p && *p != ']') {
                char lo = *p++;
                if (casefold) lo = (char)tolower((unsigned char)lo);
                if (*p == '-' && p[1] && p[1] != ']') {
                    char hi = p[1];
                    p += 2;
                    if (casefold) hi = (char)tolower((unsigned char)hi);
                    if (c >= lo && c <= hi) matched = 1;
                } else if (c == lo) {
                    matched = 1;
                }
            }
            if (*p == ']') p++;
            if (matched == negate) return 1;
            pat = p;
            str++;
            continue;
        }
        if (*pat == '\\' && pat[1]) pat++;
        char pc = *pat, sc = *str;
        if (casefold) {
            pc = (char)tolower((unsigned char)pc);
            sc = (char)tolower((unsigned char)sc);
        }
        if (pc != sc) return 1;
        pat++;
        str++;
    }
    return *str ? 1 : 0;
}

int hax_win_fnmatch(const char *pattern, const char *string, int flags)
{
    return fnmatch_impl(pattern, string, flags);
}
