/*==============================================================================
 * app_control.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 本地规则引擎：温控滞回 + 消防告警 + 优先级
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/app/ · 业务逻辑（与 RTOS 无关，纯回调式）
 * 作用：本地规则引擎：温控滞回 + 消防告警 + 优先级
 *
 * 【优先级 消防 > 温控 > 云端】
 *   消防告警一旦成立：蜂鸣器锁死（云端关不掉），温控规则冻结（风扇保持不动），
 *   云端命令全部忽略；只有人工写 REG_ALARM_RESET 且在烟雾已消失时才退出告警。
 *
 * 【为什么高温要"持续 3 秒"才动作】
 *   温度寄存器来自 RS485，偶发一帧错值就能到 30°C 以上；
 *   不确认就开风扇会出现"风扇一分钟启停好几次"。
 *   关风扇用 5 秒是因为制冷/通风停下来更该谨慎（回差 28/30 已经防了抖动）。
 *==============================================================================*/

#ifndef __APP_CONTROL_H__
#define __APP_CONTROL_H__

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 阈值：温度单位 0.1°C，用整数比较，避免浮点 */
#define APP_TEMP_ON_X10        300      /* ≥30.0°C 开风扇 */
#define APP_TEMP_OFF_X10       280      /* ≤28.0°C 关风扇（2°C 回差） */
#define APP_TEMP_ON_HOLD_MS    3000U    /* 高温要持续 3s 才开 */
#define APP_TEMP_OFF_HOLD_MS   5000U    /* 低温要持续 5s 才关 */

#define APP_CONTROL_PERIOD_MS  100U     /* 建议调度周期 */

/*==============================================================================
 * 状态机
 *==============================================================================*/
typedef enum {
    APP_STATE_NORMAL = 0,           /* 正常运行：温控按滞回动作 */
    APP_STATE_HIGH_TEMP_PENDING,    /* 高温待确认：还在数 3 秒 */
    APP_STATE_ALARM                 /* 告警中：等人工复位 */
} app_state_t;

/*==============================================================================
 * 接口
 *==============================================================================*/

void app_control_init(void);

/* ★ 周期任务体：读快照 -> 跑规则 -> 给 actuator 下请求，挂 APP_CONTROL_PERIOD_MS */
void app_control_step(uint32_t now_ms);

app_state_t app_control_get_state(void);
uint8_t     app_control_is_alarm(void);

/* 累计进入告警的次数（诊断：复位后是不是又立刻重新告警） */
uint16_t    app_control_get_alarm_count(void);

#ifdef __cplusplus
}
#endif

#endif /* __APP_CONTROL_H__ */
