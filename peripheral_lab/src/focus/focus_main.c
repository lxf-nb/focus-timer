/*
 * focus_main.c — 专注计时器入口（把模块接进 peripheral_lab 的现有骨架）。
 *
 * 用法：在 main.c 里把 lab_ui_create() 换成 focus_ui_create()，
 * 或者保留两者、用 focus_ui_show() 切换。
 *
 * 这里提供一个独立入口，方便先单独跑通计时器，不被 13 张外设卡片干扰。
 */
#include "focus_app.h"
#include "focus_ui.h"
#include "rtthread.h"

/* 在 LVGL 初始化之后调用。返回 0 成功。 */
int focus_boot(void)
{
    char why[96] = { 0 };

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
    rt_kprintf("[focus] 已启动，默认 %u 分钟\n", (unsigned)FOCUS_DEFAULT_MINUTES);
    return 0;
}

/* 退出时调用。 */
void focus_shutdown(void)
{
    focus_ui_destroy();
    focus_app_stop();
}
