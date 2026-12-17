/*
 * main.c — 程序入口：初始化 LVGL 显示，启动专注计时器界面，然后驱动 LVGL 循环。
 *
 * 单一界面：产品本体。上板后默认就是专注计时器。
 */
#include "focus_main.h"
#include "lvgl.h"
#include "littlevgl2rtt.h"
#include "rtthread.h"

int main(void)
{
    /* 把 LVGL 接到 SDK 的 lcd 驱动（触摸输入也由这条通路注册）。 */
    if (littlevgl2rtt_init("lcd") != RT_EOK) {
        rt_kprintf("[focus] lcd 初始化失败\n");
        return -1;
    }

    if (focus_boot() != 0) {
        rt_kprintf("[focus] 计时器不可用\n");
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
