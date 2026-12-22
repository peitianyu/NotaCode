/* wsl_win.h —— Windows 下 WSL 环境适配（给 hax 宿主 / 工具层用）。
 * 由宿主（hax_host.c）在启动 agent 前调用 hax_wsl_configure() 开启或关闭。
 * 全部字符串为 UTF-8；返回的 char* 由调用方 free()。 */
#ifndef HAX_WSL_WIN_H
#define HAX_WSL_WIN_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* distro 非空 = 开启 WSL 模式（wsl_cwd 为工作目录的 Linux 路径，可为空）；
 * distro 为 NULL / 空串 = 恢复 Windows 本机行为。 */
void hax_wsl_configure(const char *distro, const char *wsl_cwd);

int hax_wsl_active(void);
const char *hax_wsl_distro(void);
const char *hax_wsl_cwd(void);
/* WSL 里的 $HOME（按需查询并缓存；查不到返回 NULL）。 */
const char *hax_wsl_home(void);

/* POSIX 路径（/mnt/<drive>/...、/home/...、~/...）-> Windows 路径；
 * 已经可以原样使用的路径（相对路径、Windows 路径）返回 NULL。 */
char *hax_wsl_to_win_path(const char *path);
/* Windows 路径 -> WSL 路径（如 D:\work\x -> /mnt/d/work/x）；不能换算返回 NULL。 */
char *hax_wsl_from_win_path(const char *win_path);

/* 系统提示里展示的 shell 描述，如 "bash via wsl.exe -d Ubuntu"（malloc）。 */
char *hax_wsl_shell_label(void);
/* bash 工具在 WSL 模式下的完整命令行（malloc）；未启用 WSL 返回 NULL。 */
char *hax_wsl_bash_cmdline(const char *command);

#ifdef __cplusplus
}
#endif

#endif /* HAX_WSL_WIN_H */
