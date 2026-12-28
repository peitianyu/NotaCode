/* hax_win_compat.h —— hax 源码（POSIX 风格）在 Windows/mingw 下的兼容层入口。
 *
 * 用 gcc 的 -include 强制包含：hax 原文件一行不改即可通过编译，缺的 POSIX 名字在这里补上，
 * 具体实现放在 hax_win_compat.c。凡是语义无法照搬的（fork/exec/poll 驱动的进程管理），
 * 换成 src/3dr/hax/win/ 下的整文件 Windows 实现（spawn_win.c 等），原 POSIX 文件不进构建清单。
 */
#ifndef HAX_WIN_COMPAT_H
#define HAX_WIN_COMPAT_H

#ifdef _WIN32

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

/* 先把会用到的系统头全部包含掉（有 include guard，hax 源文件里再 include 就是空操作），
 * 否则下面的函数式宏会把系统头里的原型声明改坏（例如 `char *setlocale(int, const char *)`）。 */
#include <direct.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <locale.h>
#include <process.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <wchar.h>
#include <wctype.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 缺的常量 ---- */
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif
#ifndef O_SYNC
#define O_SYNC 0
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0
#endif
#ifndef EDQUOT
#define EDQUOT EIO
#endif
#ifndef ELOOP
#define ELOOP EINVAL
#endif
#ifndef ENOTSUP
#define ENOTSUP EINVAL
#endif
#ifndef SIGPIPE
#define SIGPIPE 13
#endif
#ifndef SIGQUIT
#define SIGQUIT 3
#endif
#ifndef SIGKILL
#define SIGKILL 9
#endif
#ifndef SIGTERM
#define SIGTERM 15
#endif
#ifndef S_ISLNK
#define S_ISLNK(m) 0
#endif
#ifndef S_ISREG
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#endif
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#endif
#ifndef X_OK
#define X_OK 1
#endif
#ifndef W_OK
#define W_OK 2
#endif
#ifndef R_OK
#define R_OK 4
#endif
#ifndef LOCK_SH
#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4
#define LOCK_UN 8
#endif

/* ---- 二进制强制：hax 的读写都按字节，Windows 文本模式会把 \n 换成 \r\n ---- */
int hax_win_open(const char *path, int flags, ...);
FILE *hax_win_fopen(const char *path, const char *mode);

/* ---- 缺失/语义不同的 POSIX 函数 ---- */
int hax_win_mkdir(const char *path, int mode);
int hax_win_access(const char *path, int mode);
int hax_win_stat(const char *path, struct stat *st);
int hax_win_unlink(const char *path);
char *hax_win_getcwd(char *buf, size_t size);
FILE *hax_win_freopen(const char *path, const char *mode, FILE *stream);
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
char *hax_win_realpath(const char *path, char *resolved);
struct tm *hax_win_gmtime_r(const time_t *timer, struct tm *out);
int hax_win_futimens(int fd, const struct timespec times[2]);
int hax_win_rename(const char *from, const char *to);

/* 函数式宏：不破坏同名的结构体字段/局部变量 */
#define open(path, flags, ...) hax_win_open((path), (flags), ##__VA_ARGS__)
#define fopen(path, mode)      hax_win_fopen((path), (mode))
#define mkdir(path, mode)      hax_win_mkdir((path), (mode))
#define access(path, mode)     hax_win_access((path), (mode))
#define stat(path, st)         hax_win_stat((path), (st))
#define unlink(path)           hax_win_unlink((path))
#define getcwd(buf, size)      hax_win_getcwd((buf), (size))
#define freopen(path, mode, stream) hax_win_freopen((path), (mode), (stream))
#define flock(fd, op)          hax_win_flock((fd), (op))
#define fchmod(fd, mode)       hax_win_fchmod((fd), (mode))
#define fsync(fd)              hax_win_fsync(fd)
#define readlink(p, b, n)      hax_win_readlink((p), (b), (n))
#define mkstemp(t)             hax_win_mkstemp(t)
#define mkdtemp(t)             hax_win_mkdtemp(t)
#define pread(fd, b, n, off)   hax_win_pread((fd), (b), (n), (long long)(off))
#define getline(l, n, s)       hax_win_getline((l), (n), (s))
#define setenv(n, v, o)        hax_win_setenv((n), (v), (o))
#define setlocale(c, l)        hax_win_setlocale((c), (l))
#define sleep(s)               hax_win_sleep(s)
#define usleep(u)              hax_win_usleep(u)
#define nanosleep(a, b)        hax_win_nanosleep((a), (b))
#define realpath(p, r)         hax_win_realpath((p), (r))
#define gmtime_r(t, out)       hax_win_gmtime_r((t), (out))
#define futimens(fd, times)    hax_win_futimens((fd), (times))
/* Windows 的 rename() 不能覆盖已存在的目标，POSIX 语义用 MoveFileEx 补上 */
#define rename(from, to)       hax_win_rename((from), (to))
#define wcwidth(wc)            hax_win_wcwidth(wc)
#define lstat(path, st)        stat((path), (st))
#define umask(m)               _umask(m)

#ifdef __cplusplus
}
#endif

#endif /* _WIN32 */
#endif /* HAX_WIN_COMPAT_H */
