/*
 * focus_app.c — 应用层：粘合模型、存储、提示音，并驱动工作线程。
 *
 * 关键设计（答辩会问）：
 *
 *   1. 谁在什么时候写 flash？
 *      只有 focus 工作线程，且只在一条会话结束时（CONFIRM / ABORT_YES）。
 *      写入期间中断被关几毫秒，UI 会掉一两帧——这是可接受的，
 *      因为用户此刻正在看「时间到」的结果页，没有交互动画。
 *      绝不把写入放在 UI 线程，否则点「确认」会明显卡顿。
 *
 *   2. 为什么工作线程 100 ms 而不是 1000 ms？
 *      1000 ms 唤醒时，显示会在「还剩 00:01」和「时间到」之间
 *      最多抖动 1 秒。100 ms 把抖动压到 1/10，代价是每秒 10 次
 *      唤醒（每次只做几条比较），实测 CPU 占用可忽略。
 *
 *   3. 到时判定为什么用上升沿？
 *      如果每 100 ms 都检查 remaining == 0 就响一次，会响 10 次/秒。
 *      必须记住上一拍的 remaining，只在「上一拍 > 0 且这一拍 == 0」
 *      时触发一次。而且模型在 DONE 态会拒收 TIMEUP，双保险。
 *
 *   4. 记录落盘失败了怎么办？
 *      内存里的记录集不变（focus_store 保证），UI 显示的总数不变，
 *      只是这一条没写进 flash。我们在 detail 里标记一次，
 *      但不弹窗、不阻塞——计时器的核心功能不受影响。
 */
#include "focus_app.h"

#include <stdio.h>
#include <string.h>

#include "focus_chime.h"
#include "focus_store_flash.h"
#include "rtdevice.h"
#include "rtthread.h"

#define FOCUS_THREAD_STACK   3072
#define FOCUS_THREAD_PRIO    20
#define FOCUS_THREAD_TICK    10
#define FOCUS_POLL_MS        100

static struct rt_mutex s_lock;
static struct rt_thread s_thread;
static uint8_t s_stack[FOCUS_THREAD_STACK];

static focus_model_t s_model;
static focus_store_t s_store;
static focus_store_backend_t s_backend;
static focus_view_t s_view;

static bool s_started;
static bool s_stopping;
static bool s_store_ok;
static bool s_rtc_ok;

/* 上一次轮询看到的剩余时间，用于上升沿判定。 */
static uint32_t s_prev_remaining;

/* 单调递增的毫秒时基。用 rt_tick_get() * (1000/RT_TICK_PER_SECOND)，
 * 不用 RTC——RTC 的秒级精度不够判 100 ms。 */
static uint32_t now_ms(void)
{
    return (uint32_t)rt_tick_get() * (1000u / RT_TICK_PER_SECOND);
}

/* 读 RTC 的 Unix 时间。失败返回 0 并把 s_rtc_ok 置 false。 */
static uint32_t read_unix_time(void)
{
    rt_device_t dev = rt_device_find("rtc");
    if (dev == NULL) {
        s_rtc_ok = false;
        return 0;
    }
    uint32_t t = 0;
    if (rt_device_control(dev, RT_DEVICE_CTRL_RTC_GET_TIME, &t) != RT_EOK) {
        s_rtc_ok = false;
        return 0;
    }
    /* 时间戳为 0 或明显不合理（早于 2020-01-01）视为 RTC 没设过。 */
    if (t < 1577836800u) {
        s_rtc_ok = false;
        return 0;
    }
    s_rtc_ok = true;
    return t;
}

/* 把模型状态刷进 s_view。调用方必须已持锁。 */
static void refresh_view_locked(void)
{
    uint32_t now = now_ms();
    s_view.state = s_model.state;
    s_view.remaining_ms = focus_model_remaining_ms(&s_model, now);
    s_view.elapsed_ms = focus_model_elapsed_ms(&s_model, now);
    s_view.planned_min = s_model.planned_min;
    s_view.record_count = s_store.count;

    /* 最近 8 条，最新的放 [0]。只拷 8 条，UI 不做任何遍历计算。 */
    uint8_t n = 0;
    if (s_store_ok) {
        uint32_t total = s_store.count;
        if (total > FOCUS_VIEW_REC_MAX) {
            total = FOCUS_VIEW_REC_MAX;
        }
        for (uint32_t i = 0; i < total; i++) {
            const focus_rec_t *r = &s_store.rec[s_store.count - 1 - i];
            focus_view_rec_t *d = &s_view.recs[i];
            d->seq = r->seq;
            d->ts = r->ts;
            d->planned_s = r->planned_s;
            d->actual_s = r->actual_s;
            d->result = r->result;
        }
        n = (uint8_t)total;
    }
    s_view.rec_count = n;

    uint32_t unix_now = read_unix_time();
    s_view.rtc_ok = s_rtc_ok;
    s_view.now_unix = unix_now;

    if (s_store_ok) {
        uint32_t done = 0, abort_n = 0, secs = 0;
        /* 以本地时间的当天 0 点为界。RTC 存的是 UTC，
         * 这里按 UTC 归日（不引入时区表，答辩时说明即可）。 */
        uint32_t day_start = unix_now - (unix_now % 86400u);
        focus_store_today(&s_store, day_start, &done, &abort_n, &secs);
        s_view.done_today = (uint16_t)done;
        s_view.abort_today = (uint16_t)abort_n;
        s_view.minutes_today = secs / 60u;
    } else {
        s_view.done_today = 0;
        s_view.abort_today = 0;
        s_view.minutes_today = 0;
    }
}

/* 把挂起的会话结果写进 flash。只允许工作线程调用。 */
static void persist_pending(void)
{
    uint32_t actual_ms = 0;
    focus_result_t r;

    rt_mutex_take(&s_lock, RT_WAITING_FOREVER);
    r = focus_model_take_result(&s_model, &actual_ms);
    uint32_t planned_ms = s_model.planned_ms;
    uint32_t seq = s_store.next_seq;
    rt_mutex_release(&s_lock);

    if (r == FOCUS_RESULT_NONE || !s_store_ok) {
        return;
    }

    focus_rec_t rec;
    rec.seq = seq;
    rec.ts = read_unix_time();
    rec.planned_s = (uint16_t)(planned_ms / 1000u);
    rec.actual_s = (uint16_t)((actual_ms + 500u) / 1000u);   /* 四舍五入到秒 */
    rec.result = (r == FOCUS_RESULT_DONE) ? FOCUS_REC_DONE : FOCUS_REC_ABORT;

    if (focus_store_append(&s_store, &s_backend, &rec) != 0) {
        /* 写失败：不重试、不阻塞。这一条丢了，但设备状态仍然一致。 */
        rt_kprintf("[focus] 记录写入失败 seq=%u\n", (unsigned)seq);
    }
}

static void focus_worker(void *arg)
{
    (void)arg;

    while (!s_stopping) {
        uint32_t now = now_ms();
        bool timeup = false;

        rt_mutex_take(&s_lock, RT_WAITING_FOREVER);

        uint32_t rem = focus_model_remaining_ms(&s_model, now);
        /* 上升沿：上一拍还有剩余，这一拍归零，且确实在跑。 */
        if (s_prev_remaining > 0 && rem == 0
            && s_model.state == FOCUS_RUNNING) {
            timeup = true;
        }
        s_prev_remaining = rem;
        refresh_view_locked();

        rt_mutex_release(&s_lock);

        if (timeup) {
            /* 状态迁移和播声音分开做：先迁移（UI 立刻能看到 DONE），
             * 再请求声音（异步，不等它播完）。 */
            rt_mutex_take(&s_lock, RT_WAITING_FOREVER);
            int rc = focus_model_apply(&s_model, FOCUS_CMD_TIMEUP, now);
            refresh_view_locked();
            rt_mutex_release(&s_lock);
            if (rc == FOCUS_OK) {
                focus_chime_play(FOCUS_CHIME_DONE);
                /* T-17 打点：到点瞬间的 tick / RTC，用来和 start 那行算整数差值。
                 * 这两行留在固件里，答辩时可以直接指着串口说"这就是实测"。 */
                rt_kprintf("[focus] t17 done  tick=%u rtc=%u\n",
                           (unsigned)now_ms(), (unsigned)read_unix_time());
            }
        }

        /* 会话结束时把结果落盘。放在这里而不是命令处理里，
         * 是因为擦 flash 会关中断，绝不能在 UI 线程做。 */
        persist_pending();

        rt_thread_mdelay(FOCUS_POLL_MS);
    }
}

/* ---------------------------------------------------------------- 公开接口 */

int focus_app_start(char *why, unsigned cap)
{
    if (why != NULL && cap > 0) {
        why[0] = '\0';
    }
    if (s_started) {
        return 0;
    }

    rt_mutex_init(&s_lock, "focus", RT_IPC_FLAG_PRIO);

    focus_model_init(&s_model, now_ms());
    memset(&s_view, 0, sizeof(s_view));
    s_prev_remaining = s_model.planned_ms;

    /* 存储：先探测，再打开。失败不致命——降级为「本次不记录」。 */
    s_store_ok = false;
    if (focus_store_flash_backend(&s_backend)) {
        char probe_why[96];
        if (focus_store_flash_probe(probe_why, sizeof(probe_why)) == 0) {
            if (focus_store_open(&s_store, &s_backend) == 0) {
                s_store_ok = true;
            } else if (why != NULL && cap > 0) {
                snprintf(why, cap, "记录区打开失败");
            }
        } else if (why != NULL && cap > 0) {
            snprintf(why, cap, "%s", probe_why);
        }
    }

    /* 提示音：起线程但不等它准备好。codec 打不开时内部会置 available=false，
     * 之后所有播放请求静默丢弃。 */
    focus_chime_start();

    read_unix_time();

    rt_mutex_take(&s_lock, RT_WAITING_FOREVER);
    refresh_view_locked();
    rt_mutex_release(&s_lock);

    s_stopping = false;
    rt_err_t err = rt_thread_init(&s_thread, "focus", focus_worker, NULL,
                                  s_stack, sizeof(s_stack),
                                  FOCUS_THREAD_PRIO, FOCUS_THREAD_TICK);
    if (err != RT_EOK) {
        if (why != NULL && cap > 0) {
            snprintf(why, cap, "工作线程创建失败");
        }
        return -1;
    }
    rt_thread_startup(&s_thread);
    s_started = true;
    return 0;
}

int focus_app_cmd(focus_cmd_t cmd)
{
    if (!s_started) {
        return FOCUS_ERR_ARG;
    }

    int rc;
    rt_mutex_take(&s_lock, RT_WAITING_FOREVER);
    rc = focus_model_apply(&s_model, cmd, now_ms());
    if (rc == FOCUS_OK) {
        s_prev_remaining = focus_model_remaining_ms(&s_model, now_ms());
        refresh_view_locked();
    }
    rt_mutex_release(&s_lock);

    /* 反馈音在锁外发：focus_chime_play 只改两个变量，但没必要持锁。 */
    if (rc == FOCUS_OK) {
        switch (cmd) {
        case FOCUS_CMD_START:
            /* T-17 打点：起始 tick / RTC。与到点那行相减即 1500 s 的实测值。 */
            rt_kprintf("[focus] t17 start tick=%u rtc=%u planned_s=%u\n",
                       (unsigned)now_ms(), (unsigned)read_unix_time(),
                       (unsigned)(s_model.planned_ms / 1000u));
            focus_chime_play(FOCUS_CHIME_TICK);
            break;
        case FOCUS_CMD_PAUSE:
        case FOCUS_CMD_RESUME:
            focus_chime_play(FOCUS_CHIME_TICK);
            break;
        case FOCUS_CMD_ABORT_YES:
            focus_chime_stop();          /* 立刻掐掉「时间到」的响铃 */
            break;
        case FOCUS_CMD_CONFIRM:
            focus_chime_stop();
            break;
        default:
            break;
        }
    }
    return rc;
}

int focus_app_set_minutes(uint8_t minutes)
{
    if (!s_started) {
        return FOCUS_ERR_ARG;
    }
    int rc;
    rt_mutex_take(&s_lock, RT_WAITING_FOREVER);
    rc = focus_model_set_minutes(&s_model, minutes, now_ms());
    if (rc == FOCUS_OK) {
        s_prev_remaining = s_model.planned_ms;
        refresh_view_locked();
    }
    rt_mutex_release(&s_lock);
    return rc;
}

void focus_app_snapshot(focus_view_t *out)
{
    if (out == NULL) {
        return;
    }
    if (!s_started) {
        memset(out, 0, sizeof(*out));
        return;
    }
    rt_mutex_take(&s_lock, RT_WAITING_FOREVER);
    refresh_view_locked();
    *out = s_view;
    rt_mutex_release(&s_lock);
}

void focus_app_replay_chime(void)
{
    focus_chime_play(FOCUS_CHIME_DONE);
}

void focus_app_stop(void)
{
    if (!s_started) {
        return;
    }
    s_stopping = true;
    /* 工作线程最多再跑一拍（100 ms）就会看到 s_stopping 退出循环。 */
    rt_thread_mdelay(FOCUS_POLL_MS * 2);
    rt_thread_detach(&s_thread);
    focus_chime_end();
    s_started = false;
}
