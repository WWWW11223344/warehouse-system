/*==============================================================================
 * mcu_tick.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : DWT 微秒/毫秒延时
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/bsp/
 * 作用：DWT 微秒/毫秒延时
 *
 * 【改造记录 —— 原来的实现有个真坑】
 *   原写法：
 *       SysTick->LOAD = nTime * delay_us;
 *       SysTick->VAL  = 0;
 *       SysTick->CTRL |= ENABLE;      // 开始倒数
 *       while (还没数到 0);
 *       SysTick->CTRL &= ~ENABLE;     // 关掉
 *
 *   它把 SysTick 当"一次性倒数计数器"用。一旦软件调度器把 SysTick
 *   配成 1ms 周期中断，两者就会互相破坏：
 *     - 延时函数把 LOAD/VAL 改掉 → 节拍乱了
 *     - 周期中断到点重装 → 延时提前结束
 *   表现为"任务周期不准 + 延时变短"，而且很难查。
 *
 *   改成 DWT 后两个功能彻底解耦。
 *==============================================================================*/

#include "mcu_tick.h"

/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名，不许直接写裸数字）
 *============================================================================*/
#define TICK_DWT_PROBE_LOOPS     100U        /* 验证 DWT 计数器在跑时空转的次数 */
#define TICK_HZ_PER_MHZ          1000000U    /* 每 MHz 赫兹数，用来算 1us 的周期数 */
#define TICK_SLICE_MS            25U         /* 毫秒延时按 25ms 分片，避开 CYCCNT 回绕 */
#define TICK_US_PER_MS           1000U       /* 每毫秒的微秒数 */


/* DWT 是否已初始化 */
static uint8_t s_dwt_ready = 0U;


/*==============================================================================
 * 初始化 DWT 周期计数器
 *==============================================================================*/
int Delay_Init(void)
{
    /* 使能跟踪与调试模块（DWT 属于它） */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;

    /* 复位并启动周期计数器 */
    DWT->CYCCNT = 0U;
    DWT->CTRL  |= DWT_CTRL_CYCCNTENA_Msk;

    /* 验证计数器真的在跑（读两次看有没有变化） */
    uint32_t cnt_a = DWT->CYCCNT;
    for (volatile uint32_t i = 0U; i < TICK_DWT_PROBE_LOOPS; i++)
    {
        __NOP();
    }
    uint32_t cnt_b = DWT->CYCCNT;

    if (cnt_a == cnt_b)
    {
        s_dwt_ready = 0U;
        return -1;
    }

    s_dwt_ready = 1U;
    return 0;
}


/*==============================================================================
 * 微秒延时
 *==============================================================================*/
void Delay_us(uint32_t nTime)
{
    if (nTime == 0U)
    {
        return;
    }

    /* 没初始化就退化成空转，总比死等好 */
    if (s_dwt_ready == 0U)
    {
        (void)Delay_Init();
        if (s_dwt_ready == 0U)
        {
            return;
        }
    }

    /* 1us 需要多少个 CPU 周期 */
    uint32_t cycles_per_us = SystemCoreClock / TICK_HZ_PER_MHZ;
    if (cycles_per_us == 0U)
    {
        cycles_per_us = 1U;         /* 防除零 */
    }

    uint32_t start  = DWT->CYCCNT;
    uint32_t target = nTime * cycles_per_us;

    /* 用无符号减法处理 CYCCNT 回绕（168MHz 下约 25.6 秒一次） */
    while ((uint32_t)(DWT->CYCCNT - start) < target)
    {
        /* 忙等 */
    }
}


/*==============================================================================
 * 毫秒延时
 *
 * 按 25ms 分片：25ms @168MHz = 420 万个周期，远小于 2^32（42.9 亿），
 * 永远不会触发回绕问题。
 *==============================================================================*/
void Delay_ms(uint32_t nTime)
{
    while (nTime >= TICK_SLICE_MS)
    {
        Delay_us(TICK_SLICE_MS * TICK_US_PER_MS);
        nTime -= TICK_SLICE_MS;
    }
    if (nTime > 0U)
    {
        Delay_us(nTime * TICK_US_PER_MS);
    }
}


/*==============================================================================
 * 兼容保留：原 SysTick_Init 是空的
 *
 * 新代码请用 Delay_Init()。这里保留只是为了不破坏已有调用点。
 *==============================================================================*/
void SysTick_Init(void)
{
    (void)Delay_Init();
}
