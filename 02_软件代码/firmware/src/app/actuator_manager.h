/*==============================================================================
 * actuator_manager.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 执行器状态机：目标态/实际态分离 + 最小保持时间
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/app/ · 业务逻辑（与 RTOS 无关，纯回调式）
 * 作用：执行器状态机：目标态/实际态分离 + 最小保持时间
 *
 * 【为什么要"目标态 / 实际态"分开】
 *   命令只想表达"我要风扇开"，什么时候真开要受约束（最小保持时间、告警锁定）。
 *   混成一个变量就会出现"命令写了、硬件没动、状态位还显示开了"。
 *
 * 【最小保持时间 5 秒】
 *   风扇是电机/带压缩机的负载，5 秒内反复启停会听到"咔咔"声，
 *   电流冲击也大。所以任何一次风扇状态改变都要距上次改变 >=5 秒。
 *   蜂鸣器不需要（有源蜂鸣器，启停无冲击）—— 火警要立刻响。
 *
 * 【供电分路】
 *   风扇（MOSFET，感性负载，浪涌大）和蜂鸣器（小电流）走独立分路，
 *   否则风扇启动的浪涌会把蜂鸣器那一路电压拉低，听感上就是"响一下哑一下"。
 *==============================================================================*/

#ifndef __ACTUATOR_MANAGER_H__
#define __ACTUATOR_MANAGER_H__

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ACTUATOR_FAN_HOLD_MS      5000U     /* 风扇最小保持时间 */
#define ACTUATOR_PERIOD_MS        100U      /* 建议调度周期 */
#define ACTUATOR_LAMP_HOLD_MS     1000U     /* 照明灯最小保持时间（去抖，防雷达抖动闪灯） */

/*==============================================================================
 * 请求来源 —— 决定优先级：告警 > 本地规则 > 云端命令
 *==============================================================================*/
typedef enum {
    ACT_SRC_CLOUD = 0,      /* 主站/云端写的 Modbus 命令 */
    ACT_SRC_LOCAL = 1,      /* 本地规则（app_control 温控） */
    ACT_SRC_ALARM = 2       /* 消防告警，最高优先级 */
} actuator_src_t;

/*==============================================================================
 * 接口
 *==============================================================================*/

/* 初始化驱动并把两个执行器都置为关（上电先给安全电平，防误动作） */
void actuator_manager_init(void);

/* ★ 周期任务体：取云端命令 -> 应用目标态 -> 回写实际态，挂 ACTUATOR_PERIOD_MS */
void actuator_manager_step(uint32_t now_ms);

/* 请求风扇目标态。告警锁定期间，非 ACT_SRC_ALARM 的请求被丢弃 */
void actuator_manager_request_fan(actuator_src_t src, uint8_t on);

/* 请求蜂鸣器目标态。无最小保持时间，立即跟随 */
void actuator_manager_request_buzzer(actuator_src_t src, uint8_t on);

/*------------------------------------------------------------------------------
 * 请求"报警输出"整体 —— 红灯 + 蜂鸣器 一起动作
 *
 * 【为什么要合成一个接口】
 *   本系统里红灯和蜂鸣器不是两件东西，是同一个报警单元。
 *   如果分开控制，很容易出现"红灯亮着但没声音"或者"响着但灯不亮"
 *   这种半吊子状态，现场根本判断不了到底是不是在报警。
 *
 * 【告警锁存期间】src != ACT_SRC_ALARM 的请求一律忽略
 *   —— 不能远程把正在响的消防告警静音。要停只有一条路：人工"恢复原状"。
 *------------------------------------------------------------------------------*/
void actuator_manager_request_alarm_out(actuator_src_t src, uint8_t on);

/* 请求照明灯目标态。不参与告警锁定：着火时更要开灯 */
void actuator_manager_request_lamp(actuator_src_t src, uint8_t on);

/* 请求告警灯（DS0 红灯）的目标态。无最小保持：报警要立刻看见 */
void actuator_manager_request_alarm_led(actuator_src_t src, uint8_t on);

/* 告警锁定：1 = 冻结风扇和蜂鸣器的一切非告警请求（消防 > 温控 > 云端）。
 * 由 app_control 在进入/退出告警态时调用；退出告警（人工复位）才解锁 */
void actuator_manager_set_alarm_lock(uint8_t lock);

uint8_t actuator_manager_get_fan_target(void);
uint8_t actuator_manager_get_fan_actual(void);
uint8_t actuator_manager_get_buzzer_actual(void);
uint8_t actuator_manager_get_lamp_actual(void);
uint8_t actuator_manager_get_alarm_led_actual(void);

#ifdef __cplusplus
}
#endif

#endif /* __ACTUATOR_MANAGER_H__ */
