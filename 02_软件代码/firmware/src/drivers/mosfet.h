/*==============================================================================
 * mosfet.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 风扇功率输出（PB0 / TIM3_CH3）：开、关、调速 + 输出回读自检
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/drivers/ · 器件驱动（只管时序，不做判断）
 * 作用：风扇功率输出（PB0 / TIM3_CH3）：开、关、调速 + 输出回读自检
 *==============================================================================*/

#ifndef __MOSFET_H__
#define __MOSFET_H__

#include <stdint.h>
#include <stddef.h>
#include "bsp_pwm.h"        /* 复用 PWM 与"有效电平"的定义 */

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 错误码
 *==============================================================================*/
#define MOSFET_OK              0
#define MOSFET_ERR_PARAM     (-1)
#define MOSFET_ERR_STATE     (-2)       /* bsp_pwm 还没初始化 */
#define MOSFET_ERR_RANGE     (-3)       /* 占空比超出 0~100 */

/*==============================================================================
 * 极性配置
 *
 * ★ 必须支持极性配置宏：模块的有效电平要实测才知道。
 *   改 bsp_gpio.h 里的 BSP_PWR_OUT_ACTIVE_HIGH 一处，这里和 PWM 一起跟着变。
 *   1 = 高电平导通，0 = 低电平导通
 *==============================================================================*/
#define MOSFET_ACTIVE_HIGH     BSP_PWM_ACTIVE_HIGH

/*==============================================================================
 * 状态
 *
 * 开 = 100% 占空比，关 = 0%。所以"开关"和"调速"走的是同一路 PWM，
 * 不存在两个输出互相打架的问题。
 *==============================================================================*/
typedef struct {
    uint8_t  initialized;
    uint8_t  valid;
    uint32_t error_count;
    uint32_t consecutive_errors;
    uint8_t  on;                        /* 逻辑开关（duty > 0 就是开） */
    uint8_t  duty;                      /* 0~100 */
    uint32_t on_count;
    uint32_t off_count;
    uint32_t mismatch_count;            /* 输出回读与预期不符的次数 */
    uint32_t last_change_ms;
} mosfet_t;

/*==============================================================================
 * 接口
 *
 * ?? 硬件注意：风扇两端必须并一只 1N5819 续流二极管。
 *    风扇是电感性负载，MOS 关断瞬间的反峰会直接打穿管子。
 *    MOS 栅极建议串 100Ω + 下拉 10k（多数模块上已经有）。
 *?? 不在这里做最小保持时间/滞回 —— 那是 app 层（actuator_manager）的事。
 *==============================================================================*/

int mosfet_init_dev(mosfet_t *dev);

/* 开/关：开 = 100%，关 = 0% */
int mosfet_set_dev(mosfet_t *dev, uint8_t on);

/* 调速：0 等价于关，100 等价于全开 */
int mosfet_set_duty_dev(mosfet_t *dev, uint8_t duty_percent);

/*------------------------------------------------------------------------------
 * 周期调用（非阻塞）：输出回读自检
 *
 * 返回：1 = 发现异常，0 = 正常，负数 = 错误码。
 *------------------------------------------------------------------------------*/
int mosfet_poll_dev(mosfet_t *dev, uint32_t now_ms);

uint8_t mosfet_is_on_dev(const mosfet_t *dev);
uint8_t mosfet_get_duty_dev(const mosfet_t *dev);

/*------------------------------------------------------------------------------
 * 无参单例封装（应用层用）
 *
 * 应用层只关心"开/关风扇"，不需要持有 mosfet_t 实例。
 * 内部维护一个静态实例，引脚与极性由 bsp_gpio.h / bsp_pwm.h 的宏决定。
 *------------------------------------------------------------------------------*/
int     mosfet_init(void);
int     mosfet_set(uint8_t on);                    /* on != 0 开，0 关 */
int     mosfet_set_duty(uint8_t duty_percent);     /* 0~100，用于调速 */
int     mosfet_poll(uint32_t now_ms);
uint8_t mosfet_is_on(void);
uint8_t mosfet_get_duty(void);
#ifdef __cplusplus
}
#endif



#endif /* __MOSFET_H__ */
