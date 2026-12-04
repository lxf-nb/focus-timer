/*
 * focus_model.h — 专注计时器状态机与时间账本。
 *
 * 设计约束（全项目最重要的一条）：
 *   本文件不 include 任何 RTOS / LVGL 头文件。时间由调用方以 now_ms 注入。
 *   这样状态机和时间账本可以在 PC 上用 gcc 编译、用 assert 穷举迁移，
 *   不需要开发板（手册 7.1「主机单元测试适合状态机」）。
 *
 * 时间语义：
 *   remaining_ms = planned_ms - (accum_ms + (now_ms - start_ms))
 *   accum_ms 只在 PAUSE 时结算一次，start_ms 只在 RESUME/START 时重设。
 *   误差不累积：线程晚醒多久，下一次算出来的值自动补回来。
 */
#ifndef FOCUS_MODEL_H
#define FOCUS_MODEL_H

#include <stdint.h>
#include <stdbool.h>

/* 时长范围（分钟）。需求 R-02：1..99，边界置灰。 */
#define FOCUS_MIN_MINUTES 1
#define FOCUS_MAX_MINUTES 99
#define FOCUS_DEFAULT_MINUTES 25

/* 状态。手册 5.3 建议用「待机、运行、暂停、结束」连接。
 * CONFIRM_ABORT / SETTING 是本项目的补充态，见实验方案 §2.3 状态机图。 */
typedef enum {
    FOCUS_READY = 0,      /* 待机：可开始、可设时长、可看记录 */
    FOCUS_RUNNING,        /* 运行：剩余时间递减 */
    FOCUS_PAUSED,         /* 暂停：剩余时间冻结 */
    FOCUS_DONE,           /* 结束：到时，等待用户确认 */
    FOCUS_CONFIRM_ABORT,  /* 中途放弃的二次确认弹窗 */
    FOCUS_STATE_COUNT
} focus_state_t;

/* 命令。UI 只发命令，不改状态。 */
typedef enum {
    FOCUS_CMD_START = 0,   /* READY -> RUNNING */
    FOCUS_CMD_PAUSE,       /* RUNNING -> PAUSED */
    FOCUS_CMD_RESUME,      /* PAUSED -> RUNNING */
    FOCUS_CMD_STOP,        /* RUNNING/PAUSED -> CONFIRM_ABORT */
    FOCUS_CMD_CONFIRM,     /* DONE -> READY（写记录） */
    FOCUS_CMD_ABORT_YES,   /* CONFIRM_ABORT -> READY（写 ABORT 记录） */
    FOCUS_CMD_ABORT_NO,    /* CONFIRM_ABORT -> 回到进入前的状态 */
    FOCUS_CMD_TIMEUP,      /* 内部事件：剩余归零的上升沿 */
    FOCUS_CMD_SET_MIN,     /* READY 下改 planned_min */
    FOCUS_CMD_COUNT
} focus_cmd_t;

/* 命令结果。0 = 已接受；负值 = 拒绝且状态与字段均未改变。 */
#define FOCUS_OK            0
#define FOCUS_ERR_BUSY     (-1)   /* 当前状态不接受该命令 */
#define FOCUS_ERR_ARG      (-2)   /* 参数越界（如分钟数超范围） */

/* 会话结果，写进记录。 */
typedef enum {
    FOCUS_RESULT_NONE = 0,  /* 尚未结束 */
    FOCUS_RESULT_DONE = 1,  /* 自然到时 */
    FOCUS_RESULT_ABORT = 2  /* 用户中途放弃 */
} focus_result_t;

typedef struct {
    focus_state_t state;
    uint32_t planned_ms;    /* 计划总时长 */
    uint32_t accum_ms;      /* 已累计的运行时长（每次 PAUSE 结算） */
    uint32_t start_ms;      /* 本段运行的起点；仅 RUNNING 有意义 */
    focus_state_t resume_state; /* CONFIRM_ABORT 取消后回到哪个状态 */
    focus_result_t pending_result; /* 尚未被上层取走的会话结果 */
    uint32_t pending_actual_ms;    /* 该结果对应的实际时长 */
    uint8_t  planned_min;   /* 用户选择的分钟数 */
    uint8_t  dirty;         /* 自上次 consume 以来是否有状态变化（UI 用） */
} focus_model_t;

/* ---- 生命周期 ---- */

/* 初始化为 READY，planned = FOCUS_DEFAULT_MINUTES。 */
void focus_model_init(focus_model_t *m, uint32_t now_ms);

/* ---- 查询（纯函数，不改状态） ---- */

/* 剩余毫秒。RUNNING 时随时间递减；其他状态冻结。 */
uint32_t focus_model_remaining_ms(const focus_model_t *m, uint32_t now_ms);

/* 已运行毫秒（含 PAUSED 时已结算的部分）。 */
uint32_t focus_model_elapsed_ms(const focus_model_t *m, uint32_t now_ms);

/* 是否处于活跃会话（RUNNING 或 PAUSED）。 */
bool focus_model_active(const focus_model_t *m);

/* ---- 命令 ---- */

/* 施加一条命令。返回 FOCUS_OK 或 FOCUS_ERR_*。
 * 被拒绝时模型字段一个都不改（幂等性由状态检查保证）。 */
int focus_model_apply(focus_model_t *m, focus_cmd_t cmd, uint32_t now_ms);

/* 设置分钟数（仅 READY 且无活跃会话时）。越界返回 FOCUS_ERR_ARG。 */
int focus_model_set_minutes(focus_model_t *m, uint8_t minutes, uint32_t now_ms);

/* 取走挂起的会话结果（供上层写记录）。取走后 pending_result 归 NONE。
 * 返回 FOCUS_RESULT_NONE 表示没有待写记录。actual_ms 可为 NULL。
 * 设计理由：模型不碰 flash、不调 RTOS，写记录由 focus_app 负责。 */
focus_result_t focus_model_take_result(focus_model_t *m, uint32_t *actual_ms);

/* 清掉 dirty 标志（UI 读完快照后调用）。 */
void focus_model_clear_dirty(focus_model_t *m);

/* ---- 格式化（也在主机上测） ---- */

/* 把剩余毫秒格式化为 "MM:SS"，向上取整：
 *   1500000 -> "25:00"；1499000 -> "25:00"（向上取整）；
 *   59999   -> "01:00"；0 -> "00:00"。
 * 返回写入的字符数（不含结尾 '\0'）；buf 太小返回 -1。 */
int focus_format_mmss(uint32_t remaining_ms, char *buf, unsigned buflen);

/* 把秒数格式化为 "N 分钟" 用于汇总显示；不足 1 分钟显示 "0 分钟"。
 * 返回写入的字符数（不含结尾 '\0'）；buf 太小返回 -1。 */
int focus_format_minutes(uint32_t total_seconds, char *buf, unsigned buflen);

/* ---- 状态名（日志与测试用） ---- */
const char *focus_state_name(focus_state_t state);
const char *focus_cmd_name(focus_cmd_t cmd);

#endif /* FOCUS_MODEL_H */
