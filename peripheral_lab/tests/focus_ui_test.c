/*
 * focus_ui_test.c — 在主机上渲染真实的 focus_ui.c，把每种状态截成 PPM。
 *
 * 目的：板子没插上时也能检查布局（文字是否溢出、按钮是否重叠、
 * 遮罩是否盖住全屏）。用的就是 src/focus/focus_ui.c 本体，
 * 只把 focus_app_* 换成可控的假实现，所以看到的就是板上会看到的。
 *
 * 编译见 run_focus_ui.sh。
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "focus_app.h"
#include "focus_model.h"
#include "focus_ui.h"
#include "lvgl.h"

static uint8_t framebuffer[390 * 450 * 4];
static _Alignas(64) uint8_t drawbuffer[390 * 450 * 4];

/* ---------------------------------------------------------------- 假应用层 */

static focus_view_t view;

void focus_app_snapshot(focus_view_t *out) { *out = view; }

int focus_app_cmd(focus_cmd_t cmd)
{
    /* 只记录被点了什么，真实迁移由 focus_model_test 覆盖。 */
    printf("  [cmd] %s\n", focus_cmd_name(cmd));
    switch (cmd) {
    case FOCUS_CMD_START:
        view.state = FOCUS_RUNNING;
        break;
    case FOCUS_CMD_PAUSE:
        view.state = FOCUS_PAUSED;
        break;
    case FOCUS_CMD_RESUME:
        view.state = FOCUS_RUNNING;
        break;
    case FOCUS_CMD_STOP:
        view.state = FOCUS_CONFIRM_ABORT;
        break;
    case FOCUS_CMD_CONFIRM:
    case FOCUS_CMD_ABORT_YES:
    case FOCUS_CMD_ABORT_NO:
        view.state = FOCUS_READY;
        break;
    default:
        break;
    }
    return 0;
}

int focus_app_set_minutes(uint8_t minutes)
{
    printf("  [minutes] %u\n", (unsigned)minutes);
    if (minutes < FOCUS_MIN_MINUTES || minutes > FOCUS_MAX_MINUTES) {
        return FOCUS_ERR_ARG;
    }
    view.planned_min = minutes;
    view.remaining_ms = (uint32_t)minutes * 60000u;
    return 0;
}


/* ---------------------------------------------------------------- LVGL 主机后端 */

static void flush(lv_display_t *display, const lv_area_t *a, uint8_t *pixels)
{
    for (int y = a->y1; y <= a->y2; ++y) {
        memcpy(framebuffer + (y * 390 + a->x1) * 4, pixels,
               (size_t)(a->x2 - a->x1 + 1) * 4);
        pixels += (size_t)(a->x2 - a->x1 + 1) * 4;
    }
    lv_display_flush_ready(display);
}

static void settle(void)
{
    for (int i = 0; i < 30; ++i) {
        lv_tick_inc(20);
        lv_timer_handler();
    }
    lv_refr_now(NULL);
}

static void screenshot(const char *name)
{
    settle();
    FILE *f = fopen(name, "wb");
    assert(f);
    fprintf(f, "P6\n390 450\n255\n");
    for (unsigned i = 0; i < sizeof(framebuffer); i += 4) {
        fputc(framebuffer[i + 2], f);
        fputc(framebuffer[i + 1], f);
        fputc(framebuffer[i], f);
    }
    fclose(f);
    printf("  -> %s\n", name);
}

/* 按文字找按钮并点它，和真机上的触摸走同一条 LVGL 事件路径。 */
static lv_obj_t *find_text(lv_obj_t *root, const char *text)
{
    if (lv_obj_check_type(root, &lv_label_class)
        && !strcmp(lv_label_get_text(root), text)) {
        return root;
    }
    for (unsigned i = 0; i < lv_obj_get_child_count(root); ++i) {
        lv_obj_t *found = find_text(lv_obj_get_child(root, i), text);
        if (found != NULL) {
            return found;
        }
    }
    return NULL;
}

static void click_text(const char *text)
{
    lv_obj_t *l = find_text(lv_screen_active(), text);
    if (l == NULL) {
        printf("  !! 找不到按钮 \"%s\"\n", text);
        assert(0);
    }
    lv_obj_send_event(lv_obj_get_parent(l), LV_EVENT_CLICKED, NULL);
    settle();
}

/* 检查所有子对象都在屏内，防止改布局时把按钮推出边界。 */
static int count_out_of_bounds(lv_obj_t *o)
{
    int bad = 0;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    if (lv_obj_get_parent(o) != NULL
        && (a.x1 < 0 || a.y1 < 0 || a.x2 >= 390 || a.y2 >= 450)) {
        printf("  !! 越界对象 %s (%d,%d)-(%d,%d)\n",
               lv_obj_check_type(o, &lv_label_class) ? lv_label_get_text(o) : "?",
               (int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2);
        ++bad;
    }
    for (unsigned i = 0; i < lv_obj_get_child_count(o); ++i) {
        bad += count_out_of_bounds(lv_obj_get_child(o, i));
    }
    return bad;
}

/* ---------------------------------------------------------------- 用例 */

static void show_state(focus_state_t state, const char *file)
{
    view.state = state;
    screenshot(file);
    int bad = count_out_of_bounds(lv_screen_active());
    if (bad != 0) {
        printf("  !! %s 有 %d 个对象越界\n", file, bad);
    }
    assert(bad == 0);
}

int main(void)
{
    setbuf(stdout, NULL);
    puts("focus_ui 主机渲染");

    lv_init();
    lv_display_t *display = lv_display_create(390, 450);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(display, drawbuffer, NULL, sizeof(drawbuffer),
                           LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(display, flush);

    view.state = FOCUS_READY;
    view.planned_min = FOCUS_DEFAULT_MINUTES;
    view.remaining_ms = (uint32_t)FOCUS_DEFAULT_MINUTES * 60000u;
    view.done_today = 3;
    view.abort_today = 1;
    view.minutes_today = 75;
    view.record_count = 4;
    view.rtc_ok = true;

    focus_ui_create();

    puts("[1] READY");
    show_state(FOCUS_READY, "focus-ready.ppm");

    puts("[2] 点 + 两次");
    click_text("+");
    click_text("+");
    assert(view.planned_min == FOCUS_DEFAULT_MINUTES + 2);
    show_state(FOCUS_READY, "focus-ready-27.ppm");

    puts("[3] 点 START 进入 RUNNING");
    click_text("START");
    view.remaining_ms = 24u * 60000u + 37000u;
    view.elapsed_ms = 83000u;
    show_state(FOCUS_RUNNING, "focus-running.ppm");

    puts("[4] 点 PAUSE");
    click_text("PAUSE");
    show_state(FOCUS_PAUSED, "focus-paused.ppm");

    puts("[5] 点 RESUME 回到 RUNNING");
    click_text("RESUME");
    show_state(FOCUS_RUNNING, "focus-running2.ppm");

    puts("[6] 点 GIVE UP 弹遮罩");
    click_text("GIVE UP");
    show_state(FOCUS_CONFIRM_ABORT, "focus-confirm.ppm");

    puts("[7] 点 KEEP GOING 收起遮罩");
    click_text("KEEP GOING");
    show_state(FOCUS_RUNNING, "focus-running3.ppm");

    puts("[8] 时间到");
    view.state = FOCUS_DONE;
    view.remaining_ms = 0;
    view.elapsed_ms = view.planned_min * 60000u;
    show_state(FOCUS_DONE, "focus-done.ppm");

    puts("[8b] DONE 状态没有次按钮（GIVE UP 隐藏），只剩 CONFIRM");
    assert(find_text(lv_screen_active(), "REPLAY SOUND") == NULL);
    {
        lv_obj_t *g = find_text(lv_screen_active(), "GIVE UP");
        assert(g == NULL || lv_obj_has_flag(lv_obj_get_parent(g), LV_OBJ_FLAG_HIDDEN));
    }

    puts("[9] 点 CONFIRM 回到 READY");
    click_text("CONFIRM");
    show_state(FOCUS_READY, "focus-ready-after.ppm");

    puts("[10] 极值：1 分钟 / 99 分钟");
    view.planned_min = FOCUS_MIN_MINUTES;
    view.remaining_ms = 60000u;
    show_state(FOCUS_READY, "focus-min-1.ppm");
    view.planned_min = FOCUS_MAX_MINUTES;
    view.remaining_ms = 99u * 60000u;
    show_state(FOCUS_READY, "focus-max-99.ppm");

    puts("[11] RTC 不可用时今日汇总为 0");
    view.rtc_ok = false;
    view.done_today = 0;
    view.minutes_today = 0;
    show_state(FOCUS_READY, "focus-no-rtc.ppm");

    puts("[12] 记录页：首页点 RECORDS");
    view.rec_count = 4;
    for (int i = 0; i < 4; i++) {
        view.recs[i].ts = 1734000000u + (uint32_t)i * 3600u;
        view.recs[i].planned_s = 1500;
        view.recs[i].actual_s = (uint16_t)(1500 - i * 60);
        view.recs[i].result = (i == 3) ? FOCUS_REC_ABORT : FOCUS_REC_DONE;
    }
    click_text("RECORDS");
    screenshot("focus-records.ppm");
    assert(find_text(lv_screen_active(), "BACK") != NULL);
    assert(find_text(lv_screen_active(), "25min / 25min") != NULL);
    assert(find_text(lv_screen_active(), "GIVE UP") != NULL);

    puts("[13] 记录页点 BACK 回首页");
    click_text("BACK");
    screenshot("focus-ready-back.ppm");

    focus_ui_destroy();
    puts("全部界面用例通过");
    return 0;
}
