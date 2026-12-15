/*
 * focus_chime.h — 到时提示音（独立线程送音，绝不阻塞 UI）。
 *
 * 为什么单独一个线程：
 *   lab_audio_play() 内部是 while (offset < samples) 的阻塞循环，
 *   在 UI 线程调用会让整个界面卡住 0.5 秒以上，触摸事件全部丢失。
 *   LVGL 的刷新也会停。这是手册点名要避免的「阻塞播放」。
 *
 * 为什么不用现成的 lab_audio_play：
 *   它按 lab_id_t 播放，且不能在播放中途取消。这里需要
 *   「用户点确认 → 立刻静音」，所以自己管一个 generation 计数。
 */
#ifndef FOCUS_CHIME_H
#define FOCUS_CHIME_H

#include <stdbool.h>

typedef enum {
    FOCUS_CHIME_DONE = 0,   /* 时间到：三声上行短音 */
    FOCUS_CHIME_ABORT,      /* 放弃确认：两声下行短音 */
    FOCUS_CHIME_TICK        /* 按键反馈：一声极短音 */
} focus_chime_t;

/* 起线程。失败返回 false（此时所有播放请求静默丢弃，业务不受影响）。 */
bool focus_chime_start(void);

/* 请求播放（非阻塞，UI 线程可调）。重复调用会替换掉还没播的那个。 */
void focus_chime_play(focus_chime_t kind);

/* 立刻静音（用户点了确认/取消）。 */
void focus_chime_stop(void);

/* 停线程。 */
void focus_chime_end(void);

/* 音频是否可用（codec 打开失败时为 false）。 */
bool focus_chime_available(void);

/* 测试用：让下一次播放强制走「codec 打不开」的降级分支（T-07），只生效一次。 */
void focus_chime_inject_failure(void);

#endif /* FOCUS_CHIME_H */
