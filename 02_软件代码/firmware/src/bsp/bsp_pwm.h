/*==============================================================================
 * bsp_pwm.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : TIM3_CH3（PB0）PWM 输出：占空比 0~100
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/bsp/ · 板级支持（严禁出现业务词）
 * 作用：TIM3_CH3（PB0）PWM 输出：占空比 0~100
 *==============================================================================*/

#ifndef __BSP_PWM_H__
#define __BSP_PWM_H__

#include <stdint.h>
#include <stddef.h>
#include "bsp_gpio.h"       /* 复用 PB0 引脚定义与有效电平 */

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 错误码
 *==============================================================================*/
#define BSP_PWM_OK              0
#define BSP_PWM_ERR_PARAM     (-1)
#define BSP_PWM_ERR_STATE     (-2)      /* 还没初始化 */
#define BSP_PWM_ERR_RANGE     (-3)      /* 占空比超出 0~100 */

/*==============================================================================
 * 参数
 *
 * 频率约 1kHz：太低风扇会有可听啸叫，太高 MOS 开关损耗和干扰都变大。
 *==============================================================================*/
#define BSP_PWM_FREQ_HZ         1000UL
#define BSP_PWM_DUTY_MAX        100U

/* 输出极性跟随功率 MOS 的有效电平，这样"占空比 100%"永远表示"输出开"：
 *   低电平导通 → TIM_OCPolarity_Low（详见 bsp_pwm.c）
 *   ? 有效电平已实测：高电平导通（见 bsp_gpio.h 的 BSP_PWR_OUT_ACTIVE_HIGH）。
 *     所以占空比 0% -> PB0 低 -> 风扇静止；100% -> PB0 恒高 -> 风扇全速。 */
#define BSP_PWM_ACTIVE_HIGH     BSP_PWR_OUT_ACTIVE_HIGH

/*==============================================================================
 * 状态
 *==============================================================================*/
typedef struct {
    uint8_t  initialized;
    uint8_t  valid;
    uint32_t error_count;
    uint32_t consecutive_errors;
    uint8_t  enabled;                   /* TIM3 计数器是否在跑 */
    uint8_t  duty;                      /* 当前设定占空比 0~100 */
    uint16_t arr;                       /* 自动重装值（= 满占空比对应 CCR） */
    uint16_t ccr;                       /* 当前比较值，poll 回读自检用 */
    uint32_t freq_hz;
} bsp_pwm_t;

/*==============================================================================
 * 接口
 *
 * 本模块是【单例】：只有一路 TIM3_CH3，句柄一律用 bsp_pwm_get()。
 *==============================================================================*/

int bsp_pwm_init(void);     /* ?? 必须先跑 bsp_gpio_init()，否则返回 ERR_STATE */
bsp_pwm_t *bsp_pwm_get(void);
int bsp_pwm_is_ready(void);

/* 占空比 0~100；>100 返回 BSP_PWM_ERR_RANGE（不静默截断，免得上层以为设进去了） */
int bsp_pwm_set_duty(uint8_t duty_percent);

/* 直接给 CCR 计数（调试/校准用，范围 0~arr） */
int bsp_pwm_set_raw(uint16_t ccr);

/* 开/关输出。★ 关的时候是"先把 CCR 清 0 再停计数器"，不是直接停 */
int bsp_pwm_start(void);
int bsp_pwm_stop(void);

uint8_t  bsp_pwm_get_duty(void);
uint8_t  bsp_pwm_is_enabled(void);
uint32_t bsp_pwm_get_freq_hz(void);

/*------------------------------------------------------------------------------
 * 周期检查：TIM3 被停掉、或 CCR 被别处改掉，都算异常。
 * 返回 1 = 输出异常，0 = 正常，负数 = 错误码。非阻塞。
 *------------------------------------------------------------------------------*/
int bsp_pwm_poll(bsp_pwm_t *dev, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_PWM_H__ */
