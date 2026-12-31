/* hax_api.c —— hax_core.dll 对外 API 的实现里不碰 hax 内部状态的那部分。
 * （hax_init / hax_shutdown / hax_set_selection 在 hax_host.c。） */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#include <stdlib.h>
#include <string.h>

#include "hax_api.h"
#include "event_queue.h"
#include "hax_host_internal.h"

int hax_send(const char *prompt)
{
    if (!hax__is_inited()) return -1;
    if (hax__is_busy()) return -1;
    return hax__start_worker(hax__dup_prompt(prompt));
}

int hax_request_models(void)
{
    return hax__request_models();
}

void hax_cancel(void)
{
    hax__set_cancel();
}

int hax_busy(void)
{
    return hax__is_busy();
}

int hax_poll(hax_event *out)
{
    if (!out) return 0;
    return hax__poll_one(out);
}

void hax_event_free(hax_event *ev)
{
    if (!ev) return;
    hax__event_free(ev);
}

void hax_set_notify(void (*fn)(void *), void *user)
{
    hax__set_notify(fn, user);
}

const char *hax_provider_name(void)
{
    return hax__provider_name();
}

const char *hax_model_name(void)
{
    return hax__model_name();
}

const char *hax_last_error(void)
{
    return hax__last_error_text();
}

const char *hax_version(void)
{
    return "hax 0.7.0 (hax_edit embedded)";
}

int hax_has_previous_session(void)
{
    return hax__has_previous_session();
}

int hax_resume_last(void)
{
    return hax__resume_last();
}

int hax_session_new(void)
{
    return hax__session_new();
}

const char *hax_session_path(void)
{
    return hax__session_path();
}

int hax_session_count(void)
{
    return hax__session_count();
}

int hax_session_info(int index, char *title, int title_cap,
                     char *path, int path_cap, long long *mtime)
{
    return hax__session_info(index, title, title_cap, path, path_cap, mtime);
}

int hax_resume_session(const char *path)
{
    return hax__resume_session(path);
}
