/*
 * focus_main.h — 专注计时器的启动/停止入口。
 */
#ifndef FOCUS_MAIN_H
#define FOCUS_MAIN_H

#include <stdbool.h>

/* 在 littlevgl2rtt_init() 之后调用。返回 0 成功。
 * 失败时计时器不可用，但不应拖垮整个固件——调用方可以只打印错误。 */
int focus_boot(void);

/* 退出时调用（正常流程不会走到，留给测试和热重启）。 */
void focus_shutdown(void);

/* 显示/隐藏专注界面。隐藏后露出底下的 peripheral_lab 卡片，
 * 当前固件只有产品界面，focus_show 保留为空实现以兼容旧调用。 */
void focus_show(bool show);

#endif /* FOCUS_MAIN_H */
