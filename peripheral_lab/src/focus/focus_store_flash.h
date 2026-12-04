/*
 * focus_store_flash.h — 把 focus_store 接到板载 NOR flash。
 *
 * 用 BSP 的 rt_flash_read / rt_flash_write / rt_flash_erase，
 * 直接操作 FS_REGION（0x129A0000 起的 4 MB 空闲分区）。
 *
 * 依据（SDK v2.5.1 已核实）：
 *   - drv_flash.h:58/67/77 声明了这三个接口，地址是内存映射绝对地址
 *   - example/rt_device/nor_flash/src/main.c:16-17 就是用 FS_REGION 做读写的
 *   - 擦除以 4 KB 对齐（地址和长度都要），读写无对齐要求
 *   - rt_flash_write/erase 内部已加锁并关中断，调用方不需要额外加锁
 *   - 但擦除期间中断是关的（毫秒级），所以只能在 focus 工作线程调用，
 *     绝不能在 UI 线程或 LVGL 回调里调用
 */
#ifndef FOCUS_STORE_FLASH_H
#define FOCUS_STORE_FLASH_H

#include "focus_store.h"

/* 取得指向 FS_REGION 的后端。不成功时返回 false 并给出原因。 */
bool focus_store_flash_backend(focus_store_backend_t *be);

/* 启动自检：读 ID、确认地址可访问。返回 0 成功。
 * 失败原因写进 why（可为 NULL）。 */
int focus_store_flash_probe(char *why, unsigned cap);

#endif /* FOCUS_STORE_FLASH_H */
