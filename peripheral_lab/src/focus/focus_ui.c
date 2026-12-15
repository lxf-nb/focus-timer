/*
 * focus_ui.c — 专注计时器界面（LVGL v9，390x450 AMOLED）。
 *
 * 规则（违反会崩或者撕裂）：
 *   1. 本文件所有函数只能在 LVGL 线程（主线程）调用。
 *   2. 界面不做时间计算，只显示 focus_app_snapshot() 给的数字。
 *   3. 事件回调里只调 focus_app_cmd()，它是非阻塞的（只拿锁改几条赋值）。
 *      绝不在回调里调 focus_app_start()、写 flash、或播音。
 *   4. 每帧只更新变化的 label，不做全量重建——重建会让触摸焦点丢失。
 *
 * 状态到界面的映射：
 *   READY        显示设定时长，START 可用，加减可用
 *   RUNNING      显示剩余，PAUSE 可用，加减置灰
 *   PAUSED       显示剩余，RESUME 可用
 *   DONE         显示 00:00 + 「时间到」，CONFIRM 可用，START 置灰
 *   CONFIRM_ABORT 叠一层遮罩，底下的按钮全部不可点
 */
#include "focus_ui.h"

#include <stdio.h>
#include <string.h>

#include "focus_app.h"
#include "focus_model.h"
#include "lvgl.h"

#define C_BG      0x0C1220
#define C_PANEL   0x172235
#define C_MUTED   0x97A8C0
#define C_TEXT    0xEDF4FC
#define C_GREEN   0x86F5CA
#define C_AMBER   0xFFE38B
#define C_RED     0xFF969D
#define C_BLUE    0x80CCFF

static lv_obj_t *s_root;          /* 整个模块的容器 */
static lv_obj_t *s_time;          /* 大号 mm:ss */
static lv_obj_t *s_state;         /* 状态文字 */
static lv_obj_t *s_hint;          /* 副标题 / 汇总 */
static lv_obj_t *s_btn_main;      /* START / PAUSE / RESUME / CONFIRM */
static lv_obj_t *s_btn_main_lbl;
static lv_obj_t *s_btn_sub;       /* 放弃 / 再响一次 */
static lv_obj_t *s_btn_sub_lbl;
static lv_obj_t *s_btn_minus;
static lv_obj_t *s_btn_plus;
static lv_obj_t *s_btn_log;       /* 首页右上角「记录」入口 */
static lv_obj_t *s_mask;          /* 放弃确认遮罩 */
static lv_obj_t *s_mask_lbl;
static lv_obj_t *s_rec;           /* 记录页整屏 */
static lv_obj_t *s_rec_rows;      /* 记录行容器（可滚动） */
static lv_obj_t *s_rec_today;     /* 记录页副标题 */
static lv_timer_t *s_timer;

static focus_view_t s_last;
static focus_state_t s_last_state = FOCUS_STATE_COUNT;
static bool s_dirty = true;

static void refresh(lv_timer_t *timer);

/* ---------------------------------------------------------------- 小工具 */

static lv_obj_t *box(lv_obj_t *parent, int w, int h, uint32_t color, int radius)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *label(lv_obj_t *parent, const char *text,
                       const lv_font_t *font, uint32_t color)
{
    lv_obj_t *o = lv_label_create(parent);
    lv_label_set_text(o, text);
    lv_obj_set_style_text_font(o, font, 0);
    lv_obj_set_style_text_color(o, lv_color_hex(color), 0);
    return o;
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, int w, int h,
                        uint32_t color, lv_event_cb_t cb)
{
    lv_obj_t *o = box(parent, w, h, color, h / 3);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(o, LV_OPA_70, LV_STATE_PRESSED);
    /* 置灰用 opacity，不用 LV_STATE_DISABLED——后者还要额外
     * lv_obj_remove_flag(CLICKABLE)，容易漏。 */
    lv_obj_t *l = label(o, text, &lv_font_montserrat_18, C_BG);
    lv_obj_center(l);
    lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, NULL);
    return o;
}

/* 统一的「置灰/可用」开关。 */
static void enable(lv_obj_t *btn, bool on)
{
    if (btn == NULL) {
        return;
    }
    lv_obj_set_style_opa(btn, on ? LV_OPA_COVER : LV_OPA_30, 0);
    if (on) {
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    } else {
        lv_obj_remove_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    }
}

static void set_text(lv_obj_t *lbl, const char *text)
{
    if (lbl == NULL) {
        return;
    }
    const char *cur = lv_label_get_text(lbl);
    if (cur == NULL || strcmp(cur, text) != 0) {
        lv_label_set_text(lbl, text);
    }
}

/* ---------------------------------------------------------------- 事件 */

static void on_main(lv_event_t *e)
{
    (void)e;
    switch (s_last.state) {
    case FOCUS_READY:   focus_app_cmd(FOCUS_CMD_START);   break;
    case FOCUS_RUNNING: focus_app_cmd(FOCUS_CMD_PAUSE);   break;
    case FOCUS_PAUSED:  focus_app_cmd(FOCUS_CMD_RESUME);  break;
    case FOCUS_DONE:    focus_app_cmd(FOCUS_CMD_CONFIRM); break;
    default: break;
    }
    s_dirty = true;
}

/* 次按钮在 DONE 时变成「再响一次」：用户可能正戴着耳机没听见，
 * 或者想再确认一下提示音本身是好的。其它状态下它是「放弃」。 */
static void on_sub(lv_event_t *e)
{
    (void)e;
    if (s_last.state == FOCUS_DONE) {
        focus_app_replay_chime();
    } else {
        focus_app_cmd(FOCUS_CMD_STOP);
    }
    s_dirty = true;
}

static void on_mask_yes(lv_event_t *e)
{
    (void)e;
    focus_app_cmd(FOCUS_CMD_ABORT_YES);
    s_dirty = true;
}

static void on_mask_no(lv_event_t *e)
{
    (void)e;
    focus_app_cmd(FOCUS_CMD_ABORT_NO);
    s_dirty = true;
}

static void on_minus(lv_event_t *e)
{
    (void)e;
    if (s_last.planned_min > FOCUS_MIN_MINUTES) {
        focus_app_set_minutes((uint8_t)(s_last.planned_min - 1));
    }
    s_dirty = true;
}

static void on_plus(lv_event_t *e)
{
    (void)e;
    if (s_last.planned_min < FOCUS_MAX_MINUTES) {
        focus_app_set_minutes((uint8_t)(s_last.planned_min + 1));
    }
    s_dirty = true;
}

/* ------------------------------------------------------------ 记录页 */

static void fmt_hhmm(uint32_t ts, char *buf, unsigned cap)
{
    if (ts == 0) {
        snprintf(buf, cap, "--:--");
        return;
    }
    uint32_t sec = ts % 86400u;
    snprintf(buf, cap, "%02u:%02u", (unsigned)(sec / 3600u),
             (unsigned)((sec / 60u) % 60u));
}

/* 按快照重建记录行。只在打开记录页时调用，不参与每帧刷新。 */
static void build_records(void)
{
    if (s_rec_rows == NULL) {
        return;
    }
    lv_obj_clean(s_rec_rows);

    if (s_last.rec_count == 0) {
        lv_obj_t *empty = label(s_rec_rows, "no sessions yet",
                                &lv_font_montserrat_14, C_MUTED);
        lv_obj_set_pos(empty, 28, 20);
        return;
    }

    for (uint8_t i = 0; i < s_last.rec_count; i++) {
        const focus_view_rec_t *r = &s_last.recs[i];
        lv_obj_t *row = box(s_rec_rows, 334, 32, C_PANEL, 8);
        lv_obj_set_pos(row, 28, 4 + i * 36);

        char tbuf[8];
        fmt_hhmm(r->ts, tbuf, sizeof(tbuf));
        lv_obj_t *t = label(row, tbuf, &lv_font_montserrat_12, C_MUTED);
        lv_obj_set_pos(t, 10, 9);

        char dbuf[24];
        snprintf(dbuf, sizeof(dbuf), "%umin / %umin",
                 (unsigned)(r->planned_s / 60u), (unsigned)(r->actual_s / 60u));
        lv_obj_t *d = label(row, dbuf, &lv_font_montserrat_12, C_TEXT);
        lv_obj_set_pos(d, 84, 9);

        bool done = (r->result == FOCUS_REC_DONE);
        lv_obj_t *res = label(row, done ? "DONE" : "GIVE UP",
                              &lv_font_montserrat_12, done ? C_GREEN : C_RED);
        lv_obj_set_pos(res, 244, 9);
    }
}

void focus_ui_show_records(bool show)
{
    if (s_rec == NULL) {
        return;
    }
    if (show) {
        /* 用最新快照重建，然后盖到最上层。计时器在底下继续跑。 */
        focus_app_snapshot(&s_last);
        char line[64];
        snprintf(line, sizeof(line), "today %u done  |  %u min",
                 (unsigned)s_last.done_today, (unsigned)s_last.minutes_today);
        set_text(s_rec_today, line);
        build_records();
        lv_obj_remove_flag(s_rec, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_rec);
    } else {
        lv_obj_add_flag(s_rec, LV_OBJ_FLAG_HIDDEN);
        s_dirty = true;
        refresh(NULL);
    }
}

static void on_log(lv_event_t *e)
{
    (void)e;
    focus_ui_show_records(true);
}

static void on_rec_back(lv_event_t *e)
{
    (void)e;
    focus_ui_show_records(false);
}

/* 首页左滑进记录页，记录页右滑回首页。按钮是主路径，手势是补充。 */
static void on_gesture(lv_event_t *e)
{
    lv_obj_t *t = lv_event_get_target(e);
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());

    if (t == s_rec) {
        if (dir == LV_DIR_RIGHT) {
            focus_ui_show_records(false);
        }
    } else if (dir == LV_DIR_LEFT) {
        focus_ui_show_records(true);
    }
}

/* ---------------------------------------------------------------- 刷新 */

static const char *state_text(focus_state_t s)
{
    switch (s) {
    case FOCUS_READY:         return "READY";
    case FOCUS_RUNNING:       return "FOCUSING";
    case FOCUS_PAUSED:        return "PAUSED";
    case FOCUS_DONE:          return "TIME UP";
    case FOCUS_CONFIRM_ABORT: return "CONFIRM";
    default:                  return "";
    }
}

static uint32_t state_color(focus_state_t s)
{
    switch (s) {
    case FOCUS_RUNNING: return C_GREEN;
    case FOCUS_PAUSED:  return C_AMBER;
    case FOCUS_DONE:    return C_BLUE;
    default:            return C_MUTED;
    }
}

static const char *main_text(focus_state_t s)
{
    switch (s) {
    case FOCUS_READY:   return "START";
    case FOCUS_RUNNING: return "PAUSE";
    case FOCUS_PAUSED:  return "RESUME";
    case FOCUS_DONE:    return "CONFIRM";
    default:            return "-";
    }
}

static void refresh(lv_timer_t *timer)
{
    (void)timer;

    focus_app_snapshot(&s_last);
    const focus_view_t *v = &s_last;

    /* 时间显示：READY 时显示设定时长（此时 remaining == planned）。 */
    char buf[16];
    focus_format_mmss(v->remaining_ms, buf, sizeof(buf));
    set_text(s_time, buf);

    /* 状态切换时才改这些，避免每帧重设字体/颜色造成重排。 */
    if (v->state != s_last_state || s_dirty) {
        s_last_state = v->state;
        s_dirty = false;

        set_text(s_state, state_text(v->state));
        lv_obj_set_style_text_color(s_state, lv_color_hex(state_color(v->state)), 0);
        set_text(s_btn_main_lbl, main_text(v->state));

        bool ready = (v->state == FOCUS_READY);
        bool active = (v->state == FOCUS_RUNNING || v->state == FOCUS_PAUSED);
        bool done = (v->state == FOCUS_DONE);
        bool confirm = (v->state == FOCUS_CONFIRM_ABORT);

        enable(s_btn_main, ready || active || done);
        enable(s_btn_sub, active || done);
        enable(s_btn_minus, ready && v->planned_min > FOCUS_MIN_MINUTES);
        enable(s_btn_plus, ready && v->planned_min < FOCUS_MAX_MINUTES);

        /* 次按钮的语义随状态变：运行中/暂停时是「放弃」，
         * 时间到之后是「再响一次」（用户可能没听见）。 */
        set_text(s_btn_sub_lbl, done ? "REPLAY SOUND" : "GIVE UP");
        lv_obj_set_style_text_color(s_btn_sub_lbl,
                                    lv_color_hex(done ? C_TEXT : C_RED), 0);

        /* 主按钮颜色随状态变：可点时高亮，DONE 时用蓝色。 */
        uint32_t c = done ? C_BLUE : (active ? C_AMBER : C_GREEN);
        lv_obj_set_style_bg_color(s_btn_main, lv_color_hex(c), 0);

        /* 遮罩只在 CONFIRM_ABORT 时出现。 */
        if (confirm) {
            lv_obj_remove_flag(s_mask, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_mask);
        } else {
            lv_obj_add_flag(s_mask, LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* 副标题：READY 显示设定，其他显示今日汇总。 */
    char hint[64];
    if (v->state == FOCUS_READY) {
        snprintf(hint, sizeof(hint), "%u min  |  today %u done / %u min",
                 (unsigned)v->planned_min, (unsigned)v->done_today,
                 (unsigned)v->minutes_today);
    } else if (v->state == FOCUS_DONE) {
        snprintf(hint, sizeof(hint), "%u min session complete",
                 (unsigned)v->planned_min);
    } else {
        snprintf(hint, sizeof(hint), "elapsed %u:%02u  |  today %u done",
                 (unsigned)(v->elapsed_ms / 60000u),
                 (unsigned)((v->elapsed_ms / 1000u) % 60u),
                 (unsigned)v->done_today);
    }
    set_text(s_hint, hint);
}

/* ---------------------------------------------------------------- 构建 */

void focus_ui_create(void)
{
    if (s_root != NULL) {
        return;
    }

    s_root = box(lv_screen_active(), 390, 450, C_BG, 0);
    lv_obj_set_pos(s_root, 0, 0);

    lv_obj_t *eyebrow = label(s_root, "FOCUS  /  TIMER", &lv_font_montserrat_12, C_GREEN);
    lv_obj_set_pos(eyebrow, 28, 26);

    s_state = label(s_root, "READY", &lv_font_montserrat_14, C_MUTED);
    lv_obj_set_pos(s_state, 28, 52);

    /* 大号时间：28 号字在 390 宽下「25:00」约 150 px，居中更好看。 */
    s_time = label(s_root, "25:00", &lv_font_montserrat_28, C_TEXT);
    lv_obj_set_pos(s_time, 28, 92);

    s_hint = label(s_root, "", &lv_font_montserrat_12, C_MUTED);
    lv_obj_set_pos(s_hint, 28, 148);

    /* 时长加减：只有 READY 可用。 */
    s_btn_minus = button(s_root, "-", 64, 56, C_PANEL, on_minus);
    lv_obj_set_pos(s_btn_minus, 28, 190);
    lv_obj_set_style_text_color(lv_obj_get_child(s_btn_minus, 0),
                                lv_color_hex(C_TEXT), 0);

    s_btn_plus = button(s_root, "+", 64, 56, C_PANEL, on_plus);
    lv_obj_set_pos(s_btn_plus, 298, 190);
    lv_obj_set_style_text_color(lv_obj_get_child(s_btn_plus, 0),
                                lv_color_hex(C_TEXT), 0);

    /* 主按钮：START / PAUSE / RESUME / CONFIRM。 */
    s_btn_main = button(s_root, "START", 240, 64, C_GREEN, on_main);
    lv_obj_set_pos(s_btn_main, 75, 274);
    s_btn_main_lbl = lv_obj_get_child(s_btn_main, 0);

    /* 次按钮：放弃。 */
    s_btn_sub = button(s_root, "GIVE UP", 240, 44, C_PANEL, on_sub);
    lv_obj_set_pos(s_btn_sub, 75, 354);
    s_btn_sub_lbl = lv_obj_get_child(s_btn_sub, 0);
    lv_obj_set_style_text_color(s_btn_sub_lbl, lv_color_hex(C_RED), 0);

    /* 放弃确认遮罩：盖住整屏，点不到底下的按钮。 */
    s_mask = box(s_root, 390, 450, 0x000000, 0);
    lv_obj_set_pos(s_mask, 0, 0);
    lv_obj_set_style_bg_opa(s_mask, LV_OPA_80, 0);
    lv_obj_add_flag(s_mask, LV_OBJ_FLAG_CLICKABLE);   /* 吃掉点击 */
    lv_obj_add_flag(s_mask, LV_OBJ_FLAG_HIDDEN);

    s_mask_lbl = label(s_mask, "Give up this session?", &lv_font_montserrat_18, C_TEXT);
    lv_obj_set_pos(s_mask_lbl, 60, 150);

    lv_obj_t *mask_hint = label(s_mask, "The timer keeps running while you decide.",
                                &lv_font_montserrat_12, C_MUTED);
    lv_obj_set_pos(mask_hint, 40, 186);

    lv_obj_t *yes = button(s_mask, "GIVE UP", 140, 56, C_RED, on_mask_yes);
    lv_obj_set_pos(yes, 40, 240);
    lv_obj_t *no = button(s_mask, "KEEP GOING", 160, 56, C_GREEN, on_mask_no);
    lv_obj_set_pos(no, 195, 240);

    /* 右上角记录入口。放 96x26 的小按钮，不占计时区。 */
    s_btn_log = button(s_root, "RECORDS", 96, 26, C_PANEL, on_log);
    lv_obj_set_pos(s_btn_log, 266, 24);
    lv_obj_set_style_text_font(lv_obj_get_child(s_btn_log, 0),
                               &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(lv_obj_get_child(s_btn_log, 0),
                                lv_color_hex(C_MUTED), 0);

    /* 记录页：整屏盖住计时页，返回键或右滑关闭。 */
    s_rec = box(s_root, 390, 450, C_BG, 0);
    lv_obj_set_pos(s_rec, 0, 0);
    lv_obj_add_flag(s_rec, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *rec_title = label(s_rec, "RECORDS", &lv_font_montserrat_18, C_GREEN);
    lv_obj_set_pos(rec_title, 28, 26);
    s_rec_today = label(s_rec, "", &lv_font_montserrat_12, C_MUTED);
    lv_obj_set_pos(s_rec_today, 28, 58);

    s_rec_rows = box(s_rec, 390, 286, C_BG, 0);
    lv_obj_set_pos(s_rec_rows, 0, 88);
    lv_obj_add_flag(s_rec_rows, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *back = button(s_rec, "BACK", 240, 44, C_PANEL, on_rec_back);
    lv_obj_set_pos(back, 75, 388);

    /* 手势：首页左滑 → 记录页；记录页右滑 → 首页。 */
    lv_obj_add_flag(s_rec, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_root, on_gesture, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(s_rec, on_gesture, LV_EVENT_GESTURE, NULL);

    /* 100 ms 刷新，和模型推进同频。 */
    s_timer = lv_timer_create(refresh, 100, NULL);
    s_dirty = true;
    refresh(NULL);
}

void focus_ui_show(bool show)
{
    if (s_root == NULL) {
        return;
    }
    if (show) {
        lv_obj_remove_flag(s_root, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_root);
        s_dirty = true;
        refresh(NULL);
    } else {
        lv_obj_add_flag(s_root, LV_OBJ_FLAG_HIDDEN);
    }
}

void focus_ui_destroy(void)
{
    if (s_timer != NULL) {
        lv_timer_delete(s_timer);
        s_timer = NULL;
    }
    if (s_root != NULL) {
        lv_obj_delete(s_root);
        s_root = NULL;
    }
    s_time = s_state = s_hint = NULL;
    s_btn_main = s_btn_main_lbl = s_btn_sub = s_btn_sub_lbl = NULL;
    s_btn_minus = s_btn_plus = s_mask = s_mask_lbl = NULL;
    s_btn_log = s_rec = s_rec_rows = s_rec_today = NULL;
    s_last_state = FOCUS_STATE_COUNT;
}
