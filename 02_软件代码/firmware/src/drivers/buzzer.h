/*==============================================================================
 * buzzer.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 板载有源蜂鸣器：常响 / 常停 / 响 N 声（全部非阻塞）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/drivers/ · 器件驱动（只管时序，不做判断）
 * 作用：板载有源蜂鸣器：常响 / 常停 / 响 N 声（全部非阻塞）
 *==============================================================================*/

#ifndef __BUZZER_H__
#define __BUZZER_H__

#include <stdint.h>
#include <stddef.h>
#include "bsp_gpio.h"       /* 复用引脚的极性定义 */

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 错误码
 *==============================================================================*/
#define BUZZER_OK              0
#define BUZZER_ERR_PARAM     (-1)
#define BUZZER_ERR_STATE     (-2)       /* bsp_gpio 还没初始化 */

/* 有效电平（?? 待实测，见 bsp_gpio.h） */
#define BUZZER_ACTIVE_HIGH     BSP_BUZZER_ACTIVE_HIGH

/*==============================================================================
 * 时序参数
 *==============================================================================*/
#define BUZZER_BEEP_ON_MS      200U     /* 一声响多久 */
#define BUZZER_BEEP_OFF_MS     200U     /* 两声之间静多久 */

/*==============================================================================
 * 模式
 *==============================================================================*/
typedef enum {
    BUZZER_MODE_OFF  = 0,       /* 静音 */
    BUZZER_MODE_ON   = 1,       /* 一直响 */
    BUZZER_MODE_BEEP = 2        /* 响 N 声 */
} buzzer_mode_t;

/*==============================================================================
 * 状态
 *==============================================================================*/
typedef struct {
    uint8_t  initialized;
    uint8_t  valid;
    uint32_t error_count;
    uint32_t consecutive_errors;
    uint8_t  mode;                  /* buzzer_mode_t */
    uint8_t  level;                 /* 当前输出：1 = 正在响 */
    uint8_t  start_pending;         /* 等 poll 把第一声开起来 */
    uint16_t beep_remain;           /* 还剩几声没响完 */
    uint32_t on_ms;
    uint32_t off_ms;
    uint32_t last_change_ms;
    uint32_t beep_count;            /* 累计响了多少声 */
} buzzer_t;

/*==============================================================================
 * 接口
 *
 * 上电默认静音 —— 板子一上电就"嘀"一声会被当成故障。
 *==============================================================================*/

int buzzer_init_dev(buzzer_t *dev);

/* 常响 / 常停（会中断正在进行的一声一声） */
int buzzer_set_dev(buzzer_t *dev, uint8_t on);

/* 响 times 声。times = 0 等价于关掉。on_ms/off_ms 传 0 用默认值 */
int buzzer_beep_dev(buzzer_t *dev, uint16_t times, uint32_t on_ms,
    uint32_t off_ms);

/*------------------------------------------------------------------------------
 * 周期调用（非阻塞）
 *
 * 返回：1 = 响/停状态有变化，0 = 没变化，负数 = 错误码。
 *------------------------------------------------------------------------------*/
int buzzer_poll_dev(buzzer_t *dev, uint32_t now_ms);

uint8_t buzzer_is_on_dev(const buzzer_t *dev);

/*------------------------------------------------------------------------------
 * 无参单例封装（应用层用）
 *------------------------------------------------------------------------------*/
int     buzzer_init(void);
int     buzzer_set(uint8_t on);                 /* on != 0 响，0 停 */
int     buzzer_beep(uint16_t times, uint32_t on_ms, uint32_t off_ms);
int     buzzer_poll(uint32_t now_ms);
uint8_t buzzer_is_on(void);
#ifdef __cplusplus
}
#endif



#endif /* __BUZZER_H__ */
