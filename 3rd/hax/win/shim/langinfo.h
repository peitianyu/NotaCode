/* langinfo.h —— Windows 兼容层：hax 只用 nl_langinfo(CODESET) 判断当前 locale 是否 UTF-8。 */
#ifndef HAX_WIN_LANGINFO_H
#define HAX_WIN_LANGINFO_H

#ifdef __cplusplus
extern "C" {
#endif

#ifndef CODESET
#define CODESET 14
#endif

const char *hax_win_nl_langinfo(int item);

#define nl_langinfo hax_win_nl_langinfo

#ifdef __cplusplus
}
#endif

#endif /* HAX_WIN_LANGINFO_H */
