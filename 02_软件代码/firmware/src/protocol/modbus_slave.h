/*==============================================================================
 * modbus_slave.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : Modbus RTU 从站（本机地址 = 1）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/protocol/
 * 作用：Modbus RTU 从站（本机地址 = 1）
 *
 * 【职责边界】
 *   本模块负责：判断功能码、访问 reg_map、生成响应帧
 *   本模块【不负责】：
 *     ? 收发字节（那是 bsp_rs485 / bsp_uart）
 *     ? 分帧（那是 frame_parser）
 *     ? 执行动作（那是 app 层，通过 reg_map 的标志位）
 *==============================================================================*/

#ifndef __MODBUS_SLAVE_H__
#define __MODBUS_SLAVE_H__

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 本机从站地址
 *
 * ?? 必须和 STM32 的地址配置一致。WS231 用的是地址 2，不能撞车。
 *==============================================================================*/
#define MODBUS_SLAVE_ADDR     1U

/*==============================================================================
 * 处理结果
 *==============================================================================*/
typedef enum {
    SILENT = 0,        /* ★ 什么都不发（地址不符 / CRC 错 / 不支持的请求） */
    RESPOND,           /* 已生成响应帧，调用方负责发出去 */
} slave_action_t;

/*==============================================================================
 * 处理一帧请求
 *
 * 参数：
 *   rx        —— 收到的完整帧
 *   rx_len    —— 帧长度
 *   out       —— 输出缓冲（调用方提供，建议 256 字节）
 *   out_cap   —— 输出缓冲容量
 *   out_len   —— 输出：响应帧长度
 *
 * 返回：
 *   SILENT   —— 不要发任何东西
 *   RESPOND  —— out/out_len 里是响应帧，立刻发出去
 *
 * 【为什么返回 SILENT 而不是出错】
 *   Modbus 从站的正确行为：只要不是给自己的、或帧本身不可信，
 *   就必须【保持静默】—— 绝不能在总线上乱发东西，否则会干扰别人。
 *==============================================================================*/
slave_action_t modbus_slave_handle(const uint8_t *rx, size_t rx_len,
                                   uint8_t *out, size_t out_cap,
                                   size_t *out_len);

/*==============================================================================
 * 统计（诊断用）
 *==============================================================================*/
typedef struct {
    uint32_t frames_in;        /* 收到的总帧数（已过 CRC） */
    uint32_t frames_answered;  /* 实际应答的帧数 */
    uint32_t dropped_addr;     /* 因地址不符而静默丢弃 */
    uint32_t dropped_crc;      /* 因 CRC 错而丢弃 */
    uint32_t exceptions_sent;  /* 发出的异常响应数 */
} modbus_slave_stats_t;

void modbus_slave_get_stats(modbus_slave_stats_t *st);
void modbus_slave_reset_stats(void);

#ifdef __cplusplus
}
#endif

#endif /* __MODBUS_SLAVE_H__ */
