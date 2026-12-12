/*==============================================================================
 * status_led.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 状态指示 LED：心跳闪灯（运行灯）+ 闪码（故障灯），全部非阻塞
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/drivers/ · 器件驱动（只管时序，不做判断）
 * 作用：状态指示 LED：心跳闪灯（运行灯）+ 闪码（故障灯），全部非阻塞
 *==============================================================================*/

#ifndef __STATUS_LED_H__
#define __STATUS_LED_H__

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 错误码
 *==============================================================================*/
#define STATUS_LED_OK              0
#define STATUS_LED_ERR_PARAM     (-1)
#define STATUS_LED_ERR_STATE     (-2)   /* bsp_gpio / led 还没初始化 */

/*==============================================================================
 * 时序参数（都用 ms，全部非阻塞：只记账，poll 里对时间）
 *==============================================================================*/
#define STATUS_LED_HEARTBEAT_MS     500U    /* 心跳：每 500ms 翻一次 = 1Hz */
#define STATUS_LED_BLINK_ON_MS      120U    /* 闪码：亮多久 */
#define STATUS_LED_BLINK_OFF_MS     280U    /* 闪码：灭多久 */
#define STATUS_LED_BLINK_GAP_MS    1200U    /* 一组闪完歇一下，方便用眼数次数 */

/*==============================================================================
 * 状态
 *
 * 心跳的意义：程序卡死时心跳立刻停，肉眼就能看出"没在跑"，
 * 比拿示波器量串口快得多。
 *==============================================================================*/
typedef struct {
    uint8_t  initialized;
    uint8_t  valid;
    uint32_t error_count;
    uint32_t consecutive_errors;

    /* 心跳（运行灯） */
    uint8_t  heartbeat_enabled;
    uint32_t heartbeat_ms;
    uint32_t last_beat_ms;
    uint8_t  beat_level;                /* 运行灯当前亮/灭 */
    uint32_t beat_count;

    /* 闪码（故障灯）：闪 blink_code 下，停一会儿，再闪 */
    uint16_t blink_code;                /* 0 = 一直灭 */
    uint16_t blink_index;               /* 本组已经闪完几下 */
    uint8_t  blink_level;               /* 故障灯当前亮/灭 */
    uint8_t  blink_rest;                /* 1 = 正在长歇 */
    uint32_t last_blink_ms;
} status_led_t;

/*==============================================================================
 * 接口
 *==============================================================================*/

/* 初始化：跑背景心跳（默认 500ms），故障灯灭。依赖 led_init() 已跑过 */
int status_led_init_dev(status_led_t *dev);

/*------------------------------------------------------------------------------
 * 周期调用（非阻塞）
 *
 * 返回：1 = 灯的状态有变化，0 = 没变化，负数 = 错误码。
 *------------------------------------------------------------------------------*/
int status_led_poll_dev(status_led_t *dev, uint32_t now_ms);

/* 改心跳周期。传 0 表示停掉心跳（运行灯保持当前电平） */
int status_led_set_heartbeat(status_led_t *dev, uint32_t heartbeat_ms);

/* 运行灯常亮/常灭（调试用，会停掉心跳） */
int status_led_hold_run(status_led_t *dev, uint8_t on);

/* 设置闪码次数（上层把故障码换算成"闪几下"，驱动不关心含义） */
int status_led_set_blink_code(status_led_t *dev, uint16_t code);

uint8_t  status_led_get_beat_level(const status_led_t *dev);
uint16_t status_led_get_blink_code(const status_led_t *dev);

/*------------------------------------------------------------------------------
 * 应用层便捷接口（单例，不需要持有 status_led_t）
 *------------------------------------------------------------------------------*/
int status_led_init(void);
int status_led_poll(uint32_t now_ms);
int status_led_set_alarm(uint8_t on);      /* on != 0 → 故障灯闪 3 下；0 → 常灭 */
int status_led_heartbeat(uint32_t now_ms); /* 500ms 翻转运行灯，证明程序在跑 */
/* 停掉运行灯心跳（运行灯已改作照明灯，不能再闪） */
int status_led_disable_heartbeat(void);
#ifdef __cplusplus
}
#endif



#endif /* __STATUS_LED_H__ */
