/*==============================================================================
 * ipc.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : IPC 对象创建 + 便捷封装
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/freertos/ · 二阶段
 * 作用：IPC 对象创建 + 便捷封装
 *==============================================================================*/

#include "ipc.h"
#include <string.h>

QueueHandle_t     g_q_snapshot    = NULL;
QueueHandle_t     g_q_command     = NULL;
QueueHandle_t     g_q_event       = NULL;
SemaphoreHandle_t g_regmap_mutex  = NULL;
SemaphoreHandle_t g_rs485_mutex   = NULL;


/*----------------------------------------------------------------------------
 * 函数名 : ipc_init
 * 功能   : 创建任务间通信对象
 * 参数   : 无
 * 返回   : pdPASS 成功；pdFAIL 任一对象创建失败
 * 说明   : 三个队列加两个互斥量，缺一个就整体失败
 *----------------------------------------------------------------------------*/
BaseType_t ipc_init(void)
{
    g_q_snapshot = xQueueCreate(IPC_QSNAP_LEN, sizeof(ipc_snapshot_t));
    g_q_command  = xQueueCreate(IPC_QCMD_LEN,  sizeof(ipc_cmd_t));
    g_q_event    = xQueueCreate(IPC_QEVT_LEN,  sizeof(ipc_event_t));

    g_regmap_mutex = xSemaphoreCreateMutex();
    g_rs485_mutex  = xSemaphoreCreateMutex();

    if ((g_q_snapshot == NULL) || (g_q_command == NULL)
        || (g_q_event == NULL) || (g_regmap_mutex == NULL)
        || (g_rs485_mutex == NULL))
    {
        return pdFAIL;
    }
    return pdPASS;
}


/* 发布快照：队列满就丢最旧的。
 * 为什么丢旧的：控制决策只关心最新状态，旧快照没有价值。 */
void ipc_publish_snapshot(const ipc_snapshot_t *snap)
{
    if ((snap == NULL) || (g_q_snapshot == NULL))
    {
        return;
    }

    if (xQueueSend(g_q_snapshot, snap, 0) != pdPASS)
    {
        ipc_snapshot_t drop;

        (void)xQueueReceive(g_q_snapshot, &drop, 0);
        (void)xQueueSend(g_q_snapshot, snap, 0);
    }
}


/* 推命令：满了返回 pdFAIL，由调用方记日志 —— 命令绝不能静默丢弃 */
BaseType_t ipc_push_command(const ipc_cmd_t *cmd)
{
    if ((cmd == NULL) || (g_q_command == NULL))
    {
        return pdFAIL;
    }
    return xQueueSend(g_q_command, cmd, 0);
}


/* 推事件：满了丢最旧的。事件是告警，丢旧的比丢新的损失小 */
BaseType_t ipc_push_event(const ipc_event_t *evt)
{
    if ((evt == NULL) || (g_q_event == NULL))
    {
        return pdFAIL;
    }

    if (xQueueSend(g_q_event, evt, 0) != pdPASS)
    {
        ipc_event_t drop;

        (void)xQueueReceive(g_q_event, &drop, 0);
        return xQueueSend(g_q_event, evt, 0);
    }
    return pdPASS;
}
