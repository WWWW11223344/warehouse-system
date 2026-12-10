/*==============================================================================
 * sensor_manager.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 采集管理：周期采集、故障判定、快照
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/app/ · 业务逻辑（与 RTOS 无关，纯回调式）
 * 作用：采集管理：周期采集、故障判定、快照
 *
 * 【故障判定为什么要"连续 3 次"】
 *   I2C 上偶发一个 NACK 是正常的（总线干扰、从机忙），立刻报故障会让主站
 *   看到满屏故障码。所以单次失败只把 valid 清掉（数据不可信），
 *   连续失败达到 SENSOR_FAIL_THRESHOLD 次才置故障码。
 *
 * 【本机没有温湿度/烟雾传感器】
 *   温度和湿度来自 WS231（第三方设备，RS485 从站地址 2），烟雾同理。
 *   本模块只把它们的值透传给 reg_map；没人调用 sensor_manager_set_* 时
 *   这些寄存器保持 0 且 valid=0 —— 温控和消防规则因此不会动作。
 *==============================================================================*/

#ifndef __SENSOR_MANAGER_H__
#define __SENSOR_MANAGER_H__

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 连续失败达到这个次数才判故障 */
#define SENSOR_FAIL_THRESHOLD     3U

/* 建议的调度周期：BH1750 一次测量要 >=120ms，200ms 留够余量 */
#define SENSOR_MANAGER_PERIOD_MS  200U

/*==============================================================================
 * 采集快照（app_control 读这个做规则判断，不直接碰驱动）
 *==============================================================================*/
typedef struct {
    uint16_t light;             /* 光照，lx */
    uint16_t presence;          /* 人体：0=无人 1=有人 */
    int16_t  temp_x10;          /* 温度 ×10，有符号，来自 WS231 */
    uint16_t humidity;          /* 湿度 %RH，来自 WS231 */
    uint16_t smoke;             /* 烟雾：0=无烟 1=有烟，来自 WS231 */
    uint8_t  light_valid;       /* 0 = 本轮失败，light 是上次的有效值 */
    uint8_t  presence_valid;
    uint8_t  temp_valid;        /* 1 = 已由 sensor_manager_set_temp_humidity 填过 */
    uint8_t  smoke_valid;
    uint16_t status_bits;       /* 提交给 reg_map 的 REG_STATUS_* 位 */
    uint16_t light_errors;      /* 累计失败次数，诊断用 */
    uint16_t presence_errors;
} sensor_manager_snapshot_t;

/*==============================================================================
 * 接口
 *==============================================================================*/

/* 初始化两个驱动并提交一次全零快照（必须在 reg_map_init 之后调） */
void sensor_manager_init(void);

/* ★ 周期任务体，直接挂到 scheduler 的 SENSOR_MANAGER_PERIOD_MS 上 */
void sensor_manager_step(uint32_t now_ms);

/* 取快照。返回 0 成功，-1 参数为空 */
int sensor_manager_get_snapshot(sensor_manager_snapshot_t *out);

/* WS231（RS485）数据注入：本机没有温湿度传感器，值由外部填入。
 * 置过之后 temp_valid=1，温控滞回规则才会动作 */
void sensor_manager_set_temp_humidity(int16_t temp_x10, uint16_t humidity);

/* 烟雾注入：置过之后 smoke_valid=1，消防规则才会动作 */
void sensor_manager_set_smoke(uint16_t smoke);

#ifdef __cplusplus
}
#endif

#endif /* __SENSOR_MANAGER_H__ */
