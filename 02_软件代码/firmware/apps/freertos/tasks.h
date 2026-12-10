/*==============================================================================
 * tasks.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 任务划分、优先级、栈大小
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/freertos/ · 二阶段（FreeRTOS 任务化）
 * 作用：任务划分、优先级、栈大小
 *
 * 【任务划分原则：按"阻塞点"划分，不按"功能"划分】
 *   同一时刻只有一个任务在跑。两个周期相同、又都会阻塞的动作应该合并 ——
 *   否则两个任务互相唤醒，切换开销白花。
 *
 * 【优先级（FreeRTOS 数值越大越高，0~6 共 7 级）】
 *   4  task_modbus   通信有硬时序（主站 500ms 超时），必须最高
 *   3  task_control  控制响应要快（告警要立即响）+ 执行器状态机
 *   2  task_sensor   采集可以稍慢
 *   1  task_health   心跳汇总 + 喂狗，最不紧急
 *   0  空闲任务      内核自带
 *
 *   6/5 留给软件定时器服务任务（configTIMER_TASK_PRIORITY = 6）
 *==============================================================================*/

#ifndef __TASKS_H__
#define __TASKS_H__

#include <stdint.h>
#include <stddef.h>
#include "FreeRTOS.h"
#include "task.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 任务优先级（0 = 空闲任务） */
#define PRIO_MODBUS     4U
#define PRIO_CONTROL    3U
#define PRIO_SENSOR     2U
#define PRIO_HEALTH     1U
#define PRIO_REPORT     1U      /* 和 health 同级：都是"能等"的后台任务 */

/*------------------------------------------------------------------------------
 * 栈大小（单位：字，1 字 = 4 字节）
 *
 * ★ 先给大，跑通后用 uxTaskGetStackHighWaterMark() 看实际用量再收紧。
 *   栈溢出是 RTOS 头号杀手，宁可浪费也不能给少。
 *   task_modbus 给 512 字（2KB）是因为分帧缓冲在任务栈上（rx/tx 各 256 字节）。
 *------------------------------------------------------------------------------*/
/* ★ modbus 栈给 640 字（2.5KB）的理由：
 *   实测空转时 uxTaskGetStackHighWaterMark 只剩 86 字余量（512-86=426 已用）。
 *   而那 426 字只是 bsp_rs485_recv + frame_parser 的深度 ——
 *   真正收帧时还会进 modbus_slave_handle（内部有局部变量和 256B 应答缓冲的引用），
 *   栈会再往下压几十到一百多字。512 会偏紧，容易偶发溢出。
 *   多给 128 字只花 512 字节堆（还剩 29KB），换来的是"不会随机死机"，很值。 */
#define STACK_MODBUS    ( 640U )
#define STACK_CONTROL   ( 384U )
#define STACK_SENSOR    ( 384U )
#define STACK_HEALTH    ( 320U )
#define STACK_REPORT    ( 384U )    /* 要 sprintf 一堆数字，给够 */

/* 任务周期（毫秒）—— 与应用层各模块的 *_PERIOD_MS 保持一致 */
#define PERIOD_MODBUS_MS    10U     /* 轮询间隔，不是响应周期 */
#define PERIOD_CONTROL_MS   100U    /* 同 APP_CONTROL_PERIOD_MS / ACTUATOR_PERIOD_MS */
#define PERIOD_SENSOR_MS    200U    /* 同 SENSOR_MANAGER_PERIOD_MS */
#define PERIOD_HEALTH_MS    500U    /* 同 HEALTH_PERIOD_MS */
#define PERIOD_REPORT_MS    5000U   /* 5 秒打一次状态，别刷屏 */

/*------------------------------------------------------------------------------
 * 任务函数
 *
 * 【与裸机版的关系】
 *   任务体不写业务逻辑，只调 firmware/src/app/ 里已有的 xxx_step(now_ms)。
 *   业务代码在裸机版和 RTOS 版之间【一行不改】。
 *------------------------------------------------------------------------------*/
void task_modbus(void *arg);
void task_control(void *arg);
void task_sensor(void *arg);
void task_health(void *arg);
void task_report(void *arg);

/* 创建全部任务。返回 pdPASS / pdFAIL（堆不够） */
BaseType_t tasks_create_all(void);

#ifdef __cplusplus
}
#endif

#endif /* __TASKS_H__ */
