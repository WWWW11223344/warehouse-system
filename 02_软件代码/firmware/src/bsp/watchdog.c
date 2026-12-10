/*==============================================================================
 * watchdog.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : IWDG 独立看门狗实现（参数换算 + 喂狗记账 + 饿死告警）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/bsp/ · 板级支持（严禁出现业务词）
 * 作用：IWDG 独立看门狗实现（参数换算 + 喂狗记账 + 饿死告警）
 *==============================================================================*/

#include "watchdog.h"
#include "bsp_clock.h"
#include "stm32f4xx_rcc.h"
#include "stm32f4xx_iwdg.h"
#include "stm32f4xx_dbgmcu.h"

/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名，不许直接写裸数字）
 *============================================================================*/
#define WDG_MS_PER_SEC           1000U       /* 每秒毫秒数，用于把 ms 换算成计数 */
#define WDG_RELOAD_MAX           0x1000U     /* reload 寄存器 12 位上限 0xFFF 再加 1 */


/* 分频表：0~6 对应 IWDG_Prescaler_4 ~ _256 */
static const uint16_t s_presc_div[7] = { 4U, 8U, 16U, 32U, 64U, 128U, 256U };
static const uint8_t  s_presc_reg[7] = {
    (uint8_t)IWDG_Prescaler_4,
    (uint8_t)IWDG_Prescaler_8,
    (uint8_t)IWDG_Prescaler_16,
    (uint8_t)IWDG_Prescaler_32,
    (uint8_t)IWDG_Prescaler_64,
    (uint8_t)IWDG_Prescaler_128,
    (uint8_t)IWDG_Prescaler_256
};


static watchdog_t s_wdg;


/*==============================================================================
 * 启动
 *
 * 计数公式：T = (reload + 1) × 分频 / LSI
 * 这里反推：需要 ticks = T × LSI / 分频，取第一个能满足 ticks ≤ 4096 的分频，
 * 分频越小越精确（LSI 的制造误差影响更小）。
 *==============================================================================*/
int watchdog_init(uint32_t timeout_ms)
{
    uint8_t  i;
    uint8_t  pick_idx = 0xFFU;
    uint32_t ticks = 0U;
    uint32_t guard;

    /* ★ IWDG 启动后预分频和重装值就锁死了，重复初始化会静默失效，所以直接拒绝 */
    if (s_wdg.initialized != 0U)
    {
        return WATCHDOG_ERR_STATE;
    }

    if (timeout_ms == 0U)
    {
        timeout_ms = WATCHDOG_DEFAULT_TIMEOUT_MS;
    }
    if (timeout_ms < WATCHDOG_MIN_TIMEOUT_MS)
    {
        timeout_ms = WATCHDOG_MIN_TIMEOUT_MS;
    }

    for (i = 0U; i < 7U; i++)
    {
        ticks = (WATCHDOG_LSI_HZ / s_presc_div[i]) * timeout_ms
            / WDG_MS_PER_SEC;
        /* reload 最大 0xFFF，即 4096 个计数，超过就得换更大分频 */
        if ((ticks > 0U) && (ticks <= WDG_RELOAD_MAX))
        {
            pick_idx = i;
            break;
        }
    }
    if (pick_idx == 0xFFU)
    {
        /* 超时太长：用最大分频兜住，实际会比要求的短 */
        pick_idx = 6U;
        ticks = WDG_RELOAD_MAX;
    }

    /* ★ IWDG 一旦使能就关不掉（只有复位能停）。
     *   调试时靠 DBGMCU 让"内核被暂停"时冻结 IWDG，否则单步两步就被咬复位。
     *   这一位只在挂调试器时起作用，现场运行没影响。 */
    DBGMCU_Config(DBGMCU_IWDG_STOP, ENABLE);

    /* LSI 正常由 IWDG 自动打开，这里显式开一次并等就绪（等不到也继续，
     * 真正的时钟源还是 IWDG 自己那路 LSI） */
    RCC_LSICmd(ENABLE);
    guard = 0U;
    while ((RCC_GetFlagStatus(RCC_FLAG_LSIRDY) == RESET) && (guard < 100000U))
    {
        guard++;
    }

    IWDG_WriteAccessCmd(IWDG_WriteAccess_Enable);   /* 解锁 PR/RLR */
    IWDG_SetPrescaler(s_presc_reg[pick_idx]);
    IWDG_SetReload((uint16_t)(ticks - 1U));
    IWDG_ReloadCounter();
    IWDG_Enable();                                  /* ★ 这一下之后就停不下来了 */

    s_wdg.initialized        = 1U;
    s_wdg.enabled            = 1U;
    s_wdg.valid              = 1U;
    s_wdg.starving           = 0U;
    s_wdg.error_count        = 0U;
    s_wdg.consecutive_errors = 0U;
    s_wdg.feed_count         = 0U;
    s_wdg.starve_count       = 0U;
    s_wdg.timeout_ms         = timeout_ms;
    s_wdg.last_feed_ms       = 0U;
    s_wdg.prescaler          = s_presc_reg[pick_idx];
    s_wdg.reload             = (uint16_t)(ticks - 1U);
    s_wdg.reset_by_iwdg      = (uint8_t)watchdog_was_reset_by_iwdg();

    return WATCHDOG_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : watchdog_get
 * 功能   : 取看门狗控制块指针
 * 参数   : 无
 * 返回   : 控制块指针
 *----------------------------------------------------------------------------*/
watchdog_t *watchdog_get(void)
{
    return &s_wdg;
}


/*----------------------------------------------------------------------------
 * 函数名 : watchdog_is_ready
 * 功能   : 判断看门狗是否已启动
 * 参数   : 无
 * 返回   : 1 已启动；0 未启动
 *----------------------------------------------------------------------------*/
int watchdog_is_ready(void)
{
    return (s_wdg.initialized != 0U) ? 1 : 0;
}


/*==============================================================================
 * 喂狗
 *==============================================================================*/
void watchdog_kick(void)
{
    IWDG_ReloadCounter();
}


/*----------------------------------------------------------------------------
 * 函数名 : watchdog_feed
 * 功能   : 喂狗并记录时间
 * 参数   : now_ms 当前毫秒
 * 返回   : 0 成功；负数为错误码
 * 说明   : 记录 last_feed_ms 供剩余时间与饿死判断使用
 *----------------------------------------------------------------------------*/
int watchdog_feed(uint32_t now_ms)
{
    if (s_wdg.initialized == 0U)
    {
        return WATCHDOG_ERR_STATE;
    }

    IWDG_ReloadCounter();

    s_wdg.last_feed_ms = now_ms;
    s_wdg.feed_count++;
    s_wdg.starving = 0U;
    return WATCHDOG_OK;
}


/*==============================================================================
 * 周期检查
 *==============================================================================*/
int watchdog_poll(watchdog_t *dev, uint32_t now_ms)
{
    uint32_t since;

    if (dev == NULL)
    {
        return WATCHDOG_ERR_PARAM;
    }
    if (dev->initialized == 0U)
    {
        return WATCHDOG_ERR_STATE;
    }

    since = now_ms - dev->last_feed_ms;     /* 无符号运算，回绕也正确 */

    if (since >= (dev->timeout_ms - WATCHDOG_WARN_MARGIN_MS))
    {
        dev->starving = 1U;
        dev->valid = 0U;
        dev->error_count++;
        dev->consecutive_errors++;
        dev->starve_count++;
        return 1;                           /* 快饿死了 */
    }

    dev->starving = 0U;
    dev->valid = 1U;
    dev->consecutive_errors = 0U;
    return 0;
}


/*----------------------------------------------------------------------------
 * 函数名 : watchdog_get_remaining_ms
 * 功能   : 取距超时还剩多少毫秒
 * 参数   : now_ms 当前毫秒
 * 返回   : 剩余毫秒；未启动返回 0
 *----------------------------------------------------------------------------*/
uint32_t watchdog_get_remaining_ms(uint32_t now_ms)
{
    uint32_t since;

    if (s_wdg.initialized == 0U)
    {
        return 0U;
    }

    since = now_ms - s_wdg.last_feed_ms;
    if (since >= s_wdg.timeout_ms)
    {
        return 0U;
    }
    return s_wdg.timeout_ms - since;
}


/*----------------------------------------------------------------------------
 * 函数名 : watchdog_was_reset_by_iwdg
 * 功能   : 判断上次复位是否由看门狗引起
 * 参数   : 无
 * 返回   : 1 是；0 否
 * 说明   : 不能直接读 RCC_CSR，时钟初始化时已清标志，这里读缓存的原因
 *----------------------------------------------------------------------------*/
int watchdog_was_reset_by_iwdg(void)
{
    /* ★ 不能直接读 RCC_CSR：bsp_clock_init() 早就读过并 RCC_ClearFlag() 了 */
    if ((bsp_clock_get_reset_cause() & BSP_RESET_IWDG) != 0U)
    {
        return 1;
    }
    return 0;
}


/*==============================================================================
 * 兼容别名 / 便捷封装
 *==============================================================================*/

/* 应用层用的名字，语义和 watchdog_was_reset_by_iwdg() 一样 */
int watchdog_was_reset(void)
{
    return watchdog_was_reset_by_iwdg();
}

/* 无参喂狗：内部取当前时刻。给不方便传 now_ms 的地方用 */
int watchdog_feed_now(void)
{
    /* 无参版本就是"立刻喂一次"，不关心记账时刻。
     * 需要精确记账的场合请用带 now_ms 的 watchdog_feed()。 */
    watchdog_kick();
    return 0;
}
