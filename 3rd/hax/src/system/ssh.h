/* SPDX-License-Identifier: MIT */
/* SSH 环境适配层（仅 Windows 有效；其它平台全部是惰性空实现）。
 * 宿主通过 hax_set_ssh_env() 打开；打开后工具按 SSH 语义工作：
 *   - bash 通过 ssh.exe 在远端主机上执行
 *   - read / write / edit 经宿主回调读写远端文件
 *   - 系统提示里展示远端的 $HOME、工作目录与 shell */
#ifndef HAX_SYSTEM_SSH_H
#define HAX_SYSTEM_SSH_H

#include <stddef.h>

/* 是否处于 SSH 模式。 */
int ssh_env_active(void);
/* 远端登录用户 / 主机名 / 端口，未知时 NULL / 0。 */
const char *ssh_env_user(void);
const char *ssh_env_host(void);
int ssh_env_port(void);
/* 远端工作目录 / $HOME（POSIX 路径），未知时 NULL。 */
const char *ssh_env_cwd(void);
const char *ssh_env_home(void);
/* 会话/工作区键（malloc）："ssh://[user@]host[:port]/remote/cwd"；非 SSH 返回 NULL。
 * hax 的会话目录、历史列表、恢复上次会话都按它区分远端工作区和本地目录。 */
char *ssh_env_session_cwd(void);
/* 系统提示里展示的 shell 描述，如 "bash via ssh tt@host"（malloc）。 */
char *ssh_env_shell_label(void);
/* SSH 模式下 bash 工具的完整命令行（malloc）；非 SSH 返回 NULL。 */
char *ssh_env_bash_cmdline(const char *command);
/* 远端路径展开（~/...、相对路径 -> 绝对 POSIX 路径，malloc）；失败返回 NULL。 */
char *ssh_env_expand_path(const char *path);
/* 远端文件读写（返回的 data / err 用 free() 释放）。0 成功，-1 失败。 */
int ssh_env_read_file(const char *path, char **data, size_t *len, char **err);
int ssh_env_write_file(const char *path, const char *data, size_t len, int *created, char **err);
/* 把下载的内容落到临时文件，供 read 工具复用本地读取逻辑（malloc 的路径；不成返回 NULL）。 */
char *ssh_env_stage_temp(const char *data, size_t len);
void ssh_env_unlink_temp(const char *path);

#endif /* HAX_SYSTEM_SSH_H */
