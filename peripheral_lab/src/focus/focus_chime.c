/*
 * focus_chime.c — 到时提示音的线程实现。
 *
 * 结构沿用本工程早期阻塞式播放的写法，但改成可随时取消的流式发送，
 * 因为那套写法解决过这些具体问题（重写会重新踩一遍）：
 *
 *   1. 单槽 pending + generation
 *      只保留「最新想播的那个」，老的自动作废。generation 每次请求 +1，
 *      线程播完一块就检查自己的 token 是否还是最新的，不是就退出。
 *      这样「用户点确认」能把正在播的声音立刻掐掉，而不需要 audio_stop。
 *
 *   2. 10 ms 分块
 *      一次 audio_write 写太长，取消的响应就慢；太短则系统调用开销大。
 *      10 ms 在 16 kHz / 16 bit 单声道下正好 160 个采样 = 320 字节。
 *
 *   3. 写不进去就 mdelay(1)，写不进去连续失败就 mdelay(5)
 *      不能忙等，否则 chime 线程（优先级 18）会饿死 UI 线程（19）。
 *      注意 18 比 19 数字小 = 优先级更高，所以让出必须主动做。
 *
 *   4. 收尾要等完整时间线
 *      audio_write 返回只代表数据进了缓冲，不代表放完了。
 *      必须 AUDIO_IOCTL_FLUSH_TIME_MS + 采样数/采样率 + 余量。
 *
 *   5. 失败即静音，不改业务结果
 *      codec 打不开就置 available=false，之后所有请求直接返回。
 *      计时器照常工作，只是不响——这比因为没声音而卡死好。
 */
#include "focus_chime.h"

#include "audio_server.h"
#include "rtthread.h"

#define CHIME_SAMPLE_RATE   16000
#define CHIME_BLOCK_SAMPLES (CHIME_SAMPLE_RATE / 100)   /* 10 ms = 160 */
#define CHIME_THREAD_STACK  4096
#define CHIME_THREAD_PRIO   18
#define CHIME_THREAD_TICK   10
#define CHIME_DRAIN_MARGIN  200     /* ms，等声音真正放完的余量 */
/* 「时间到」改成闹钟式重复响：同一组三声，组间隔 1.5 s，总共最多响 30 s。
 * 用户按确认/放弃时 focus_chime_stop() 把 generation +1，循环下一拍就退出。 */
#define CHIME_REPEAT_TOTAL_MS  30000
#define CHIME_REPEAT_GAP_MS    1500
#define CHIME_REPEAT_SLICE_MS  50

static struct rt_mutex s_lock;
static struct rt_thread s_thread;
static uint8_t s_stack[CHIME_THREAD_STACK];

static bool s_initialized;
static bool s_available = true;
static bool s_inject_fail;      /* 测试注入：压一次「打不开 codec」的降级 */
static bool s_running;          /* 线程是否在播 */
static uint32_t s_generation;   /* 每次请求 +1 */
static int s_pending = -1;      /* 待播的 focus_chime_t，-1 表示无 */

/* ---------------------------------------------------------------- 波形 */

/* 一段音：freq 为 0 表示静音间隔。 */
typedef struct {
    uint16_t freq;
    uint16_t samples;
    uint16_t amplitude;
} tone_seg_t;

/* 三种提示音都用同一张表描述，播放时按段推进。
 *
 * 为什么不先拼出一整段 PCM 再播：0.6 s 的 16 kHz 单声道要 19 KB 静态
 * 缓冲，而这块板子的 RAM 要留给 LVGL。改成每 10 ms 现算 160 个采样，
 * 缓冲降到 320 B，听感完全一样——三角波是纯算术，算 160 个点的开销
 * 远小于一次 audio_write。 */
static const tone_seg_t kDone[] = {
    { 880,  2400, 6000 }, { 0, 800, 0 },
    { 1108, 2400, 6000 }, { 0, 800, 0 },
    { 1318, 2400, 6000 },
};
static const tone_seg_t kAbort[] = {
    { 660, 2400, 5000 }, { 0, 800, 0 },
    { 440, 2400, 5000 },
};
static const tone_seg_t kTick[] = {
    { 1760, 320, 3000 },
};

typedef struct {
    const tone_seg_t *seg;
    unsigned count;
    unsigned idx;        /* 当前段 */
    unsigned pos;        /* 当前段内已生成的采样数 */
    uint32_t phase;      /* 当前段的相位累加器 */
} tone_gen_t;

static void tone_begin(tone_gen_t *g, focus_chime_t kind)
{
    switch (kind) {
    case FOCUS_CHIME_ABORT:
        g->seg = kAbort;
        g->count = (unsigned)(sizeof(kAbort) / sizeof(kAbort[0]));
        break;
    case FOCUS_CHIME_TICK:
        g->seg = kTick;
        g->count = (unsigned)(sizeof(kTick) / sizeof(kTick[0]));
        break;
    case FOCUS_CHIME_DONE:
    default:
        g->seg = kDone;
        g->count = (unsigned)(sizeof(kDone) / sizeof(kDone[0]));
        break;
    }
    g->idx = 0;
    g->pos = 0;
    g->phase = 0;
}

static unsigned tone_total(const tone_gen_t *g)
{
    unsigned total = 0;
    for (unsigned i = 0; i < g->count; i++) {
        total += g->seg[i].samples;
    }
    return total;
}

/* 生成最多 want 个采样，返回实际写入数（0 表示整段已放完）。 */
static unsigned tone_next(tone_gen_t *g, int16_t *buf, unsigned want)
{
    unsigned written = 0;

    while (written < want && g->idx < g->count) {
        const tone_seg_t *s = &g->seg[g->idx];

        if (s->freq == 0) {
            /* 静音段：直接填 0，不用走相位。 */
            unsigned n = s->samples - g->pos;
            if (n > want - written) {
                n = want - written;
            }
            for (unsigned i = 0; i < n; i++) {
                buf[written++] = 0;
            }
            g->pos += n;
        } else {
            uint32_t step = (uint32_t)(((uint64_t)s->freq << 32) / CHIME_SAMPLE_RATE);
            unsigned ramp = CHIME_SAMPLE_RATE / 50;   /* 20 ms 淡入淡出 */

            while (written < want && g->pos < s->samples) {
                unsigned i = g->pos;
                /* 取相位高 8 位，三角波近似正弦：比查表省 512 B 常量。 */
                unsigned idx = (unsigned)(g->phase >> 24) & 0xFFu;
                int tri = (idx < 128) ? (int)idx : (256 - (int)idx);
                int v = (tri * 2 - 128) * (int)s->amplitude / 128;

                /* 首尾各 20 ms 渐变，避免扬声器「啪」一声。 */
                if (i < ramp) {
                    v = v * (int)i / (int)ramp;
                } else if (i + ramp > s->samples) {
                    v = v * (int)(s->samples - i) / (int)ramp;
                }

                buf[written++] = (int16_t)v;
                g->phase += step;
                g->pos++;
            }
        }

        if (g->pos >= s->samples) {
            g->idx++;
            g->pos = 0;
            g->phase = 0;
        }
    }

    return written;
}

/* ---------------------------------------------------------------- 播放 */

static bool still_current(uint32_t token)
{
    bool ok;
    rt_mutex_take(&s_lock, RT_WAITING_FOREVER);
    ok = (token == s_generation);
    rt_mutex_release(&s_lock);
    return ok;
}

static void play_one(focus_chime_t kind, uint32_t token)
{
    tone_gen_t gen;
    tone_begin(&gen, kind);

    unsigned total = tone_total(&gen);
    if (total == 0) {
        return;
    }

    if (s_inject_fail) {
        s_inject_fail = false;
        s_available = false;
        rt_kprintf("[focus] chime: injected open failure (T-07)\n");
        return;
    }

    audio_parameter_t param = { 0 };
    param.write_samplerate = CHIME_SAMPLE_RATE;
    param.write_channnel_num = 1;
    param.write_bits_per_sample = 16;
    param.write_cache_size = 4096;

    audio_client_t client = audio_open2(AUDIO_TYPE_LOCAL_MUSIC, AUDIO_TX,
                                        &param, NULL, NULL,
                                        AUDIO_DEVICE_SPEAKER);
    if (client == NULL) {
        s_available = false;
        return;
    }

    /* 统一音量，避免沿用上一次的私有音量导致忽大忽小。 */
    int volume = 10;    /* 0..15 */
    audio_server_set_private_volume(AUDIO_TYPE_LOCAL_MUSIC, (uint8_t)volume);

    /* 现算现发：block 只有 320 B，不用为整段音预留 19 KB。
     * filled/start 记录 block 里「已生成但还没全写进去」的部分，
     * 因为 audio_write 可能只吃下一部分。 */
    int16_t block[CHIME_BLOCK_SAMPLES];
    unsigned sent = 0;
    unsigned filled = 0;
    unsigned start = 0;

    while (sent < total && still_current(token)) {
        if (start >= filled) {
            filled = tone_next(&gen, block, CHIME_BLOCK_SAMPLES);
            start = 0;
            if (filled == 0) {
                break;
            }
        }

        int wrote = audio_write(client, (uint8_t *)(block + start),
                                (filled - start) * sizeof(int16_t));
        unsigned n = (wrote > 0) ? ((unsigned)wrote / sizeof(int16_t)) : 0u;
        if (n > 0) {
            start += n;
            sent += n;
            rt_thread_mdelay(1);
        } else {
            /* 缓冲满：让出 CPU，绝不忙等（chime 优先级比 UI 高）。 */
            rt_thread_mdelay(5);
        }
    }

    /* 收尾：等数据真正放完，否则 audio_close 会把尾巴截掉。 */
    if (sent > 0) {
        uint32_t drain = 0;
        audio_ioctl(client, AUDIO_IOCTL_FLUSH_TIME_MS, &drain);
        uint32_t timeline = (sent * 1000u) / CHIME_SAMPLE_RATE;
        rt_thread_mdelay((rt_int32_t)(timeline + CHIME_DRAIN_MARGIN));
    }

    audio_close(client);
}

static void chime_worker(void *arg)
{
    (void)arg;

    for (;;) {
        int kind;
        uint32_t token;

        rt_mutex_take(&s_lock, RT_WAITING_FOREVER);
        kind = s_pending;
        s_pending = -1;
        token = s_generation;
        s_running = (kind >= 0);
        rt_mutex_release(&s_lock);

        if (kind < 0) {
            rt_thread_mdelay(20);
            continue;
        }
        if (!s_available) {
            continue;
        }

        if ((focus_chime_t)kind == FOCUS_CHIME_DONE) {
            /* 闹钟式重复：一组三声 → 间隔 → 再一组，直到 30 s 或被打断。 */
            uint32_t t0 = rt_tick_get();
            while (still_current(token) && s_available) {
                play_one(FOCUS_CHIME_DONE, token);
                if (!still_current(token) || !s_available) {
                    break;
                }
                uint32_t elapsed = rt_tick_get() - t0;
                if (elapsed >= CHIME_REPEAT_TOTAL_MS) {
                    break;
                }
                /* 组间隔分片等待，确认键按下后最多 50 ms 内退出。 */
                uint32_t gap = CHIME_REPEAT_GAP_MS;
                while (gap > 0) {
                    if (!still_current(token)) {
                        break;
                    }
                    if ((rt_tick_get() - t0) >= CHIME_REPEAT_TOTAL_MS) {
                        break;
                    }
                    uint32_t step = (gap > CHIME_REPEAT_SLICE_MS) ? CHIME_REPEAT_SLICE_MS : gap;
                    rt_thread_mdelay((rt_int32_t)step);
                    gap -= step;
                }
            }
            rt_kprintf("[focus] chime: done alarm stop after %u ms\n",
                       (unsigned)(rt_tick_get() - t0));
        } else {
            play_one((focus_chime_t)kind, token);
        }

        rt_mutex_take(&s_lock, RT_WAITING_FOREVER);
        s_running = false;
        rt_mutex_release(&s_lock);
    }
}

/* ---------------------------------------------------------------- 公开接口 */

bool focus_chime_start(void)
{
    if (s_initialized) {
        return s_available;
    }
    rt_mutex_init(&s_lock, "chime", RT_IPC_FLAG_PRIO);

    rt_err_t err = rt_thread_init(&s_thread, "chime", chime_worker, NULL,
                                  s_stack, sizeof(s_stack),
                                  CHIME_THREAD_PRIO, CHIME_THREAD_TICK);
    if (err != RT_EOK) {
        s_available = false;
        return false;
    }
    rt_thread_startup(&s_thread);
    s_initialized = true;
    return true;
}

void focus_chime_play(focus_chime_t kind)
{
    if (!s_initialized) {
        return;
    }
    rt_mutex_take(&s_lock, RT_WAITING_FOREVER);
    s_pending = (int)kind;
    s_generation++;
    rt_mutex_release(&s_lock);
}

void focus_chime_stop(void)
{
    if (!s_initialized) {
        return;
    }
    rt_mutex_take(&s_lock, RT_WAITING_FOREVER);
    s_pending = -1;
    s_generation++;     /* 让正在播的那一轮立刻失效 */
    rt_mutex_release(&s_lock);
}

bool focus_chime_available(void)
{
    return s_initialized && s_available;
}

void focus_chime_inject_failure(void)
{
    s_inject_fail = true;
}

void focus_chime_end(void)
{
    if (!s_initialized) {
        return;
    }
    focus_chime_stop();
    /* 等线程把手上的那一块放完（最多一个块 + 收尾时间）。 */
    for (int i = 0; i < 100 && s_running; i++) {
        rt_thread_mdelay(10);
    }
    rt_thread_detach(&s_thread);
    s_initialized = false;
}
