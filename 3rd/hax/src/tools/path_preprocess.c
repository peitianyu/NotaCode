/* SPDX-License-Identifier: MIT */
#include "tools/path_preprocess.h"

#include <jansson.h>
#include <limits.h>
#include <stdlib.h>
#include <unistd.h>

#include "system/path.h"
#include "system/ssh.h"
#include "xalloc.h"

char *tool_relativize_path_args(const char *args_json)
{
    if (!args_json)
        return NULL;

    json_t *root = json_loads(args_json, 0, NULL);
    if (!root)
        return NULL;

    char *rewritten_args = NULL;
    const char *path = json_string_value(json_object_get(root, "path"));
    if (!path)
        goto out;

    /* SSH 模式下以远端工作目录为基准（本机 HOME 的 ~ 展开对远端地址无效） */
    const int ssh = ssh_env_active();
    char *expanded_path = ssh ? xstrdup(path) : path_expand_home(path);
    char cwd[PATH_MAX];
    char *relative_path = NULL;
    if (ssh) {
        const char *ssh_cwd = ssh_env_cwd();
        if (ssh_cwd && *ssh_cwd)
            relative_path = path_relativize(expanded_path, ssh_cwd);
    } else if (getcwd(cwd, sizeof(cwd))) {
        relative_path = path_relativize(expanded_path, cwd);
    }
    free(expanded_path);
    if (!relative_path)
        goto out;

    json_object_set_new(root, "path", json_string(relative_path));
    free(relative_path);
    rewritten_args = json_dumps(root, JSON_COMPACT);

out:
    json_decref(root);
    return rewritten_args;
}
