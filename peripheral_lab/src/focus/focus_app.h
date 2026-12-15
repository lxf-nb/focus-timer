/*
 * focus_app.h — 把模型、存储、提示音粘在一起的应用层。
 *
 * 线程模型（改代码前先读）：
 *
 *   UI 线程（LVGL，优先级 19）
 *     - 只在 focus_ui.c 里碰 LVGL 对象
 *     - 发命令走 focus_app_cmd()，它只拿锁改模型，不碰 flash、不播音
 *     - 读显示走 focus_app_snapshot()，锁内复制一份出来
 *
 *   focus 工作线程（优先级 20，栈 3072 B，100 ms 唤醒）
 *     - 推进时间、判定到时
 *     - 到点时把结果交给 chime 线程（不自己播）
 *     - 记录落盘也在这里做（擦 flash 会关中断，不能放 UI）
 *
 *   chime 线程（优先级 18，栈 4096 B）
 *     - 只负责送 PCM，播完就睡
 *
 * 锁只保护 focus_app 内部的模型副本，粒度极小（几条赋值），
 * 不跨越任何可能阻塞的调用——这是「不要在持锁时做 I/O」的直接落实。
 */
#ifndef FOCUS_APP_H
#define FOCUS_APP_H

#include <stdbool.h>
#include <stdint.h>

#include "focus_model.h"
#include "focus_store.h"

/* 界面上最多显示最近 8 条记录（存储里保留 32 条）。 */
#define FOCUS_VIEW_REC_MAX   8

typedef struct {
    uint32_t seq;
    uint32_t ts;         /* 结束时刻 Unix 时间；0 表示当时 RTC 不可用 */
    uint16_t planned_s;
    uint16_t actual_s;
    uint8_t  result;     /* focus_rec_result_t */
} focus_view_rec_t;

/* 一份给 UI 读的只读快照。UI 每帧复制一次，不做任何计算。 */
typedef struct {
    focus_state_t state;
    uint32_t remaining_ms;
    uint32_t elapsed_ms;
    uint16_t planned_min;
    uint16_t done_today;
    uint16_t abort_today;
    uint32_t minutes_today;
    uint32_t record_count;
    bool     rtc_ok;        /* RTC 读到的时间是否可信 */
    uint32_t now_unix;      /* 当前 Unix 时间；rtc_ok 为 false 时是 0 */
    /* 最近 8 条记录，最新的在 [0]（界面直接按顺序画）。 */
    focus_view_rec_t recs[FOCUS_VIEW_REC_MAX];
    uint8_t  rec_count;
} focus_view_t;

/* 启动：初始化模型、打开存储、起工作线程与提示音线程。
 * 返回 0 成功。失败时 *why 给出原因，UI 应显示「存储不可用」而不是崩溃。 */
int focus_app_start(char *why, unsigned cap);

/* 提交一条命令（UI 线程调用，非阻塞）。返回 focus_model.h 里的错误码。 */
int focus_app_cmd(focus_cmd_t cmd);

/* 设置分钟数（UI 线程调用）。 */
int focus_app_set_minutes(uint8_t minutes);

/* 取一份快照（UI 线程调用，锁内复制）。 */
void focus_app_snapshot(focus_view_t *out);

/* 请求重放最近一次提示音（「时间到」界面上再响一次）。 */
void focus_app_replay_chime(void);

/* 停止工作线程（退出/测试用）。 */
void focus_app_stop(void);

#endif /* FOCUS_APP_H */
