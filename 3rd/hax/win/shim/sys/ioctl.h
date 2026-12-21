/* sys/ioctl.h —— Windows 兼容层：hax 只用 ioctl(TIOCGWINSZ) 探测终端行列。 */
#ifndef HAX_WIN_SYS_IOCTL_H
#define HAX_WIN_SYS_IOCTL_H

#ifdef __cplusplus
extern "C" {
#endif

struct winsize {
    unsigned short ws_row;
    unsigned short ws_col;
    unsigned short ws_xpixel;
    unsigned short ws_ypixel;
};

#define TIOCGWINSZ 0x5413

int hax_win_ioctl(int fd, unsigned long request, ...);

#define ioctl hax_win_ioctl

#ifdef __cplusplus
}
#endif

#endif /* HAX_WIN_SYS_IOCTL_H */
