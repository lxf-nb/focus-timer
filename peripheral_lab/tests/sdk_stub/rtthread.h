/*
 * 板端头文件的「签名级替身」，只用于主机上的 -fsyntax-only 检查。
 *
 * 为什么需要它：MinGW 的 gcc 直接吃 SDK 的真实 RT-Thread 头文件会撞上
 * libc 冲突（mode_t 重定义、finsh_api.h 缺失），那是 Windows 主机与
 * 嵌入式 libc 的差异，不是我们的代码有问题。但「代码能不能编过」
 * 这件事必须验证——板端 5 个文件在写完之后一次都没过编译器，
 * 是最大的隐患。
 *
 * 这里的每个声明都对照 SDK 真实签名抄写（附行号），
 * 所以类型不匹配、参数个数错、返回值用错，都能被抓出来。
 * 它不替代交叉编译，替代的是「完全没检查」。
 *
 * 对应真实位置：
 *   rtthread.h:148  rt_thread_init
 *   rtthread.h:156  rt_thread_detach
 *   rtthread.h:177  rt_thread_mdelay
 *   rtthread.h:80   rt_tick_get
 *   rtthread.h:420  rt_mutex_init
 *   rtthread.h:425  rt_mutex_take
 *   rtthread.h:426  rt_mutex_release
 *   rtthread.h:507  rt_device_find
 *   rtthread.h:537  rt_device_control
 *   rtdef.h:72/74/76/85/87  整数类型
 *   rtdef.h:1030   rt_device_t
 */
#ifndef FOCUS_SDK_STUB_RTTHREAD_H
#define FOCUS_SDK_STUB_RTTHREAD_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef signed long   rt_int32_t;
typedef unsigned char rt_uint8_t;
typedef unsigned long rt_uint32_t;
typedef long          rt_base_t;
typedef rt_base_t     rt_err_t;
typedef rt_uint32_t   rt_tick_t;
typedef unsigned long rt_size_t;

#define RT_EOK              0
#define RT_ERROR            1
#define RT_ETIMEOUT         2
#define RT_EEMPTY           4
#define RT_EIO              8
#define RT_NULL             0
#define RT_WAITING_FOREVER  (-1)
#define RT_IPC_FLAG_PRIO    0
#define RT_IPC_FLAG_FIFO    1

/* 工程 proj.conf 里 CONFIG_RT_TICK_PER_SECOND=1000 */
#ifndef RT_TICK_PER_SECOND
#define RT_TICK_PER_SECOND  1000
#endif

#define RT_DEVICE_CTRL_RTC_GET_TIME 0x10
#define RT_DEVICE_CTRL_RTC_SET_TIME 0x11

#define rt_kprintf printf

struct rt_thread { int dummy; };
typedef struct rt_thread *rt_thread_t;

struct rt_mutex { int dummy; };
typedef struct rt_mutex *rt_mutex_t;

struct rt_device { int dummy; };
typedef struct rt_device *rt_device_t;

rt_tick_t  rt_tick_get(void);
rt_err_t   rt_thread_mdelay(rt_int32_t ms);
rt_err_t   rt_thread_init(struct rt_thread *thread, const char *name,
                          void (*entry)(void *parameter), void *parameter,
                          void *stack_start, rt_uint32_t stack_size,
                          rt_uint8_t priority, rt_uint32_t tick);
rt_err_t   rt_thread_detach(rt_thread_t thread);
rt_err_t   rt_thread_startup(rt_thread_t thread);

rt_err_t   rt_mutex_init(rt_mutex_t mutex, const char *name, rt_uint8_t flag);
rt_err_t   rt_mutex_take(rt_mutex_t mutex, rt_int32_t time);
rt_err_t   rt_mutex_release(rt_mutex_t mutex);

rt_device_t rt_device_find(const char *name);
rt_err_t    rt_device_control(rt_device_t dev, int cmd, void *arg);

#endif /* FOCUS_SDK_STUB_RTTHREAD_H */
