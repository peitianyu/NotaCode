/* sys/wait.h —— Windows 兼容层：hax 只在等待状态上做 WIFEXITED/WEXITSTATUS 判断，
 * 我们的 Win32 进程封装直接把退出码当作 wait status 返回，所以这些宏按「直接是退出码」解释。 */
#ifndef HAX_WIN_SYS_WAIT_H
#define HAX_WIN_SYS_WAIT_H

#ifndef _WIN32
#error "hax/win/shim/sys/wait.h 只用于 Windows 构建"
#endif

#include <sys/types.h>

#ifndef WNOHANG
#define WNOHANG 1
#endif

#define WIFEXITED(s)   ((s) >= 0)
#define WEXITSTATUS(s) ((s) & 0xff)
#define WIFSIGNALED(s) (0)
#define WTERMSIG(s)    (0)

#endif /* HAX_WIN_SYS_WAIT_H */
