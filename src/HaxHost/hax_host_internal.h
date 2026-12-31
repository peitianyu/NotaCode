/* hax_host_internal.h —— hax_core.dll 内部各 .c 之间的约定（不含 Win32 类型）。 */
#ifndef HAX_EDIT_HAX_HOST_INTERNAL_H
#define HAX_EDIT_HAX_HOST_INTERNAL_H

#include <stddef.h>

#include "hax_api.h"

struct agent_loop_hooks;
struct provider;
struct agent_session;

/* 入队一条事件（text/text2 会被复制；text_len < 0 表示按 strlen 计算）并触发 notify。 */
void hax__emit(int kind, int sub, long long v1, long long v2, double d1, const char *text,
               int text_len, const char *text2, int text2_len);

/* 取消旗标（interrupt_abort_requested 的取值来源）。 */
int hax__cancel_requested(void);
void hax__clear_cancel(void);

/* 供 hax_hooks.c 使用的会话/提供方/诊断入口。 */
struct provider *hax__provider(void);
struct agent_session *hax__session(void);
void hax__note(const char *fmt, ...);
void hax__fail(const char *fmt, ...);

/* 工作线程里填好 agent_loop_hooks（实现见 hax_hooks.c）。 */
void hax__hooks_fill(struct agent_loop_hooks *hooks);
/* 释放 hooks 里分配的资源（compact 用的缓冲等）。 */
void hax__hooks_reset(void);

/* 供 hax_api.c / hax_hooks.c 使用的 host 内部入口。 */
int hax__start_worker(char *prompt);
int hax__request_models(void);
char *hax__take_input(void);
char *hax__dup_prompt(const char *prompt);
int hax__is_inited(void);
int hax__is_busy(void);
void hax__set_cancel(void);
void hax__set_notify(void (*fn)(void *), void *user);
int hax__poll_one(hax_event *out);
void hax__event_free(hax_event *ev);
const char *hax__provider_name(void);
const char *hax__model_name(void);
const char *hax__last_error_text(void);

/* 会话持久化（见 hax_api.h）。 */
int hax__has_previous_session(void);
int hax__resume_last(void);
int hax__session_new(void);
const char *hax__session_path(void);
int hax__session_count(void);
int hax__session_info(int index, char *title, int title_cap,
                      char *path, int path_cap, long long *mtime);
int hax__resume_session(const char *path);

#endif /* HAX_EDIT_HAX_HOST_INTERNAL_H */
