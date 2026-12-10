/*==============================================================================
 * led.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 板载 LED（PF9 运行灯 / PF10 故障灯）的开关与状态查询
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/drivers/ · 器件驱动（只管时序，不做判断）
 * 作用：板载 LED（PF9 运行灯 / PF10 故障灯）的开关与状态查询
 *==============================================================================*/

#ifndef __LED_H
#define __LED_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 错误码
 *==============================================================================*/
#define LED_OK              0
#define LED_ERR_PARAM     (-1)      /* 灯编号越界 */
#define LED_ERR_STATE     (-2)      /* bsp_gpio 还没初始化 */

/*==============================================================================
 * 灯编号
 *==============================================================================*/
typedef enum {
    LED_ID_RUN   = 0,       /* PF9  运行灯 */
    LED_ID_FAULT = 1,       /* PF10 故障灯 */
    LED_ID_COUNT = 2
} led_id_t;

/*==============================================================================
 * 状态
 *==============================================================================*/
typedef struct {
    uint8_t  initialized;
    uint8_t  valid;
    uint32_t error_count;
    uint32_t consecutive_errors;
    uint32_t on_mask;           /* bit0 = 运行灯亮，bit1 = 故障灯亮 */
    uint32_t toggle_count;
} led_status_t;

/*==============================================================================
 * 接口
 *
 * 纯输出，没有时序状态，所以【没有 poll】—— 需要周期性动作的是 status_led。
 * 依赖：bsp_gpio_init() 必须先跑过。
 *==============================================================================*/

int  led_init(void);

/* 兼容既有调用（public.h 里声明过） */
void LED_Init(void);

int  led_set(led_id_t id, uint8_t on);
int  led_on(led_id_t id);
int  led_off(led_id_t id);
int  led_toggle(led_id_t id);
uint8_t led_is_on(led_id_t id);

const led_status_t *led_get_status(void);

#ifdef __cplusplus
}
#endif

#endif /* __LED_H */
