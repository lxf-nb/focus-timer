/*
 * drv_flash.h 的签名级替身（仅主机语法检查用）。
 *
 * 对照 SDK 真实定义抄写：
 *   D:/SiFli-SDK/v2.5.1/rtos/rtthread/bsp/sifli/drivers/drv_flash.h
 *     :17  #define SPI_NOR_PAGE_SIZE (256)
 *     :18  #define SPI_NOR_SECT_SIZE (4096)
 *     :58  int rt_flash_read(uint32_t addr, uint8_t *buf, int size);
 *     :67  int rt_flash_write(uint32_t addr, const uint8_t *buf, int size);
 *     :77  int rt_flash_erase(uint32_t addr, int size);
 *     :109 int rt_flash_get_erase_alignment(uint32_t addr);
 *     :203 void *rt_flash_get_handle_by_addr(uint32_t addr);
 *
 * 注意 rt_flash_erase 返回的是 RT_EOK（0）而不是字节数——
 * 这个差异只有对着真头文件写才会发现，也正是替身要抓的东西。
 */
#ifndef FOCUS_SDK_STUB_DRV_FLASH_H
#define FOCUS_SDK_STUB_DRV_FLASH_H

#include <stdint.h>

#define SPI_NOR_PAGE_SIZE  (256)
#define SPI_NOR_SECT_SIZE  (4096)
#define SPI_NOR_BLK32_SIZE (0x8000)
#define SPI_NOR_BLK64_SIZE (0x10000)

int   rt_flash_read(uint32_t addr, uint8_t *buf, int size);
int   rt_flash_write(uint32_t addr, const uint8_t *buf, int size);
int   rt_flash_erase(uint32_t addr, int size);
int   rt_flash_get_erase_alignment(uint32_t addr);
void *rt_flash_get_handle_by_addr(uint32_t addr);
int   rt_flash_get_total_size(uint32_t addr);

#endif /* FOCUS_SDK_STUB_DRV_FLASH_H */
