/*==============================================================================
 * health.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 心跳汇总：决定是否喂狗
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/app/ · 业务逻辑（与 RTOS 无关，纯回调式）
 * 作用：心跳汇总：决定是否喂狗
 *
 * 【为什么不能在主循环里无脑喂狗】
 *   无脑喂狗的话，哪怕某个任务卡死（比如 I2C 死在等待 ACK 的循环里），
 *   主循环里剩下的任务还在跑、还在喂狗 —— 看门狗永远不触发，
 *   系统表面"活着"但功能已经废了。所以必须每个关键任务自己报心跳，
 *   全部新鲜才喂狗；只要有一个超时就停止喂狗，让 IWDG 把系统复位回来。
 *
 * 【★ required 掩码】
 *   默认只要求已接入调度的三个任务（采集/执行/规则）。接入 Modbus 通信任务后，
 *   主循环里要调 health_set_required(HEALTH_REQUIRE_ALL) 把它也纳入。
 *   ★ 若把没接入调度的模块留在 required 里，系统会每 2 秒复位一次 —— 死循环。
 *==============================================================================*/

#ifndef __HEALTH_H__
#define __HEALTH_H__

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HEALTH_TIMEOUT_MS         3000U     /* 心跳超时阈值 */
#define HEALTH_PERIOD_MS          500U      /* 建议调度周期 */

/*==============================================================================
 * 模块编号（顺序变了要同步改 required 掩码）
 *==============================================================================*/
typedef enum {
    HEALTH_MOD_SENSOR = 0,      /* sensor_manager_step */
    HEALTH_MOD_ACTUATOR = 1,    /* actuator_manager_step */
    HEALTH_MOD_CONTROL = 2,     /* app_control_step */
    HEALTH_MOD_COMMS = 3,       /* Modbus 从站任务 */
    HEALTH_MOD_COUNT = 4
} health_module_t;

/* 全部模块都报心跳才算健康 */
#define HEALTH_REQUIRE_ALL      ((1U << HEALTH_MOD_COUNT) - 1U)

/* 上电默认要求：已接入调度的三个 app 任务 */
#define HEALTH_REQUIRE_DEFAULT  ((1U << HEALTH_MOD_SENSOR) |   \
                                 (1U << HEALTH_MOD_ACTUATOR) | \
                                 (1U << HEALTH_MOD_CONTROL))

/*==============================================================================
 * 接口
 *==============================================================================*/

/* 初始化：清心跳表，并记录上次是不是看门狗复位 */
void health_init(void);

/* ★ 各任务在周期回调里调一次（传自己的 now_ms） */
void health_report(health_module_t id, uint32_t now_ms);

/* ★ 周期任务体：检查心跳 -> 喂狗或停止喂狗，挂 HEALTH_PERIOD_MS。
 *   顺带翻转心跳灯（证明调度器还在跑） */
void health_step(uint32_t now_ms);

/* 设置哪些模块是"必须报心跳的"（默认 HEALTH_REQUIRE_DEFAULT） */
void health_set_required(uint32_t mask);

/* 1 = 上一轮所有必需模块心跳都新鲜 */
uint8_t health_is_ok(void);

/* 累计超时次数（诊断用） */
uint32_t health_get_timeout_count(void);

/* 上一次复位是不是看门狗干的（1 = 程序跑飞过，上电时该打印出来） */
uint8_t health_last_boot_was_watchdog(void);

#ifdef __cplusplus
}
#endif

#endif /* __HEALTH_H__ */
