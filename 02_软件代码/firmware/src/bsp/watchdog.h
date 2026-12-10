/*==============================================================================
 * watchdog.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : IWDG 独立看门狗：按 ms 配超时 + 喂狗记账 + 上次复位原因
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/bsp/ · 板级支持（严禁出现业务词）
 * 作用：IWDG 独立看门狗：按 ms 配超时 + 喂狗记账 + 上次复位原因
 *==============================================================================*/

#ifndef __WATCHDOG_H__
#define __WATCHDOG_H__

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 错误码
 *==============================================================================*/
#define WATCHDOG_OK             0
#define WATCHDOG_ERR_PARAM    (-1)
#define WATCHDOG_ERR_STATE    (-2)      /* 重复初始化（IWDG 启动后改不了参数） */

/*==============================================================================
 * 参数
 *
 * ★ LSI 是 RC 振荡器：标称 32kHz，实际 17~47kHz（datasheet 给的散差很大）。
 *   所以"2 秒"实际可能是 1.4~3.8 秒 —— 不能当精确计时用。
 *==============================================================================*/
#define WATCHDOG_LSI_HZ             32000UL
#define WATCHDOG_DEFAULT_TIMEOUT_MS 2000U
#define WATCHDOG_MIN_TIMEOUT_MS      100U

/* 距上次喂狗超过 (timeout - 余量) 就认为"快饿死了"，先报出来别等复位 */
#define WATCHDOG_WARN_MARGIN_MS      500U

/*==============================================================================
 * 状态（单例）
 *==============================================================================*/
typedef struct {
    uint8_t  initialized;
    uint8_t  valid;
    uint8_t  enabled;
    uint8_t  starving;                  /* 1 = 喂狗太慢，快要被复位了 */
    uint8_t  reset_by_iwdg;             /* 上次复位是 IWDG 干的 */
    uint32_t error_count;
    uint32_t consecutive_errors;
    uint32_t feed_count;
    uint32_t starve_count;
    uint32_t timeout_ms;
    uint32_t last_feed_ms;
    uint8_t  prescaler;                 /* IWDG_Prescaler_*，日志里能看 */
    uint16_t reload;
} watchdog_t;

/*==============================================================================
 * 接口
 *
 * 本模块是【单例】：句柄一律用 watchdog_get()。
 * ?? IWDG 一旦启动就关不掉（只有复位能停）。
 *    调试时靠 DBGMCU 在"内核被暂停"时冻结它，否则单步两步就被狗咬复位。
 *==============================================================================*/

/* 启动看门狗。timeout_ms = 0 用默认 2s。重复调用返回 WATCHDOG_ERR_STATE */
int watchdog_init(uint32_t timeout_ms);

watchdog_t *watchdog_get(void);
int watchdog_is_ready(void);

/*------------------------------------------------------------------------------
 * 喂狗
 *
 * ★ 什么时候该喂是 app/health 的事：要等所有关键任务的"心跳"都新鲜了才喂。
 *   本函数只负责重装计数 + 记账。
 *------------------------------------------------------------------------------*/
int watchdog_feed(uint32_t now_ms);

/* 无参版本：内部用 bsp 的当前时刻。调度器场景下更方便 */
int watchdog_feed_now(void);

/* 只重装计数，不记账（给健康检查里的紧急路径用） */
void watchdog_kick(void);

/*------------------------------------------------------------------------------
 * 周期检查：喂狗太慢就报一次
 *
 * 返回：1 = 快饿死了（上层该报故障/查是谁卡住了），0 = 正常，负数 = 错误码。
 * 非阻塞。注意这里【只报不改】：喂不喂由上层决定。
 *------------------------------------------------------------------------------*/
int watchdog_poll(watchdog_t *dev, uint32_t now_ms);

/* 距离超时还有多少 ms（0 = 已经该复位了） */
uint32_t watchdog_get_remaining_ms(uint32_t now_ms);

/*------------------------------------------------------------------------------
 * 上次复位是不是 IWDG 干的
 *
 * ★ 必须走 bsp_clock_get_reset_cause()：bsp_clock_init() 里已经读过 RCC_CSR
 *   并 RCC_ClearFlag() 了，现在再读 RCC_CSR 只会读到 0。
 *------------------------------------------------------------------------------*/
int watchdog_was_reset_by_iwdg(void);

/* 兼容别名（应用层 health.c 用的名字） */
int watchdog_was_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* __WATCHDOG_H__ */
