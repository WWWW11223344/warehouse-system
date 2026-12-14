/*==============================================================================
 * reg_map.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : Modbus 寄存器镜像 —— 从站对外暴露的全部数据和命令入口
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/protocol/ · 把顶层 protocol/ 接到本机外设
 * 作用：Modbus 寄存器镜像 —— 从站对外暴露的全部数据和命令入口
 *
 * 【设计要点：写回调只置标志，不干活】
 *   主站写"风扇开"时，本模块【只置一个标志位】就立刻返回响应，
 *   真正的 GPIO/PWM 操作由 app 层在自己的周期里执行。
 *
 *   为什么：
 *     ① Modbus 响应有时间要求（主站超时通常 500ms），
 *        在写回调里做耗时操作（如等 PWM 稳定）会拖长响应；
 *     ② 业务判断（滞回、最小保持时间、联锁）属于 app 层职责，
 *        混进协议层就破坏了分层。
 *==============================================================================*/

#ifndef __REG_MAP_H__
#define __REG_MAP_H__

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 寄存器地址表（零基地址，即 Modbus 文档地址 4x0001 对应本表的 0x0000）
 *
 * 布局说明（连续分配，前 0x0000~0x0007 是只读数据，0x0008 起是命令）：
 *==============================================================================*/
enum {
    /* ---- 只读区：主站读这些 ---- */
    REG_STATUS         = 0x0000,  /* 状态位：bit0=采集有效 bit1=风扇开 bit2=告警 bit3=故障 */
    REG_LIGHT          = 0x0001,  /* 光照，单位 lx */
    REG_PRESENCE       = 0x0002,  /* 人体存在：0=无人 1=有人 */
    REG_TEMP           = 0x0003,  /* ★ 温度 ×10，【有符号】（负温度时高位为 1） */
    REG_HUMIDITY       = 0x0004,  /* 湿度 %RH */
    REG_SMOKE          = 0x0005,  /* 烟雾：0=无烟 1=有烟 */
    REG_FAN_STATE      = 0x0006,  /* 风扇实际状态：0=关 1=开（与命令区分开） */
    REG_FAULT_CODE     = 0x0007,  /* 故障码：0=正常，非 0 见 FAULT_* */

    /* ---- 命令区：主站写这些 ---- */
    REG_FAN_CMD        = 0x0008,  /* 风扇命令：0=关 1=开 */
    /* 报警输出命令：0=关 1=开。
     * 【注意】线路上的名字沿用 BUZZER，但本板把它当【报警输出】用：
     *   写 1 -> 红灯 + 蜂鸣器 一起开；写 0 -> 一起关。
     *   红灯和蜂鸣器是同一个报警单元，不拆开控制。 */
    REG_BUZZER_CMD     = 0x0009,
    REG_ALARM_RESET    = 0x000A,  /* 写 1 = 复位告警 */
    REG_SEQ            = 0x000B,  /* 写入序号，用于看"有没有卡在某一次" */
};

/* 寄存器总数（读写边界都靠它） */
#define REG_MAP_COUNT      12U

/* ---- REG_STATUS 的位定义 ---- */
#define REG_STATUS_SENSOR_OK   0x0001U   /* 采集数据有效 */
#define REG_STATUS_FAN_ON      0x0002U   /* 风扇在转 */
#define REG_STATUS_ALARM       0x0004U   /* 有告警 */
#define REG_STATUS_FAULT       0x0008U   /* 有故障 */

/* ---- REG_FAULT_CODE 的取值 ---- */
#define FAULT_NONE             0x0000U
#define FAULT_LIGHT_SENSOR     0x0001U   /* 光照传感器读失败（预留故障码，实物未装光照） */
#define FAULT_PRESENCE_SENSOR  0x0002U   /* LD2410C 读失败 */
#define FAULT_FAN              0x0003U   /* 风扇反馈异常 */
#define FAULT_WATCHDOG         0x0004U   /* 看门狗即将复位 */
#define FAULT_TEMP_SENSOR      0x0005U   /* 温度传感器异常 */

/*==============================================================================
 * 接口
 *==============================================================================*/

/* 初始化：全部寄存器清零 */
void reg_map_init(void);

/*------------------------------------------------------------------------------
 * 从协议层（modbus_slave）调用
 *------------------------------------------------------------------------------*/

/* 读一个寄存器。返回 0=成功，-1=地址越界 */
int reg_map_read(uint16_t addr, uint16_t *value);

/* 写一个寄存器。返回 0=成功，-1=地址越界，-2=只读寄存器 */
int reg_map_write(uint16_t addr, uint16_t value);

/*------------------------------------------------------------------------------
 * 从 app 层调用
 *------------------------------------------------------------------------------*/

/* 提交采集结果（app 的 sensor_manager 调这个） */
void reg_map_commit_sensors(uint16_t light, uint16_t presence,
                            int16_t  temp_x10, uint16_t humidity,
                            uint16_t smoke, int status_bits);

/* 提交风扇实际状态（app 的 actuator_manager 调这个） */
void reg_map_commit_fan_state(uint8_t on);

/* 设置/清除故障码 */
void reg_map_set_fault(uint16_t fault_code);

/* 设置/清除告警位（REG_STATUS 的 bit2）
 *
 * 【为什么必须单独有这么一个函数】
 *   reg_map_commit_sensors() 里的状态合并是「保留 FAN_ON / ALARM，只更新
 *   SENSOR_OK 和 FAULT 位」，也就是说这两个位【只能靠这里显式写入】。
 *   在补上本函数之前，ALARM 位从头到尾没人写过，主站读到的永远是 0，
 *   屏幕和云端只能靠 smoke 字段猜告警 —— 而告警是锁存的（要人工复位），
 *   烟雾一散 smoke 就回 0，外部看到的就是「一切正常」，与实际情况相反。
 */
void reg_map_set_alarm(uint8_t on);

/*------------------------------------------------------------------------------
 * 命令标志（app 层读取并执行，读完自动清）
 *
 * 【用法】
 *   if (reg_map_take_fan_cmd(&cmd)) {
 *       actuator_manager_set_fan(cmd);   // 真正去开/关风扇
 *   }
 *------------------------------------------------------------------------------*/

/* 取出风扇命令。返回 1=有新命令（并把 cmd 写出来），0=没有 */
int reg_map_take_fan_cmd(uint8_t *cmd);

/* 取出蜂鸣器命令 */
int reg_map_take_buzzer_cmd(uint8_t *cmd);

/* 取出"告警复位"请求。返回 1=有请求 */
int reg_map_take_alarm_reset(void);

/* 取出最近一次心跳序号（用于诊断主站是否还在轮询） */
uint16_t reg_map_get_seq(void);

#ifdef __cplusplus
}
#endif

#endif /* __REG_MAP_H__ */
