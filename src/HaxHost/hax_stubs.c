/* hax_stubs.c —— 被裁剪掉的 terminal/ 模块的替身：
 *   terminal/interrupt.h  → 取消旗标（hax_cancel → interrupt_abort_requested）
 *   terminal/ui.h         → ui_error/ui_note 变成 HAX_EV_DIAG 事件 + diag 输出
 *   terminal/theme.h      → 纯文本界面，无 ANSI 样式
 */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hax_host_internal.h"

#include "diag.h"
#include "terminal/interrupt.h"
#include "terminal/theme.h"
#include "terminal/ui.h"

/* ------------------------------------------------------------ interrupt.h */

int interrupt_abort_requested(void)
{
    return hax__cancel_requested();
}

int interrupt_pause_requested(void)
{
    return 0;
}

void interrupt_clear_requests(void)
{
    hax__clear_cancel();
}

void interrupt_resolve_pending_escape(void)
{
}

void interrupt_init(void)
{
}

void interrupt_arm(void)
{
}

void interrupt_disarm(void)
{
}

void interrupt_install_fatal_signal_handlers(void)
{
}

void interrupt_set_fatal_signal_hook(void (*hook)(void))
{
    (void)hook;
}

void interrupt_set_stop_hooks(void (*stopping)(void), void (*resumed)(void))
{
    (void)stopping;
    (void)resumed;
}

void interrupt_install_request_signal_handlers(void)
{
}

/* ------------------------------------------------------------ ui.h */

void ui_error(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    hax__emit(HAX_EV_DIAG, 1, 0, 0, 0, buf, -1, NULL, 0);
    hax_err("%s", buf);
}

void ui_note(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    hax__emit(HAX_EV_DIAG, 0, 0, 0, 0, buf, -1, NULL, 0);
}

void ui_wrapped_rows(const char *text, int indent, int columns, const char *style_open)
{
    (void)indent;
    (void)columns;
    (void)style_open;
    if (text) hax__emit(HAX_EV_NOTE, 0, 0, 0, 0, text, -1, NULL, 0);
}

void ui_label_row(const char *label, const char *label_open, const char *text,
                  const char *text_open, int text_column, int columns)
{
    (void)label_open;
    (void)text_open;
    (void)text_column;
    (void)columns;
    char buf[1024];
    snprintf(buf, sizeof buf, "%s%s%s", label ? label : "", (label && text) ? " " : "",
             text ? text : "");
    hax__emit(HAX_EV_NOTE, 0, 0, 0, 0, buf, -1, NULL, 0);
}

/* ------------------------------------------------------------ theme.h */

const char *theme_open(enum theme_role role)
{
    (void)role;
    return "";
}

const char *theme_close(enum theme_role role)
{
    (void)role;
    return "";
}

int theme_set(const char *name)
{
    (void)name;
    return 0;
}

int theme_tint_set(const char *name)
{
    (void)name;
    return 0;
}

void theme_init(void)
{
}

void theme_tint_ignore_preset(void)
{
}

const char *theme_name(void)
{
    return "off";
}

const char *theme_tint_name(void)
{
    return "teal";
}

const char *theme_tint_open(const char *name)
{
    (void)name;
    return NULL;
}

/* ------------------------------------------------------------ terminal/escape、session_prune 的桩 */

/* escape_sequence_len()（terminal/escape.c 被裁掉）：width.c 用它跳过 ANSI 序列，这里视为无转义 */
size_t escape_sequence_len(const char *bytes, size_t len)
{
    (void)bytes;
    (void)len;
    return 0;
}

/* session_retention_cutoff()（session_prune.c 被裁掉）：保留全部历史 */
long long session_retention_cutoff(void)
{
    return 0;
}

/* ------------------------------------------------------------ 被裁掉的其它模块的桩 */

/* transcript.c（TUI 转录日志）——嵌入后不写转录文件 */
struct transcript_log;
struct item;
void transcript_log_append(struct transcript_log *log, const struct item *items, size_t n_items)
{
    (void)log;
    (void)items;
    (void)n_items;
}

/* busy.c（TUI 转圈 + Esc 监视）——嵌入后 UI 自己管，这里全为 no-op */
struct busy;
struct busy *busy_begin(const char *label)
{
    (void)label;
    return NULL;
}

int busy_tick(void *user)
{
    (void)user;
    return hax__cancel_requested();
}

int busy_end(struct busy *b)
{
    (void)b;
    return 0;
}

/* usage_render.c（/usage 报表）——嵌入版暂不提供 */
struct usage_window;
void usage_heading_print(const char *name, const char *const *details, size_t n_details)
{
    (void)name;
    (void)details;
    (void)n_details;
}

void usage_window_print(const struct usage_window *window)
{
    (void)window;
}

void usage_note_print(const char *text)
{
    (void)text;
}

void usage_value_print(const char *label, const char *fmt, ...)
{
    (void)label;
    (void)fmt;
}

/* codex_login.c（OAuth 登录）——嵌入版不做交互登录，借用的 CLI 凭据原样使用 */
struct codex_auth;
int codex_login_ensure_fresh(struct codex_auth *auth, int force, void *tick, void *tick_user)
{
    (void)auth;
    (void)tick;
    (void)tick_user;
    return force ? 2 /* CODEX_REFRESH_DEAD */ : 0 /* CODEX_REFRESH_FRESH */;
}

int codex_login_token_expiring(const char *access_token, long margin_s)
{
    (void)access_token;
    (void)margin_s;
    return 0;
}
