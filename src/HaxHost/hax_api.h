/* hax_api.h —— hax_core.dll 对外接口（只含 C99 基础类型，tcc 一侧也能直接包含）。
 *
 * 边界约定：
 *   - DLL 内部持有 hax 的 agent_session / provider / 工作线程；exe 只看到事件。
 *   - 所有字符串由 DLL 分配（heap 与 exe 的 CRT 不同，但都用 UCRT 的 malloc，hax_edit 与
 *     hax_core.dll 都由同一 mingw 运行时环境构建时可直接 free；为稳妥，释放统一走
 *     hax_event_free）。
 *   - 工作线程投递事件后调用 notify 回调（exe 在回调里 cui_app_wake），主线程每帧 hax_poll。
 */
#ifndef HAX_EDIT_HAX_API_H
#define HAX_EDIT_HAX_API_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(HAX_CORE_BUILD)
#define HAX_API __declspec(dllexport)
#else
#define HAX_API
#endif

/* hax_event.kind */
enum hax_event_kind {
    HAX_EV_NONE = 0,
    HAX_EV_TEXT = 1,        /* 助手正文增量: text/text_len */
    HAX_EV_REASONING = 2,   /* 思考增量（可空 = 仅表示活动）*/
    HAX_EV_TOOL_START = 3,  /* text = 工具名, text2 = call_id */
    HAX_EV_TOOL_DISPLAY = 4,/* 工具实时输出字节: text/text_len */
    HAX_EV_TOOL_SEEN = 5,   /* 历史里记录的工具调用: text = 工具名, text2 = 参数 JSON */
    HAX_EV_TOOL_END = 6,    /* text = 工具名, text2 = call_id, v1 = action(0 run,1 refuse,2 skip) */
    HAX_EV_RETRY = 7,       /* text = 描述; v1 = attempt, v2 = max_attempts */
    HAX_EV_PROGRESS = 8,    /* v1 = processed, v2 = total */
    HAX_EV_NOTE = 9,        /* 提示/备注: text */
    HAX_EV_DIAG = 10,       /* ui_error / ui_note: sub 0 = note, 1 = error; text */
    HAX_EV_ERROR = 11,      /* 流内错误: text */
    HAX_EV_STATE = 12,      /* v1 = 1 忙 / 0 空闲 */
    HAX_EV_DONE = 13,       /* 一轮结束: sub = outcome, v1 = turns, v2 = context_tokens, d1 = spend */
    HAX_EV_USER = 14,       /* 用户消息（恢复历史会话时回放）: text */
    HAX_EV_TOOL_IMAGE = 15, /* 工具结果附带的图片: text = base64, text2 = MIME, v1 = 宽, v2 = 高 */
    HAX_EV_MODELS = 16      /* hax_request_models 的结果: sub 0 = 成功（text = '\n' 分隔的模型
                             * id，v1 = 个数），1 = 失败（text = 错误信息）*/
};

/* hax_event.sub for HAX_EV_DONE */
enum hax_outcome {
    HAX_OUTCOME_COMPLETE = 0,
    HAX_OUTCOME_PROVIDER_ERROR = 1,
    HAX_OUTCOME_INTERRUPTED = 2,
    HAX_OUTCOME_PAUSED = 3,
    HAX_OUTCOME_MAX_TURNS = 4,
    HAX_OUTCOME_FAILED = 5 /* 启动失败（无 provider / 无模型等） */
};

typedef struct hax_event {
    int kind;
    int sub;
    long long v1;
    long long v2;
    double d1;
    char *text;       /* 可能为 NULL；text_len 为字节数（可含 '\0'）*/
    int text_len;
    char *text2;
    int text2_len;
} hax_event;

typedef struct hax_queue hax_queue; /* event_queue.h */

/* ---- 生命周期 ---- */
/* 启动：记录工作目录、初始化 locale/config/libcurl/CA、选择 provider 并建立会话。
 * 返回 0 成功，-1 失败（详情见 hax_last_error）。 */
HAX_API int hax_init(const char *cwd);
/* 可选：指定 provider / model（NULL 表示按配置自动）。返回 0 成功，-1 失败。
 * 切换时保留当前会话历史（同一会话内换模型不会丢上下文），选择结果写入 state.json，
 * 下次启动沿用。 */
HAX_API int hax_set_selection(const char *provider, const char *model);
/* 多模型选择（UI 用）：异步列出当前 provider 的模型（GET <base_url>/models）。
 * 结果以 HAX_EV_MODELS 事件回传。0 = 已受理，-1 = 未初始化/正忙/已在拉取。
 * 进度可通过 hax_cancel() 取消。 */
HAX_API int hax_request_models(void);
/* 可选：告知当前终端环境（Windows 本机 / WSL）。须在建会话提示之前调用（hax_init 之前
 * 或 hax_session_new 之前）。distro 非空 = WSL 环境：bash 工具通过 wsl.exe 执行，
 * read / write / edit 接受 /mnt/<drive>/...、/home/...、~/... 等 POSIX 路径并映射到
 * Windows 文件系统，系统提示里显示 WSL 的工作目录、$HOME 与 shell；wsl_cwd 为工作目录的
 * Linux 路径（可 NULL）。distro 为 NULL/空串恢复本机 Windows 行为。 */
HAX_API void hax_set_wsl_env(const char *distro, const char *wsl_cwd);
/* 可选：告知当前为 SSH 环境（远端工作区）。字符串均为 UTF-8：
 * user / host / cwd（远端工作目录的 POSIX 路径）/ home（远端 $HOME，可 NULL）；
 * port <= 0 视为 22。io 提供远端文件读写回调（可为 NULL：此时只有 bash 工具可用，
 * read / write / edit 返回明确错误）；回调分配的内存用 io->free_buf 释放。
 * host 为 NULL/空串恢复本机行为。须在 hax_init 之前或 hax_session_new 之前调用。 */
typedef struct hax_ssh_io {
    int (*read_file)(const char *path, char **data, size_t *len, char **err, void *user);
    int (*write_file)(const char *path, const char *data, size_t len, int *created, char **err,
                      void *user);
    void (*free_buf)(void *ptr, void *user);
    void *user;
} hax_ssh_io;
HAX_API void hax_set_ssh_env(const char *user, const char *host, int port, const char *cwd,
                             const char *home, const hax_ssh_io *io);
/* 发送一条用户消息；忙碌时返回 -1。0 = 已受理。 */
HAX_API int hax_send(const char *prompt);
/* 运行中插入补充输入：排队，在下一个模型请求前作为新的用户消息注入；一轮结束仍有
 * 排队输入时自动继续处理。未在运行返回 -1，0 = 已入队。 */
HAX_API int hax_inject_input(const char *prompt);
/* 请求取消当前运行（等价 Esc）。 */
HAX_API void hax_cancel(void);
/* 1 = 正在跑一轮；0 = 空闲。 */
HAX_API int hax_busy(void);
/* 取一个事件：1 = 有事件（*out 的所有权随事件转移，用完调 hax_event_free），0 = 队列空。 */
HAX_API int hax_poll(hax_event *out);
HAX_API void hax_event_free(hax_event *ev);
/* 工作线程入队事件后调用的唤醒回调（在 worker 线程里调用，必须轻量、线程安全）。 */
HAX_API void hax_set_notify(void (*fn)(void *), void *user);
/* 收尾：取消 + 等线程结束 + 释放会话与 provider。可重复调用。 */
HAX_API void hax_shutdown(void);

/* ---- 会话持久化（M7）----
 * 每轮对话会自动追加写入会话文件（%LOCALAPPDATA%\hax\sessions\<cwd 桶>\*.jsonl）。
 * 恢复时把记录灌回会话，并以事件回放给 UI：USER 一条 / TEXT / REASONING / 工具三连，
 * 最后一条 NOTE 作总结。忙碌或有对话内容时拒绝恢复。 */
/* 1 = 当前工作目录还有可恢复的历史会话。 */
HAX_API int hax_has_previous_session(void);
/* 恢复当前目录最新的一份会话。0 成功，-1 失败（原因见 hax_last_error）。 */
HAX_API int hax_resume_last(void);
/* 新会话：清空会话内容并换一份新的会话文件（旧文件留在磁盘）。0 成功，-1 忙碌。 */
HAX_API int hax_session_new(void);
/* 当前会话文件路径（未写入时为 NULL）；DLL 持有。 */
HAX_API const char *hax_session_path(void);
/* 当前工作目录下的历史会话数量（新的在前）。 */
HAX_API int hax_session_count(void);
/* 第 index 个历史会话（0 = 最新）：title / path 写入调用方缓冲区（UTF-8）。
 * 返回 0 成功，-1 越界或失败。 */
HAX_API int hax_session_info(int index, char *title, int title_cap,
                             char *path, int path_cap, long long *mtime);
/* 恢复指定会话文件（替换当前会话），成功时通过事件回放历史内容。 */
HAX_API int hax_resume_session(const char *path);

/* ---- 只读信息（UI 显示用；返回的字符串由 DLL 持有，直到下一次 hax_shutdown）---- */
HAX_API const char *hax_provider_name(void);
HAX_API const char *hax_model_name(void);
HAX_API const char *hax_last_error(void);
HAX_API const char *hax_version(void);

/* ---- Markdown 渲染（面板显示用）----
 * 使用 hax 自带的流式 Markdown 渲染器（3rd/hax/src/render/markdown.c）把源码渲染成
 * 带 ANSI SGR 样式的 UTF-8 文本；固定使用 hax 的 "dark" 主题：
 *   标题 = SGR 粗体 + 颜色 38；行内代码 = 颜色 38；代码块 = 颜色 31；
 *   链接 = 下划线 + 颜色 31；列表符号/引用/分隔线 = dim；**粗体** = SGR 粗体；*斜体* = SGR 斜体。
 * width <= 0 时不做终端按列换行（调用方用自己的字体排版）。
 * 返回 malloc 的 NUL 结尾字符串（UTF-8），用 hax_md_free 释放；失败返回 NULL。 */
HAX_API char *hax_md_render(const char *markdown, int len, int width);
HAX_API void hax_md_free(char *text);

#ifdef __cplusplus
}
#endif

#endif /* HAX_EDIT_HAX_API_H */
