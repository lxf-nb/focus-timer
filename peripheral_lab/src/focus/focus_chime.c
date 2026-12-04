/*
 * focus_chime.c — 到时提示音的线程实现。
 *
 * 结构直接照搬 peripheral_lab/src/lab_game_sound.c 里已经跑通过的写法，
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

/* 三种提示音的 PCM 长度（采样数）。 */
#define TONE_DONE_SAMPLES   (CHIME_SAMPLE_RATE * 6 / 10)   /* 0.6 s */
#define TONE_ABORT_SAMPLES  (CHIME_SAMPLE_RATE * 4 / 10)   /* 0.4 s */
#define TONE_TICK_SAMPLES   (CHIME_SAMPLE_RATE / 50)       /* 0.02 s */

static struct rt_mutex s_lock;
static struct rt_thread s_thread;
static uint8_t s_stack[CHIME_THREAD_STACK];

static bool s_initialized;
static bool s_available = true;
static bool s_running;          /* 线程是否在播 */
static uint32_t s_generation;   /* 每次请求 +1 */
static int s_pending = -1;      /* 待播的 focus_chime_t，-1 表示无 */

/* ---------------------------------------------------------------- 波形 */

/* 运行时生成正弦波。每个音只有几百毫秒、总量不到 1 万采样，
 * 生成开销可以忽略；这样省掉一个 .h 里几千个数字的 PCM 数组，
 * 也省掉离线生成脚本这一环。 */
static void fill_tone(int16_t *buf, unsigned samples, unsigned freq_hz,
                      unsigned amplitude, bool fade)
{
    /* 用定点相位累加，避免每采样一次浮点除法。 */
    uint32_t phase = 0;
    uint32_t step = (uint32_t)(((uint64_t)freq_hz << 32) / CHIME_SAMPLE_RATE);

    for (unsigned i = 0; i < samples; i++) {
        /* 取相位高 8 位做查表索引，256 点正弦表。 */
        unsigned idx = (unsigned)(phase >> 24) & 0xFFu;

        /* 三角波近似正弦：比真查表省 512 B 常量，听感足够。
         * 值域 0..255 → 映射到 -amplitude..+amplitude。 */
        int tri = (idx < 128) ? (int)idx : (256 - (int)idx);
        int v = (tri * 2 - 128) * (int)amplitude / 128;

        /* 首尾各 20 ms 淡入淡出，避免爆音（扬声器会「啪」一声）。 */
        if (fade) {
            unsigned ramp = CHIME_SAMPLE_RATE / 50;   /* 20 ms */
            if (i < ramp) {
                v = v * (int)i / (int)ramp;
            } else if (i + ramp > samples) {
                v = v * (int)(samples - i) / (int)ramp;
            }
        }
        buf[i] = (int16_t)v;
        phase += step;
    }
}

/* 生成一段提示音。返回采样数，buf 由调用方提供（够长即可）。 */
static unsigned build_tone(focus_chime_t kind, int16_t *buf, unsigned cap)
{
    unsigned total = 0;

    switch (kind) {
    case FOCUS_CHIME_DONE: {
        /* 三声上行：880 / 1108 / 1318 Hz，每声 150 ms，间隔 50 ms 静音。 */
        static const unsigned freqs[3] = { 880, 1108, 1318 };
        const unsigned on = CHIME_SAMPLE_RATE * 15 / 100;
        const unsigned gap = CHIME_SAMPLE_RATE * 5 / 100;
        for (int k = 0; k < 3 && total + on + gap <= cap; k++) {
            fill_tone(buf + total, on, freqs[k], 6000, true);
            total += on;
            for (unsigned i = 0; i < gap; i++) {
                buf[total++] = 0;
            }
        }
        break;
    }
    case FOCUS_CHIME_ABORT: {
        /* 两声下行：660 / 440 Hz。 */
        static const unsigned freqs[2] = { 660, 440 };
        const unsigned on = CHIME_SAMPLE_RATE * 15 / 100;
        const unsigned gap = CHIME_SAMPLE_RATE * 5 / 100;
        for (int k = 0; k < 2 && total + on + gap <= cap; k++) {
            fill_tone(buf + total, on, freqs[k], 5000, true);
            total += on;
            for (unsigned i = 0; i < gap; i++) {
                buf[total++] = 0;
            }
        }
        break;
    }
    case FOCUS_CHIME_TICK:
    default:
        total = CHIME_SAMPLE_RATE / 50;
        if (total > cap) {
            total = cap;
        }
        fill_tone(buf, total, 1760, 3000, true);
        break;
    }
    return total;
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
    /* 最长 0.6 s，留够余量。 */
    static int16_t pcm[TONE_DONE_SAMPLES + 1];
    unsigned total = build_tone(kind, pcm, TONE_DONE_SAMPLES);
    if (total == 0) {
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

    unsigned offset = 0;
    while (offset < total && still_current(token)) {
        unsigned n = total - offset;
        if (n > CHIME_BLOCK_SAMPLES) {
            n = CHIME_BLOCK_SAMPLES;
        }
        int wrote = audio_write(client, (uint8_t *)(pcm + offset), n * sizeof(int16_t));
        if (wrote > 0) {
            offset += (unsigned)wrote / sizeof(int16_t);
            rt_thread_mdelay(1);
        } else {
            /* 缓冲满：让出 CPU，绝不忙等（chime 优先级比 UI 高）。 */
            rt_thread_mdelay(5);
        }
    }

    /* 收尾：等数据真正放完，否则 audio_close 会把尾巴截掉。 */
    if (offset > 0) {
        uint32_t drain = 0;
        audio_ioctl(client, AUDIO_IOCTL_FLUSH_TIME_MS, &drain);
        uint32_t timeline = (offset * 1000u) / CHIME_SAMPLE_RATE;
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

        play_one((focus_chime_t)kind, token);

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
