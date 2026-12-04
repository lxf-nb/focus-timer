/*
 * focus_store_test.c — 双扇区快照存储的主机测试（含断电注入）。
 *
 * 覆盖：
 *   T-13  断电注入：在写入流程的每一个字节边界「拔电」，
 *         重启后记录集必须要么是旧的、要么是新的，绝不允许出现
 *         半条记录、丢多条、或两个扇区都读不出。
 *   环形覆盖：写 33 条后最旧的被挤掉，剩下的 seq 连续
 *   扇区损坏：手动把当前扇区 header 打坏，回退到另一个扇区
 *   今日汇总：跨日边界、ts=0 不计入
 *   CRC：篡改任意一个字节都必须被检出
 *
 * 编译：
 *   gcc -std=c11 -Wall -Wextra -I../src/focus focus_store_test.c \
 *       ../src/focus/focus_store.c -o focus_store_test && ./focus_store_test
 */
#include "focus_store.h"

#include <stdio.h>
#include <string.h>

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

/* ---------------------------------------------------------------- RAM 后端 */

#define FLASH_BYTES (FOCUS_SECTOR_SIZE * FOCUS_SECTOR_COUNT)

typedef struct {
    uint8_t mem[FLASH_BYTES];
    /* 故障注入：budget < 0 表示不注入（无限额度）。
     * budget >= 0 表示「还能成功写入这么多字节」，用完后下一次写入
     * 只写进去剩余额度那么多字节，然后断电（返回 -1）。
     * 这样 budget=0 就精确表示「一个字节都没写进去」。 */
    long budget;
    int  erase_count;
} ram_flash_t;

static void ram_reset(ram_flash_t *f)
{
    memset(f, 0, sizeof(*f));
    memset(f->mem, 0xFF, sizeof(f->mem));   /* NOR 擦除态 */
    f->budget = -1;
}

/* NOR 语义：program 只能把 1 变 0。 */
static void nor_program(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        dst[i] &= src[i];
    }
}

static int ram_erase(void *ctx, uint32_t off, uint32_t size)
{
    ram_flash_t *f = ctx;
    if (off + size > FLASH_BYTES) {
        return -1;
    }
    memset(f->mem + off, 0xFF, size);
    f->erase_count++;
    return 0;
}

static int ram_program(void *ctx, uint32_t off, const void *buf, uint32_t size)
{
    ram_flash_t *f = ctx;
    const uint8_t *src = buf;

    if (off + size > FLASH_BYTES) {
        return -1;
    }
    if (f->budget < 0) {
        nor_program(f->mem + off, src, size);
        return 0;
    }
    if ((long)size <= f->budget) {
        nor_program(f->mem + off, src, size);
        f->budget -= (long)size;
        return 0;
    }
    /* 额度不够：写进去剩下的那部分，然后断电。 */
    if (f->budget > 0) {
        nor_program(f->mem + off, src, (uint32_t)f->budget);
    }
    f->budget = 0;
    return -1;
}

static int ram_read(void *ctx, uint32_t off, void *buf, uint32_t size)
{
    ram_flash_t *f = ctx;
    if (off + size > FLASH_BYTES) {
        return -1;
    }
    memcpy(buf, f->mem + off, size);
    return 0;
}

static void make_backend(focus_store_backend_t *be, ram_flash_t *f)
{
    be->erase = ram_erase;
    be->program = ram_program;
    be->read = ram_read;
    be->ctx = f;
}

/* ---------------------------------------------------------------- 辅助 */

static focus_rec_t make_rec(uint32_t seq, uint32_t ts, uint16_t planned_s,
                            uint16_t actual_s, uint8_t result)
{
    focus_rec_t r;
    r.seq = seq;
    r.ts = ts;
    r.planned_s = planned_s;
    r.actual_s = actual_s;
    r.result = result;
    return r;
}

/* 把内存里的记录集序列化成可比较的字符串。 */
static void dump(const focus_store_t *st, char *out, size_t cap)
{
    size_t n = 0;
    n += (size_t)snprintf(out + n, cap - n, "n=%u [", (unsigned)st->count);
    for (uint32_t i = 0; i < st->count && n < cap; i++) {
        n += (size_t)snprintf(out + n, cap - n, "%u:%u,%u,%u;",
                              (unsigned)st->rec[i].seq,
                              (unsigned)st->rec[i].actual_s,
                              (unsigned)st->rec[i].result,
                              (unsigned)st->rec[i].ts);
    }
    if (n < cap) {
        snprintf(out + n, cap - n, "]");
    }
}

/* 读某个扇区 header 里的 gen（偏移 8，小端）。 */
static uint32_t sector_gen(const ram_flash_t *f, int s)
{
    const uint8_t *h = f->mem + (uint32_t)s * FOCUS_SECTOR_SIZE + 8;
    return (uint32_t)h[0] | ((uint32_t)h[1] << 8)
         | ((uint32_t)h[2] << 16) | ((uint32_t)h[3] << 24);
}

/* ---------------------------------------------------------------- 基本读写 */

static void test_basic(void)
{
    ram_flash_t f;
    focus_store_backend_t be;
    focus_store_t st;

    ram_reset(&f);
    make_backend(&be, &f);

    /* 首次上电：空白 flash，0 条记录。 */
    CHECK_EQ(focus_store_open(&st, &be), 0);
    CHECK_EQ(st.count, 0u);
    CHECK_EQ(st.next_seq, 1u);

    for (uint32_t i = 1; i <= 5; i++) {
        focus_rec_t r = make_rec(i, 1700000000u + i * 60u, 1500, 1500,
                                 FOCUS_REC_DONE);
        CHECK_EQ(focus_store_append(&st, &be, &r), 0);
    }
    CHECK_EQ(st.count, 5u);
    CHECK_EQ(st.next_seq, 6u);

    /* 重新打开（模拟重启）：记录必须原样回来。 */
    focus_store_t st2;
    CHECK_EQ(focus_store_open(&st2, &be), 0);
    CHECK_EQ(st2.count, 5u);
    for (uint32_t i = 0; i < 5; i++) {
        CHECK_EQ(st2.rec[i].seq, i + 1);
        CHECK_EQ(st2.rec[i].actual_s, 1500);
        CHECK_EQ(st2.rec[i].result, FOCUS_REC_DONE);
        CHECK_EQ(st2.rec[i].planned_s, 1500);
        CHECK_EQ(st2.rec[i].ts, 1700000000u + (i + 1) * 60u);
    }
    CHECK_EQ(st2.next_seq, 6u);

    /* 两个扇区轮流写：5 次 append 后应该各写过至少一次。 */
    CHECK(f.erase_count >= 5);

    printf("PASS: 基本读写（5 条落盘、重启后原样读回）\n");
}

/* ---------------------------------------------------------------- 环形覆盖 */

static void test_ring(void)
{
    ram_flash_t f;
    focus_store_backend_t be;
    focus_store_t st;

    ram_reset(&f);
    make_backend(&be, &f);
    CHECK_EQ(focus_store_open(&st, &be), 0);

    /* 写满 + 溢出 1 条。 */
    for (uint32_t i = 1; i <= FOCUS_REC_MAX + 1; i++) {
        focus_rec_t r = make_rec(i, 1700000000u + i, 1500, 100, FOCUS_REC_DONE);
        CHECK_EQ(focus_store_append(&st, &be, &r), 0);
    }
    CHECK_EQ(st.count, FOCUS_REC_MAX);
    /* 最旧的 seq=1 被挤掉，剩下 2..33。 */
    CHECK_EQ(st.rec[0].seq, 2u);
    CHECK_EQ(st.rec[FOCUS_REC_MAX - 1].seq, (uint32_t)FOCUS_REC_MAX + 1);

    focus_store_t st2;
    CHECK_EQ(focus_store_open(&st2, &be), 0);
    CHECK_EQ(st2.count, FOCUS_REC_MAX);
    CHECK_EQ(st2.rec[0].seq, 2u);
    CHECK_EQ(st2.next_seq, (uint32_t)FOCUS_REC_MAX + 2);

    /* 再写一轮，确认 gen 不会因为环形覆盖而回退。 */
    uint32_t gen_before = sector_gen(&f, 0);
    uint32_t gen_before1 = sector_gen(&f, 1);
    uint32_t max_before = gen_before > gen_before1 ? gen_before : gen_before1;
    focus_rec_t r = make_rec(100, 0, 1500, 100, FOCUS_REC_DONE);
    CHECK_EQ(focus_store_append(&st2, &be, &r), 0);
    uint32_t gen_after = sector_gen(&f, 0);
    uint32_t gen_after1 = sector_gen(&f, 1);
    uint32_t max_after = gen_after > gen_after1 ? gen_after : gen_after1;
    CHECK_EQ(max_after, max_before + 1);

    printf("PASS: 环形覆盖（写 %d 条后丢最旧、seq 连续、gen 单调）\n",
           FOCUS_REC_MAX + 1);
}

/* ---------------------------------------------------------------- 扇区损坏 */

static void test_corrupt_sector(void)
{
    ram_flash_t f;
    focus_store_backend_t be;
    focus_store_t st;

    ram_reset(&f);
    make_backend(&be, &f);
    CHECK_EQ(focus_store_open(&st, &be), 0);
    for (uint32_t i = 1; i <= 3; i++) {
        focus_rec_t r = make_rec(i, 0, 1500, 1500, FOCUS_REC_DONE);
        CHECK_EQ(focus_store_append(&st, &be, &r), 0);
    }

    /* 把 gen 大的那个（当前有效）扇区 header 的 magic 打坏。 */
    int cur = (sector_gen(&f, 0) >= sector_gen(&f, 1)) ? 0 : 1;
    f.mem[(uint32_t)cur * FOCUS_SECTOR_SIZE + 0] = 0x00;

    /* 重新打开：必须回退到另一个扇区，且不能崩、不能返回垃圾。 */
    focus_store_t st2;
    CHECK_EQ(focus_store_open(&st2, &be), 0);
    /* 另一份是上一次的快照，条数一定 <= 3，且 seq 连续。 */
    CHECK(st2.count <= 3u);
    for (uint32_t i = 1; i < st2.count; i++) {
        CHECK_EQ(st2.rec[i].seq, st2.rec[i - 1].seq + 1);
    }

    /* 坏扇区还能被 append 覆盖修复。 */
    focus_rec_t r = make_rec(4, 0, 1500, 1500, FOCUS_REC_DONE);
    CHECK_EQ(focus_store_append(&st2, &be, &r), 0);
    focus_store_t st3;
    CHECK_EQ(focus_store_open(&st3, &be), 0);
    CHECK_EQ(st3.rec[st3.count - 1].seq, 4u);

    printf("PASS: 扇区损坏回退（当前扇区 header 损坏 → 用另一份，count=%u）\n",
           (unsigned)st2.count);
}

/* ---------------------------------------------------------------- 记录 CRC */

static void test_record_crc(void)
{
    ram_flash_t f;
    focus_store_backend_t be;
    focus_store_t st;

    ram_reset(&f);
    make_backend(&be, &f);
    CHECK_EQ(focus_store_open(&st, &be), 0);
    focus_rec_t r = make_rec(1, 0, 1500, 1500, FOCUS_REC_DONE);
    CHECK_EQ(focus_store_append(&st, &be, &r), 0);

    /* 找到写入了记录的那个扇区，翻转记录区第一个字节的某一位。 */
    int target = -1;
    for (int s = 0; s < FOCUS_SECTOR_COUNT; s++) {
        uint32_t base = (uint32_t)s * FOCUS_SECTOR_SIZE;
        if (f.mem[base + 16] != 0xFF) {
            target = s;
            break;
        }
    }
    CHECK(target >= 0);
    if (target >= 0) {
        f.mem[(uint32_t)target * FOCUS_SECTOR_SIZE + 16] ^= 0x01;

        /* 该扇区应被判无效。若另一份也没有这条记录 → 0 条，
         * 但绝不能把损坏的数据当有效读出来。 */
        focus_store_t st2;
        CHECK_EQ(focus_store_open(&st2, &be), 0);
        for (uint32_t i = 0; i < st2.count; i++) {
            CHECK(st2.rec[i].actual_s == 1500);
        }
    }

    printf("PASS: 记录 CRC（篡改一个字节 → 该扇区整体判无效）\n");
}

/* ---------------------------------------------------------------- T-13 断电注入 */

static void test_power_cut(void)
{
    /* 建立基线：flash 里有 5 条记录。 */
    ram_flash_t f;
    focus_store_backend_t be;
    focus_store_t st;

    ram_reset(&f);
    make_backend(&be, &f);
    CHECK_EQ(focus_store_open(&st, &be), 0);
    for (uint32_t i = 1; i <= 5; i++) {
        focus_rec_t r = make_rec(i, 0, 1500, 1500, FOCUS_REC_DONE);
        CHECK_EQ(focus_store_append(&st, &be, &r), 0);
    }

    uint8_t baseline[FLASH_BYTES];
    memcpy(baseline, f.mem, FLASH_BYTES);

    char expect_old[512], expect_new[512];
    dump(&st, expect_old, sizeof(expect_old));

    /* 第 6 条要写进去的字节数：6 条记录 + 16 字节 header。 */
    focus_rec_t nr = make_rec(6, 0, 1500, 900, FOCUS_REC_ABORT);
    focus_store_t st_new = st;
    CHECK_EQ(focus_store_append(&st_new, &be, &nr), 0);
    dump(&st_new, expect_new, sizeof(expect_new));

    const long total_bytes = 6L * FOCUS_REC_SIZE + 16L;
    int lost_none = 0, lost_new = 0, bad = 0;

    for (long cut = 0; cut <= total_bytes; cut++) {
        ram_flash_t g;
        focus_store_backend_t gbe;
        focus_store_t after, boot;

        /* 从基线恢复，注入「只写得进 cut 个字节就断电」。 */
        memcpy(g.mem, baseline, FLASH_BYTES);
        g.erase_count = 0;
        g.budget = cut;
        make_backend(&gbe, &g);

        /* 内存里先恢复到 5 条，再 append 第 6 条。 */
        CHECK_EQ(focus_store_open(&after, &gbe), 0);
        focus_store_append(&after, &gbe, &nr);

        /* 「重新上电」：额度放开，只看 flash。 */
        g.budget = -1;
        int rc = focus_store_open(&boot, &gbe);

        char got[512];
        dump(&boot, got, sizeof(got));

        if (rc != 0) {
            bad++;
            printf("  cut=%ld open 失败 rc=%d\n", cut, rc);
            continue;
        }
        if (strcmp(got, expect_old) == 0) {
            lost_none++;
        } else if (strcmp(got, expect_new) == 0) {
            lost_new++;
        } else {
            bad++;
            if (bad <= 3) {
                printf("  cut=%ld 既不是旧也不是新: %s\n", cut, got);
            }
        }
    }

    CHECK_EQ(bad, 0);
    CHECK_EQ(lost_none + lost_new, (int)total_bytes + 1);
    /* 只有最后一个字节位置（header 完整写进去）才能保住新记录。
     * 其它任何位置断电都必须回退到旧的完整记录集。 */
    CHECK_EQ(lost_new, 1);
    CHECK_EQ(lost_none, (int)total_bytes);

    printf("PASS: T-13 断电注入（%d 个字节位置：%d 次提交成功、%d 次回退旧记录、%d 次异常）\n",
           (int)total_bytes + 1, lost_new, lost_none, bad);
}

/* ---------------------------------------------------------------- 今日汇总 */

static void test_today(void)
{
    ram_flash_t f;
    focus_store_backend_t be;
    focus_store_t st;

    ram_reset(&f);
    make_backend(&be, &f);
    CHECK_EQ(focus_store_open(&st, &be), 0);

    const uint32_t day = 1700006400u;   /* 某天 00:00:00 */

    /* 昨天的：不该计入。 */
    focus_rec_t r = make_rec(1, day - 3600u, 1500, 1500, FOCUS_REC_DONE);
    CHECK_EQ(focus_store_append(&st, &be, &r), 0);
    /* 今天 09:00 完成 25 分钟。 */
    r = make_rec(2, day + 9 * 3600u, 1500, 1500, FOCUS_REC_DONE);
    CHECK_EQ(focus_store_append(&st, &be, &r), 0);
    /* 今天 10:00 放弃，实际 5 分钟。 */
    r = make_rec(3, day + 10 * 3600u, 1500, 300, FOCUS_REC_ABORT);
    CHECK_EQ(focus_store_append(&st, &be, &r), 0);
    /* 今天 23:59:59 完成 50 分钟。 */
    r = make_rec(4, day + 86399u, 3000, 3000, FOCUS_REC_DONE);
    CHECK_EQ(focus_store_append(&st, &be, &r), 0);
    /* 明天的：不该计入。 */
    r = make_rec(5, day + 86400u, 1500, 1500, FOCUS_REC_DONE);
    CHECK_EQ(focus_store_append(&st, &be, &r), 0);
    /* RTC 不可用写的（ts=0）：不该计入。 */
    r = make_rec(6, 0, 1500, 1500, FOCUS_REC_DONE);
    CHECK_EQ(focus_store_append(&st, &be, &r), 0);

    uint32_t done, abort_n, secs;
    focus_store_today(&st, day, &done, &abort_n, &secs);
    CHECK_EQ(done, 2u);
    CHECK_EQ(abort_n, 1u);
    CHECK_EQ(secs, 1500u + 300u + 3000u);

    /* 汇总不依赖内存状态：重新 open 后结果一致。 */
    focus_store_t st2;
    CHECK_EQ(focus_store_open(&st2, &be), 0);
    focus_store_today(&st2, day, &done, &abort_n, &secs);
    CHECK_EQ(done, 2u);
    CHECK_EQ(abort_n, 1u);
    CHECK_EQ(secs, 4800u);

    printf("PASS: 今日汇总（跨日边界、ts=0 不计入、重启后一致）\n");
}

/* ---------------------------------------------------------------- 写入失败 */

static void test_io_failure(void)
{
    ram_flash_t f;
    focus_store_backend_t be;
    focus_store_t st;

    ram_reset(&f);
    make_backend(&be, &f);
    CHECK_EQ(focus_store_open(&st, &be), 0);
    focus_rec_t r = make_rec(1, 0, 1500, 1500, FOCUS_REC_DONE);
    CHECK_EQ(focus_store_append(&st, &be, &r), 0);

    focus_store_t before = st;

    /* 写入失败时，内存状态不能变（否则 UI 显示的和 flash 里的不一致）。 */
    f.budget = 0;
    focus_rec_t r2 = make_rec(2, 0, 1500, 1500, FOCUS_REC_DONE);
    CHECK_EQ(focus_store_append(&st, &be, &r2), FOCUS_STORE_ERR_IO);
    CHECK_EQ(st.count, before.count);
    CHECK(memcmp(st.rec, before.rec, sizeof(st.rec)) == 0);

    /* 恢复后可以继续写，且不会丢之前的数据。 */
    f.budget = -1;
    CHECK_EQ(focus_store_append(&st, &be, &r2), 0);
    CHECK_EQ(st.count, 2u);

    focus_store_t st2;
    CHECK_EQ(focus_store_open(&st2, &be), 0);
    CHECK_EQ(st2.count, 2u);
    CHECK_EQ(st2.rec[0].seq, 1u);
    CHECK_EQ(st2.rec[1].seq, 2u);

    printf("PASS: 写入失败不改内存状态、恢复后可继续\n");
}

/* ---------------------------------------------------------------- 清空 */

static void test_clear(void)
{
    ram_flash_t f;
    focus_store_backend_t be;
    focus_store_t st;

    ram_reset(&f);
    make_backend(&be, &f);
    CHECK_EQ(focus_store_open(&st, &be), 0);
    for (uint32_t i = 1; i <= 4; i++) {
        focus_rec_t r = make_rec(i, 0, 1500, 1500, FOCUS_REC_DONE);
        CHECK_EQ(focus_store_append(&st, &be, &r), 0);
    }
    CHECK_EQ(focus_store_clear(&st, &be), 0);
    CHECK_EQ(st.count, 0u);

    focus_store_t st2;
    CHECK_EQ(focus_store_open(&st2, &be), 0);
    CHECK_EQ(st2.count, 0u);

    /* 清空后还能正常写。 */
    focus_rec_t r = make_rec(1, 0, 1500, 1500, FOCUS_REC_DONE);
    CHECK_EQ(focus_store_append(&st2, &be, &r), 0);
    CHECK_EQ(st2.count, 1u);

    printf("PASS: 清空记录（两个扇区都擦掉，之后可继续写）\n");
}

/* ---------------------------------------------------------------- main */

int main(void)
{
    printf("=== focus_store host tests ===\n");

    test_basic();
    test_ring();
    test_corrupt_sector();
    test_record_crc();
    test_power_cut();
    test_today();
    test_io_failure();
    test_clear();

    printf("=== %d checks, %d failures ===\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
