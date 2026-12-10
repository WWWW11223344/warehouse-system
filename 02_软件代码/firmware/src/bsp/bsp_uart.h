/*==============================================================================
 * bsp_uart.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 三个串口的收发封装：中断收字节进环形缓冲 + 带超时的发送与 TC 等待
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/bsp/ · 板级支持（严禁出现业务词）
 * 作用：三个串口的收发封装：中断收字节进环形缓冲 + 带超时的发送与 TC 等待
 *==============================================================================*/

#ifndef __BSP_UART_H__
#define __BSP_UART_H__

#include <stdint.h>
#include <stddef.h>
#include "stm32f4xx.h"
#include "ring_buffer.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 错误码
 *==============================================================================*/
#define BSP_UART_OK             0
#define BSP_UART_ERR_PARAM    (-1)      /* 端口号/指针非法 */
#define BSP_UART_ERR_STATE    (-2)      /* 该端口还没初始化 */
#define BSP_UART_ERR_TIMEOUT  (-3)      /* 等标志超时（硬件没在动） */
#define BSP_UART_ERR_OVERFLOW (-4)      /* 发送缓冲/接收缓冲溢出 */

/*==============================================================================
 * 端口表
 *
 * 三个口的总线不一样，波特率写错整条链路全是乱码：
 *   USART1 在 APB2（84MHz），USART2/3 在 APB1（42MHz）
 *
 * ★★ 2026-10-10 重大修正（依据参考例程 16_RS485）：
 *     板载 SP3485 收发器接的是【USART2 (PA2/PA3)】，不是 USART3！
 *     方向控制脚是【PG8】，不是 PB12！
 *     参考例程原文：//PA3--》RX；PA2--》TX；PG8--》读写使能RE
 *     → 所以 BUS 口 = USART2，SENSOR（LD2410C）口 = USART3
 *==============================================================================*/
typedef enum {
    BSP_UART_DEBUG  = 0,        /* USART1 PA9/PA10   115200  调试打印 */
    BSP_UART_SENSOR = 1,        /* ★ USART3 PB10/PB11 256000  LD2410C（已搬到 USART3）*/
    BSP_UART_BUS    = 2,        /* ★ USART2 PA2/PA3    9600  接 SP3485（参考例程确认）*/
    BSP_UART_PORT_COUNT = 3
} bsp_uart_port_t;

#define BSP_UART_BAUD_DEBUG     115200UL
#define BSP_UART_BAUD_SENSOR    256000UL    /* ★ LD2410C 默认 256000，不是 115200 */
#define BSP_UART_BAUD_BUS         9600UL

/* 收缓冲容量：必须是 2 的幂（ring_buffer 用 & 取模） */
#define BSP_UART_RX_BUF_SIZE       256U

/* 溢出后 poll 的判定：每次发现的溢出算一次错误 */
#define BSP_UART_PRINTF_TIMEOUT_MS  50U

/* printf 重定向到调试口（占 Flash，且 printf 是阻塞的）。
 * 谁想自己实现 fputc，就把它置 0，否则会重定义报错。 */
#ifndef BSP_UART_ENABLE_PRINTF
#define BSP_UART_ENABLE_PRINTF      1
#endif

/*==============================================================================
 * 端口句柄
 *
 * ?? 中断只碰 rx_ring / rx_bytes / overrun_count，主循环碰别的字段。
 *==============================================================================*/
typedef struct {
    USART_TypeDef    *instance;
    ring_buffer_t     rx_ring;                    /* ISR 写，主循环读 */
    uint8_t           rx_buf[BSP_UART_RX_BUF_SIZE];

    volatile uint32_t rx_bytes;                   /* ISR 累加 */
    volatile uint32_t tx_bytes;
    volatile uint32_t overrun_count;              /* ORE + 环形满，累计 */

    uint32_t          baudrate;
    uint32_t          overrun_reported;           /* poll 上次报过的溢出数 */

    uint8_t           initialized;
    uint8_t           valid;
    uint32_t          error_count;
    uint32_t          consecutive_errors;
} bsp_uart_t;

/*==============================================================================
 * 接口
 *==============================================================================*/

/* 三个口一起配好（波特率用上面的默认值）。返回 0 / BSP_UART_ERR_* */
int bsp_uart_init(void);

/* 单独配一个口。baudrate = 0 用默认值。返回 0 / BSP_UART_ERR_* */
int bsp_uart_port_init(bsp_uart_port_t port, uint32_t baudrate);

/* 取句柄（端口号非法返回 NULL），poll 类接口用它 */
bsp_uart_t *bsp_uart_get(bsp_uart_port_t port);

/* 是否已初始化 */
int bsp_uart_is_ready(bsp_uart_port_t port);

/*------------------------------------------------------------------------------
 * 发送（阻塞，带超时）
 *
 * timeout_ms 是【每等待一个字节】的上限，不是整帧的。
 * 返回：0 = 全部发出，BSP_UART_ERR_TIMEOUT = 硬件没在动。
 *------------------------------------------------------------------------------*/
int bsp_uart_write(bsp_uart_port_t port, const uint8_t *data, uint32_t len,
                   uint32_t timeout_ms);
int bsp_uart_write_byte(bsp_uart_port_t port, uint8_t byte,
    uint32_t timeout_ms);

/*------------------------------------------------------------------------------
 * 等"发送完成"（TC = 移位寄存器也空了）
 *
 * ★ RS485 拉低 DE 之前必须等这个，不能等 TXE：
 *   TXE 只说明 DR 被搬进了移位寄存器，此时最后一两个字节还在线上，
 *   拉低 DE 会把它们截断 —— 现象是"CRC 永远错，但大部分数据是对的"。
 *------------------------------------------------------------------------------*/
int bsp_uart_wait_tx_complete(bsp_uart_port_t port, uint32_t timeout_ms);

/*------------------------------------------------------------------------------
 * 接收（只从环形缓冲取，不阻塞）
 *------------------------------------------------------------------------------*/
uint32_t bsp_uart_read(bsp_uart_port_t port, uint8_t *buf, uint32_t max_len);
int      bsp_uart_read_byte(bsp_uart_port_t port, uint8_t *byte);
uint32_t bsp_uart_available(bsp_uart_port_t port);
void     bsp_uart_flush_rx(bsp_uart_port_t port);

/*------------------------------------------------------------------------------
 * 暂停 / 恢复接收中断（半双工 485 发送期间用）
 *
 * 【为什么需要】
 *   485 是半双工：发送时整条总线被我占着，此时收到的任何字节
 *   要么是我自己的回显，要么是别人违规抢发 —— 都不该进接收缓冲。
 *
 *   暂停期间字节直接不进环形缓冲（RXNEIE 关掉），
 *   比"发完再 flush"安全得多：flush 会把主站【已经开始发来的
 *   下一帧开头】一起清掉，实测丢 1 字节后整条流错位。
 *
 *   恢复时会把发送期间置起的 ORE/RXNE 标志清掉（顺序：先 SR 再 DR）。
 *---------------------------------------------------------------------------*/
void bsp_uart_rx_pause(bsp_uart_port_t port);
void bsp_uart_rx_resume(bsp_uart_port_t port);
uint32_t bsp_uart_get_overrun(bsp_uart_port_t port);
ring_buffer_t *bsp_uart_get_rx_ring(bsp_uart_port_t port);

/*------------------------------------------------------------------------------
 * 周期检查：把"接收溢出"折算成故障计数
 *
 * 返回：1 = 本次发现了新的溢出（上层可置故障），0 = 正常，负数 = 错误码。
 * 非阻塞，给软件调度器每周期调。
 *------------------------------------------------------------------------------*/
int bsp_uart_poll(bsp_uart_t *dev, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_UART_H__ */
