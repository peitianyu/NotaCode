/* termios.h —— Windows 兼容层：hax 的终端输入/核心只在 TUI 里用，
 * 但 terminal/input_core.h 被 file_mention.c 间接包含，这里给一个空壳让编译通过。 */
#ifndef HAX_WIN_SHIELD_TERMIOS_H
#define HAX_WIN_SHIELD_TERMIOS_H

/* 只需要一个完整类型，让 input_core.h 里的结构体能声明（实际终端操作在 Windows 构建里不进清单） */
struct termios {
    int unused;
};

#endif /* HAX_WIN_SHIELD_TERMIOS_H */
