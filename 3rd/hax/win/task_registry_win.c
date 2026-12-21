/* task_registry_win.c —— tools/task_registry.h 的 Windows 退化实现。
 *
 * 上游的后台任务依赖 fork 后的进程组、waitid 与 drainer 线程；MVP 阶段在 Windows 上不做后台
 * 任务：task_adopt 恒返回 NULL，bash_process_win 于是永远同步跑完（超时即杀）。其余入口给出
 * 空状态/可读的说明文本，保证模型侧工具调用（task_wait 等）不崩。 */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include "tool.h"
#include "xalloc.h"
#include "tools/task_registry.h"

char *task_name_error(const char *name)
{
    (void)name;
    return NULL;
}

const char *task_adopt(pid_t pid, int pipe_fd, const char *command, const char *name,
                       long started_ms, int spool_fd, char *spool_path, size_t spooled_bytes,
                       int binary, int pipe_eof)
{
    (void)pid;
    (void)pipe_fd;
    (void)command;
    (void)name;
    (void)started_ms;
    (void)spool_fd;
    (void)spool_path;
    (void)spooled_bytes;
    (void)binary;
    (void)pipe_eof;
    return NULL;
}

char *task_report_output(const char *id, char **marker_out)
{
    (void)id;
    if (marker_out) *marker_out = NULL;
    return NULL;
}

char *task_wait_stream(const char *id, long timeout_ms, int kill_on_timeout,
                       tool_display_fn display, void *display_data)
{
    (void)timeout_ms;
    (void)kill_on_timeout;
    (void)display;
    (void)display_data;
    return xasprintf("[task %s is not available: background tasks are disabled on this platform]\n",
                     id && *id ? id : "?");
}

size_t task_stop(const char *const *ids, size_t n_ids)
{
    (void)ids;
    (void)n_ids;
    return 0;
}

char *task_collect_notes(void)
{
    return NULL;
}

char *task_exit_note(void)
{
    return NULL;
}

size_t task_list(struct task_info **rows_out)
{
    if (rows_out) *rows_out = NULL;
    return 0;
}

size_t task_running_count(void)
{
    return 0;
}

void task_registry_shutdown(void)
{
}
