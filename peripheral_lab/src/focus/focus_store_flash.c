/*
 * focus_store_flash.c — focus_store 的板端后端（NOR flash）。
 *
 * 所有地址都是 FS_REGION_START_ADDR + 扇区内偏移。
 * FS_REGION 是 ptab.h 里定义、但 FAL 表没登记、链接器也没用的
 * 4 MB 空闲分区——正好拿来放记录，不会踩到代码或 DFU 区。
 */
#include "focus_store_flash.h"

#include <stdio.h>

/* rtthread.h 必须排在 drv_flash.h 之前：drv_flash.h 用到 rt_err_t，
 * 而它自己并不 include rtthread.h（板端实测报 unknown type name 'rt_err_t'）。 */
#include "rtthread.h"

#include "bf0_hal.h"
#include "drv_flash.h"
#include "ptab.h"

/* 记录区从 FS_REGION 的头部开始。只用前两个扇区（8 KB）。 */
#define FOCUS_FLASH_BASE   ((uint32_t)FS_REGION_START_ADDR)

_Static_assert(FOCUS_SECTOR_COUNT * FOCUS_SECTOR_SIZE <= FS_REGION_SIZE,
               "记录区放不进 FS_REGION");

static int flash_erase(void *ctx, uint32_t off, uint32_t size)
{
    (void)ctx;
    /* NOR 擦除要求地址和长度都按 4 KB 对齐。 */
    if ((off % SPI_NOR_SECT_SIZE) != 0 || (size % SPI_NOR_SECT_SIZE) != 0) {
        return -1;
    }
    if (off + size > FS_REGION_SIZE) {
        return -1;
    }
    return (rt_flash_erase(FOCUS_FLASH_BASE + off, (int)size) == RT_EOK) ? 0 : -1;
}

static int flash_program(void *ctx, uint32_t off, const void *buf, uint32_t size)
{
    (void)ctx;
    if (off + size > FS_REGION_SIZE) {
        return -1;
    }
    /* 写入无对齐要求，但源缓冲区不能位于同一片 flash 上（XIP 冲突）。
     * 这里传的都是栈上的临时数组，天然满足。 */
    int n = rt_flash_write(FOCUS_FLASH_BASE + off, (const uint8_t *)buf, (int)size);
    return (n == (int)size) ? 0 : -1;
}

static int flash_read(void *ctx, uint32_t off, void *buf, uint32_t size)
{
    (void)ctx;
    if (off + size > FS_REGION_SIZE) {
        return -1;
    }
    int n = rt_flash_read(FOCUS_FLASH_BASE + off, (uint8_t *)buf, (int)size);
    return (n == (int)size) ? 0 : -1;
}

bool focus_store_flash_backend(focus_store_backend_t *be)
{
    if (be == NULL) {
        return false;
    }
    be->erase = flash_erase;
    be->program = flash_program;
    be->read = flash_read;
    be->ctx = NULL;
    return true;
}

int focus_store_flash_probe(char *why, unsigned cap)
{
    if (why != NULL && cap > 0) {
        why[0] = '\0';
    }

    /* 地址必须能被 flash 驱动识别，否则后面的擦写全是空操作。 */
    if (rt_flash_get_handle_by_addr(FOCUS_FLASH_BASE) == NULL) {
        if (why != NULL && cap > 0) {
            snprintf(why, cap, "0x%08X 不在 NOR flash 映射内",
                     (unsigned)FOCUS_FLASH_BASE);
        }
        return -1;
    }

    /* 读一个扇区头，确认真的能读（不能只信句柄）。 */
    uint8_t probe[16];
    if (rt_flash_read(FOCUS_FLASH_BASE, probe, sizeof(probe)) != (int)sizeof(probe)) {
        if (why != NULL && cap > 0) {
            snprintf(why, cap, "读 0x%08X 失败", (unsigned)FOCUS_FLASH_BASE);
        }
        return -1;
    }
    /* 读成功但地址可能被写保护：真写一次 4 KB 擦除才能确认，
     * 那件事留给 P2 预研，启动路径上不做破坏性操作。 */

    /* 擦除对齐必须是 4 KB，否则双扇区布局要改。 */
    int align = rt_flash_get_erase_alignment(FOCUS_FLASH_BASE);
    if (align != (int)SPI_NOR_SECT_SIZE) {
        if (why != NULL && cap > 0) {
            snprintf(why, cap, "擦除粒度 %d 不是 %d", align, SPI_NOR_SECT_SIZE);
        }
        return -1;
    }

    return 0;
}
