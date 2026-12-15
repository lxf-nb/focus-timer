/*
 * focus_model_test.c — 主机单元测试（不需要开发板、不需要 SDK）。
 *
 * 覆盖：
 *   T-11  状态迁移穷举：5 个状态 × 9 条命令 = 45 组，全部断言
 *         期望结果 + 「被拒绝时字段一个都不改」
 *   T-15  mm:ss 格式化边界与向上取整
 *   时间账本的准确性：不累积误差、暂停/继续、tick 回绕
 *   记录交接：take_result 只交付一次
 *
 * 编译（Windows MinGW 或任意 gcc）：
 *   gcc -std=c11 -Wall -Wextra -I../src/focus focus_model_test.c \
 *       ../src/focus/focus_model.c -o focus_model_test && ./focus_model_test
 * 或直接跑 tests/run_host_tests.sh
 */
#include "focus_model.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

/* ---------------------------------------------------------------- 辅助 */

static int g_checks;
static int g_failures;

#define CHECK(cond) do {                                                   \
    g_checks++;                                                            \
    if (!(cond)) {                                                         \
        g_failures++;                                                      \
        printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);             \
    }                                                                      \
} while (0)

#define CHECK_EQ(a, b) do {                                                \
    long _a = (long)(a), _b = (long)(b);                                   \
    g_checks++;                                                            \
    if (_a != _b) {                                                        \
        g_failures++;                                                      \
        printf("FAIL %s:%d  %s == %s  (%ld vs %ld)\n",                     \
               __FILE__, __LINE__, #a, #b, _a, _b);                        \
    }                                                                      \
} while (0)

/* 把模型驱动到指定状态，返回所用时间。 */
static uint32_t drive_to(focus_model_t *m, focus_state_t target)
{
    uint32_t now = 0;
    focus_model_init(m, now);

    if (target == FOCUS_READY) {
        return now;
    }
    /* 所有非 READY 状态都从 START 开始。 */
    assert(focus_model_apply(m, FOCUS_CMD_START, now) == FOCUS_OK);

    if (target == FOCUS_RUNNING) {
        return now;
    }
    if (target == FOCUS_PAUSED) {
        now += 1000;
        assert(focus_model_apply(m, FOCUS_CMD_PAUSE, now) == FOCUS_OK);
        return now;
    }
    if (target == FOCUS_CONFIRM_ABORT) {
        now += 1000;
        assert(focus_model_apply(m, FOCUS_CMD_STOP, now) == FOCUS_OK);
        return now;
    }
    if (target == FOCUS_DONE) {
        /* 直接把时基推到计划时长之后，再发 TIMEUP。 */
        now = m->planned_ms;
        assert(focus_model_apply(m, FOCUS_CMD_TIMEUP, now) == FOCUS_OK);
        return now;
    }
    assert(0 && "unreachable");
    return now;
}

/* ---------------------------------------------------------------- T-11 */

/* 期望结果表：expected[state][cmd]。1 = 应接受，0 = 应拒绝。
 * SET_MIN 一列全是 0：它必须走 focus_model_set_minutes()。 */
static const int kExpect[FOCUS_STATE_COUNT][FOCUS_CMD_COUNT] = {
    /* READY          START PAUSE RESUME STOP CONFIRM ABORT_Y ABORT_N TIMEUP SET_MIN */
    /* READY         */ { 1, 0, 0, 0, 0, 0, 0, 0, 0 },
    /* RUNNING       */ { 0, 1, 0, 1, 0, 0, 0, 1, 0 },
    /* PAUSED        */ { 0, 0, 1, 1, 0, 0, 0, 0, 0 },
    /* DONE          */ { 0, 0, 0, 0, 1, 0, 0, 0, 0 },
    /* CONFIRM_ABORT */ { 0, 0, 0, 0, 0, 1, 1, 0, 0 },
};

/* 每个 (状态, 命令) 组合接受后应迁移到的状态；拒绝时为 -1（不检查）。 */
static const int kNext[FOCUS_STATE_COUNT][FOCUS_CMD_COUNT] = {
    /* READY         */ { FOCUS_RUNNING, -1, -1, -1, -1, -1, -1, -1, -1 },
    /* RUNNING       */ { -1, FOCUS_PAUSED, -1, FOCUS_CONFIRM_ABORT, -1, -1, -1, FOCUS_DONE, -1 },
    /* PAUSED        */ { -1, -1, FOCUS_RUNNING, FOCUS_CONFIRM_ABORT, -1, -1, -1, -1, -1 },
    /* DONE          */ { -1, -1, -1, -1, FOCUS_READY, -1, -1, -1, -1 },
    /* CONFIRM_ABORT */ { -1, -1, -1, -1, -1, FOCUS_READY, -1, -1, -1 },
};

static void test_transition_matrix(void)
{
    for (int s = 0; s < FOCUS_STATE_COUNT; s++) {
        for (int c = 0; c < FOCUS_CMD_COUNT; c++) {
            focus_model_t m;
            uint32_t now = drive_to(&m, (focus_state_t)s);

            /* 记录迁移前的整份字节，用于验证「拒绝时一个字段都不改」。 */
            focus_model_t before = m;
            int rc = focus_model_apply(&m, (focus_cmd_t)c, now);

            int expect_ok = kExpect[s][c];
            if (expect_ok) {
                CHECK_EQ(rc, FOCUS_OK);
            } else {
                /* SET_MIN 走参数错误码，其余走 BUSY。 */
                CHECK_EQ(rc, (c == FOCUS_CMD_SET_MIN) ? FOCUS_ERR_ARG : FOCUS_ERR_BUSY);
                /* 关键断言：被拒绝的命令不得改动任何字段。 */
                CHECK(memcmp(&before, &m, sizeof(m)) == 0);
            }

            if (expect_ok && kNext[s][c] >= 0) {
                CHECK_EQ((int)m.state, kNext[s][c]);
            }

            if (!expect_ok) {
                printf("  reject %-13s on %-13s -> %s\n",
                       focus_cmd_name((focus_cmd_t)c),
                       focus_state_name((focus_state_t)s),
                       rc == FOCUS_ERR_ARG ? "ERR_ARG" : "ERR_BUSY");
            }
        }
    }
    printf("PASS: T-11 状态迁移穷举（%d 组）\n",
           FOCUS_STATE_COUNT * FOCUS_CMD_COUNT);
}

/* ---------------------------------------------------------------- 时间账本 */

static void test_time_ledger(void)
{
    focus_model_t m;
    focus_model_init(&m, 0);
    focus_model_set_minutes(&m, 25, 0);

    /* 开始时剩余 = 计划时长。 */
    focus_model_apply(&m, FOCUS_CMD_START, 1000);
    CHECK_EQ(focus_model_remaining_ms(&m, 1000), 25u * 60u * 1000u);

    /* 走 10 分钟。 */
    CHECK_EQ(focus_model_remaining_ms(&m, 1000 + 600000), 15u * 60u * 1000u);

    /* 线程晚醒：一次跳 300 ms 也不丢账。 */
    CHECK_EQ(focus_model_remaining_ms(&m, 1000 + 600300), 15u * 60u * 1000u - 300);

    /* 暂停：剩余冻结，即使时间继续走。 */
    focus_model_apply(&m, FOCUS_CMD_PAUSE, 1000 + 600000);
    CHECK_EQ(focus_model_remaining_ms(&m, 1000 + 900000), 15u * 60u * 1000u);
    CHECK_EQ(focus_model_elapsed_ms(&m, 1000 + 900000), 600000);

    /* 继续：从暂停时的值接着走，暂停的 5 分钟不计入。 */
    focus_model_apply(&m, FOCUS_CMD_RESUME, 1000 + 900000);
    CHECK_EQ(focus_model_remaining_ms(&m, 1000 + 900000), 15u * 60u * 1000u);
    CHECK_EQ(focus_model_remaining_ms(&m, 1000 + 960000), 14u * 60u * 1000u);

    /* 归零后钳位到 0，不出现负数回绕。 */
    CHECK_EQ(focus_model_remaining_ms(&m, 1000 + 10000000), 0u);

    /* 反复暂停/继续 100 次，总误差必须为 0（因为记的是绝对差）。 */
    focus_model_init(&m, 0);
    focus_model_set_minutes(&m, 25, 0);
    focus_model_apply(&m, FOCUS_CMD_START, 0);
    uint32_t t = 0;
    for (int i = 0; i < 100; i++) {
        t += 1000;
        focus_model_apply(&m, FOCUS_CMD_PAUSE, t);
        t += 7000;                        /* 暂停 7 秒，不该计入 */
        focus_model_apply(&m, FOCUS_CMD_RESUME, t);
    }
    CHECK_EQ(focus_model_elapsed_ms(&m, t), 100u * 1000u);
    CHECK_EQ(focus_model_remaining_ms(&m, t), 25u * 60u * 1000u - 100000u);

    printf("PASS: 时间账本（不累积误差、暂停冻结、归零钳位、100 次暂停/继续）\n");
}

static void test_tick_wrap(void)
{
    focus_model_t m;
    focus_model_init(&m, 0);
    focus_model_set_minutes(&m, 1, 0);

    /* 从接近 uint32 上限处开始，跨过回绕点。 */
    uint32_t start = 0xFFFFFF00u;   /* 距回绕 256 ms */
    focus_model_apply(&m, FOCUS_CMD_START, start);

    /* 跨回绕后走了 1000 ms：0xFFFFFF00 + 1000 在无符号下回绕。 */
    uint32_t now = start + 1000u;
    CHECK_EQ(focus_model_elapsed_ms(&m, now), 1000u);
    CHECK_EQ(focus_model_remaining_ms(&m, now), 60000u - 1000u);

    printf("PASS: rt_tick 回绕（无符号减法天然正确）\n");
}

/* ---------------------------------------------------------------- T-15 */

static void test_format(void)
{
    char buf[16];

    CHECK_EQ(focus_format_mmss(25u * 60u * 1000u, buf, sizeof(buf)), 5);
    CHECK(strcmp(buf, "25:00") == 0);

    /* 向上取整：剩 1 ms 显示 00:01，不闪 00:00。 */
    focus_format_mmss(1, buf, sizeof(buf));
    CHECK(strcmp(buf, "00:01") == 0);

    focus_format_mmss(0, buf, sizeof(buf));
    CHECK(strcmp(buf, "00:00") == 0);

    /* 1499000 ms = 24:59 整（1499 秒）→ 24:59。 */
    focus_format_mmss(1499000, buf, sizeof(buf));
    CHECK(strcmp(buf, "24:59") == 0);

    /* 59999 ms → 向上取整 60 秒 → 01:00。 */
    focus_format_mmss(59999, buf, sizeof(buf));
    CHECK(strcmp(buf, "01:00") == 0);

    /* 99 分钟上限。 */
    focus_format_mmss(99u * 60u * 1000u, buf, sizeof(buf));
    CHECK(strcmp(buf, "99:00") == 0);

    /* 缓冲区不足必须返回 -1，不能越界写。 */
    CHECK_EQ(focus_format_mmss(1000, buf, 5), -1);
    CHECK_EQ(focus_format_mmss(1000, NULL, 16), -1);

    /* 汇总用的分钟数。 */
    focus_format_minutes(0, buf, sizeof(buf));
    CHECK(strcmp(buf, "0") == 0);
    focus_format_minutes(59, buf, sizeof(buf));
    CHECK(strcmp(buf, "0") == 0);
    focus_format_minutes(60, buf, sizeof(buf));
    CHECK(strcmp(buf, "1") == 0);
    focus_format_minutes(25u * 60u, buf, sizeof(buf));
    CHECK(strcmp(buf, "25") == 0);

    printf("PASS: T-15 mm:ss 格式化（向上取整、边界、缓冲不足）\n");
}

/* ---------------------------------------------------------------- 分钟数 */

static void test_set_minutes(void)
{
    focus_model_t m;
    focus_model_init(&m, 0);

    CHECK_EQ(m.planned_min, FOCUS_DEFAULT_MINUTES);
    CHECK_EQ(focus_model_set_minutes(&m, 1, 0), FOCUS_OK);
    CHECK_EQ(m.planned_ms, 60000u);
    CHECK_EQ(focus_model_set_minutes(&m, 99, 0), FOCUS_OK);
    CHECK_EQ(m.planned_ms, 99u * 60000u);

    /* 越界拒绝，且不改字段。 */
    focus_model_t before = m;
    CHECK_EQ(focus_model_set_minutes(&m, 0, 0), FOCUS_ERR_ARG);
    CHECK_EQ(focus_model_set_minutes(&m, 100, 0), FOCUS_ERR_ARG);
    CHECK(memcmp(&before, &m, sizeof(m)) == 0);

    /* 会话进行中不允许改时长。 */
    focus_model_apply(&m, FOCUS_CMD_START, 0);
    CHECK_EQ(focus_model_set_minutes(&m, 10, 1000), FOCUS_ERR_BUSY);

    /* 同值设置是幂等的，不标脏。 */
    focus_model_init(&m, 0);
    focus_model_clear_dirty(&m);
    CHECK_EQ(focus_model_set_minutes(&m, FOCUS_DEFAULT_MINUTES, 0), FOCUS_OK);
    CHECK_EQ(m.dirty, 0);

    printf("PASS: R-02 分钟数设置（1/99 边界、越界拒绝、会话中拒绝、幂等）\n");
}

/* ---------------------------------------------------------------- 记录交接 */

static void test_result_handoff(void)
{
    focus_model_t m;
    uint32_t actual = 0;

    /* 自然到时：TIMEUP 本身不产生记录，必须等用户确认（R-07）。 */
    focus_model_init(&m, 0);
    focus_model_set_minutes(&m, 1, 0);
    focus_model_apply(&m, FOCUS_CMD_START, 0);
    CHECK_EQ(focus_model_take_result(&m, &actual), FOCUS_RESULT_NONE);

    focus_model_apply(&m, FOCUS_CMD_TIMEUP, 60000);
    /* DONE 只是提醒用户，还没写记录：用户可能直接关掉弹窗或拔电。 */
    CHECK_EQ(focus_model_take_result(&m, &actual), FOCUS_RESULT_NONE);

    /* 确认之后才产生一条 DONE 记录，且实际时长 = 计划时长。 */
    focus_model_apply(&m, FOCUS_CMD_CONFIRM, 70000);   /* 盯着界面发了 10 秒呆 */
    CHECK_EQ(focus_model_take_result(&m, &actual), FOCUS_RESULT_DONE);
    CHECK_EQ(actual, 60000u);                          /* 不是 70000 */

    /* 只交付一次。 */
    CHECK_EQ(focus_model_take_result(&m, &actual), FOCUS_RESULT_NONE);

    /* 确认后 READY 首页显示完整时长（1:00），而不是停在 00:00。 */
    CHECK_EQ((int)m.state, FOCUS_READY);
    CHECK_EQ(focus_model_remaining_ms(&m, 80000), 60000u);

    /* 确认后回到 READY，连点 CONFIRM 不再产生记录。 */
    CHECK_EQ((int)m.state, FOCUS_READY);
    CHECK_EQ(focus_model_apply(&m, FOCUS_CMD_CONFIRM, 70001), FOCUS_ERR_BUSY);
    CHECK_EQ(focus_model_take_result(&m, &actual), FOCUS_RESULT_NONE);

    /* 中途放弃：实际时长按放弃时刻算，不是计划时长。 */
    focus_model_init(&m, 0);
    focus_model_set_minutes(&m, 25, 0);
    focus_model_apply(&m, FOCUS_CMD_START, 0);
    focus_model_apply(&m, FOCUS_CMD_STOP, 600000);      /* 走了 10 分钟 */
    focus_model_apply(&m, FOCUS_CMD_ABORT_YES, 600000);
    CHECK_EQ(focus_model_take_result(&m, &actual), FOCUS_RESULT_ABORT);
    CHECK_EQ(actual, 600000u);
    CHECK_EQ((int)m.state, FOCUS_READY);

    /* 放弃后首页要回到整段 25:00，不能停在走了 10 分钟的位置（R-08）。 */
    CHECK_EQ(focus_model_remaining_ms(&m, 600000), 25u * 60000u);
    CHECK_EQ(m.accum_ms, 0u);

    /* 放弃后又开始新会话：结果字段必须被清空，不能串到下一次。 */
    focus_model_apply(&m, FOCUS_CMD_START, 700000);
    CHECK_EQ(focus_model_take_result(&m, &actual), FOCUS_RESULT_NONE);
    CHECK_EQ(m.accum_ms, 0u);

    printf("PASS: 记录交接（只交付一次、ABORT 按实际时长、新会话不串结果）\n");
}

/* ---------------------------------------------------------------- 边角 */

static void test_edge_cases(void)
{
    focus_model_t m;

    /* 连续点 START 10 次：只启动一次，起点不变。 */
    focus_model_init(&m, 0);
    focus_model_apply(&m, FOCUS_CMD_START, 1000);
    uint32_t start = m.start_ms;
    for (int i = 0; i < 10; i++) {
        CHECK_EQ(focus_model_apply(&m, FOCUS_CMD_START, 1000 + i), FOCUS_ERR_BUSY);
    }
    CHECK_EQ(m.start_ms, start);

    /* 连续点 PAUSE 10 次：accum 只结算一次。 */
    focus_model_apply(&m, FOCUS_CMD_PAUSE, 2000);
    uint32_t accum = m.accum_ms;
    for (int i = 0; i < 10; i++) {
        CHECK_EQ(focus_model_apply(&m, FOCUS_CMD_PAUSE, 3000 + i), FOCUS_ERR_BUSY);
    }
    CHECK_EQ(m.accum_ms, accum);

    /* 连续点 RESUME 10 次：起点只重设一次。 */
    focus_model_apply(&m, FOCUS_CMD_RESUME, 5000);
    start = m.start_ms;
    for (int i = 0; i < 10; i++) {
        CHECK_EQ(focus_model_apply(&m, FOCUS_CMD_RESUME, 6000 + i), FOCUS_ERR_BUSY);
    }
    CHECK_EQ(m.start_ms, start);

    /* DONE 之后连点 TIMEUP：只接受一次，不会重复响铃。 */
    focus_model_init(&m, 0);
    focus_model_set_minutes(&m, 1, 0);
    focus_model_apply(&m, FOCUS_CMD_START, 0);
    CHECK_EQ(focus_model_apply(&m, FOCUS_CMD_TIMEUP, 60000), FOCUS_OK);
    for (int i = 0; i < 10; i++) {
        CHECK_EQ(focus_model_apply(&m, FOCUS_CMD_TIMEUP, 60100 + i * 100), FOCUS_ERR_BUSY);
    }

    /* STOP 取消后回到原状态：从 RUNNING 来 → 回 RUNNING 且时间继续走。 */
    focus_model_init(&m, 0);
    focus_model_set_minutes(&m, 25, 0);
    focus_model_apply(&m, FOCUS_CMD_START, 0);
    focus_model_apply(&m, FOCUS_CMD_STOP, 60000);       /* 走 1 分钟 */
    /* 弹窗期间计时不暂停（R-08），此时看已运行应是 1 分钟。 */
    CHECK_EQ(focus_model_elapsed_ms(&m, 60000), 60000u);
    focus_model_apply(&m, FOCUS_CMD_ABORT_NO, 120000);  /* 弹窗看了 1 分钟 */
    CHECK_EQ((int)m.state, FOCUS_RUNNING);
    /* 弹窗期间的时间不能丢：2 分钟都算进去。 */
    CHECK_EQ(focus_model_elapsed_ms(&m, 120000), 120000u);

    /* 从 PAUSED 来 → 回 PAUSED，accum 不变。 */
    focus_model_init(&m, 0);
    focus_model_apply(&m, FOCUS_CMD_START, 0);
    focus_model_apply(&m, FOCUS_CMD_PAUSE, 60000);
    focus_model_apply(&m, FOCUS_CMD_STOP, 70000);
    focus_model_apply(&m, FOCUS_CMD_ABORT_NO, 90000);
    CHECK_EQ((int)m.state, FOCUS_PAUSED);
    CHECK_EQ(m.accum_ms, 60000u);
    CHECK_EQ(focus_model_elapsed_ms(&m, 90000), 60000u);

    printf("PASS: 边角（连点 START/PAUSE/RESUME/TIMEUP、STOP 取消回原状态）\n");
}

/* ---------------------------------------------------------------- main */

int main(void)
{
    printf("=== focus_model host tests ===\n");

    test_transition_matrix();
    test_time_ledger();
    test_tick_wrap();
    test_format();
    test_set_minutes();
    test_result_handoff();
    test_edge_cases();

    printf("=== %d checks, %d failures ===\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
