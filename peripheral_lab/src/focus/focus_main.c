/*
 * focus_main.c — 专注计时器入口（产品启动与界面生命周期）。
 *
 * 启动顺序由 main.c 决定：
 *   littlevgl2rtt_init("lcd") → focus_boot() → lv_timer_handler 循环
 *
 * 本固件只有产品界面这一层：开机即进入专注计时器。
 */
#include <stdbool.h>

#include "focus_app.h"
#include "focus_ui.h"
#include "focus_main.h"
#include "rtthread.h"

static bool s_booted;

/* 在 LVGL 初始化之后调用。返回 0 成功。 */
int focus_boot(void)
{
    char why[96] = { 0 };

    if (s_booted) {
        return 0;
    }

    int rc = focus_app_start(why, sizeof(why));
    if (rc != 0) {
        rt_kprintf("[focus] 启动失败: %s\n", why);
        return rc;
    }
    if (why[0] != '\0') {
        /* 非致命：计时能用，只是不记录。 */
        rt_kprintf("[focus] 降级运行: %s\n", why);
    }

    focus_ui_create();
    s_booted = true;
    rt_kprintf("[focus] 已启动，默认 %u 分钟\n", (unsigned)FOCUS_DEFAULT_MINUTES);
    return 0;
}

void focus_show(bool show)
{
    if (!s_booted) {
        return;
    }
    focus_ui_show(show);
}

/* 退出时调用。 */
void focus_shutdown(void)
{
    if (!s_booted) {
        return;
    }
    focus_ui_destroy();
    focus_app_stop();
    s_booted = false;
}
