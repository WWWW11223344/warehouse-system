/*==============================================================================
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 四个任务的实现
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * tasks.c
 *
 * 所属：firmware/apps/freertos/ · 二阶段
 * 作用：四个任务的实现
 *
 * 【核心思想：任务体只做"触发 + 转发"，不做业务】
 *   业务逻辑全在 firmware/src/app/ 里，裸机版和 RTOS 版共用同一份。
 *   这就是为什么迁移风险最小 —— 业务代码一行不改。
 *
 * 【和裸机版的四个对应关系】
 *   裸机 sched_add(SCHED_10MS,  task_modbus)   -> vTaskDelayUntil(10ms)
 *   裸机 sched_add(SCHED_100MS, task_control)  -> 队列唤醒 + 100ms 兜底
 *   裸机 sched_add(SCHED_200MS, task_sensor)   -> vTaskDelayUntil(200ms)
 *   裸机 sched_add(SCHED_500MS, task_health)   -> vTaskDelayUntil(500ms)
 *
 * 【为什么用 vTaskDelayUntil 而不是 vTaskDelay】
 *   vTaskDelay(10) 是"从现在起再等 10ms"，函数执行耗时会让周期越拖越长（累积漂移）。
 *   vTaskDelayUntil 是"到绝对时刻就唤醒"，周期严格恒定，不累积漂移。
 *   对 Modbus 这种有时序要求的任务必须用它。
 *==============================================================================*/

#include <stdio.h>

#include "tasks.h"
#include "ipc.h"

#include "sensor_manager.h"
#include "actuator_manager.h"
#include "app_control.h"
#include "health.h"
#include "reg_map.h"
#include "status_led.h"

#include "modbus_slave.h"
#include "ota_client.h"
#include "bsp_rs485.h"
#include "bsp_uart.h"
#include "watchdog.h"

#include "frame_parser.h"
#include "modbus.h"

/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名，不许直接写裸数字）
 *============================================================================*/
#define APP_MS_PER_SEC           1000U       /* 每秒毫秒数，tick 换算用 */
#define APP_MODBUS_CHUNK_MAX     64U         /* 一次处理的最大字节数 */
#define APP_RS485_TX_TIMEOUT_MS  100U        /* RS485 单帧发送超时 */
#define APP_OTA_RESET_DELAY_MS   50U         /* 响应发出后再等这么久才复位 */
#define APP_FRAME_IDLE_MS        100U        /* 帧间空隙超过此值就判本帧结束 */


/* tick 转毫秒。configTICK_RATE_HZ = 1000 时 1 tick = 1ms，
 * 包成函数是为了以后改 tick 频率时不用满世界找。 */
static uint32_t now_ms_from_ticks(TickType_t t)
{
    return (uint32_t)(((uint64_t)t * APP_MS_PER_SEC)
        / (uint64_t)configTICK_RATE_HZ);
}


/* 任务句柄：建任务时存下来，report 任务用它查栈水位 */
static TaskHandle_t s_h_modbus  = NULL;
static TaskHandle_t s_h_control = NULL;
static TaskHandle_t s_h_sensor  = NULL;
static TaskHandle_t s_h_health  = NULL;


/* 查某个任务的栈水位（返回：栈还剩下几个字，1 字 = 4 字节）
 * ★ 这个数是"历史最低剩余"，越小越危险。
 *   低于 一个经验值（比如 64 字）就该把 STACK_xxx 加大。 */
static uint32_t stack_free_words(TaskHandle_t h)
{
    if (h == NULL)
    {
        return 0U;
    }
    return (uint32_t)uxTaskGetStackHighWaterMark(h);
}


/*==============================================================================
 * 任务 1：Modbus 从站（优先级 4，最高）
 *
 * 【为什么最高】
 *   主站有超时（通常 500ms）。从站响应太慢会让主站判离线并重试，
 *   重试又加剧总线拥堵，形成恶性循环。所以通信任务必须优先。
 *
 * 【为什么只有这个任务碰 RS485】
 *   半双工总线，两个任务同时发就撞车。收发全部集中在这里。
 *
 * 每个周期做三件事：
 *   1 串口收到的字节 -> 分帧器
 *   2 切出完整帧 -> 从站状态机 -> 通过 RS485 回出去
 *   3 100ms 没有新字节就清掉构不成帧的残留
 *==============================================================================*/
void task_modbus(void *arg)
{
    (void)arg;

    frame_parser_t parser;
    uint8_t        rx_frame[MODBUS_MAX_ADU_LENGTH];
    uint8_t        tx_frame[MODBUS_MAX_ADU_LENGTH];
    uint8_t        chunk[APP_MODBUS_CHUNK_MAX];
    size_t         tx_len  = 0U;
    uint32_t       idle_ms = 0U;
    TickType_t     last_wake;

    (void)frame_parser_init(&parser);
    last_wake = xTaskGetTickCount();

    for (;;)
    {
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(PERIOD_MODBUS_MS));

        /* ---- 1 串口字节 -> 分帧器 ---- */
        for (;;)
        {
            uint32_t nbytes = bsp_rs485_recv(chunk, (uint32_t)sizeof(chunk));

            if (nbytes == 0U)
            {
                break;
            }
            (void)frame_parser_feed(&parser, chunk, (size_t)nbytes);
            idle_ms = 0U;
        }

        /* ---- 2 切帧 -> 从站状态机 -> 发送 ---- */
        for (;;)
        {
            size_t         flen = 0U;
            slave_action_t act;

            if (frame_parser_next(&parser, rx_frame, sizeof(rx_frame),
                &flen) != FP_OK)
            {
                break;
            }


            /* ------------------------------------------------------------
             * ★ 必须加锁：从站状态机内部会【读写 reg_map】
             *   （主站用 0x06/0x10 写寄存器，0x03 读寄存器），
             *   而 task_sensor / task_control 也在碰同一个寄存器数组。
             *   这里是裸机版迁移时最容易漏的一处 ——
             *   漏了的表现是"偶发读到半更新的寄存器值"，极难复现。
             *
             * ★ 锁只包住状态机本身，【不包】后面的串口发送：
             *   bsp_rs485_send 可能等到 TC 超时（最长 100ms），
             *   把锁占那么久会把采集和控制任务一起拖住。
             * ------------------------------------------------------------ */
            REGMAP_LOCK();
            act = modbus_slave_handle(rx_frame, flen,
                                      tx_frame, sizeof(tx_frame), &tx_len);
            REGMAP_UNLOCK();

            if ((act == RESPOND) && (tx_len > 0U))
            {
                (void)bsp_rs485_send(tx_frame, (uint32_t)tx_len,
                    APP_RS485_TX_TIMEOUT_MS);

                /*--------------------------------------------------------------
                 * ★ OTA 0x43 成功后：响应【已经发出去了】，现在才允许复位。
                 *
                 *   顺序不能反：如果在 ota_client_end() 里直接复位，
                 *   主站收不到"升级已受理"的应答，只会认为超时并重传，
                 *   于是每次都显示失败、实际每次都成功 —— 极难查。
                 *
                 *   停 50ms 是给主站收完这一帧的时间（9600 下 8 字节约 8.3ms，
                 *   留 6 倍余量；同时保证 485 方向已经切回接收）。
                 *------------------------------------------------------------*/
                if (ota_client_take_reset() != 0)
                {
                    printf("[ota] 升级已受理（B 区校验通过），复位进 Bootloader 搬运\r\n");
                    vTaskDelay(pdMS_TO_TICKS(APP_OTA_RESET_DELAY_MS));
                    NVIC_SystemReset();
                }
            }
            tx_len = 0U;
        }


        /* ---- 3 帧间空隙清理 ---- */
        idle_ms += PERIOD_MODBUS_MS;
        if (idle_ms >= APP_FRAME_IDLE_MS)
        {
            (void)frame_parser_timeout(&parser);
            idle_ms = 0U;
        }

        health_report(HEALTH_MOD_COMMS, now_ms_from_ticks(xTaskGetTickCount()));
    }
}


/*==============================================================================
 * 任务 2：控制（优先级 3）
 *
 * 被快照队列唤醒；最多等 PERIOD_CONTROL_MS 兜底（保证状态机不"饿死"）。
 *   1 取主站写下来的命令（reg_map_take_*）
 *   2 跑本地规则 app_control_step
 *   3 跑执行器状态机 actuator_manager_step
 *   4 刷状态灯
 *
 * 【为什么命令用 REGMAP_LOCK 而不是队列】
 *   命令本来就写在 Modbus 寄存器里（主站用 0x06 写），
 *   用 take_ 语义"取走并清零"就够了，不必再抄一份到队列。
 *   g_q_command 留给"非寄存器来源"的命令（比如将来云端 MQTT 直接下发）。
 *==============================================================================*/
void task_control(void *arg)
{
    (void)arg;

    ipc_snapshot_t snap;

    for (;;)
    {
        uint32_t now;
        uint8_t  cmd   = 0U;
        int      has;

        /* 等新快照；超时也继续跑一次，防止采集任务挂了控制就停摆 */
        /* 队列超时本身就提供 100ms 的兜底节拍，
         * 所以这里【不需要】再套 vTaskDelayUntil —— 套了反而周期错乱。 */
        (void)xQueueReceive(g_q_snapshot, &snap,
                            pdMS_TO_TICKS(PERIOD_CONTROL_MS));
        (void)snap;      /* 数据已由 app_control 内部读快照，这里只用作唤醒 */

        now = now_ms_from_ticks(xTaskGetTickCount());

        REGMAP_LOCK();

        /* ---- 1 主站命令 ---- */
        has = reg_map_take_fan_cmd(&cmd);
        if (has != 0)
        {
            actuator_manager_request_fan(ACT_SRC_CLOUD, cmd);
        }

        has = reg_map_take_buzzer_cmd(&cmd);
        if (has != 0)
        {
            /* 屏幕"报警开 / 报警关"：红灯 + 蜂鸣器 一起动作 */
            actuator_manager_request_alarm_out(ACT_SRC_CLOUD, cmd);
        }

        /* 【2026-12-11 删掉这段"人工复位"】
         * reg_map_take_alarm_reset() 是【读即清】的，这里先 take 一次，
         * 下面就轮到 app_control_step() 里再 take —— 永远拿到 0，
         * exit_alarm() 于是从来没执行过：红灯不灭、ALARM 位卡住、
         * 蜂鸣器还会被下面的重新加锁逻辑点回去。
         * 告警生命周期统一交给 app_control，这里不再重复处理。 */

        /* ---- 2 本地规则 ---- */
        app_control_step(now);

        /* enter_alarm() 内部已做过加锁 + 开蜂鸣 + 点红灯，
         * 这里原来又补一遍，会在"恢复原状"后把锁和蜂鸣器重新点回去。
         * 2026-12-11 删除。 */

        /* ---- 3 执行器 ---- */
        actuator_manager_step(now);

        /* ---- 4 状态灯：改由 actuator_manager 统一驱动 ----
         * status_led_poll 会翻 RUN 灯心跳，并在 blink_code=0 时熄灭故障灯，
         * 与在场绿灯 / 告警红灯抢同一个引脚，故此处不再调用。 */

        REGMAP_UNLOCK();

        /* 心跳放在锁外：health_report 不需要保护，放锁里会白占临界区 */
        health_report(HEALTH_MOD_CONTROL, now);
        health_report(HEALTH_MOD_ACTUATOR, now);
    }
}


/*==============================================================================
 * 任务 3：采集（优先级 2）
 *
 *   1 sensor_manager_step 采集（BH1750 / LD2410C / 缓存的温湿度烟雾）
 *   2 取快照
 *   3 投给控制任务（队列满则丢最旧的 —— 控制只关心最新状态）
 *==============================================================================*/
void task_sensor(void *arg)
{
    (void)arg;

    sensor_manager_snapshot_t snap;
    ipc_snapshot_t            msg;
    TickType_t                last_wake;

    last_wake = xTaskGetTickCount();

    for (;;)
    {
        uint32_t now;

        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(PERIOD_SENSOR_MS));

        now = now_ms_from_ticks(xTaskGetTickCount());

        REGMAP_LOCK();
        sensor_manager_step(now);
        (void)sensor_manager_get_snapshot(&snap);
        REGMAP_UNLOCK();

        msg.now_ms         = now;
        msg.light          = snap.light;
        msg.presence       = snap.presence;
        msg.temp_x10       = snap.temp_x10;
        msg.humidity       = snap.humidity;
        msg.smoke          = snap.smoke;
        msg.light_valid    = snap.light_valid;
        msg.presence_valid = snap.presence_valid;
        ipc_publish_snapshot(&msg);

        health_report(HEALTH_MOD_SENSOR, now);
    }
}


/*==============================================================================
 * 任务 4：健康汇总 + 喂狗（优先级 1，最低）
 *
 * ★ 这里【只调 health_step】，不要自己再调 watchdog_feed。
 *   health_step 内部已经做了：
 *     所有必需模块的心跳都新鲜 -> watchdog_feed(now_ms)
 *     有模块超时            -> reg_map_set_fault(FAULT_WATCHDOG) 且【不喂狗】
 *   这样任何一个任务卡死，IWDG 都会把系统复位。
 *   如果再自己喂一次，这个保护就形同虚设了。
 *==============================================================================*/
void task_health(void *arg)
{
    (void)arg;

    TickType_t last_wake;

    last_wake = xTaskGetTickCount();

    for (;;)
    {
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(PERIOD_HEALTH_MS));

        REGMAP_LOCK();
        health_step(now_ms_from_ticks(xTaskGetTickCount()));
        REGMAP_UNLOCK();
    }
}


/*==============================================================================
 * 任务 5：状态报告（优先级 1）
 *
 * 每 PERIOD_REPORT_MS 打一次，回答三个问题：
 *   1. 调度器还在跑吗？          -> 看时间戳是否连续递增
 *   2. 四个任务都在动吗？        -> 看 modbus 计数器 + 采集值
 *   3. 栈够不够 / 堆还剩多少？   -> 看栈水位和 xPortGetFreeHeapSize
 *
 * 【为什么专门加这个任务】
 *   启动调度器之后 main 就再也不返回了，任务内部又不打印，
 *   一旦"什么都没输出"你根本分不清是"调度器没跑"还是"任务都正常只是不说话"。
 *   这个任务就是 RTOS 版的"心跳灯"（文字版）。
 *==============================================================================*/
void task_report(void *arg)
{
    TickType_t last_wake;

    (void)arg;
    last_wake = xTaskGetTickCount();

    for (;;)
    {
        sensor_manager_snapshot_t snap;
        modbus_slave_stats_t      mst;
        uint32_t                  now;

        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(PERIOD_REPORT_MS));

        now = now_ms_from_ticks(xTaskGetTickCount());

        REGMAP_LOCK();
        (void)sensor_manager_get_snapshot(&snap);
        REGMAP_UNLOCK();

        modbus_slave_get_stats(&mst);

        printf("[%6lu ms] 光照 %5u lx%s | 人体 %u%s | 风扇 %u/%u | 告警 %u\r\n",
               (unsigned long)now,
               snap.light, (snap.light_valid != 0U) ? "" : "(旧)",
               snap.presence, (snap.presence_valid != 0U) ? "" : "(旧)",
               actuator_manager_get_fan_actual(),
               actuator_manager_get_fan_target(),
               app_control_is_alarm());

        printf("           modbus: in=%lu crc=%lu addr=%lu ans=%lu exc=%lu\r\n",
               (unsigned long)mst.frames_in,
               (unsigned long)mst.dropped_crc,
               (unsigned long)mst.dropped_addr,
               (unsigned long)mst.frames_answered,
               (unsigned long)mst.exceptions_sent);

        /* 栈水位单位是"字"。低于 40 字（160 字节）就该加大 STACK_xxx */
        printf("           堆余 %lu B | 栈余(字) mod=%lu ctl=%lu sen=%lu "
               "hlt=%lu rpt=%lu\r\n",
               (unsigned long)xPortGetFreeHeapSize(),
               (unsigned long)stack_free_words(s_h_modbus),
               (unsigned long)stack_free_words(s_h_control),
               (unsigned long)stack_free_words(s_h_sensor),
               (unsigned long)stack_free_words(s_h_health),
               (unsigned long)stack_free_words(xTaskGetCurrentTaskHandle()));
    }
}


/*==============================================================================
 * 创建全部任务
 *==============================================================================*/
BaseType_t tasks_create_all(void)
{
    BaseType_t ret;

    ret = xTaskCreate(task_modbus, "modbus", STACK_MODBUS, NULL,
        PRIO_MODBUS, &s_h_modbus);
    if (ret != pdPASS)
    {
        return pdFAIL;
    }

    ret = xTaskCreate(task_control, "control", STACK_CONTROL, NULL,
        PRIO_CONTROL, &s_h_control);
    if (ret != pdPASS)
    {
        return pdFAIL;
    }

    ret = xTaskCreate(task_sensor, "sensor", STACK_SENSOR, NULL,
        PRIO_SENSOR, &s_h_sensor);
    if (ret != pdPASS)
    {
        return pdFAIL;
    }

    ret = xTaskCreate(task_health, "health", STACK_HEALTH, NULL,
        PRIO_HEALTH, &s_h_health);
    if (ret != pdPASS)
    {
        return pdFAIL;
    }

    ret = xTaskCreate(task_report, "report", STACK_REPORT, NULL,
        PRIO_REPORT, NULL);
    if (ret != pdPASS)
    {
        return pdFAIL;
    }

    return pdPASS;
}
