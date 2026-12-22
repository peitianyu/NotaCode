/* hax_hooks.c —— 把 hax 的 agent_loop 回调翻译成 hax_event 事件流。
 *
 *   observe      → TEXT / REASONING / TOOL_CALL_START / RETRY / PROGRESS / ERROR
 *   poll         → 取消旗标 → AGENT_SIGNAL_ABORT
 *   checkpoint   → 同上
 *   tool_seen    → TOOL_SEEN（工具名 + 参数 JSON）
 *   tool_call    → agent_tool_call_init/run + tool_run_ctx.display → TOOL_START / TOOL_DISPLAY /
 *                  TOOL_END；REFUSE/SKIP 走 agent_loop 的约定产物
 *   compact      → compact_run（阈值/超限自动压缩）
 *   task_note    → NOTE
 */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hax_host_internal.h"

#include "agent_core.h"
#include "agent_loop.h"
#include "agent_stream.h"
#include "agent_tool.h"
#include "compact.h"
#include "item.h"
#include "provider.h"
#include "tool.h"

static enum agent_signal check_signal(void *user)
{
    (void)user;
    return hax__cancel_requested() ? AGENT_SIGNAL_ABORT : AGENT_SIGNAL_NONE;
}

static int hook_observe(const struct stream_event *ev, void *user)
{
    (void)user;
    if (!ev) return 0;
    switch (ev->kind) {
    case EV_TEXT_DELTA:
        if (ev->u.text_delta.text && *ev->u.text_delta.text)
            hax__emit(HAX_EV_TEXT, 0, 0, 0, 0, ev->u.text_delta.text, -1, NULL, 0);
        break;
    case EV_REASONING_DELTA:
        hax__emit(HAX_EV_REASONING, 0, 0, 0, 0, ev->u.reasoning_delta.text, -1, NULL, 0);
        break;
    case EV_TOOL_CALL_START:
        hax__emit(HAX_EV_TOOL_START, 0, 0, 0, 0, ev->u.tool_call_start.name, -1,
                  ev->u.tool_call_start.id, -1);
        break;
    case EV_TOOL_CALL_DELTA:
    case EV_TOOL_CALL_END:
    case EV_REASONING_ITEM:
    case EV_DONE:
        break;
    case EV_RETRY: {
        char buf[256];
        snprintf(buf, sizeof buf, "第 %d/%d 次重试（HTTP %d，等待 %ld ms）", ev->u.retry.attempt,
                 ev->u.retry.max_attempts, ev->u.retry.http_status, ev->u.retry.delay_ms);
        hax__emit(HAX_EV_RETRY, 0, ev->u.retry.attempt, ev->u.retry.max_attempts, 0, buf, -1, NULL,
                  0);
        break;
    }
    case EV_PROGRESS:
        hax__emit(HAX_EV_PROGRESS, 0, ev->u.progress.processed, ev->u.progress.total, 0, NULL, -1,
                  NULL, 0);
        break;
    case EV_ERROR:
        hax__emit(HAX_EV_ERROR, 0, ev->u.error.http_status, 0, 0,
                  ev->u.error.message ? ev->u.error.message : "stream error", -1, NULL, 0);
        break;
    }
    return 0;
}

static void hook_tool_seen(const struct item *call, void *user)
{
    (void)user;
    if (!call) return;
    hax__emit(HAX_EV_TOOL_SEEN, 0, 0, 0, 0, call->tool_name ? call->tool_name : "(?)", -1,
              call->tool_arguments_json ? call->tool_arguments_json : "", -1);
}

/* 工具实时输出：字节数明确，二进制安全。data 指向 “是否已流式输出” 的标记。 */
static void hook_tool_display(const char *bytes, size_t n, void *data)
{
    if (data && n > 0) *(int *)data = 1;
    if (!bytes || n == 0) return;
    hax__emit(HAX_EV_TOOL_DISPLAY, 0, 0, 0, 0, bytes, (int)n, NULL, 0);
}

static struct item hook_tool_call(const struct item *call, enum agent_loop_tool_action action,
                                  int image_input, void *user)
{
    (void)user;
    struct agent_tool_call prepared;
    agent_tool_call_init(&prepared, call);
    const char *name = prepared.effective.tool_name ? prepared.effective.tool_name
                                                    : (call->tool_name ? call->tool_name : "?");
    const char *call_id = call->call_id ? call->call_id : "";

    /* TOOL_START 由 observe 里的 EV_TOOL_CALL_START 发（每个调用一条），这里只发结束事件。 */
    struct item result;
    if (action == AGENT_LOOP_TOOL_REFUSE) {
        result = agent_tool_result_make(call, REFUSED_RESULT, NULL);
        result.origin = ITEM_ORIGIN_REFUSED;
    } else if (action == AGENT_LOOP_TOOL_SKIP) {
        result = agent_tool_result_make(call, INTERRUPT_MARKER, NULL);
        result.origin = ITEM_ORIGIN_SKIPPED;
    } else {
        struct tool_run_ctx run_ctx;
        memset(&run_ctx, 0, sizeof run_ctx);
        int shown = 0;
        run_ctx.display = hook_tool_display;
        run_ctx.display_data = &shown;
        run_ctx.image_input = image_input;
        char *output = agent_tool_call_run(&prepared, &run_ctx);
        /* 非流式工具（read / write / edit 等）的结果也发到卡片里显示：
         * write / edit 返回的统一差异（unified diff）借此可视化，方便检查改动 */
        if (!shown && output && *output)
            hax__emit(HAX_EV_TOOL_DISPLAY, 0, 0, 0, 0, output, -1, NULL, 0);
        result = agent_tool_result_make(call, output, &run_ctx);
        free(output);
    }

    /* 结果附带图片（read 工具读取图片/截图时）：每张一条事件，聊天面板据此直接显示缩略图。 */
    for (size_t i = 0; i < result.n_images; i++) {
        const struct item_image *image = &result.images[i];
        if (!image->data_b64 || !*image->data_b64) continue;
        hax__emit(HAX_EV_TOOL_IMAGE, 0, image->width, image->height, 0, image->data_b64, -1,
                  image->mime ? image->mime : "image/png", -1);
    }

    hax__emit(HAX_EV_TOOL_END, 0, (long long)action, 0, 0, name, -1, call_id, -1);
    agent_tool_call_destroy(&prepared);
    return result;
}

static int hook_compact(enum compact_reason reason, void *user)
{
    (void)user;
    struct compact_params params;
    memset(&params, 0, sizeof params);
    params.session = hax__session();
    params.provider = hax__provider();
    params.session_log = NULL;
    params.transcript_log = NULL;
    params.instructions = NULL;
    params.reason = reason;
    params.hooks.user = NULL;
    params.hooks.poll = check_signal;
    params.hooks.checkpoint = check_signal;

    struct compact_result result;
    memset(&result, 0, sizeof result);
    compact_run(&params, &result);
    int completed = result.outcome == COMPACT_COMPLETE;
    if (completed)
        hax__note("[已压缩上下文]");
    else if (result.error_message)
        hax__note("[压缩失败] %s", result.error_message);
    compact_result_destroy(&result);
    return completed;
}

static void hook_task_note(const char *text, void *user)
{
    (void)user;
    if (text && *text) hax__emit(HAX_EV_NOTE, 0, 0, 0, 0, text, -1, NULL, 0);
}

static char *hook_take_input(void *user)
{
    (void)user;
    return hax__take_input();
}

void hax__hooks_fill(struct agent_loop_hooks *hooks)
{
    if (!hooks) return;
    memset(hooks, 0, sizeof *hooks);
    hooks->user = NULL;
    hooks->observe = hook_observe;
    hooks->poll = check_signal;
    hooks->checkpoint = check_signal;
    hooks->tool_seen = hook_tool_seen;
    hooks->tool_call = hook_tool_call;
    hooks->compact = hook_compact;
    hooks->task_note = hook_task_note;
    hooks->take_input = hook_take_input;
}

void hax__hooks_reset(void)
{
    /* 目前 hooks 没有跨调用堆状态；留个钩子以便将来加缓冲清理。 */
}
