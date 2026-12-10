/*==============================================================================
 * ipc.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 任务间通信对象（队列 / 互斥量）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/freertos/ · 二阶段
 * 作用：任务间通信对象（队列 / 互斥量）
 *
 * 【为什么必须加互斥量保护 reg_map】
 *   裸机是单线程，reg_map 不需要保护。多任务之后：
 *     task_modbus   写（主站 0x06 / 0x10 写寄存器）
 *     task_sensor   写（提交采集值）
 *     task_control  读写（取命令、判阈值、回写执行器状态）
 *   三个任务同时碰同一个寄存器数组 -> 必须加锁。
 *
 * 【为什么用互斥量而不是二值信号量】
 *   互斥量带【优先级继承】：低优先级任务持锁时，高优先级任务来抢会被
 *   临时提升到高优先级，避免"优先级反转"导致 Modbus 任务被拖住。
 *   二值信号量没有这个特性。
 *
 * 【临界区里不能有阻塞调用】
 *   vTaskDelay / 等队列 / 等信号量 都不能出现在 REGMAP_LOCK() 和
 *   REGMAP_UNLOCK() 之间，否则死锁。
 *==============================================================================*/

#ifndef __IPC_H__
#define __IPC_H__

#include <stdint.h>
#include <stddef.h>
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IPC_QSNAP_LEN    4U     /* 快照队列：只留最近几帧就够 */
#define IPC_QCMD_LEN     8U     /* 命令队列：有界，满了返回失败不能静默丢 */
#define IPC_QEVT_LEN     16U    /* 事件队列 */

/* 采集快照（task_sensor -> task_control） */
typedef struct
{
    uint32_t now_ms;
    uint16_t light;
    uint16_t presence;
    int16_t  temp_x10;      /* 有符号，单位 0.1 摄氏度 */
    uint16_t humidity;
    uint16_t smoke;
    uint8_t  light_valid;
    uint8_t  presence_valid;
} ipc_snapshot_t;

/* 待下发命令（非寄存器来源的命令走这里） */
typedef struct
{
    uint32_t command_id;
    uint16_t reg;
    uint16_t value;
    uint8_t  device_addr;
    uint8_t  priority;
} ipc_cmd_t;

/* 事件 */
typedef struct
{
    uint32_t now_ms;
    uint16_t code;
    uint8_t  level;
    uint8_t  device_addr;
} ipc_event_t;

extern QueueHandle_t     g_q_snapshot;
extern QueueHandle_t     g_q_command;
extern QueueHandle_t     g_q_event;
extern SemaphoreHandle_t g_regmap_mutex;
extern SemaphoreHandle_t g_rs485_mutex;

BaseType_t ipc_init(void);

void       ipc_publish_snapshot(const ipc_snapshot_t *snap);
BaseType_t ipc_push_command(const ipc_cmd_t *cmd);
BaseType_t ipc_push_event(const ipc_event_t *evt);

/* reg_map 加锁访问（带优先级继承的互斥量） */
#define REGMAP_LOCK()    do { if (g_regmap_mutex != NULL) { (void)xSemaphoreTake(g_regmap_mutex, portMAX_DELAY); } } while (0)
#define REGMAP_UNLOCK()  do { if (g_regmap_mutex != NULL) { (void)xSemaphoreGive(g_regmap_mutex); } } while (0)

#ifdef __cplusplus
}
#endif

#endif /* __IPC_H__ */
