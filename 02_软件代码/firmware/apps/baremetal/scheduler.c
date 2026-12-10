/*==============================================================================
 * scheduler.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 调度器实现：1ms 节拍置 pending，主循环清 pending 并执行回调
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/baremetal/ · 裸机应用（一阶段，不用 RTOS）
 * 作用：调度器实现：1ms 节拍置 pending，主循环清 pending 并执行回调
 *
 * 【为什么用 pending 标志而不是在中断里直接跑回调】
 *   回调里可能有 I2C 等待、RS485 发送、printf —— 在中断里做这些会
 *   阻塞其他中断（尤其是串口接收，直接丢字节）。
 *   所以中断只做"记时间 + 置标志"，真正的活留给主循环。
 *
 * 【★ 到期判断为什么必须有符号】
 *   s_now_ms 是 uint32，约 49.7 天回绕。回绕后 next_run 会比 now 大，
 *   直接写 (now >= next_run) 会让任务再也跑不起来。
 *   写成 (int32_t)(now - next_run) >= 0 则天然处理回绕，
 *   前提是两次比较的间隔小于 2^31 ms（约 24 天），本项目远小于。
 *==============================================================================*/

#include "scheduler.h"
#include "mcu_tick.h"       /* Delay_us + stm32f4xx.h（DWT/CoreDebug 寄存器）*/
#include <stdio.h>          /* sched_dump 的 printf */
#include <stddef.h>         /* NULL */

/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名，不许直接写裸数字）
 *============================================================================*/
#define SCHED_HZ_PER_MHZ         1000000U    /* 每 MHz 赫兹数，把 CPU 频率换算成 1us 的周期数 */

/*==============================================================================
 * 任务表（静态，禁止 malloc）
 *==============================================================================*/
typedef struct {
    sched_callback_t  cb;
    const char       *name;
    uint32_t          period_ms;
    uint32_t          next_run;     /* 下一次到期时刻 */
    uint32_t          run_count;
    volatile uint32_t missed;       /* 主循环卡顿被丢掉的拍数 */
    volatile uint8_t  pending;      /* 中断置位，主循环清 */
    uint8_t           enabled;
    uint8_t           used;
} sched_task_t;

static sched_task_t s_tasks[SCHED_MAX_TASKS];

static volatile uint32_t s_now_ms;      /* SysTick 中断累加 */
static uint32_t          s_last_run_us; /* 上一轮 sched_run 耗时 */


/*==============================================================================
 * DWT 周期计数器：测 sched_run 一轮的耗时
 *
 * ★ bsp_clock_verify() 用完会关掉 CYCCNT，所以每轮都重新使能一次。
 *==============================================================================*/
static void dwt_init(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0U;
    DWT->CTRL  |= DWT_CTRL_CYCCNTENA_Msk;
}

/*----------------------------------------------------------------------------
 * 函数名 : dwt_us
 * 功能   : DWT 周期数换算成微秒
 * 参数   : cycles DWT 周期计数
 * 返回   : 微秒数；SystemCoreClock 为 0 时返回 0
 * 说明   : 先除后乘，避免 cycles*1000000 溢出
 *----------------------------------------------------------------------------*/
static uint32_t dwt_us(uint32_t cycles)
{
    /* 168MHz 下每微秒 168 个周期；先除后乘，避免 cycles*1000000 溢出 */
    uint32_t per_us = SystemCoreClock / SCHED_HZ_PER_MHZ;

    if (per_us == 0U)
    {
        return 0U;
    }
    return cycles / per_us;
}


/*==============================================================================
 * 句柄 → 任务指针（句柄非法返回 NULL）
 *==============================================================================*/
static sched_task_t *task_of(sched_handle_t h)
{
    if ((h == SCHED_INVALID_HANDLE) || ((uint32_t)h > SCHED_MAX_TASKS))
    {
        return NULL;
    }
    if (s_tasks[h - 1U].used == 0U)
    {
        return NULL;
    }
    return &s_tasks[h - 1U];
}


/*==============================================================================
 * 初始化
 *==============================================================================*/
void sched_init(void)
{
    for (uint32_t i = 0U; i < SCHED_MAX_TASKS; i++)
    {
        s_tasks[i].cb        = NULL;
        s_tasks[i].name      = NULL;
        s_tasks[i].period_ms = 0U;
        s_tasks[i].next_run  = 0U;
        s_tasks[i].run_count = 0U;
        s_tasks[i].missed    = 0U;
        s_tasks[i].pending   = 0U;
        s_tasks[i].enabled   = 0U;
        s_tasks[i].used      = 0U;
    }
    s_now_ms      = 0U;
    s_last_run_us = 0U;

    dwt_init();
}


/*==============================================================================
 * 添加周期任务
 *
 * period_ms 必须 >= 1：等于 0 会让 tick 里的追赶循环死循环。
 *==============================================================================*/
int sched_add(uint32_t period_ms, sched_callback_t cb, const char *name,
              sched_handle_t *out_handle)
{
    if ((cb == NULL) || (period_ms == 0U))
    {
        return SCHED_ERR_PARAM;
    }

    /* 找第一个空槽 */
    uint32_t idx = SCHED_MAX_TASKS;
    for (uint32_t i = 0U; i < SCHED_MAX_TASKS; i++)
    {
        if (s_tasks[i].used == 0U)
        {
            idx = i;
            break;
        }
    }
    if (idx >= SCHED_MAX_TASKS)
    {
        return SCHED_ERR_FULL;
    }

    s_tasks[idx].cb        = cb;
    s_tasks[idx].name      = name;
    s_tasks[idx].period_ms = period_ms;
    s_tasks[idx].next_run  = s_now_ms + period_ms;   /* 一个周期后第一次跑 */
    s_tasks[idx].run_count = 0U;
    s_tasks[idx].missed    = 0U;
    s_tasks[idx].pending   = 0U;
    s_tasks[idx].enabled   = 1U;
    s_tasks[idx].used      = 1U;

    if (out_handle != NULL)
    {
        *out_handle = (sched_handle_t)(idx + 1U);
    }
    return SCHED_OK;
}


/*==============================================================================
 * 使能 / 暂停
 *==============================================================================*/
void sched_enable(sched_handle_t h, uint8_t enable)
{
    sched_task_t *t = task_of(h);

    if (t == NULL)
    {
        return;
    }
    t->enabled = (enable != 0U) ? 1U : 0U;
    t->pending = 0U;                                 /* 丢弃暂停期间攒下的拍 */
    t->next_run = s_now_ms + t->period_ms;           /* 恢复时重新对齐 */
}


/*==============================================================================
 * 改周期
 *==============================================================================*/
void sched_set_period(sched_handle_t h, uint32_t period_ms)
{
    sched_task_t *t = task_of(h);

    if ((t == NULL) || (period_ms == 0U))
    {
        return;
    }
    t->period_ms = period_ms;
    t->next_run  = s_now_ms + period_ms;
}


/*==============================================================================
 * 1ms 节拍中断
 *==============================================================================*/
void sched_tick_isr(void)
{
    s_now_ms++;

    for (uint32_t i = 0U; i < SCHED_MAX_TASKS; i++)
    {
        sched_task_t *t = &s_tasks[i];

        if ((t->used == 0U) || (t->enabled == 0U))
        {
            continue;
        }
        /* 防御：0 周期会让 next_run 永远不前进，变成死循环 */
        if (t->period_ms == 0U)
        {
            t->next_run = s_now_ms + 1U;
            continue;
        }
        /* 用有符号差值判到点没到：计数器回绕时也不会算错 */
        if ((int32_t)(s_now_ms - t->next_run) < 0)
        {
            continue;
        }

        if (t->pending != 0U)
        {
            /* 上一拍还没被主循环执行（主循环被卡住）：这一拍丢掉，只记数 */
            t->missed++;
        }

        /* ★ 一次性跳过所有已到期的拍：卡了 100ms 也不要补跑 100 次 */
        do
        {
            t->next_run += t->period_ms;
        } while ((int32_t)(s_now_ms - t->next_run) >= 0);

        t->pending = 1U;                             /* 最后才置位 */
    }
}


/*==============================================================================
 * 主循环：执行所有到期的任务
 *==============================================================================*/
void sched_run(void)
{
    uint32_t now = s_now_ms;

    DWT->CYCCNT = 0U;
    DWT->CTRL  |= DWT_CTRL_CYCCNTENA_Msk;            /* bsp_clock_verify 可能关过 */

    for (uint32_t i = 0U; i < SCHED_MAX_TASKS; i++)
    {
        sched_task_t *t = &s_tasks[i];

        if ((t->used == 0U) || (t->pending == 0U) || (t->enabled == 0U))
        {
            continue;
        }

        /* ★ 先清 pending 再执行：反过来的话，执行期间中断又置的位会被这轮吞掉 */
        t->pending = 0U;

        if (t->cb != NULL)
        {
            t->cb(now);
        }
        t->run_count++;
    }

    s_last_run_us = dwt_us(DWT->CYCCNT);
}


/*==============================================================================
 * 立刻执行一次
 *==============================================================================*/
void sched_run_now(sched_handle_t h)
{
    sched_task_t *t = task_of(h);

    if (t == NULL)
    {
        return;
    }
    t->pending = 0U;
    if (t->cb != NULL)
    {
        t->cb(s_now_ms);
    }
    t->run_count++;
}


/*==============================================================================
 * 查询
 *==============================================================================*/
uint32_t sched_now_ms(void)
{
    return s_now_ms;
}

/*----------------------------------------------------------------------------
 * 函数名 : sched_get_missed
 * 功能   : 取某任务累计「到点没来得及跑」的次数
 * 参数   : h 任务句柄
 * 返回   : 错过的轮次数；句柄非法返回 0
 * 说明   : 这个数持续增长说明该任务被压得太狠，要拆周期
 *----------------------------------------------------------------------------*/
uint32_t sched_get_missed(sched_handle_t h)
{
    sched_task_t *t = task_of(h);

    return (t == NULL) ? 0U : t->missed;
}

/*----------------------------------------------------------------------------
 * 函数名 : sched_get_last_run_us
 * 功能   : 取上一轮 sched_run() 的总耗时
 * 参数   : 无
 * 返回   : 微秒数
 * 说明   : 和调度周期相减就是剩余余量，判断会不会超时靠它
 *----------------------------------------------------------------------------*/
uint32_t sched_get_last_run_us(void)
{
    return s_last_run_us;
}


/*==============================================================================
 * 打印全部任务状态
 *
 * ?? printf 需要 fputc 重定向到串口（bsp_uart）；没重定向时 ARMCC 会走
 *    semihosting —— 脱离调试器调用会卡死在 BKPT。只在调试时调这个函数。
 *==============================================================================*/
void sched_dump(void)
{
    printf("\r\n---- sched @ %u ms, last round %u us ----\r\n",
           (unsigned)s_now_ms, (unsigned)s_last_run_us);
    printf(" h  en  name              period   next    run  miss\r\n");

    for (uint32_t i = 0U; i < SCHED_MAX_TASKS; i++)
    {
        sched_task_t *t = &s_tasks[i];

        if (t->used == 0U)
        {
            continue;
        }
        printf(" %-2u %-3u %-16s %6u %6u %6u %5u\r\n",
               (unsigned)(i + 1U),
               (unsigned)t->enabled,
               (t->name != NULL) ? t->name : "?",
               (unsigned)t->period_ms,
               (unsigned)t->next_run,
               (unsigned)t->run_count,
               (unsigned)t->missed);
    }
}
