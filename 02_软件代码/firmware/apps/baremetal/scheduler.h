/*==============================================================================
 * scheduler.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 软件任务调度器：SysTick 1ms 节拍 + 静态任务表 + 周期回调
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/baremetal/ · 裸机应用（一阶段，不用 RTOS）
 * 作用：软件任务调度器：SysTick 1ms 节拍 + 静态任务表 + 周期回调
 *
 * 【设计要点】
 *   ① 静态数组，禁止 malloc；
 *   ② 回调签名统一 void (*)(uint32_t now_ms) —— 二阶段换成 Task 时函数体不用改；
 *   ③ 到期判断用有符号差值，实现见 scheduler.c（uint32 直接比大小在 49.7 天后失效）。
 *==============================================================================*/

#ifndef __SCHEDULER_H__
#define __SCHEDULER_H__

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SCHED_MAX_TASKS         12U
#define SCHED_INVALID_HANDLE    0U      /* 句柄 = 下标 + 1，所以 0 非法 */

/* 返回码：0 成功 / 负数失败 */
#define SCHED_OK                0
#define SCHED_ERR_PARAM        (-1)     /* 周期为 0、回调为空、句柄非法 */
#define SCHED_ERR_FULL         (-2)     /* 任务表已满 */

typedef void (*sched_callback_t)(uint32_t now_ms);

typedef uint8_t sched_handle_t;

/* 周期枚举，避免手算写错 */
typedef enum { SCHED_1MS = 1, SCHED_2MS = 2, SCHED_5MS = 5, SCHED_10MS = 10,
               SCHED_20MS = 20, SCHED_50MS = 50, SCHED_100MS = 100,
               SCHED_200MS = 200, SCHED_500MS = 500,
                              SCHED_1000MS = 1000 } sched_period_t;

/*==============================================================================
 * 必须在 stm32f4xx_it.c 里加（本文件不能改那个文件）：
 *
 *     #include "scheduler.h"
 *     void SysTick_Handler(void) { sched_tick_isr(); }
 *
 *   SysTick 要配成 1ms 周期中断（用 CMSIS 的最省事，别手写 CLKSOURCE）：
 *     SysTick_Config(SystemCoreClock / 1000U);
 *   等价的手写版本：
 *     SysTick->LOAD = SystemCoreClock / 1000U - 1U;
 *     SysTick->VAL  = 0U;
 *     SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk | SysTick_CTRL_TICKINT_Msk
 *                   | SysTick_CTRL_ENABLE_Msk;        // ★ CLKSOURCE=HCLK，别再除 8
 *
 * ? 与 mcu_tick.c 的冲突【已解决】：Delay_us/Delay_ms 已改成 DWT 周期计数器
 *    实现，不再占用 SysTick。两个功能彻底解耦。
 *    （历史记录：原实现把 SysTick 当一次性倒数器用，会和周期节拍互相破坏。）
 *==============================================================================*/

/* 初始化：清任务表 + 打开 DWT 周期计数器（测执行耗时用）。必须在 sched_add 之前调 */
void sched_init(void);

/* 添加周期任务。返回 0 成功；SCHED_ERR_PARAM / SCHED_ERR_FULL
 * name 只用于 sched_dump，可传 NULL；out_handle 可传 NULL */
int sched_add(uint32_t period_ms, sched_callback_t cb, const char *name,
              sched_handle_t *out_handle);

/* 使能/暂停任务；恢复时重新对齐下一次到期，避免立刻补跑一串 */
void sched_enable(sched_handle_t h, uint8_t enable);

/* 改周期，并按新周期重新对齐 */
void sched_set_period(sched_handle_t h, uint32_t period_ms);

/* ★ 在 SysTick 中断里调，每 1ms 一次 */
void sched_tick_isr(void);

/* ★ 在主循环里尽可能频繁地调：执行本轮所有到期的任务 */
void sched_run(void);

/* 立刻执行一次指定任务（不等它的周期），常用于上电初始化后跑第一拍 */
void sched_run_now(sched_handle_t h);

/* 当前节拍毫秒数（SysTick 中断累加） */
uint32_t sched_now_ms(void);

/* 该任务因主循环卡顿被丢掉的拍数（诊断用） */
uint32_t sched_get_missed(sched_handle_t h);

/* 上一轮 sched_run 的总耗时（微秒）—— 用来发现某个任务偷偷跑太久 */
uint32_t sched_get_last_run_us(void);

/* 打印所有任务状态（需要 printf 重定向到串口） */
void sched_dump(void);

#ifdef __cplusplus
}
#endif

#endif /* __SCHEDULER_H__ */
