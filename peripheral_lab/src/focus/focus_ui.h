/*
 * focus_ui.h — 专注计时器的界面（只在 LVGL 线程中调用）。
 *
 * 界面结构：
 *   首页  大号 mm:ss + 时长加减 + START
 *   运行中 大号 mm:ss + PAUSE / 放弃
 *   暂停   大号 mm:ss + RESUME / 放弃
 *   时间到 mm:ss 归零 + 「时间到」 + 再响一次 / 确认
 *   放弃确认 遮罩层 + 「确定放弃？」 + 继续 / 放弃
 *   记录   今日汇总 + 最近 8 条
 *
 * 所有数字都来自 focus_app_snapshot() 的一份拷贝，UI 不做任何时间计算。
 */
#ifndef FOCUS_UI_H
#define FOCUS_UI_H

#include <stdbool.h>

/* 创建界面并启动刷新定时器。返回首页对象。 */
void focus_ui_create(void);

/* 显示/隐藏整个专注模块（用于从主界面进入和返回）。 */
void focus_ui_show(bool show);

/* 显示/隐藏记录页（首页右上角按钮或左滑进入，返回键或右滑退出）。 */
void focus_ui_show_records(bool show);

/* 销毁（退出时）。 */
void focus_ui_destroy(void);

#endif /* FOCUS_UI_H */
