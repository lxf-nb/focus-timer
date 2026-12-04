/*
 * focus_store.c — 双扇区快照存储（纯 C，无 RTOS 依赖）。
 *
 * 扇区布局（每个扇区 4096 B）：
 *
 *   偏移 0    header (16 B)
 *             0x00  magic      u32   0x434F4655
 *             0x04  version    u16   1
 *             0x06  count      u16   本扇区记录条数（0..32）
 *             0x08  gen        u32   提交代号，每次落盘 +1，单调递增
 *             0x0C  hdr_crc    u32   crc32(magic..gen)，即前 12 字节
 *   偏移 16   记录区，count * 16 B
 *   偏移 16+512  空闲
 *
 * 为什么用 gen 而不是「第一条记录的 seq」：
 *   环形覆盖后窗口的起点会往前跳，seq_lo 不是单调的。
 *   用 seq_lo 比较新旧会在绕圈之后选错扇区（这个 bug 是
 *   T-13 断电注入测试抓出来的）。gen 每次提交严格 +1，
 *   不受环形覆盖影响。
 *
 * 提交点：header 是最后一个被写的。header 写之前，这个扇区在
 * 读回时是「magic 不对」或「crc 不对」，一律判无效。
 *
 * 磨损：每次 append 擦一次目标扇区，两个扇区轮换 → 每个扇区
 * 每两次 append 擦一次。32 条/天 → 每天 16 次/扇区 → 一年 5840 次
 * → 10 万次寿命 ≈ 17 年。即使按最坏情况（每次都擦同一扇区）
 * 也有 8.5 年。
 */
#include "focus_store.h"

#include <string.h>

#define HDR_OFF       0u
#define HDR_LEN       16u
#define REC_OFF       HDR_LEN
#define HDR_MAGIC     0u
#define HDR_VERSION   4u
#define HDR_COUNT     6u
#define HDR_GEN       8u
#define HDR_CRC       12u

/* ---------------------------------------------------------------- CRC32 */

/* 用逐位算法而不是查表：省 1 KB 的表，数据量只有几百字节，速度无关紧要。 */
static uint32_t crc32_bytes(const uint8_t *p, uint32_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

/* ---------------------------------------------------------------- 小端读写 */

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static uint16_t get_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

/* ---------------------------------------------------------------- 记录编码 */

static void rec_encode(const focus_rec_t *r, uint8_t *buf)
{
    put_u32(buf + 0, r->seq);
    put_u32(buf + 4, r->ts);
    put_u16(buf + 8, r->planned_s);
    put_u16(buf + 10, r->actual_s);
    buf[12] = r->result;
    buf[13] = 0;   /* reserved，写 0 便于将来加字段 */
    /* 前 14 字节的 crc，占 2 字节 → 共 16 B。 */
    put_u16(buf + 14, (uint16_t)(crc32_bytes(buf, 14) & 0xFFFFu));
}

static bool rec_decode(const uint8_t *buf, focus_rec_t *r)
{
    uint16_t want = (uint16_t)(crc32_bytes(buf, 14) & 0xFFFFu);
    uint16_t got = get_u16(buf + 14);
    if (want != got) {
        return false;
    }
    r->seq = get_u32(buf + 0);
    r->ts = get_u32(buf + 4);
    r->planned_s = get_u16(buf + 8);
    r->actual_s = get_u16(buf + 10);
    r->result = buf[12];
    return true;
}

/* ---------------------------------------------------------------- header */

static uint32_t hdr_crc(const uint8_t *hdr)
{
    return crc32_bytes(hdr, 12);
}

static bool hdr_valid(const uint8_t *hdr)
{
    if (get_u32(hdr + HDR_MAGIC) != FOCUS_MAGIC) {
        return false;
    }
    if (get_u16(hdr + HDR_VERSION) != FOCUS_VERSION) {
        return false;
    }
    if (get_u16(hdr + HDR_COUNT) > FOCUS_REC_MAX) {
        return false;
    }
    return get_u32(hdr + HDR_CRC) == hdr_crc(hdr);
}

static void hdr_encode(uint8_t *hdr, uint16_t count, uint32_t gen)
{
    memset(hdr, 0, HDR_LEN);
    put_u32(hdr + HDR_MAGIC, FOCUS_MAGIC);
    put_u16(hdr + HDR_VERSION, FOCUS_VERSION);
    put_u16(hdr + HDR_COUNT, count);
    put_u32(hdr + HDR_GEN, gen);
    put_u32(hdr + HDR_CRC, hdr_crc(hdr));
}

/* ---------------------------------------------------------------- 扇区元信息 */

typedef struct {
    bool valid;
    uint16_t count;
    uint32_t gen;
} sector_info_t;

static void probe_sector(const focus_store_backend_t *be, int sector,
                         sector_info_t *out)
{
    uint8_t hdr[HDR_LEN];
    out->valid = false;
    out->count = 0;
    out->gen = 0;

    if (be->read(be->ctx, (uint32_t)sector * FOCUS_SECTOR_SIZE + HDR_OFF,
                 hdr, HDR_LEN) != 0) {
        return;
    }
    if (!hdr_valid(hdr)) {
        return;
    }
    out->valid = true;
    out->count = get_u16(hdr + HDR_COUNT);
    out->gen = get_u32(hdr + HDR_GEN);
}

/* 读一个扇区的全部记录。header 已由 probe_sector 确认有效。 */
static bool load_records(const focus_store_backend_t *be, int sector,
                         uint16_t count, focus_rec_t *out)
{
    if (count == 0) {
        return true;
    }
    uint8_t buf[FOCUS_REC_MAX * FOCUS_REC_SIZE];
    uint32_t need = (uint32_t)count * FOCUS_REC_SIZE;

    if (be->read(be->ctx, (uint32_t)sector * FOCUS_SECTOR_SIZE + REC_OFF,
                 buf, need) != 0) {
        return false;
    }
    for (uint16_t i = 0; i < count; i++) {
        if (!rec_decode(buf + (uint32_t)i * FOCUS_REC_SIZE, &out[i])) {
            return false;   /* 任何一条 crc 不对 → 整个扇区不可信 */
        }
    }
    return true;
}

/* ---------------------------------------------------------------- 公开接口 */

int focus_store_open(focus_store_t *st, const focus_store_backend_t *be)
{
    if (st == NULL || be == NULL || be->read == NULL) {
        return FOCUS_STORE_ERR_ARG;
    }
    memset(st, 0, sizeof(*st));

    sector_info_t info[FOCUS_SECTOR_COUNT];
    for (int s = 0; s < FOCUS_SECTOR_COUNT; s++) {
        probe_sector(be, s, &info[s]);
    }

    /* 选 gen 大的（后提交的）。gen 相同或都无效时依次退化：
     * 有效优先 → 条数多的优先 → 扇区 1 优先。 */
    int pick = -1;
    if (info[0].valid && info[1].valid) {
        if (info[0].gen != info[1].gen) {
            pick = (info[0].gen > info[1].gen) ? 0 : 1;
        } else {
            pick = (info[0].count > info[1].count) ? 0 : 1;
        }
    } else if (info[0].valid) {
        pick = 0;
    } else if (info[1].valid) {
        pick = 1;
    }

    if (pick < 0) {
        /* 首次上电：两个扇区都是空白。 */
        st->count = 0;
        st->next_seq = 1;
        return 0;
    }

    focus_rec_t tmp[FOCUS_REC_MAX];
    if (!load_records(be, pick, info[pick].count, tmp)) {
        /* header 有效但记录区坏了：退回另一个扇区。 */
        int other = pick ^ 1;
        if (!info[other].valid
            || !load_records(be, other, info[other].count, tmp)) {
            st->count = 0;
            st->next_seq = 1;
            return 0;
        }
        pick = other;
    }

    memcpy(st->rec, tmp, sizeof(focus_rec_t) * info[pick].count);
    st->count = info[pick].count;

    uint32_t max_seq = 0;
    for (uint32_t i = 0; i < st->count; i++) {
        if (st->rec[i].seq > max_seq) {
            max_seq = st->rec[i].seq;
        }
    }
    st->next_seq = max_seq + 1u;
    if (st->next_seq == 0) {
        st->next_seq = 1;   /* seq 回绕保护 */
    }
    return 0;
}

int focus_store_append(focus_store_t *st, const focus_store_backend_t *be,
                       const focus_rec_t *rec)
{
    if (st == NULL || be == NULL || rec == NULL
        || be->erase == NULL || be->program == NULL || be->read == NULL) {
        return FOCUS_STORE_ERR_ARG;
    }

    /* 算出新记录集：旧的（超过容量时丢最旧的）+ 新的。 */
    focus_rec_t next[FOCUS_REC_MAX];
    uint32_t n = 0;
    uint32_t drop = (st->count >= FOCUS_REC_MAX) ? (st->count - FOCUS_REC_MAX + 1) : 0;
    for (uint32_t i = drop; i < st->count; i++) {
        next[n++] = st->rec[i];
    }
    next[n++] = *rec;

    /* 选目标扇区：擦掉 gen 小的那个（旧快照），保留 gen 大的。 */
    sector_info_t info[FOCUS_SECTOR_COUNT];
    for (int s = 0; s < FOCUS_SECTOR_COUNT; s++) {
        probe_sector(be, s, &info[s]);
    }

    int target;
    uint32_t next_gen;
    if (!info[0].valid && !info[1].valid) {
        target = 0;
        next_gen = 1;
    } else if (info[0].valid && info[1].valid) {
        if (info[0].gen >= info[1].gen) {
            target = 1;                    /* 擦较旧的扇区 1 */
            next_gen = info[0].gen + 1u;
        } else {
            target = 0;
            next_gen = info[1].gen + 1u;
        }
    } else {
        target = info[0].valid ? 1 : 0;
        next_gen = (info[0].valid ? info[0].gen : info[1].gen) + 1u;
    }
    if (next_gen == 0) {
        next_gen = 1;   /* gen 回绕保护 */
    }

    uint32_t base = (uint32_t)target * FOCUS_SECTOR_SIZE;

    /* ① 擦目标扇区。此刻掉电 → 该扇区无效，另一个仍完整。 */
    if (be->erase(be->ctx, base, FOCUS_SECTOR_SIZE) != 0) {
        return FOCUS_STORE_ERR_IO;
    }

    /* ② 写记录区（不含 header）。 */
    uint8_t buf[FOCUS_REC_MAX * FOCUS_REC_SIZE];
    for (uint32_t i = 0; i < n; i++) {
        rec_encode(&next[i], buf + i * FOCUS_REC_SIZE);
    }
    if (be->program(be->ctx, base + REC_OFF, buf, n * FOCUS_REC_SIZE) != 0) {
        return FOCUS_STORE_ERR_IO;
    }

    /* ③ 最后写 header —— 提交点。此刻掉电 → 该扇区 header 不完整，
     *    回退到另一个扇区，丢失的只是这一次 append。 */
    uint8_t newhdr[HDR_LEN];
    hdr_encode(newhdr, (uint16_t)n, next_gen);
    if (be->program(be->ctx, base + HDR_OFF, newhdr, HDR_LEN) != 0) {
        return FOCUS_STORE_ERR_IO;
    }

    /* 落盘成功才更新内存状态。 */
    memcpy(st->rec, next, sizeof(focus_rec_t) * n);
    st->count = n;
    if (rec->seq >= st->next_seq) {
        st->next_seq = rec->seq + 1u;
    }
    return 0;
}

void focus_store_today(const focus_store_t *st, uint32_t day_start,
                       uint32_t *done_count, uint32_t *abort_count,
                       uint32_t *total_seconds)
{
    uint32_t done = 0, abort = 0, secs = 0;
    if (st != NULL) {
        for (uint32_t i = 0; i < st->count; i++) {
            const focus_rec_t *r = &st->rec[i];
            /* ts == 0 表示写入时 RTC 不可用，无法归日，不计入。 */
            if (r->ts == 0 || r->ts < day_start) {
                continue;
            }
            if (r->ts - day_start >= 86400u) {
                continue;
            }
            if (r->result == FOCUS_REC_DONE) {
                done++;
            } else {
                abort++;
            }
            secs += r->actual_s;
        }
    }
    if (done_count)  { *done_count = done; }
    if (abort_count) { *abort_count = abort; }
    if (total_seconds) { *total_seconds = secs; }
}

int focus_store_clear(focus_store_t *st, const focus_store_backend_t *be)
{
    if (st == NULL || be == NULL || be->erase == NULL) {
        return FOCUS_STORE_ERR_ARG;
    }
    for (int s = 0; s < FOCUS_SECTOR_COUNT; s++) {
        if (be->erase(be->ctx, (uint32_t)s * FOCUS_SECTOR_SIZE,
                      FOCUS_SECTOR_SIZE) != 0) {
            return FOCUS_STORE_ERR_IO;
        }
    }
    memset(st, 0, sizeof(*st));
    st->next_seq = 1;
    return 0;
}
