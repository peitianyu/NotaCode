/* ssh_win.h —— Windows 下 SSH 环境适配（给 hax 宿主 / 工具层用）。
 *
 * 当 NotaCode 的工作区是 SSH 环境时，agent 的工具也在远端主机上工作：
 *   - bash 工具：`ssh.exe -T -p <port> -l <user> <host> "cd '<cwd>'; bash -lc '<command>'"`
 *     （ssh.exe 的密码认证复用宿主设好的 SSH_ASKPASS 环境，本层不接触密码）
 *   - read / write / edit：经宿主注册的回调读写远端文件（复用宿主已建立的会话）
 *   - 系统提示（agent_env.c）：显示远端工作目录、$HOME 与 shell
 * 由宿主（hax_host.c）在启动 agent 前调用 hax_ssh_configure() 开启或关闭。
 * 全部字符串为 UTF-8。 */
#ifndef HAX_SSH_WIN_H
#define HAX_SSH_WIN_H

#include <stddef.h>

#include "hax_api.h" /* hax_ssh_io */

#ifdef __cplusplus
extern "C" {
#endif

/* host 为空则关闭 SSH 模式（恢复本机行为）；cwd / home 可为空 */
void hax_ssh_configure(const char *user, const char *host, int port, const char *cwd,
                       const char *home);
void hax_ssh_set_io(const hax_ssh_io *io);

int hax_ssh_active(void);
const char *hax_ssh_user(void);
const char *hax_ssh_host(void);
int hax_ssh_port(void);
const char *hax_ssh_cwd(void);
const char *hax_ssh_home(void);

/* 会话/工作区键（malloc）："ssh://[user@]host[:port]/remote/cwd"，与宿主工作区 URI 一致。
 * 会话历史按这个键分目录，远端工作区不会和本地当前目录共用同一批会话。未启用返回 NULL。 */
char *hax_ssh_session_cwd(void);

/* 系统提示里展示的 shell 描述，如 "bash via ssh tt@100.85.88.60"（malloc）。 */
char *hax_ssh_shell_label(void);
/* bash 工具在 SSH 模式下的完整命令行（malloc）；未启用返回 NULL。 */
char *hax_ssh_bash_cmdline(const char *command);

/* 远端路径展开：~/x -> $HOME/x，相对路径 -> cwd/相对路径，绝对路径原样。
 * 无法展开（home / cwd 未知）返回 NULL。返回 malloc 的字符串。 */
char *hax_ssh_expand_path(const char *path);
/* 经宿主回调读取远端文件（返回的 *data / *err 用 free() 释放）。0 成功，-1 失败。 */
int hax_ssh_read_file(const char *path, char **data, size_t *len, char **err);
/* 经宿主回调写入远端文件（*err 用 free() 释放）。0 成功，-1 失败。 */
int hax_ssh_write_file(const char *path, const char *data, size_t len, int *created, char **err);

/* 把下载的内容落到临时文件（给 read 工具复用现有的本地读取逻辑）。返回 malloc 的路径或 NULL。 */
char *hax_ssh_stage_temp(const char *data, size_t len);
void hax_ssh_unlink_temp(const char *path);

#ifdef __cplusplus
}
#endif

#endif /* HAX_SSH_WIN_H */
