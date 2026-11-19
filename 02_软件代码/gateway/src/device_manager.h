/*==============================================================================
 * device_manager.h
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：M23 设备表 + 描述表翻译（int16/uint16/缩放）
 *
 * 【设计要点】
 *   数据翻译全部由【描述表】驱动，没有一处 if (设备 == A)。
 *   加第三个从站只需在 device_manager.c 的 DEVICE_TABLE 里加一项，
 *   本文件、modbus_master、rule_engine 都不用改。
 *==============================================================================*/

#ifndef __DEVICE_MANAGER_H__
#define __DEVICE_MANAGER_H__

#include <stdint.h>

#include "../include/gateway_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DEV_MGR_MAX_DEVICES   8U

/*==============================================================================
 * PT100 之外的"状态位"速查（来自 firmware/src/protocol/reg_map.h）
 *
 * 网关不重复定义从站寄存器地址常量，只用这些位做解译 —— 位定义是
 * 双方约定的接口，抄错一位整条告警链就是错的，所以放在描述表旁边。
 *==============================================================================*/
#define DEV_STM32_ADDR        0x01U
#define DEV_WS231_ADDR        0x02U

#define DEV_STM32_REG_COUNT   8U    /* 0x0000~0x0007 只读区 */
#define DEV_WS231_REG_COUNT   6U    /* 0x0000~0x0005：故障/温度/湿度/水浸/门磁/烟雾 */

#define DEV_STM32_FAN_CMD_REG     0x0008U
#define DEV_STM32_BUZZER_CMD_REG  0x0009U
#define DEV_STM32_ALARM_RESET_REG 0x000AU

/* REG_STATUS 位 */
#define DEV_STATUS_SENSOR_OK  0x0001U
#define DEV_STATUS_FAN_ON     0x0002U
#define DEV_STATUS_ALARM      0x0004U
#define DEV_STATUS_FAULT      0x0008U

/*==============================================================================
 * 设备描述
 *==============================================================================*/
typedef struct {
    uint8_t              addr;          /* 从站地址 */
    const char          *name;          /* 设备名（日志/SQLite/MQTT）*/
    uint16_t             start_reg;     /* 轮询起始寄存器（零基）*/
    uint16_t             reg_count;     /* 一次读几个寄存器 */
    uint32_t             poll_period_ms;/* 轮询周期（STM32 1s / WS231 2s）*/
    uint8_t              is_reporting;  /* 1 = 会主动上报，需要双路径接收 */
    uint8_t              field_count;
    const gw_field_desc_t *fields;
} device_desc_t;

/*==============================================================================
 * 初始化 / 查询
 *==============================================================================*/

/* 挂上设备表。静态表，不拷贝、不分配。 */
int device_manager_init(const device_desc_t *table, uint8_t count);

/* ★ 按从站地址查描述。找不到返回 NULL（调用方必须判空）。 */
const device_desc_t *device_manager_find_by_addr(uint8_t addr);

/* 按轮询顺序取第 index 个（给 modbus_master 顺序轮询用） */
const device_desc_t *device_manager_get(uint8_t index);
uint8_t              device_manager_count(void);

/* 描述表里某个字段在寄存器数组中的下标；找不到返回 -1 */
int device_manager_field_index(const device_desc_t *desc, const char *name);

/*==============================================================================
 * ★ 翻译
 *
 * 参数：
 *   desc   —— 设备描述
 *   regs   —— 从站返回的原始寄存器（大端已在 protocol 层转好，此处是主机序）
 *   count  —— regs 个数
 *   out    —— 输出快照（field_count / value_milli / valid 会被填）
 *
 * 返回：GW_OK / GW_ERR_PARAM / GW_ERR_DEV_UNKNOWN
 *
 * 【为什么温度必须按 int16】
 *   WS231 和 STM32 的温度寄存器规定是【有符号】的：-5.0°C 存成 0xFFCE。
 *   按 uint16 解析就成了 65486，缩放后 6548.6°C —— 数据看着"有值"，
 *   但告警逻辑会被彻底带偏，而且很难从数值上看出是符号问题。
 *==============================================================================*/
int device_manager_translate(const device_desc_t *desc,
                             const uint16_t *regs, uint8_t count,
                             gw_device_snapshot_t *out);

/*==============================================================================
 * 设备状态存储（在线/last_seen/失败计数）
 *
 * ★ 任何【合法帧】都要调 touch（哪怕内容不是我们要的）。
 *   否则会出现"设备明明在应答、却被判离线"的鬼故事。
 *
 * 【分层】在线判定本身不在这里，而在 modbus_master：
 *   只有主站知道"这次轮询是成功还是超时"。device_manager 只如实记账，
 *   不产生告警事件（避免它反向依赖 rule_engine）。
 *==============================================================================*/
void device_manager_store_init(void);
int  device_manager_touch(uint8_t addr, uint64_t now_ms);

/* 轮询成功/失败记账。
 * mark_fail 在 fail_count 达到 offline_threshold 时把 online 置 0，
 * 返回 1 表示"本次【刚】转为离线"（上升沿，调用方据此只报一次告警）。 */
int  device_manager_mark_ok(uint8_t addr);
int  device_manager_mark_fail(uint8_t addr, uint8_t offline_threshold);

int  device_manager_get_snapshot(uint8_t addr, gw_device_snapshot_t *out);

/* 成功率 = ok / (ok + fail)，用于健康监控打印（千分数，避免浮点）*/
uint32_t device_manager_success_permille(uint8_t addr);

/* 从 STATUS 位判断采集是否有效 */
int device_manager_status_is_valid(uint16_t status_word);

/* 内置的两张描述表（默认设备表，main 直接挂上） */
const device_desc_t *device_manager_default_table(uint8_t *out_count);

#ifdef __cplusplus
}
#endif

#endif /* __DEVICE_MANAGER_H__ */
