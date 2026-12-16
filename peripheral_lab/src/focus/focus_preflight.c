/*
 * focus_preflight.c — 板端预研 P2：FS_REGION 是否可擦写。
 *
 * 为什么要单独一个文件：P2 是「最可能推翻存储方案」的那一步。它必须在
 * 写任何业务代码之前跑一次，把结论落成 docs/preflight-flash.md。
 *
 * 用法（finsh 串口）：
 *     preflight_flash            # 跑完整流程
 *     preflight_flash 1          # 只擦不写（单独测擦除耗时）
 *
 * 做的事：
 *   1. rt_flash_get_handle_by_addr 确认 0x129A0000 在 NOR 映射内
 *   2. 读 16 B 原始内容（应为 0xFF，若是旧数据也照实打印）
 *   3. 擦 4 KB，记耗时
 *   4. 写 20 B 特征串，记耗时
 *   5. 读回比对
 *   6. 再擦一次，把扇区还原成 0xFF（不污染后续业务数据）
 *
 * 判据：
 *   读回一致           → 路线 A 成立，存储方案不改
 *   写返回 0 / 擦非 EOK → 被写保护，试 remove_protect / disable_protect
 *   仍失败             → 改走路线 B（工程内自维护 FAL 分区）
 *
 * 注意：擦除期间中断被关（毫秒级），所以这里只在 finsh 线程跑，
 * 不放进 focus 工作线程，也不放进 UI。
 */
#include <string.h>
#include <stdlib.h>

/* rtthread.h 必须排在 drv_flash.h 之前：drv_flash.h 用到 rt_err_t，
 * 而它自己并不 include rtthread.h（板端实测报 unknown type name 'rt_err_t'）。 */
#include "rtthread.h"

#include "bf0_hal.h"
#include "drv_flash.h"
#include "ptab.h"

#define PF_TAG          "[preflight] "
#define PF_SECTOR       FS_REGION_START_ADDR
#define PF_TEST_LEN     20

/* 特征串：带时间戳式的可辨识内容，方便读回时肉眼确认 */
static const uint8_t kPattern[PF_TEST_LEN] = {
    0x46, 0x4F, 0x43, 0x55, 0x53,             /* "FOCUS" */
    0x50, 0x32, 0x00, 0x01,                   /* "P2", ver 1 */
    0x12, 0x9A, 0x00, 0x00,                   /* 分区基址低 16 位 */
    0xDE, 0xAD, 0xBE, 0xEF,                   /* 哨兵 */
    0x5A, 0xA5, 0x3C                          /* 尾部校验位 */
};

static void hex_dump(const char *tag, const uint8_t *p, unsigned n)
{
    rt_kprintf(PF_TAG "%s", tag);
    for (unsigned i = 0; i < n; i++) {
        rt_kprintf("%02X ", p[i]);
    }
    rt_kprintf("\n");
}

/* 返回 0 = 可擦写；非 0 = 失败（原因已打印） */
static int preflight_flash_impl(int erase_only)
{
    uint8_t before[16] = {0};
    uint8_t readback[PF_TEST_LEN] = {0};
    uint32_t t0, t1;
    int ret;

    rt_kprintf("\n" PF_TAG "===== P2: FS_REGION 可擦写性 =====\n");
    rt_kprintf(PF_TAG "分区基址 0x%08X，大小 0x%08X\n",
               (unsigned)FS_REGION_START_ADDR, (unsigned)FS_REGION_SIZE);
    rt_kprintf(PF_TAG "测试扇区 0x%08X（4 KB）\n", (unsigned)PF_SECTOR);

    /* --- 1. 句柄检查：地址不在 NOR 映射内会返回 NULL --- */
    void *h = rt_flash_get_handle_by_addr(PF_SECTOR);
    if (h == RT_NULL) {
        rt_kprintf(PF_TAG "FAIL: 0x%08X 不在 NOR flash 映射内\n", (unsigned)PF_SECTOR);
        return -1;
    }
    rt_kprintf(PF_TAG "OK: 句柄 %p\n", h);

    /* --- 2. 擦除前先读，记录原始内容 --- */
    ret = rt_flash_read(PF_SECTOR, before, sizeof(before));
    if (ret != (int)sizeof(before)) {
        rt_kprintf(PF_TAG "FAIL: 读失败，返回 %d\n", ret);
        return -2;
    }
    hex_dump("擦前 16 B: ", before, sizeof(before));

    /* --- 3. 擦除 --- */
    t0 = rt_tick_get();
    ret = rt_flash_erase(PF_SECTOR, SPI_NOR_SECT_SIZE);
    t1 = rt_tick_get();
    rt_kprintf(PF_TAG "擦除返回 %d（RT_EOK=%d），耗时 %u ms\n",
               ret, RT_EOK, (unsigned)(t1 - t0));
    if (ret != RT_EOK) {
        rt_kprintf(PF_TAG "FAIL: 擦除失败，可能被写保护\n");
        rt_kprintf(PF_TAG "  下一步：试 rt_flash_remove_protect(0x%08X)\n",
                   (unsigned)PF_SECTOR);
        return -3;
    }

    /* 擦完应该是全 0xFF */
    ret = rt_flash_read(PF_SECTOR, before, sizeof(before));
    if (ret == (int)sizeof(before)) {
        hex_dump("擦后 16 B: ", before, sizeof(before));
        int all_ff = 1;
        for (unsigned i = 0; i < sizeof(before); i++) {
            if (before[i] != 0xFF) { all_ff = 0; break; }
        }
        if (!all_ff) {
            rt_kprintf(PF_TAG "WARN: 擦后不是全 0xFF，可能有写保护或地址不对\n");
        }
    }

    if (erase_only) {
        rt_kprintf(PF_TAG "（只测擦除，跳过写入）\n");
        return 0;
    }

    /* --- 4. 写入 20 B --- */
    t0 = rt_tick_get();
    ret = rt_flash_write(PF_SECTOR, kPattern, PF_TEST_LEN);
    t1 = rt_tick_get();
    rt_kprintf(PF_TAG "写入返回 %d（期望 %d），耗时 %u ms\n",
               ret, PF_TEST_LEN, (unsigned)(t1 - t0));
    if (ret != PF_TEST_LEN) {
        rt_kprintf(PF_TAG "FAIL: 写入失败或被截断\n");
        return -4;
    }

    /* --- 5. 读回比对 --- */
    ret = rt_flash_read(PF_SECTOR, readback, PF_TEST_LEN);
    if (ret != PF_TEST_LEN) {
        rt_kprintf(PF_TAG "FAIL: 读回失败，返回 %d\n", ret);
        return -5;
    }
    hex_dump("读回 20 B: ", readback, PF_TEST_LEN);

    if (memcmp(readback, kPattern, PF_TEST_LEN) != 0) {
        rt_kprintf(PF_TAG "FAIL: 读回内容与写入不一致\n");
        return -6;
    }
    rt_kprintf(PF_TAG "OK: 读回一致\n");

    /* --- 6. 还原：擦回 0xFF，别污染后续业务数据 --- */
    ret = rt_flash_erase(PF_SECTOR, SPI_NOR_SECT_SIZE);
    rt_kprintf(PF_TAG "还原擦除返回 %d\n", ret);

    rt_kprintf(PF_TAG "===== 结论：路线 A 成立，可直接用 rt_flash_* =====\n\n");
    return 0;
}

/* finsh 命令：preflight_flash [1] */
static int cmd_preflight_flash(int argc, char **argv)
{
    int erase_only = 0;
    if (argc >= 2 && argv[1][0] == '1') {
        erase_only = 1;
    }
    return preflight_flash_impl(erase_only);
}

MSH_CMD_EXPORT_ALIAS(cmd_preflight_flash, preflight_flash,
                     P2: test if FS_REGION is writable);

/* ------------------------------------------------------------------ *
 * 附加：一条通用自测命令，给 P1/P3 用
 *
 *   focus_selftest chime   —— 播一次「时间到」提示音，测 P3
 *   focus_selftest abort   —— 播一次「放弃」提示音
 *   focus_selftest rtc     —— 读两次 RTC，间隔 1 秒，打印差值，测 P1 的读通路
 *   focus_selftest store   —— 往存储里塞一条假记录再读回，测落盘通路
 *   focus_selftest now     —— 打印 rt_tick_get() 与 RTC，给 T-17 记两个时基用
 * ------------------------------------------------------------------ */

#include "focus_app.h"
#include "focus_chime.h"

static int cmd_focus_selftest(int argc, char **argv)
{
    if (argc < 2) {
        rt_kprintf("usage: focus_selftest <chime|abort|chimefail|rtc|store|now>\n");
        return -1;
    }

    const char *what = argv[1];

    if (strcmp(what, "chime") == 0 || strcmp(what, "abort") == 0) {
        if (!focus_chime_start()) {
            rt_kprintf(PF_TAG "FAIL: chime 线程起不来（audio 不可用）\n");
            return -1;
        }
        rt_kprintf(PF_TAG "播放 %s 提示音...\n", what);
        focus_chime_play(strcmp(what, "chime") == 0 ? FOCUS_CHIME_DONE
                                                    : FOCUS_CHIME_ABORT);
        /* 等它播完（DONE 是 3×150ms + 2×50ms ≈ 550ms，留足余量） */
        rt_thread_mdelay(1200);
        rt_kprintf(PF_TAG "available=%d\n", focus_chime_available());
        return 0;
    }

    if (strcmp(what, "chimefail") == 0) {
        focus_chime_inject_failure();
        rt_kprintf(PF_TAG "armed: 下一次提示音注入 audio_open2 失败（T-07）\n");
        return 0;
    }

    if (strcmp(what, "rtc") == 0) {
        rt_device_t dev = rt_device_find("rtc");
        if (dev == RT_NULL) {
            rt_kprintf(PF_TAG "FAIL: 找不到 rtc 设备\n");
            return -1;
        }
        rt_uint32_t t1 = 0, t2 = 0;
        rt_device_control(dev, RT_DEVICE_CTRL_RTC_GET_TIME, &t1);
        rt_kprintf(PF_TAG "t1=%u\n", (unsigned)t1);
        rt_thread_mdelay(1000);
        rt_device_control(dev, RT_DEVICE_CTRL_RTC_GET_TIME, &t2);
        rt_kprintf(PF_TAG "t2=%u  delta=%u（期望 1）\n",
                   (unsigned)t2, (unsigned)(t2 - t1));
        if (t1 < 1577836800u) {
            rt_kprintf(PF_TAG "WARN: 时间早于 2020-01-01，日历可能没设过\n");
        }
        return 0;
    }

    if (strcmp(what, "store") == 0) {
        focus_view_t v;
        focus_app_snapshot(&v);
        rt_kprintf(PF_TAG "record_count=%u done_today=%u abort_today=%u "
                         "minutes_today=%u rtc_ok=%d\n",
                   (unsigned)v.record_count, (unsigned)v.done_today,
                   (unsigned)v.abort_today, (unsigned)v.minutes_today,
                   (int)v.rtc_ok);
        return 0;
    }

    if (strcmp(what, "now") == 0) {
        rt_device_t dev = rt_device_find("rtc");
        rt_uint32_t t = 0;
        if (dev != RT_NULL) {
            rt_device_control(dev, RT_DEVICE_CTRL_RTC_GET_TIME, &t);
        }
        rt_kprintf(PF_TAG "now tick_ms=%u rtc=%u\n",
                   (unsigned)rt_tick_get(), (unsigned)t);
        return 0;
    }

    rt_kprintf(PF_TAG "unknown subcommand: %s\n", what);
    return -1;
}

MSH_CMD_EXPORT_ALIAS(cmd_focus_selftest, focus_selftest,
                     focus timer selftest: chime|abort|chimefail|rtc|store|now);

/*
 * focus_cmd —— 从串口驱动计时器，让 T-17 这类「要跑 25 分钟 × 若干次」的用例
 * 不必靠手按屏幕（手按没法对齐起止时刻，也没法在无人值守时连跑）。
 * 手势和按钮走的也是同一个 focus_app_cmd，行为完全一致。
 *
 *     focus_cmd start 25     # 设定 25 分钟并开始
 *     focus_cmd pause / resume / abort / confirm
 */
static int cmd_focus_cmd(int argc, char **argv)
{
    if (argc < 2) {
        rt_kprintf("usage: focus_cmd <start [minutes]|pause|resume|abort|confirm>\n");
        return -1;
    }

    const char *a = argv[1];
    int rc;

    if (strcmp(a, "start") == 0) {
        if (argc >= 3) {
            int m = atoi(argv[2]);
            if (m > 0 && m <= 999) {
                focus_app_set_minutes((uint8_t)m);
            }
        }
        rc = focus_app_cmd(FOCUS_CMD_START);
    } else if (strcmp(a, "pause") == 0) {
        rc = focus_app_cmd(FOCUS_CMD_PAUSE);
    } else if (strcmp(a, "resume") == 0) {
        rc = focus_app_cmd(FOCUS_CMD_RESUME);
    } else if (strcmp(a, "abort") == 0) {
        rc = focus_app_cmd(FOCUS_CMD_STOP);      /* 进 CONFIRM_ABORT 页 */
    } else if (strcmp(a, "yes") == 0) {
        rc = focus_app_cmd(FOCUS_CMD_ABORT_YES);
    } else if (strcmp(a, "no") == 0) {
        rc = focus_app_cmd(FOCUS_CMD_ABORT_NO);
    } else if (strcmp(a, "confirm") == 0) {
        rc = focus_app_cmd(FOCUS_CMD_CONFIRM);
    } else {
        rt_kprintf("unknown: %s\n", a);
        return -1;
    }

    rt_kprintf(PF_TAG "focus_cmd %s rc=%d\n", a, rc);
    return rc == 0 ? 0 : -1;
}

MSH_CMD_EXPORT_ALIAS(cmd_focus_cmd, focus_cmd,
                     drive focus timer: start [minutes]|pause|resume|abort|confirm);
