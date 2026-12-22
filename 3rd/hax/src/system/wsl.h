/* SPDX-License-Identifier: MIT */
/* WSL 环境适配层（仅 Windows 有效；其它平台全部是惰性空实现）。
 * 宿主通过 hax_set_wsl_env() 打开；打开后工具按 WSL 语义工作：
 *   - bash 通过 wsl.exe 在发行版里执行
 *   - read / write / edit 把 /mnt/<drive>/...、~/... 等 POSIX 路径映射到 Windows 文件系统
 *   - 系统提示里展示 WSL 的工作目录、$HOME 与 shell */
#ifndef HAX_SYSTEM_WSL_H
#define HAX_SYSTEM_WSL_H

/* 是否处于 WSL 模式。 */
int wsl_env_active(void);
/* 工作目录的 POSIX 路径（如 /mnt/d/work/notepad），未知时 NULL。 */
const char *wsl_env_cwd(void);
/* WSL 发行版里 $HOME（按需查询），未知时 NULL。 */
const char *wsl_env_home(void);
/* WSL 发行版名，未知时 NULL。 */
const char *wsl_env_distro(void);
/* 系统提示里展示的 shell 描述，如 "bash via wsl.exe -d Ubuntu"（malloc）。 */
char *wsl_env_shell_label(void);

/* POSIX 路径 -> 本机文件 I/O 路径（malloc）。不适用（非 WSL、相对路径、
 * 已是本机路径）返回 NULL，调用方原样使用。 */
char *wsl_path_to_local(const char *path);
/* 本机路径 -> WSL 路径（malloc）。不能换算返回 NULL。 */
char *wsl_path_from_local(const char *path);

/* WSL 模式下 bash 工具的完整命令行（malloc）；非 WSL 返回 NULL。 */
char *wsl_env_bash_cmdline(const char *command);

#endif /* HAX_SYSTEM_WSL_H */
