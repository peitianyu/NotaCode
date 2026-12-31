/* hax_host.c —— hax_core.dll 的宿主：进程初始化、provider/会话生命周期、工作线程。
 *
 * 线程模型：UI 线程调 hax_init / hax_set_selection / hax_send / hax_poll / hax_shutdown；
 * 每次 hax_send 起一个 worker 线程跑 agent_loop_run，事件经 event_queue 回到 UI 线程，
 * 入队后通过 notify 回调（exe 侧 = cui_app_wake）唤醒事件循环。 */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN

#include <windows.h>

#include <curl/curl.h>
#include <direct.h>
#include <jansson.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "event_queue.h"
#include "hax_api.h"
#include "hax_host_internal.h"

#include "agent_core.h"
#include "agent_loop.h"
#include "agent_stats.h"
#include "buf.h"
#include "busy.h"
#include "catalog.h"
#include "config.h"
#include "diag.h"
#include "item.h"
#include "provider.h"
#include "providers/http_provider.h"
#include "providers/openai_models.h"
#include "providers/registry.h"
#include "session.h"
#include "system/clock.h"
#include "system/locale.h"
#include "transport/api_error.h"
#include "transport/ca.h"
#include "transport/http.h"
#include "wsl_win.h"
#include "ssh_win.h"
#include "xalloc.h"

/* 从 /models 的 supported_endpoint_types 学到的协议规则：模型不支持 Chat Completions
 * 时，切换模型写入 providers.<id>.model_apis，让该模型的请求改走 responses / messages。 */
struct model_rule {
    char *provider_id;
    char *pattern;
    char *wire;
};

struct hax_host {
    hax_queue queue;
    void (*notify)(void *);
    void *notify_user;

    volatile LONG cancel; /* 取消请求（hax_cancel → interrupt_abort_requested）*/
    volatile LONG busy;   /* 1 = worker 正在跑一轮 */
    volatile LONG stop;

    int inited;
    int session_inited;

    struct provider *provider;
    struct agent_session session;
    struct session_log *slog; /* 会话记录：每轮自动追加写盘（NULL = 未启用）*/

    HANDLE worker;
    HANDLE models_worker;        /* 列出模型的后台线程（按需创建）*/
    volatile LONG models_busy; /* 1 = 正在拉取模型列表 */

    struct model_rule *pending_rules; /* 最近一次 /models 学到的协议规则 */
    size_t n_pending_rules;

    char *cwd;
    char *prompt; /* 待 worker 取走的用户输入 */
    char *override_provider;
    char *override_model;

    char provider_name[128];
    char model_name[200];
    char last_error[600];
};

static struct hax_host g;

static char *dup_str(const char *s);

/* 运行中补充输入队列（UI 线程入队，worker 线程取走）。 */
struct host_input {
    char *text;
    struct host_input *next;
};
static SRWLOCK g_input_lock = SRWLOCK_INIT;
static struct host_input *g_input_head;
static struct host_input *g_input_tail;

static void host_input_clear(void)
{
    AcquireSRWLockExclusive(&g_input_lock);
    struct host_input *node = g_input_head;
    g_input_head = g_input_tail = NULL;
    ReleaseSRWLockExclusive(&g_input_lock);
    while (node) {
        struct host_input *next = node->next;
        free(node->text);
        free(node);
        node = next;
    }
}

char *hax__take_input(void)
{
    AcquireSRWLockExclusive(&g_input_lock);
    struct host_input *node = g_input_head;
    if (node) {
        g_input_head = node->next;
        if (!g_input_head) g_input_tail = NULL;
    }
    ReleaseSRWLockExclusive(&g_input_lock);
    if (!node) return NULL;
    char *text = node->text;
    free(node);
    return text;
}

int hax_inject_input(const char *prompt)
{
    if (!g.inited || !prompt || !*prompt) return -1;
    if (InterlockedCompareExchange(&g.busy, 0, 0) == 0) return -1;
    struct host_input *node = malloc(sizeof *node);
    if (!node) return -1;
    node->text = dup_str(prompt);
    node->next = NULL;
    if (!node->text) {
        free(node);
        return -1;
    }
    AcquireSRWLockExclusive(&g_input_lock);
    if (g_input_tail) g_input_tail->next = node; else g_input_head = node;
    g_input_tail = node;
    ReleaseSRWLockExclusive(&g_input_lock);
    return 0;
}

/* ------------------------------------------------------------ 内部小工具 */

static char *dup_str(const char *s)
{
    if (!s) return NULL;
    size_t n = strlen(s);
    char *out = malloc(n + 1);
    if (out) memcpy(out, s, n + 1);
    return out;
}

void hax__emit(int kind, int sub, long long v1, long long v2, double d1, const char *text,
               int text_len, const char *text2, int text2_len)
{
    hax_event ev;
    memset(&ev, 0, sizeof ev);
    ev.kind = kind;
    ev.sub = sub;
    ev.v1 = v1;
    ev.v2 = v2;
    ev.d1 = d1;
    if (text) {
        if (text_len < 0) text_len = (int)strlen(text);
        ev.text = malloc((size_t)text_len + 1);
        if (ev.text) {
            memcpy(ev.text, text, (size_t)text_len);
            ev.text[text_len] = '\0';
            ev.text_len = text_len;
        }
    }
    if (text2) {
        if (text2_len < 0) text2_len = (int)strlen(text2);
        ev.text2 = malloc((size_t)text2_len + 1);
        if (ev.text2) {
            memcpy(ev.text2, text2, (size_t)text2_len);
            ev.text2[text2_len] = '\0';
            ev.text2_len = text2_len;
        }
    }
    hax_queue_push(&g.queue, &ev);
    if (g.notify) g.notify(g.notify_user);
}

int hax__cancel_requested(void)
{
    return InterlockedCompareExchange(&g.cancel, 0, 0) != 0;
}

void hax__clear_cancel(void)
{
    InterlockedExchange(&g.cancel, 0);
}

struct provider *hax__provider(void)
{
    return g.provider;
}

struct agent_session *hax__session(void)
{
    return &g.session;
}

void hax__note(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    hax__emit(HAX_EV_NOTE, 0, 0, 0, 0, buf, -1, NULL, 0);
}

void hax__fail(const char *fmt, ...)
{
    char buf[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    snprintf(g.last_error, sizeof g.last_error, "%s", buf);
    hax__emit(HAX_EV_ERROR, 0, 0, 0, 0, buf, -1, NULL, 0);
}

/* ------------------------------------------------------------ provider / 会话 */

static int provider_select(void)
{
    const char *name = (g.override_provider && *g.override_provider) ? g.override_provider
                                                                     : config_str("provider");
    if (g.override_model && *g.override_model) config_set_override("model", g.override_model);

    if (name && *name) {
        const struct provider_def *def = provider_find(name);
        if (def) g.provider = provider_construct(def);
    }
    if (!g.provider) {
        const struct provider_def *def = provider_default();
        if (def) g.provider = provider_construct(def);
    }
    if (!g.provider) {
        size_t n = 0;
        const struct provider_def *const *all = provider_all(&n);
        for (size_t i = 0; i < n && !g.provider; i++) g.provider = provider_construct(all[i]);
    }
    if (!g.provider) {
        snprintf(g.last_error, sizeof g.last_error,
                 "没有可用的 provider：请设置 HAX_PROVIDER/HAX_API_KEY 或配置 hax 配置文件");
        return -1;
    }
    const char *pname = g.provider->id ? g.provider->id : (g.provider->name ? g.provider->name : "?");
    snprintf(g.provider_name, sizeof g.provider_name, "%s", pname);
    return 0;
}

static int session_start(void)
{
    struct hax_opts opts;
    memset(&opts, 0, sizeof opts);
    agent_session_init(&g.session, g.provider, &opts);
    g.session_inited = 1;
    if (!g.session.model || !*g.session.model) {
        snprintf(g.last_error, sizeof g.last_error,
                 "provider '%s' 尚未选择模型：请设置 HAX_MODEL 或在配置里指定 model",
                 g.provider_name);
        return -1;
    }
    snprintf(g.model_name, sizeof g.model_name, "%s", g.session.model);

    /* 会话记录（hax 自带 JSONL 持久化）：每轮结束把新条目追加进会话文件。 */
    if (agent_recording_enabled(g.provider))
        g.slog = session_log_open(agent_provider_log_name(g.provider), g.session.model,
                                  g.session.model_label, g.session.effort, config_str("preset"));
    return 0;
}

static void session_log_restart(void)
{
    if (g.slog) session_log_close(g.slog);
    g.slog = NULL;
    if (!g.session_inited || !g.provider || !agent_recording_enabled(g.provider)) return;
    g.slog = session_log_open(agent_provider_log_name(g.provider), g.session.model,
                              g.session.model_label, g.session.effort, config_str("preset"));
}

static void session_stop(void)
{
    if (g.slog) {
        session_log_close(g.slog);
        g.slog = NULL;
    }
    if (g.session_inited) {
        agent_session_free(&g.session);
        g.session_inited = 0;
    }
    if (g.provider) {
        if (g.provider->destroy) g.provider->destroy(g.provider);
        g.provider = NULL;
    }
}

/* ------------------------------------------------------------ 工作线程 */

static DWORD WINAPI worker_main(LPVOID arg)
{
    (void)arg;
    char *prompt = g.prompt;
    g.prompt = NULL;

    size_t items_before = g.session.n_items;
    long started_ms = monotonic_ms();

    agent_session_add_user(&g.session, prompt ? prompt : "");
    free(prompt);

    struct agent_loop_params params;
    memset(&params, 0, sizeof params);
    params.session = &g.session;
    params.provider = g.provider;
    params.tlog = NULL;
    params.slog = g.slog;
    params.max_turns = 0;
    params.continued = 0;
    hax__hooks_fill(&params.hooks);

    struct agent_loop_result result;
    memset(&result, 0, sizeof result);
    agent_loop_run(&params, &result);
    /* Supplemental input queued after the run finished: continue with it as a new turn. */
    while (result.outcome == AGENT_LOOP_COMPLETE) {
        char *extra = hax__take_input();
        if (!extra) break;
        agent_session_add_user(&g.session, extra);
        free(extra);
        struct agent_loop_result next;
        memset(&next, 0, sizeof next);
        agent_loop_run(&params, &next);
        result.turns += next.turns;
        result.last_context_tokens = next.last_context_tokens;
        result.final_items_from = next.final_items_from;
        result.final_items_to = next.final_items_to;
        result.abort_marker_placed = next.abort_marker_placed;
        free(result.error_message);
        result.error_message = next.error_message;
        next.error_message = NULL;
        result.outcome = next.outcome;
        agent_loop_result_destroy(&next);
    }
    hax__hooks_reset();

    long elapsed_ms = monotonic_ms() - started_ms;
    (void)elapsed_ms;

    struct agent_stats stats;
    memset(&stats, 0, sizeof stats);
    agent_stats_collect(&g.session, items_before, 0, g.provider, &stats);

    int sub = HAX_OUTCOME_FAILED;
    switch (result.outcome) {
    case AGENT_LOOP_COMPLETE: sub = HAX_OUTCOME_COMPLETE; break;
    case AGENT_LOOP_PROVIDER_ERROR: sub = HAX_OUTCOME_PROVIDER_ERROR; break;
    case AGENT_LOOP_INTERRUPTED: sub = HAX_OUTCOME_INTERRUPTED; break;
    case AGENT_LOOP_PAUSED: sub = HAX_OUTCOME_PAUSED; break;
    case AGENT_LOOP_MAX_TURNS: sub = HAX_OUTCOME_MAX_TURNS; break;
    }
    hax__emit(HAX_EV_DONE, sub, result.turns, result.last_context_tokens, stats.total.spend,
              result.error_message, -1, NULL, 0);
    agent_loop_result_destroy(&result);

    InterlockedExchange(&g.busy, 0);
    hax__emit(HAX_EV_STATE, 0, 0, 0, 0, NULL, -1, NULL, 0);
    return 0;
}

/* ------------------------------------------------------------ 环境（CA 证书 / 系统代理）
 * 静态链接的 OpenSSL 没有内置 CA 路径；MinGW 运行时 getenv() 读的是 CRT 缓存，
 * 因此必须在 DLL 内部用 _putenv_s 设置，才来得及让 libcurl 看到。 */

static void host_setup_env(void)
{
    if (!getenv("CURL_CA_BUNDLE") && !getenv("SSL_CERT_FILE")) {
        char dll[MAX_PATH];
        HMODULE hm = NULL;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                               | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(void *)&host_setup_env, &hm);
        if (hm && GetModuleFileNameA(hm, dll, sizeof dll)) {
            char *slash = strrchr(dll, '\\');
            if (slash) {
                *slash = '\0';
                const char *names[] = { "cacert.pem", "ca-bundle.crt" };
                for (int i = 0; i < 2; i++) {
                    char path[MAX_PATH];
                    snprintf(path, sizeof path, "%s\\%s", dll, names[i]);
                    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) {
                        _putenv_s("CURL_CA_BUNDLE", path);
                        break;
                    }
                }
            }
        }
    }
    if (!getenv("HTTPS_PROXY") && !getenv("https_proxy")) {
        HKEY key = NULL;
        if (RegOpenKeyExA(HKEY_CURRENT_USER,
                "Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings", 0, KEY_READ, &key) == ERROR_SUCCESS) {
            DWORD enabled = 0, size = sizeof enabled, type = 0;
            if (RegQueryValueExA(key, "ProxyEnable", NULL, &type, (BYTE *)&enabled, &size) == ERROR_SUCCESS
                && type == REG_DWORD && enabled != 0) {
                char server[512];
                size = sizeof server;
                if (RegQueryValueExA(key, "ProxyServer", NULL, &type, (BYTE *)server, &size) == ERROR_SUCCESS
                    && (type == REG_SZ || type == REG_EXPAND_SZ) && server[0]) {
                    char proxy[512];
                    const char *https = strstr(server, "https=");
                    if (https) {
                        const char *p = https + 6;
                        const char *end = strchr(p, ';');
                        size_t n = end ? (size_t)(end - p) : strlen(p);
                        if (n >= sizeof proxy) n = sizeof proxy - 1;
                        memcpy(proxy, p, n);
                        proxy[n] = '\0';
                    } else if (strchr(server, '=')) {
                        proxy[0] = '\0';
                    } else {
                        snprintf(proxy, sizeof proxy, "%s", server);
                    }
                    if (proxy[0]) {
                        char url[560];
                        if (!strstr(proxy, "://"))
                            snprintf(url, sizeof url, "http://%s", proxy);
                        else
                            snprintf(url, sizeof url, "%s", proxy);
                        _putenv_s("HTTPS_PROXY", url);
                        _putenv_s("HTTP_PROXY", url);
                    }
                }
            }
            RegCloseKey(key);
        }
    }
}

/* ------------------------------------------------------------ 模型列表（多模型选择） */

/* "supported_endpoint_types" 条目 → 协议标签。返回 1 表示认出了这个条目。 */
static int endpoint_flag(const char *name, int *chat, int *responses, int *anthropic)
{
    if (!name || !*name) return 0;
    if (strcmp(name, "openai") == 0 || strcmp(name, "chat") == 0 ||
        strcmp(name, "openai-chat") == 0 || strcmp(name, "openai-completions") == 0 ||
        strcmp(name, "chat-completions") == 0) {
        *chat = 1;
        return 1;
    }
    if (strcmp(name, "openai-response") == 0 || strcmp(name, "openai-responses") == 0 ||
        strcmp(name, "responses") == 0) {
        *responses = 1;
        return 1;
    }
    if (strcmp(name, "anthropic") == 0 || strcmp(name, "anthropic-messages") == 0 ||
        strcmp(name, "messages") == 0) {
        *anthropic = 1;
        return 1;
    }
    return 0;
}

/* 配置键以 '.' 分层，模型 id 里的 '.' 换成 fnmatch 的单字符通配 '?'。 */
static char *model_pattern(const char *id)
{
    char *pattern = dup_str(id);
    if (pattern) {
        for (char *c = pattern; *c; c++)
            if (*c == '.') *c = '?';
    }
    return pattern;
}

static void free_model_rules(struct model_rule *rules, size_t n_rules)
{
    for (size_t i = 0; i < n_rules; i++) {
        free(rules[i].provider_id);
        free(rules[i].pattern);
        free(rules[i].wire);
    }
    free(rules);
}

/* 自己拉 GET <base_url>/models：既收集模型 id，也读每个模型的 supported_endpoint_types，
 * 供不支持 Chat Completions 的模型自动改走 responses / messages。仅标准 OpenAI 形状的
 * provider（list_models == openai_list_models）走这条路；解析失败回退 provider->list_models。 */
static int fetch_models_raw(struct provider *provider, char **out_text, size_t *out_count,
                            struct model_rule **out_rules, size_t *out_n_rules, char **error)
{
    *out_text = NULL;
    *out_count = 0;
    *out_rules = NULL;
    *out_n_rules = 0;
    const char *base_url = http_provider_base_url(provider);
    if (!base_url || !*base_url) {
        *error = dup_str("provider has no base_url");
        return -1;
    }
    char *url = xasprintf("%s/models", base_url);
    char **headers = http_provider_metadata_headers(provider);
    char *body = NULL;
    long status = 0;
    int rc = http_get(url, (const char *const *)headers, 10, 0, busy_tick, NULL, &body, &status);
    string_array_free(headers);
    free(url);
    if (rc != 0) {
        *error = format_model_list_error(provider->name, base_url,
                                         http_provider_has_api_key(provider), status);
        free(body);
        return -1;
    }

    json_error_t jerr;
    json_t *root = body ? json_loads(body, 0, &jerr) : NULL;
    free(body);
    const json_t *data = json_is_object(root) ? json_object_get(root, "data") : NULL;
    if (!json_is_array(data)) {
        json_decref(root);
        *error = dup_str("模型列表不是有效的 OpenAI /models 响应");
        return -1;
    }

    const char *provider_id = provider_stable_id(provider);
    struct buf out;
    buf_init(&out);
    struct model_rule *rules = NULL;
    size_t n_rules = 0, cap_rules = 0, count = 0;
    size_t index;
    json_t *entry;
    json_array_foreach((json_t *)data, index, entry)
    {
        if (!json_is_object(entry)) continue;
        const char *id = json_string_value(json_object_get(entry, "id"));
        if (!id || !*id) continue;
        if (count > 0) buf_append_str(&out, "\n");
        buf_append_str(&out, id);
        count++;

        const json_t *types = json_object_get(entry, "supported_endpoint_types");
        if (!json_is_array(types)) continue;
        int chat = 0, responses = 0, anthropic = 0, recognized = 0;
        size_t type_index;
        json_t *type;
        json_array_foreach((json_t *)types, type_index, type)
        {
            if (endpoint_flag(json_string_value(type), &chat, &responses, &anthropic))
                recognized = 1;
        }
        if (!recognized || chat) continue; /* Chat Completions 可用 → 保持 provider 默认 wire */
        const char *wire = responses ? "openai-responses"
                           : anthropic ? "anthropic-messages"
                                       : NULL;
        if (!wire) continue;
        if (n_rules == cap_rules) {
            cap_rules = cap_rules ? cap_rules * 2 : 8;
            rules = realloc(rules, cap_rules * sizeof(*rules));
            if (!rules) {
                buf_free(&out);
                json_decref(root);
                *error = dup_str("out of memory");
                return -1;
            }
        }
        struct model_rule *rule = &rules[n_rules++];
        rule->provider_id = dup_str(provider_id);
        rule->pattern = model_pattern(id);
        rule->wire = dup_str(wire);
    }
    json_decref(root);

    if (count == 0) {
        free_model_rules(rules, n_rules);
        buf_free(&out);
        *error = dup_str("模型列表为空");
        return -1;
    }
    *out_text = buf_steal(&out);
    *out_count = count;
    *out_rules = rules;
    *out_n_rules = n_rules;
    return 0;
}

/* 把从 /models 学到的规则落到 providers.<id>.model_apis（config.json，失败退 state.json），
 * 必须在 provider_construct 之前调用：model_apis 在构造 provider 时解析成 wire 规则。 */
static void apply_pending_model_rules(const char *provider_id)
{
    if (!provider_id || !g.pending_rules || g.n_pending_rules == 0) return;
    char *block_key = xasprintf("providers.%s.model_apis", provider_id);
    const json_t *configured = config_json_node(block_key);
    /* 数组格式是用户明确维护的有序规则；不要用旧的标量持久化接口破坏它。 */
    if (json_is_array(configured)) {
        free(block_key);
        return;
    }
    for (size_t i = 0; i < g.n_pending_rules; i++) {
        const struct model_rule *rule = &g.pending_rules[i];
        if (strcmp(rule->provider_id, provider_id) != 0) continue;
        const json_t *existing = config_json_node(block_key);
        if (json_is_object(existing) && json_object_get(existing, rule->pattern)) continue;
        char *key = xasprintf("%s.%s", block_key, rule->pattern);
        if (config_persist(key, rule->wire) != 0)
            config_persist_state(key, rule->wire);
        free(key);
    }
    free(block_key);
}

static DWORD WINAPI models_worker_main(LPVOID arg)
{
    (void)arg;
    struct provider *provider = g.provider;
    char *text = NULL;
    size_t count = 0;
    struct model_rule *rules = NULL;
    size_t n_rules = 0;
    char *error = NULL;
    int rc = -1;

    if (provider && provider->list_models == openai_list_models)
        rc = fetch_models_raw(provider, &text, &count, &rules, &n_rules, &error);

    if (rc != 0) {
        free(error);
        error = NULL;
        free(text);
        text = NULL;
        free_model_rules(rules, n_rules);
        rules = NULL;
        n_rules = 0;
        count = 0;
        if (provider && provider->list_models) {
            struct model_info *models = NULL;
            rc = provider->list_models(provider, &models, &count, &error, busy_tick, NULL);
            if (rc == 0) {
                struct buf out;
                buf_init(&out);
                for (size_t i = 0; i < count; i++) {
                    if (i > 0) buf_append_str(&out, "\n");
                    buf_append_str(&out, models[i].id ? models[i].id : "");
                }
                text = buf_steal(&out);
            }
            model_info_free(models, count);
        } else {
            error = dup_str("当前 provider 不支持列出模型");
        }
    }

    if (rc == 0) {
        free_model_rules(g.pending_rules, g.n_pending_rules);
        g.pending_rules = rules;
        g.n_pending_rules = n_rules;
        rules = NULL;
        n_rules = 0;
        hax__emit(HAX_EV_MODELS, 0, (long long)count, 0, 0, text ? text : "", -1, NULL, 0);
    } else {
        free_model_rules(rules, n_rules);
        const char *msg = (error && *error) ? error : "无法获取模型列表";
        hax__emit(HAX_EV_MODELS, 1, 0, 0, 0, msg, -1, NULL, 0);
    }
    free(text);
    free(error);
    InterlockedExchange(&g.models_busy, 0);
    return 0;
}

int hax__request_models(void)
{
    if (!g.inited) {
        snprintf(g.last_error, sizeof g.last_error, "hax 尚未初始化");
        return -1;
    }
    if (InterlockedCompareExchange(&g.busy, 0, 0) != 0) {
        snprintf(g.last_error, sizeof g.last_error, "Agent 正在运行：请等这一轮结束后再切换模型");
        return -1;
    }
    if (InterlockedCompareExchange(&g.models_busy, 1, 0) != 0) {
        snprintf(g.last_error, sizeof g.last_error, "正在获取模型列表，请稍候");
        return -1;
    }
    if (g.models_worker) {
        CloseHandle(g.models_worker);
        g.models_worker = NULL;
    }
    InterlockedExchange(&g.cancel, 0);
    g.models_worker = CreateThread(NULL, 0, models_worker_main, NULL, 0, NULL);
    if (!g.models_worker) {
        InterlockedExchange(&g.models_busy, 0);
        snprintf(g.last_error, sizeof g.last_error, "CreateThread failed");
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------ 对外生命周期 */

int hax_init(const char *cwd)
{
    if (g.inited) return 0;
    hax_queue_init(&g.queue);
    if (cwd && *cwd) {
        g.cwd = dup_str(cwd);
        SetCurrentDirectoryA(cwd);
    }

    host_setup_env();
    locale_init_utf8();
    config_init();
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != 0) {
        snprintf(g.last_error, sizeof g.last_error, "curl_global_init failed");
        return -1;
    }
    ca_init();

    if (provider_select() != 0) {
        curl_global_cleanup();
        return -1;
    }
    if (session_start() != 0) {
        session_stop();
        curl_global_cleanup();
        return -1;
    }
    g.inited = 1;
    return 0;
}

int hax_set_selection(const char *provider, const char *model)
{
    if (g.busy) return -1;
    if (InterlockedCompareExchange(&g.models_busy, 0, 0) != 0) {
        snprintf(g.last_error, sizeof g.last_error, "正在获取模型列表：请稍后再试");
        return -1;
    }
    free(g.override_provider);
    free(g.override_model);
    g.override_provider = dup_str(provider);
    g.override_model = dup_str(model);
    if (!g.inited) return 0;

    const char *wanted = (provider && *provider) ? provider
                                                  : (g.provider_name[0] ? g.provider_name : NULL);
    const struct provider_def *def = wanted ? provider_find(wanted) : provider_default();
    if (!def) {
        snprintf(g.last_error, sizeof g.last_error, "未知的 provider: %s",
                 wanted ? wanted : "(未配置)");
        return -1;
    }

    /* 切换模型不丢当前对话：重建 provider 后就地重配置会话（agent_session_reconfigure
     * 只刷新模型/系统提示，保留 items 历史）。 */
    apply_pending_model_rules(def->id); /* 不支持 Chat Completions 的模型改走对应协议 */
    struct config_snapshot *snap = config_snapshot_take();
    struct provider *old_provider = g.provider;
    config_set_override("provider", def->id);
    config_set_override("model", (model && *model) ? model : CONFIG_VALUE_DEFAULT);
    config_set_override("effort", CONFIG_VALUE_DEFAULT);

    struct provider *np = provider_construct(def);
    if (!np) {
        config_snapshot_restore(snap);
        snprintf(g.last_error, sizeof g.last_error,
                 "无法初始化 provider '%s'（检查 API Key / base_url / 登录状态）", def->id);
        return -1;
    }
    if (g.session_inited) {
        agent_session_reconfigure(&g.session, np);
        if (!g.session.model || !*g.session.model) {
            np->destroy(np);
            config_snapshot_restore(snap);
            snprintf(g.last_error, sizeof g.last_error, "provider '%s' 需要先指定模型", def->id);
            return -1;
        }
    }

    g.provider = np;
    if (old_provider && old_provider != np && old_provider->destroy)
        old_provider->destroy(old_provider);
    snprintf(g.provider_name, sizeof g.provider_name, "%s", provider_stable_id(np));
    snprintf(g.model_name, sizeof g.model_name, "%s", g.session.model ? g.session.model : "");
    if (g.slog)
        session_log_set_meta(g.slog, agent_provider_log_name(np), g.session.model,
                             g.session.model_label, g.session.effort, config_str("preset"));
    config_snapshot_free(snap);

    /* 记住这次选择（写 state.json，层级高于 config.json）：下次启动沿用。 */
    config_persist_selection(g.provider_name, (model && *model) ? model : CONFIG_VALUE_DEFAULT,
                             CONFIG_VALUE_DEFAULT);
    return 0;
}

/* 终端环境（WSL）配置：转发给 win 层，工具层按需查询。 */
void hax_set_wsl_env(const char *distro, const char *wsl_cwd)
{
    hax_wsl_configure(distro, wsl_cwd);
    /* wsl.exe 自己的提示信息按 UTF-8 输出，避免 UTF-16 混进工具输出 */
    if (distro && *distro) SetEnvironmentVariableA("WSL_UTF8", "1");
}

/* SSH 环境配置：转发给 win 层（bash 命令行 / 系统提示），文件读写回调也交给它。 */
void hax_set_ssh_env(const char *user, const char *host, int port, const char *cwd,
                     const char *home, const hax_ssh_io *io)
{
    hax_ssh_configure(user, host, port, cwd, home);
    hax_ssh_set_io(io);
}

void hax_shutdown(void)
{
    InterlockedExchange(&g.cancel, 1);
    if (g.worker) {
        WaitForSingleObject(g.worker, INFINITE);
        CloseHandle(g.worker);
        g.worker = NULL;
    }
    /* 模型列表线程仍可能引用 g.provider：必须在 session_stop 之前等它退出。 */
    if (g.models_worker) {
        WaitForSingleObject(g.models_worker, INFINITE);
        CloseHandle(g.models_worker);
        g.models_worker = NULL;
    }
    session_stop();
    free_model_rules(g.pending_rules, g.n_pending_rules);
    g.pending_rules = NULL;
    g.n_pending_rules = 0;
    if (g.inited) {
        catalog_shutdown();
        curl_global_cleanup();
        config_free();
    }
    hax_queue_destroy(&g.queue);
    host_input_clear();
    free(g.cwd);
    free(g.prompt);
    free(g.override_provider);
    free(g.override_model);
    memset(&g, 0, sizeof g);
}

/* 供 hax_api.c 调用：起 worker（prompt 的所有权转移给 host）。 */
int hax__start_worker(char *prompt);
int hax__start_worker(char *prompt)
{
    if (!g.inited) {
        free(prompt);
        return -1;
    }
    if (g.worker) {
        CloseHandle(g.worker); /* 上一轮的句柄，线程早已结束（busy 已清零才会进来）*/
        g.worker = NULL;
    }
    free(g.prompt);
    g.prompt = prompt;
    InterlockedExchange(&g.cancel, 0);
    InterlockedExchange(&g.busy, 1);
    g.worker = CreateThread(NULL, 0, worker_main, NULL, 0, NULL);
    if (!g.worker) {
        InterlockedExchange(&g.busy, 0);
        free(g.prompt);
        g.prompt = NULL;
        snprintf(g.last_error, sizeof g.last_error, "CreateThread failed");
        return -1;
    }
    return 0;
}

char *hax__dup_prompt(const char *prompt)
{
    return dup_str(prompt ? prompt : "");
}

int hax__is_inited(void)
{
    return g.inited;
}

int hax__is_busy(void)
{
    return InterlockedCompareExchange(&g.busy, 0, 0) != 0;
}

void hax__set_cancel(void)
{
    InterlockedExchange(&g.cancel, 1);
}

void hax__set_notify(void (*fn)(void *), void *user)
{
    g.notify = fn;
    g.notify_user = user;
}

int hax__poll_one(hax_event *out)
{
    return hax_queue_pop(&g.queue, out);
}

void hax__event_free(hax_event *ev)
{
    if (!ev) return;
    free(ev->text);
    free(ev->text2);
    ev->text = NULL;
    ev->text2 = NULL;
    ev->text_len = 0;
    ev->text2_len = 0;
}

const char *hax__provider_name(void)
{
    return g.provider_name;
}

const char *hax__model_name(void)
{
    return g.model_name;
}

const char *hax__last_error_text(void)
{
    return g.last_error;
}

/* ------------------------------------------------------------ 会话持久化（M7） */

static int host_cwd(char *out, size_t cap)
{
    /* SSH 工作区：会话/历史/恢复上次会话按远端工作区 URI 归档，不能落到本机当前目录 */
    if (hax_ssh_active()) {
        char *key = hax_ssh_session_cwd();
        if (key) {
            snprintf(out, cap, "%s", key);
            free(key);
            return 0;
        }
    }
    return _getcwd(out, (int)cap) ? 0 : -1;
}

/* 把会话条目回放成 UI 事件：与实时事件同一套（USER / TEXT / REASONING / TOOL_*）。
 * 工具按「开始 → 参数 → 输出 → 结束」的顺序发；TOOL_END 的 d1 = 1 标记这是历史，
 * UI 不会据此重载编辑器里的文件。 */
static void replay_history(const struct item *items, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        const struct item *it = &items[i];
        switch (it->kind) {
        case ITEM_USER_MESSAGE:
            if (it->origin == ITEM_ORIGIN_NONE) {
                hax__emit(HAX_EV_USER, 0, 0, 0, 0, it->text ? it->text : "", -1, NULL, 0);
            } else if (it->origin == ITEM_ORIGIN_COMPACT_SEED) {
                hax__emit(HAX_EV_NOTE, 0, 0, 0, 0, "（更早的对话已被压缩成摘要）", -1, NULL, 0);
            }
            break;
        case ITEM_ASSISTANT_MESSAGE:
            if (it->text && *it->text) hax__emit(HAX_EV_TEXT, 0, 0, 0, 0, it->text, -1, NULL, 0);
            break;
        case ITEM_REASONING:
            if (it->reasoning_text && *it->reasoning_text)
                hax__emit(HAX_EV_REASONING, 0, 0, 0, 0, it->reasoning_text, -1, NULL, 0);
            break;
        case ITEM_TOOL_CALL: {
            const char *name = (it->tool_name && *it->tool_name) ? it->tool_name : "tool";
            hax__emit(HAX_EV_TOOL_START, 0, 0, 0, 0, name, -1, it->call_id ? it->call_id : "", -1);
            hax__emit(HAX_EV_TOOL_SEEN, 0, 0, 0, 0, name, -1,
                      it->tool_arguments_json ? it->tool_arguments_json : "{}", -1);
            break;
        }
        case ITEM_TOOL_RESULT: {
            int action = it->origin == ITEM_ORIGIN_REFUSED ? 1
                         : it->origin == ITEM_ORIGIN_SKIPPED ? 2
                                                             : 0;
            const char *out = it->output ? it->output : "";
            size_t len = strlen(out);
            if (it->output_hidden_tail < len) len -= it->output_hidden_tail;
            if (len > 0) hax__emit(HAX_EV_TOOL_DISPLAY, 0, 0, 0, 0, out, (int)len, NULL, 0);
            for (size_t k = 0; k < it->n_images; k++) {
                const struct item_image *image = &it->images[k];
                if (!image->data_b64 || !*image->data_b64) continue;
                hax__emit(HAX_EV_TOOL_IMAGE, 0, image->width, image->height, 0, image->data_b64, -1,
                          image->mime ? image->mime : "image/png", -1);
            }
            hax__emit(HAX_EV_TOOL_END, 0, action, 0, 1.0, "", -1, it->call_id ? it->call_id : "", -1);
            break;
        }
        default:
            break;
        }
    }
}

int hax__has_previous_session(void)
{
    if (!g.inited) return 0;
    char cwd[1024];
    if (host_cwd(cwd, sizeof cwd) != 0) return 0;
    struct session_entry *entries = NULL;
    size_t count = 0;
    if (session_list(cwd, &entries, &count) != 0) return 0;
    int has = count > 0;
    session_list_free(entries, count);
    return has;
}

#define HAX_RESTORE_MAX_ITEMS 400u
#define HAX_RESTORE_MAX_BYTES (1024u * 1024u)

static size_t item_restore_bytes(const struct item *it)
{
    size_t n = sizeof(*it);
    if (it->text) n += strlen(it->text);
    if (it->call_id) n += strlen(it->call_id);
    if (it->tool_name) n += strlen(it->tool_name);
    if (it->tool_arguments_json) n += strlen(it->tool_arguments_json);
    if (it->output) n += strlen(it->output);
    if (it->reasoning_json) n += strlen(it->reasoning_json);
    if (it->reasoning_text) n += strlen(it->reasoning_text);
    if (it->reasoning_field) n += strlen(it->reasoning_field);
    if (it->provider) n += strlen(it->provider);
    if (it->model) n += strlen(it->model);
    for (size_t i = 0; i < it->n_images; i++) {
        if (it->images[i].mime) n += strlen(it->images[i].mime);
        if (it->images[i].data_b64) n += strlen(it->images[i].data_b64);
    }
    return n;
}

/* Returns the index of the first kept item, or 0 when the whole session fits.
 * The kept tail starts at a user message so tool call/result pairs stay intact. */
static size_t limit_restore_tail(const struct item *items, size_t n)
{
    if (n <= 1) return 0;
    size_t start = n;
    size_t bytes = 0;
    size_t count = 0;
    while (start > 0) {
        if (count > 0 && (count >= HAX_RESTORE_MAX_ITEMS || bytes >= HAX_RESTORE_MAX_BYTES)) break;
        const struct item *it = &items[start - 1];
        const size_t sz = item_restore_bytes(it);
        if (count > 0 && bytes + sz > HAX_RESTORE_MAX_BYTES) break;
        --start;
        bytes += sz;
        ++count;
    }
    if (start == 0) return 0;
    for (size_t i = start; i < n; ++i) {
        if (items[i].kind == ITEM_USER_MESSAGE) return i;
    }
    /* The budget landed inside the final turn: extend back to its user message. */
    for (size_t i = start; i > 0; --i) {
        if (items[i - 1].kind == ITEM_USER_MESSAGE) return i - 1;
    }
    return 0;
}

static int resume_session_path(const char *path)
{
    if (!g.inited) return -1;
    if (InterlockedCompareExchange(&g.busy, 0, 0) != 0) {
        snprintf(g.last_error, sizeof g.last_error, "hax 正在运行：先等它结束或取消");
        return -1;
    }
    struct session_loaded loaded;
    memset(&loaded, 0, sizeof loaded);
    if (!path || !*path || session_load_all(path, &loaded) != 0) {
        session_loaded_free(&loaded);
        snprintf(g.last_error, sizeof g.last_error, "会话文件读不出来");
        return -1;
    }

    const size_t original_items = loaded.n_items;
    const size_t cut = limit_restore_tail(loaded.items, loaded.n_items);
    struct session_log *fork_log = NULL;
    char *fork_path = NULL;
    if (cut > 0 && cut < loaded.n_items) {
        const size_t kept = loaded.n_items - cut;
        struct session_header selection = {
            .provider = loaded.meta.provider,
            .model = loaded.meta.model,
            .effort = loaded.meta.effort,
            .preset = loaded.meta.preset,
        };
        if (session_fork_file(path, loaded.items + cut, kept, &selection, &fork_path) == 0
                && fork_path != NULL) {
            fork_log = session_log_resume(fork_path, loaded.meta.provider, loaded.meta.model,
                                          loaded.meta.effort, loaded.meta.preset, kept);
            if (fork_log != NULL) {
                for (size_t i = 0; i < cut; ++i) item_free(&loaded.items[i]);
                memmove(loaded.items, loaded.items + cut, kept * sizeof(*loaded.items));
                loaded.n_items = kept;
            } else {
                remove(fork_path);
                free(fork_path);
                fork_path = NULL;
            }
        } else if (fork_path != NULL) {
            remove(fork_path);
            free(fork_path);
            fork_path = NULL;
        }
        if (fork_log == NULL) {
            /* Could not fork a bounded session; keep the original history intact. */
            loaded.n_items = original_items;
        }
    }

    agent_session_adopt(&g.session, &loaded); /* 接管 items 数组（会重置旧会话）*/
    if (g.slog) session_log_close(g.slog);
    if (fork_log != NULL) {
        g.slog = fork_log;
        free(fork_path);
    } else {
        g.slog = session_log_resume(path, loaded.meta.provider, loaded.meta.model, loaded.meta.effort,
                                    loaded.meta.preset, g.session.n_items);
    }
    /* 之后的新记录按当前 provider/model 写；没发消息前不改动文件。 */
    session_log_set_meta(g.slog, agent_provider_log_name(g.provider), g.session.model,
                         g.session.model_label, g.session.effort, config_str("preset"));

    char summary[256];
    if (fork_log != NULL && original_items > g.session.n_items) {
        snprintf(summary, sizeof summary, "已恢复最近 %zu 条历史记录（较长会话已截取最近部分），可以接着聊。",
                 g.session.n_items);
    } else {
        snprintf(summary, sizeof summary, "已恢复历史会话（%zu 条记录），可以接着聊。", g.session.n_items);
    }
    replay_history(g.session.items, g.session.n_items);
    hax__emit(HAX_EV_NOTE, 0, 0, 0, 0, summary, -1, NULL, 0);

    session_loaded_free(&loaded); /* 内含 session_meta_free；items 已被 adopt 接管 */
    return 0;
}

int hax__resume_last(void)
{
    if (!g.inited) return -1;
    if (InterlockedCompareExchange(&g.busy, 0, 0) != 0) {
        snprintf(g.last_error, sizeof g.last_error, "hax 正在运行：先等它结束或取消");
        return -1;
    }
    char cwd[1024];
    if (host_cwd(cwd, sizeof cwd) != 0) {
        snprintf(g.last_error, sizeof g.last_error, "无法取得当前目录");
        return -1;
    }
    struct session_entry *entries = NULL;
    size_t count = 0;
    session_list(cwd, &entries, &count);
    if (count == 0) {
        session_list_free(entries, count);
        snprintf(g.last_error, sizeof g.last_error, "这个目录下还没有历史会话");
        return -1;
    }
    char *path = dup_str(entries[0].path); /* 新的在前 */
    session_list_free(entries, count);
    if (!path) return -1;
    const int rc = resume_session_path(path);
    free(path);
    return rc;
}

static int copy_utf8_buf(char *dst, int cap, const char *src)
{
    if (!dst || cap <= 0) return 0;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= (size_t)cap) n = (size_t)cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
    return (int)n;
}

int hax__session_count(void)
{
    if (!g.inited) return 0;
    char cwd[1024];
    if (host_cwd(cwd, sizeof cwd) != 0) return 0;
    struct session_entry *entries = NULL;
    size_t count = 0;
    if (session_list(cwd, &entries, &count) != 0) return 0;
    const int n = (int)count;
    session_list_free(entries, count);
    return n;
}

static void copy_title_utf8(char *dst, int cap, const char *src)
{
    if (!dst || cap <= 0) return;
    if (!src) src = "";
    size_t limit = (size_t)cap - 1;
    size_t len = strlen(src);
    if (len > limit) {
        size_t cut = limit;
        while (cut > 0 && ((unsigned char)src[cut] & 0xC0) == 0x80) cut--;
        len = cut;
    }
    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
        dst[j++] = (char)c;
    }
    dst[j] = '\0';
}

int hax__session_info(int index, char *title, int title_cap,
                      char *path, int path_cap, long long *mtime)
{
    if (!g.inited || index < 0) return -1;
    char cwd[1024];
    if (host_cwd(cwd, sizeof cwd) != 0) return -1;
    struct session_entry *entries = NULL;
    size_t count = 0;
    if (session_list(cwd, &entries, &count) != 0 || (size_t)index >= count) {
        session_list_free(entries, count);
        return -1;
    }
    struct session_entry *e = &entries[index];
    const char *prompt = NULL;
    int seed_only = 0;
    struct session_loaded loaded;
    memset(&loaded, 0, sizeof loaded);
    if (session_load_all(e->path, &loaded) == 0) {
        for (size_t i = 0; i < loaded.n_items; i++) {
            const struct item *it = &loaded.items[i];
            if (it->kind != ITEM_USER_MESSAGE) continue;
            if (it->origin == ITEM_ORIGIN_NONE && it->text && *it->text) {
                prompt = it->text;
                break;
            }
            if (it->origin == ITEM_ORIGIN_COMPACT_SEED) seed_only = 1;
        }
    }
    if (!prompt) prompt = seed_only ? "(compacted)" : "(untitled)";
    copy_title_utf8(title, title_cap, prompt);
    copy_utf8_buf(path, path_cap, e->path);
    if (mtime) *mtime = (long long)e->mtime;
    session_loaded_free(&loaded);
    session_list_free(entries, count);
    return 0;
}

int hax__resume_session(const char *path)
{
    return resume_session_path(path);
}

int hax__session_new(void)
{
    if (!g.inited) return -1;
    if (InterlockedCompareExchange(&g.busy, 0, 0) != 0) {
        snprintf(g.last_error, sizeof g.last_error, "hax 正在运行：先等它结束或取消");
        return -1;
    }
    agent_session_reset(&g.session);
    session_log_restart();
    return 0;
}

const char *hax__session_path(void)
{
    return g.slog ? session_log_path(g.slog) : NULL;
}


