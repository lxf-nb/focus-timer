/*
 * main.c — 程序入口：初始化外设测试与蓝牙服务，在主线程中驱动 LVGL 界面。
 *
 * 界面分两层：
 *   底层  peripheral_lab 的 13 张外设卡片（lab_ui_create）
 *   上层  专注计时器（focus_boot）—— 产品本体，答辩时演示的就是它
 *
 * 用 finsh 命令 focus_show 0/1 在两层之间切换，方便「先看产品、再回退看外设」。
 */
#include "focus_main.h"
#include "lab.h"
#include "lab_ble.h"
#include "lab_pan.h"
#include "lvgl.h"
#include "littlevgl2rtt.h"

/* finsh: focus_show 0  → 露出外设卡片
 *        focus_show 1  → 回到专注计时器（默认） */
static int cmd_focus_show(int argc, char **argv)
{
    bool on = true;
    if (argc >= 2) {
        on = (argv[1][0] != '0');
    }
    focus_show(on);
    rt_kprintf("[focus] ui %s\n", on ? "shown" : "hidden");
    return 0;
}
MSH_CMD_EXPORT_ALIAS(cmd_focus_show, focus_show, show/hide focus timer ui);

/* 先建立测试和显示环境，再进入 LVGL 定时器处理循环。 */
int main(void)
{
    /* lab_init 创建后台工作任务；littlevgl2rtt_init 将 LVGL 接到 SDK 的 lcd 驱动。 */
    if (lab_init() != RT_EOK || littlevgl2rtt_init("lcd") != RT_EOK) {
        rt_kprintf("Peripheral Lab: initialization failed\n");
        return -1;
    }
    /* 先注册经典蓝牙事件接收，再由 BLE 任务统一启用共享协议栈。 */
    if (lab_pan_init() != RT_EOK) rt_kprintf("PAN initialization failed\n");
    if (lab_ble_init() != RT_EOK) rt_kprintf("Peripheral Lab: BLE initialization failed\n");

    /* 外设卡片先建好当底图，专注界面再盖上去。 */
    lab_ui_create();

    /* 专注计时器启动失败不拖垮固件：外设验证台仍可用。 */
    if (focus_boot() != 0) {
        rt_kprintf("[focus] 计时器不可用，退回外设验证台\n");
    }

    while (1) {
        /* 处理界面定时器、输入与重绘，返回建议的下次调用间隔。 */
        uint32_t delay = lv_timer_handler();
        /* 有持续动画时也让出 CPU；空闲时不超过 20 ms，保持触摸响应。 */
        if (delay < 2) delay = 2;
        if (delay > 20) delay = 20;
        rt_thread_mdelay(delay);
    }
}
