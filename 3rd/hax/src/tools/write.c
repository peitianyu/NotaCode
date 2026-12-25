/* SPDX-License-Identifier: MIT */
#include <jansson.h>
#include <stddef.h>
#include <stdlib.h>

#include "tool.h"
#include "tool_schema.h"
#include "xalloc.h"
#include "system/fs.h"
#include "system/path.h"
#include "system/wsl.h"
#include "system/ssh.h"
#include "tools/path_preprocess.h"

static size_t count_lines(const char *content, size_t content_len)
{
    if (content_len == 0)
        return 0;

    size_t line_count = content[content_len - 1] == '\n' ? 0 : 1;
    for (size_t i = 0; i < content_len; i++) {
        if (content[i] == '\n')
            line_count++;
    }
    return line_count;
}

static char *run(const char *args_json, struct tool_run_ctx *ctx)
{
    json_error_t json_error;
    json_t *root = json_loads(args_json ? args_json : "{}", 0, &json_error);
    if (!root)
        return xasprintf("invalid arguments: %s", json_error.text);

    char *result = NULL;
    char *path = NULL;
    char *local_path = NULL;
    const char *raw_path = json_string_value(json_object_get(root, "path"));
    json_t *content_json = json_object_get(root, "content");
    if (!raw_path || !*raw_path) {
        result = xstrdup("missing 'path' argument");
        goto out;
    }
    if (!json_is_string(content_json)) {
        result = xstrdup("missing 'content' argument");
        goto out;
    }

    const char *content = json_string_value(content_json);
    size_t content_len = json_string_length(content_json);
    int created = 0;

    if (ssh_env_active()) {
        /* SSH 环境：远端读写经宿主回调；diff 用下载的旧内容计算 */
        path = ssh_env_expand_path(raw_path);
        if (!path) {
            result = xasprintf("%s: cannot resolve the remote path (remote working directory "
                               "unknown); pass an absolute path such as /home/<user>/...",
                               raw_path);
            goto out;
        }
        char *old_data = NULL;
        size_t old_len = 0;
        char *read_err = NULL;
        if (ssh_env_read_file(path, &old_data, &old_len, &read_err) != 0) {
            free(read_err);
            old_data = NULL;
            old_len = 0;
        }
        char *write_err = NULL;
        if (ssh_env_write_file(path, content, content_len, &created, &write_err) != 0) {
            result = write_err ? write_err : xasprintf("error writing %s", path);
            free(old_data);
            goto out;
        }
        result = fs_compute_write_diff(path, old_data ? old_data : "", old_len,
                                       old_data != NULL, content, content_len);
        free(old_data);
    } else {
        /* WSL 环境：POSIX 路径换算成本机路径做 I/O，提示里保留模型给的写法 */
        local_path = wsl_path_to_local(raw_path);
        if (wsl_env_active()) {
            if (!local_path && raw_path[0] == '~') {
                result = xasprintf("%s: cannot expand '~' in WSL mode; pass an absolute path such as "
                                   "/mnt/<drive>/... or /home/<user>/...",
                                   raw_path);
                goto out;
            }
            path = xstrdup(raw_path);
        } else {
            path = path_expand_home(raw_path);
        }
        const char *fs_path = local_path ? local_path : path;
        char *error = NULL;
        result = fs_write_with_diff(fs_path, content, content_len, &error, &created);
        if (error) {
            free(result);
            result = error;
            goto out;
        }
    }

    if (created) {
        free(result);
        /* The streamed preview already carries new-file content in the user-facing history. */
        if (ctx && ctx->display && content_len > 0) {
            ctx->display(content, content_len, ctx->display_data);
            ctx->output_summarizes_display = 1;
        }

        size_t line_count = count_lines(content, content_len);
        if (content_len == 0) {
            result = xasprintf("created %s (empty)", path);
        } else {
            result =
                xasprintf("created %s (%zu line%s, %zu byte%s)", path, line_count,
                          line_count == 1 ? "" : "s", content_len, content_len == 1 ? "" : "s");
        }
    }

out:
    free(local_path);
    free(path);
    json_decref(root);
    return result;
}

static const char WRITE_DESCRIPTION[] =
    "Write a file, replacing it entirely (creating it if needed). Parent directories are created "
    "automatically.";

static const struct tool_param WRITE_PARAMS[] = {
    {.name = "path", .type = "string", .required = 1, .description = "Path to the file."},
    {.name = "content",
     .type = "string",
     .required = 1,
     .description = "Full new contents of the file."},
};

const struct tool TOOL_WRITE = {
    .def = {.name = "write",
            .description = WRITE_DESCRIPTION,
            .params = WRITE_PARAMS,
            .n_params = sizeof(WRITE_PARAMS) / sizeof(WRITE_PARAMS[0])},
    .run = run,
    .preprocess_args = tool_relativize_path_args,
    .display = {.arg_name = "path", .output_style = TOOL_OUTPUT_UNIFIED_DIFF},
};
