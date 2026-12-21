/* jansson_config.h —— mingw-w64 (gcc) 静态构建用手写配置（来自 jansson-2.14 的 .in 模板）。
 * 需要重新生成时见 build-win.ps1 -Target lib 的说明。 */
#ifndef JANSSON_CONFIG_H
#define JANSSON_CONFIG_H

/* jansson 的内部头文件（utf.h / jansson_private.h）习惯靠 HAVE_STDINT_H 决定是否包含它，
 * 而有些 .c 在包含内部头之前就用到 uint32_t / int32_t，所以这里直接包含。 */
#ifndef HAVE_STDINT_H
#define HAVE_STDINT_H 1
#endif
#include <stdint.h>

#ifdef __cplusplus
#define JSON_INLINE inline
#else
#define JSON_INLINE inline
#endif

#define JSON_INTEGER_IS_LONG_LONG 1
#define JSON_HAVE_LOCALECONV 1
/* jansson_private.h / utf.h 靠它决定是否包含 <stdint.h> */
#ifndef HAVE_STDINT_H
#define HAVE_STDINT_H 1
#endif
#define JSON_HAVE_ATOMIC_BUILTINS 1
#define JSON_HAVE_SYNC_BUILTINS 0

#define JSON_PARSER_MAX_DEPTH 2048

#endif
