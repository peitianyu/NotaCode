/* poll.h —— Windows 兼容层：基于 WaitForSingleObject(Win32 HANDLE) 的最小 poll()。
 * 仅支持管道/文件句柄上的 POLLIN / POLLOUT（hax 只用这两种）。 */
#ifndef HAX_WIN_POLL_H
#define HAX_WIN_POLL_H

#ifndef _WIN32
#error "hax/win/shim/poll.h 只用于 Windows 构建"
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned long hax_nfds_t;

struct pollfd {
    int fd;
    short events;
    short revents;
};

#define POLLIN   0x0001
#define POLLOUT  0x0004
#define POLLERR  0x0008
#define POLLHUP  0x0010
#define POLLNVAL 0x0020

int hax_win_poll(struct pollfd *fds, unsigned long nfds, int timeout_ms);

#define poll hax_win_poll

#ifdef __cplusplus
}
#endif

#endif /* HAX_WIN_POLL_H */
