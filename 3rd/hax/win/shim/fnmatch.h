/* fnmatch.h —— Windows 兼容层：hax 只用它做 provider wire 规则的模型名通配匹配。 */
#ifndef HAX_WIN_FNMATCH_H
#define HAX_WIN_FNMATCH_H

#ifdef __cplusplus
extern "C" {
#endif

#define FNM_NOMATCH 1
#define FNM_PATHNAME (1 << 0)
#define FNM_NOESCAPE (1 << 1)
#define FNM_CASEFOLD (1 << 4)

int hax_win_fnmatch(const char *pattern, const char *string, int flags);

#define fnmatch hax_win_fnmatch

#ifdef __cplusplus
}
#endif

#endif /* HAX_WIN_FNMATCH_H */
