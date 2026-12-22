/* hax_md.c —— 用 hax 自带的 Markdown 渲染器把文本渲染为带 SGR 样式的 UTF-8。
 *
 * 面板一侧解析 SGR 属性做本地绘制，所以这里不做终端按列换行（width <= 0），
 * 并且固定选择 "dark" 主题，使各语义角色对应确定的 SGR 编码（见 hax_api.h）。
 */
#define _CRT_SECURE_NO_WARNINGS
#include <stdlib.h>
#include <string.h>

#include "hax_api.h"
#include "buf.h"
#include "render/ctrl_strip.h"
#include "render/markdown.h"
#include "terminal/theme.h"
#include "text/utf8_sanitize.h"
#include "xalloc.h"

static void md_append(const char *bytes, size_t n, int is_raw, void *user)
{
    (void)is_raw;
    buf_append((struct buf *)user, bytes, n);
}

char *hax_md_render(const char *markdown, int len, int width)
{
    if (!markdown) return NULL;
    if (len < 0) len = (int)strlen(markdown);

    /* Drop control bytes / malformed UTF-8 from model output before parsing it as Markdown. */
    struct ctrl_strip strip;
    ctrl_strip_init(&strip);
    char *stripped = xmalloc((size_t)len + 1);
    size_t stripped_len = ctrl_strip_feed(&strip, markdown, (size_t)len, stripped);
    char *visible = utf8_sanitize(stripped, stripped_len);
    free(stripped);

    /* Deterministic SGR set the panel maps to its own fonts and colors. */
    theme_set("dark");

    struct buf out;
    buf_init(&out);
    struct md_renderer *md = md_new(md_append, &out, width);
    if (md) {
        md_set_whole_input(md);
        md_feed(md, visible, strlen(visible));
        md_flush(md);
        md_free(md);
    }
    free(visible);
    return buf_steal(&out);
}

void hax_md_free(char *text)
{
    free(text);
}
