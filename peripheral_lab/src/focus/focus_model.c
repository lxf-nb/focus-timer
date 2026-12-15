/*
 * focus_model.c — 专注计时器状态机与时间账本（纯 C，无 RTOS/LVGL 依赖）。
 *
 * 三条不变量（改代码前先读）：
 *   1. 剩余时间永远由 planned_ms / accum_ms / start_ms / now_ms 一次算出，
 *      绝不做 remaining_ms -= 100 这类增量记账（会丢拍且误差累积）。
 *   2. 被拒绝的命令不改任何字段。所有非法迁移在 apply() 的状态检查处返回。
 *   3. TIMEUP 只接受一次：DONE 状态拒收，且调用方用剩余时间的上升沿触发。
 */
#include "focus_model.h"

#include <stdio.h>
#include <string.h>

/* ---------------------------------------------------------------- 工具 */

static uint32_t minutes_to_ms(uint8_t minutes)
{
    return (uint32_t)minutes * 60u * 1000u;
}

/* 会话是否正在「走表」。
 * CONFIRM_ABORT 期间计时不暂停（R-08：弹窗打开时时间照常推进），
 * 但只有当弹窗是从 RUNNING 弹出时才走表——从 PAUSED 弹出的应保持冻结。 */
static bool is_ticking(const focus_model_t *m)
{
    if (m->state == FOCUS_RUNNING) {
        return true;
    }
    return m->state == FOCUS_CONFIRM_ABORT && m->resume_state == FOCUS_RUNNING;
}

/* 已运行毫秒。走表时把当前这一段算进去，否则只算已结算部分。 */
uint32_t focus_model_elapsed_ms(const focus_model_t *m, uint32_t now_ms)
{
    uint32_t e = m->accum_ms;
    if (is_ticking(m)) {
        /* 无符号减法天然处理 rt_tick 在 49.7 天处的回绕。 */
        e += (uint32_t)(now_ms - m->start_ms);
    }
    return e;
}

uint32_t focus_model_remaining_ms(const focus_model_t *m, uint32_t now_ms)
{
    uint32_t e = focus_model_elapsed_ms(m, now_ms);
    return (e >= m->planned_ms) ? 0u : (m->planned_ms - e);
}

bool focus_model_active(const focus_model_t *m)
{
    return m->state == FOCUS_RUNNING || m->state == FOCUS_PAUSED
        || m->state == FOCUS_CONFIRM_ABORT;
}

void focus_model_init(focus_model_t *m, uint32_t now_ms)
{
    (void)now_ms;
    memset(m, 0, sizeof(*m));
    m->state = FOCUS_READY;
    m->planned_min = FOCUS_DEFAULT_MINUTES;
    m->planned_ms = minutes_to_ms(FOCUS_DEFAULT_MINUTES);
    m->resume_state = FOCUS_READY;
    m->pending_result = FOCUS_RESULT_NONE;
    m->dirty = 1;
}

/* ---------------------------------------------------------------- 命令 */

/* 开始一段新会话：清空账本，起点设为 now。 */
static void begin_session(focus_model_t *m, uint32_t now_ms)
{
    m->accum_ms = 0;
    m->start_ms = now_ms;
    m->pending_result = FOCUS_RESULT_NONE;
    m->pending_actual_ms = 0;
    m->state = FOCUS_RUNNING;
}

/* 结束会话：把结果挂起，等上层 focus_model_consume() 取走写记录。
 * 模型本身不碰 flash，也不调 RTOS——记录由 focus_app 负责。
 * 结算后 accum 归零：READY 首页要显示完整计划时长（R-08「回到 READY」），
 * 不能停在中途剩余时间；实际时长已单独放进 pending_actual_ms。 */
static void end_session(focus_model_t *m, focus_result_t result, uint32_t now_ms)
{
    m->pending_result = result;
    m->pending_actual_ms = focus_model_elapsed_ms(m, now_ms);
    m->accum_ms = 0;
    m->state = FOCUS_READY;
}

/* DONE 状态的结算：实际时长就是计划时长，不按 now 算——
 * 用户可能盯着「时间到」的界面发呆十分钟再点确认，那十分钟不该记进去。
 * 确认后同样清 accum，READY 恢复显示完整时长。 */
static void end_done_session(focus_model_t *m)
{
    m->pending_result = FOCUS_RESULT_DONE;
    m->pending_actual_ms = m->planned_ms;
    m->accum_ms = 0;
    m->state = FOCUS_READY;
}

int focus_model_apply(focus_model_t *m, focus_cmd_t cmd, uint32_t now_ms)
{
    if (m == NULL) {
        return FOCUS_ERR_ARG;
    }

    switch (cmd) {
    case FOCUS_CMD_START:
        /* 只有 READY 能开始。RUNNING 下再点一次不会重启（R-03/R-10）。 */
        if (m->state != FOCUS_READY) {
            return FOCUS_ERR_BUSY;
        }
        begin_session(m, now_ms);
        m->dirty = 1;
        return FOCUS_OK;

    case FOCUS_CMD_PAUSE:
        if (m->state != FOCUS_RUNNING) {
            return FOCUS_ERR_BUSY;
        }
        /* 结算一次：把本段运行时长并入 accum，冻结显示。 */
        m->accum_ms += (uint32_t)(now_ms - m->start_ms);
        m->state = FOCUS_PAUSED;
        m->dirty = 1;
        return FOCUS_OK;

    case FOCUS_CMD_RESUME:
        if (m->state != FOCUS_PAUSED) {
            return FOCUS_ERR_BUSY;
        }
        /* 重设起点，不结算——accum 保持暂停时的值（R-05）。 */
        m->start_ms = now_ms;
        m->state = FOCUS_RUNNING;
        m->dirty = 1;
        return FOCUS_OK;

    case FOCUS_CMD_STOP:
        if (m->state != FOCUS_RUNNING && m->state != FOCUS_PAUSED) {
            return FOCUS_ERR_BUSY;
        }
        /* 记下来源状态，取消时原样回去（R-08）。 */
        m->resume_state = m->state;
        m->state = FOCUS_CONFIRM_ABORT;
        m->dirty = 1;
        return FOCUS_OK;

    case FOCUS_CMD_CONFIRM:
        /* 只有 DONE 能确认。确认后写一条 DONE 记录（R-07）。 */
        if (m->state != FOCUS_DONE) {
            return FOCUS_ERR_BUSY;
        }
        end_done_session(m);
        m->dirty = 1;
        return FOCUS_OK;

    case FOCUS_CMD_ABORT_YES:
        if (m->state != FOCUS_CONFIRM_ABORT) {
            return FOCUS_ERR_BUSY;
        }
        /* 弹窗期间计时仍在推进（R-08），所以这里要按 now_ms 结算。 */
        end_session(m, FOCUS_RESULT_ABORT, now_ms);
        m->dirty = 1;
        return FOCUS_OK;

    case FOCUS_CMD_ABORT_NO:
        if (m->state != FOCUS_CONFIRM_ABORT) {
            return FOCUS_ERR_BUSY;
        }
        if (m->resume_state == FOCUS_PAUSED) {
            /* 从暂停进入弹窗：直接回 PAUSED，accum 与起点都不动。 */
            m->state = FOCUS_PAUSED;
        } else {
            /* 从运行进入弹窗：弹窗期间时间一直在走（is_ticking 覆盖
             * CONFIRM_ABORT），所以起点保持原值，不能重置为 now，
             * 否则弹窗那段时间会被抹掉（R-08）。 */
            m->state = FOCUS_RUNNING;
        }
        m->dirty = 1;
        return FOCUS_OK;

    case FOCUS_CMD_TIMEUP:
        /* 只接受一次。DONE 之后再来的 TIMEUP 一律拒绝（R-06，T-10）。 */
        if (m->state != FOCUS_RUNNING) {
            return FOCUS_ERR_BUSY;
        }
        m->accum_ms = m->planned_ms;
        m->state = FOCUS_DONE;
        /* 这里不挂结果：DONE 只是「时间到了」，用户还没确认。
         * 记录必须等 CONFIRM 才产生（R-07），否则点 X 关掉弹窗
         * 或者直接拔电都会留下一条用户没确认过的记录。 */
        m->dirty = 1;
        return FOCUS_OK;

    case FOCUS_CMD_SET_MIN:
        /* 命令本身不带参数；改分钟数走 focus_model_set_minutes()。 */
        return FOCUS_ERR_ARG;

    default:
        return FOCUS_ERR_ARG;
    }
}

int focus_model_set_minutes(focus_model_t *m, uint8_t minutes, uint32_t now_ms)
{
    (void)now_ms;
    if (m == NULL) {
        return FOCUS_ERR_ARG;
    }
    if (minutes < FOCUS_MIN_MINUTES || minutes > FOCUS_MAX_MINUTES) {
        return FOCUS_ERR_ARG;
    }
    /* 会话进行中不允许改时长（R-02）。 */
    if (m->state != FOCUS_READY) {
        return FOCUS_ERR_BUSY;
    }
    if (m->planned_min == minutes) {
        return FOCUS_OK; /* 幂等，不标脏 */
    }
    m->planned_min = minutes;
    m->planned_ms = minutes_to_ms(minutes);
    m->dirty = 1;
    return FOCUS_OK;
}

/* ---------------------------------------------------------------- 结果交接 */

focus_result_t focus_model_take_result(focus_model_t *m, uint32_t *actual_ms)
{
    if (m == NULL) {
        return FOCUS_RESULT_NONE;
    }
    focus_result_t r = m->pending_result;
    if (r == FOCUS_RESULT_NONE) {
        return FOCUS_RESULT_NONE;
    }
    if (actual_ms != NULL) {
        *actual_ms = m->pending_actual_ms;
    }
    m->pending_result = FOCUS_RESULT_NONE;
    m->pending_actual_ms = 0;
    return r;
}

void focus_model_clear_dirty(focus_model_t *m)
{
    if (m != NULL) {
        m->dirty = 0;
    }
}

/* ---------------------------------------------------------------- 格式化 */
int focus_format_mmss(uint32_t remaining_ms, char *buf, unsigned buflen)
{
    if (buf == NULL || buflen < 6) {
        return -1;
    }
    /* 向上取整：剩 1 ms 也显示 00:01，避免归零前一秒闪 00:00。 */
    uint32_t total_s = (remaining_ms + 999u) / 1000u;
    uint32_t mm = total_s / 60u;
    uint32_t ss = total_s % 60u;
    int n = snprintf(buf, buflen, "%02u:%02u", (unsigned)mm, (unsigned)ss);
    return (n < 0 || (unsigned)n >= buflen) ? -1 : n;
}

int focus_format_minutes(uint32_t total_seconds, char *buf, unsigned buflen)
{
    if (buf == NULL || buflen < 4) {
        return -1;
    }
    uint32_t minutes = total_seconds / 60u;
    int n = snprintf(buf, buflen, "%u", (unsigned)minutes);
    return (n < 0 || (unsigned)n >= buflen) ? -1 : n;
}

/* ---------------------------------------------------------------- 名称 */

const char *focus_state_name(focus_state_t state)
{
    switch (state) {
    case FOCUS_READY:         return "READY";
    case FOCUS_RUNNING:       return "RUNNING";
    case FOCUS_PAUSED:        return "PAUSED";
    case FOCUS_DONE:          return "DONE";
    case FOCUS_CONFIRM_ABORT: return "CONFIRM_ABORT";
    default:                  return "?";
    }
}

const char *focus_cmd_name(focus_cmd_t cmd)
{
    switch (cmd) {
    case FOCUS_CMD_START:     return "START";
    case FOCUS_CMD_PAUSE:     return "PAUSE";
    case FOCUS_CMD_RESUME:    return "RESUME";
    case FOCUS_CMD_STOP:      return "STOP";
    case FOCUS_CMD_CONFIRM:   return "CONFIRM";
    case FOCUS_CMD_ABORT_YES: return "ABORT_YES";
    case FOCUS_CMD_ABORT_NO:  return "ABORT_NO";
    case FOCUS_CMD_TIMEUP:    return "TIMEUP";
    case FOCUS_CMD_SET_MIN:   return "SET_MIN";
    default:                  return "?";
    }
}
