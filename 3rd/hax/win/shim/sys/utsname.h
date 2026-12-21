/* sys/utsname.h —— Windows 兼容层：uname() 由 hax_win_compat.c 实现（GetVersionExW/系统版本）。 */
#ifndef HAX_WIN_SYS_UTSNAME_H
#define HAX_WIN_SYS_UTSNAME_H

#ifdef __cplusplus
extern "C" {
#endif

struct utsname {
    char sysname[65];
    char nodename[257];
    char release[65];
    char version[257];
    char machine[65];
};

int hax_win_uname(struct utsname *name);
int uname(struct utsname *name);

#ifdef __cplusplus
}
#endif

#endif /* HAX_WIN_SYS_UTSNAME_H */
