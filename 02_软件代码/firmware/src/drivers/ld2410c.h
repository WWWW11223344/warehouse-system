/*==============================================================================
 * ld2410c.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 人体存在传感器：第一版只读 OUT 引脚（有人=高），带消抖与保持时间
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/drivers/ · 器件驱动（只管时序，不做判断）
 * 作用：人体存在传感器：第一版只读 OUT 引脚（有人=高），带消抖与保持时间
 *==============================================================================*/

#ifndef __LD2410C_H__
#define __LD2410C_H__

#include <stdint.h>
#include <stddef.h>
#include "ring_buffer.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 错误码
 *==============================================================================*/
#define LD2410C_OK              0
#define LD2410C_ERR_PARAM     (-1)
#define LD2410C_ERR_STATE     (-2)      /* bsp_gpio 还没初始化 */

/*==============================================================================
 * 参数
 *==============================================================================*/

/* OUT 引脚：有人 = 高（模块的数字输出，直接读电平即可） */
#define LD2410C_OUT_ACTIVE_HIGH     1U

/*------------------------------------------------------------------------------
 * ★ 默认波特率是 256000，不是 115200。
 *   第一版不走 UART，只把参数记在这里；接串口助手时按 115200 打开
 *   会看到满屏乱码，那不是模块坏了。
 *------------------------------------------------------------------------------*/
#define LD2410C_UART_BAUD           256000UL

/* 消抖：OUT 的有效延迟本身就有 ~100ms，消抖窗口别比它小 */
#define LD2410C_DEBOUNCE_MS         100U

/* 保持时间：确认"有人"之后，即使中间丢了几拍也先保持一会儿再报"无人"。
 * 否则人坐着不动时传感器偶发报无人，灯和空调就会闪断。 */
#define LD2410C_HOLD_MS             5000U

/* 采样周期：50ms 一次足够，没必要每个调度周期都去读引脚 */
#define LD2410C_SAMPLE_PERIOD_MS    50U

/* 抖动率监控：引脚悬空/接触不良时会疯狂翻转，用它把"线掉了"区分出来 */
#define LD2410C_GLITCH_WINDOW_MS    60000U
#define LD2410C_GLITCH_LIMIT        200U

/*==============================================================================
 * 状态
 *==============================================================================*/
typedef struct {
    uint8_t  initialized;
    uint8_t  valid;
    uint32_t error_count;
    uint32_t consecutive_errors;

    uint8_t  presence;                  /* 消抖 + 保持之后的结论：1 = 有人 */
    uint8_t  raw_level;                 /* 本次读到的原始电平 */
    uint8_t  stable_level;              /* 消抖之后的电平 */
    uint8_t  pending_level;             /* 正在观察的新电平 */
    uint32_t pending_since_ms;
    uint32_t stable_since_ms;
    uint32_t presence_since_ms;         /* 本轮"有人"是从什么时候开始的 */

    uint32_t debounce_ms;
    uint32_t hold_ms;
    uint32_t sample_period_ms;
    uint32_t last_sample_ms;
    uint32_t change_count;              /* 消抖后确认的跳变次数 */
    uint32_t glitch_count;              /* 本窗口内被消抖丢掉的抖动数 */
    uint32_t glitch_window_ms;
    uint8_t  glitch_alarm;

    /* 预留：UART 帧解析（第二版；第一版只抽干缓冲不解析） */
    uint8_t  uart_bound;
    uint32_t uart_dropped;
    ring_buffer_t *uart_rx;
} ld2410c_t;

/*==============================================================================
 * 接口
 *==============================================================================*/

int ld2410c_init(ld2410c_t *dev);

/* 改消抖/保持时间（传 0 用默认值） */
int ld2410c_set_timing(ld2410c_t *dev, uint32_t debounce_ms, uint32_t hold_ms);

/*------------------------------------------------------------------------------
 * 周期调用（非阻塞）
 *
 * 返回：1 = "有人/无人"结论变了，0 = 没变，负数 = 错误码。
 *------------------------------------------------------------------------------*/
int ld2410c_poll(ld2410c_t *dev, uint32_t now_ms);

int ld2410c_get_presence(const ld2410c_t *dev);
uint8_t ld2410c_get_raw_level(const ld2410c_t *dev);

/* 本轮"有人"持续了多久（无人时返回 0） */
uint32_t ld2410c_get_presence_ms(const ld2410c_t *dev, uint32_t now_ms);

/*------------------------------------------------------------------------------
 * UART 预留接口（第一版不解析协议）
 *
 * ld2410c_uart_bind  把 USART2 的接收环形缓冲挂进来；
 * ld2410c_uart_poll  第一版只把缓冲【抽干丢弃】并计数 —— 模块会持续往外发，
 *                    不抽干会撑爆 256 字节的环，然后被上层的"接收溢出"
 *                    当成故障报上去，那是假故障。
 *                    真正的帧解析留到第二版，返回值恒为 0。
 *------------------------------------------------------------------------------*/
int ld2410c_uart_bind(ld2410c_t *dev, ring_buffer_t *rx_ring);
int ld2410c_uart_poll(ld2410c_t *dev, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* __LD2410C_H__ */
