/*
 * focus_store.h — 专注记录的持久化（双扇区快照，断电安全）。
 *
 * 设计要点（答辩会问，先写在这里）：
 *
 *   1. 为什么不用文件系统 / FlashDB？
 *      只需要存 32 条定长记录（512 B）。引入 KVDB 或文件系统会带进
 *      一个完整的依赖、自己的调试面和「格式化失败怎么办」的分支。
 *      手册也说「不默认追加文件系统」。裸扇区 + 自己的校验，
 *      代码量约 200 行，全部行为可测。
 *
 *   2. 为什么是两个扇区？
 *      NOR flash 只能整扇区擦除（4 KB），而记录只有 20 B。
 *      每次写都擦一次会让该扇区很快磨损，而且擦除瞬间掉电就全没了。
 *      双扇区轮转：写新的那个，旧的那个完整保留。
 *      任何一个扇区损坏，另一个仍然能给出完整记录集。
 *
 *   3. 掉电发生在擦除中间怎么办？
 *      header 最后写。header 里有 magic + count + crc。
 *      擦除中掉电 → 该扇区 header 变成 0xFF 或半新半旧 → crc 不符
 *      → 判为无效，回退到另一个扇区。这就是「提交点」。
 *
 *   4. 写入顺序（不可调换）：
 *        ① 读两个 header，选当前有效的那个（seq 大且 crc 对的）
 *        ② 把另一个扇区擦除
 *        ③ 把「旧记录 + 新记录」写进刚擦的扇区（不含 header）
 *        ④ 最后写 header  ——  此刻提交生效
 *
 * 这一层不 include 任何 RTOS 头文件：flash 操作通过 backend 注入，
 * 主机测试用 RAM 后端 + 故障注入，板端用 rt_flash_* 后端。
 */
#ifndef FOCUS_STORE_H
#define FOCUS_STORE_H

#include <stdbool.h>
#include <stdint.h>

#define FOCUS_REC_MAX        32          /* 环形容量 */
#define FOCUS_REC_SIZE       16          /* 单条记录的线上字节数 */
#define FOCUS_SECTOR_SIZE    4096        /* NOR 擦除粒度 */
#define FOCUS_SECTOR_COUNT   2
#define FOCUS_MAGIC          0x434F4655u /* "UFOC" */
#define FOCUS_VERSION        1

/* 记录结果码。和 focus_result_t 的数值保持一致，方便直接赋值。 */
typedef enum {
    FOCUS_REC_DONE  = 1,
    FOCUS_REC_ABORT = 2
} focus_rec_result_t;

/* 内存中的一条记录（比线上格式好用，避免到处做字节序转换）。 */
typedef struct {
    uint32_t seq;        /* 单调递增，用于排序和去重 */
    uint32_t ts;         /* 结束时刻的 Unix 时间；RTC 不可用时为 0 */
    uint16_t planned_s;  /* 计划时长（秒） */
    uint16_t actual_s;   /* 实际时长（秒） */
    uint8_t  result;     /* focus_rec_result_t */
} focus_rec_t;

/* 一次读取的结果：records 按 seq 升序，最新的在最后。 */
typedef struct {
    focus_rec_t rec[FOCUS_REC_MAX];
    uint32_t count;
    uint32_t next_seq;   /* 下一条记录该用的 seq */
} focus_store_t;

/* flash 后端。主机测试注入 RAM，板端注入 rt_flash_*。
 * 三个回调都返回 0 表示成功，非 0 表示失败。 */
typedef struct {
    int  (*erase)(void *ctx, uint32_t offset, uint32_t size);
    int  (*program)(void *ctx, uint32_t offset, const void *buf, uint32_t size);
    int  (*read)(void *ctx, uint32_t offset, void *buf, uint32_t size);
    void *ctx;
} focus_store_backend_t;

/* 打开存储：读两个扇区，选出有效的那份，填进 st。
 * 两个扇区都无效时返回 0 条记录（首次上电的正常情况）。
 * 返回 0 成功；负数为错误码。 */
int focus_store_open(focus_store_t *st, const focus_store_backend_t *be);

/* 追加一条记录并立即落盘。
 * 返回 0 成功；FOCUS_STORE_ERR_IO 表示写入失败（内存里的记录也不会变）。 */
#define FOCUS_STORE_ERR_IO   (-1)
#define FOCUS_STORE_ERR_ARG  (-2)
int focus_store_append(focus_store_t *st, const focus_store_backend_t *be,
                       const focus_rec_t *rec);

/* 今日汇总：从 ts 落在 [day_start, day_start+86400) 的记录里统计。
 * ts 为 0 的记录（RTC 不可用）不计入。返回完成的会话数与总秒数。 */
void focus_store_today(const focus_store_t *st, uint32_t day_start,
                       uint32_t *done_count, uint32_t *abort_count,
                       uint32_t *total_seconds);

/* 清空（擦两个扇区）。仅用于「设置 - 清除记录」。 */
int focus_store_clear(focus_store_t *st, const focus_store_backend_t *be);

#endif /* FOCUS_STORE_H */
