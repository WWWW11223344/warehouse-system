/*==============================================================================
 * main.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 初始化 -> 建 IPC -> 建任务 -> 启动调度器
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/freertos/ · 二阶段
 * 作用：初始化 -> 建 IPC -> 建任务 -> 启动调度器
 *
 * 【初始化顺序不能乱】（和裸机版一致，只是最后换成了 vTaskStartScheduler）
 *   时钟 -> 安全IO -> 调试串口 -> 延时 -> 业务串口/RS485 -> I2C -> PWM
 *   -> 寄存器镜像 -> 看门狗 -> 应用层初始化 -> IPC -> 任务 -> 调度器
 *
 * 【★ NVIC 优先级分组必须是 Group_4】
 *   裸机版用 Group_2（2 bit 抢占 + 2 bit 子优先级，只有 0~3 可用）。
 *   FreeRTOS 要求【全部 4 位都当抢占优先级】用，也就是 Group_4（0~15）。
 *   否则 configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY = 5 根本无法表达，
 *   临界区屏蔽会失效 -> 随机死机。
 *
 * 【★ 应用层初始化放在建任务之前，不要在任务里 init】
 *   如果在任务里 init，task_health 的 health_init() 可能把别的任务
 *   刚报的心跳清零；watchdog 也可能在 init 前就被别的任务用到。
 *   全部在 main 里 init 完，任务只跑 step，没有竞态。
 *==============================================================================*/

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

#include "FreeRTOS.h"
#include "task.h"

#include "ipc.h"
#include "tasks.h"

#include "bsp_clock.h"
#include "bsp_gpio.h"
#include "bsp_uart.h"
#include "bsp_rs485.h"
#include "bsp_i2c.h"
#include "bsp_pwm.h"
#include "mcu_tick.h"
#include "watchdog.h"

#include "stm32f4xx.h"

#include "reg_map.h"
#include "sensor_manager.h"
#include "actuator_manager.h"
#include "app_control.h"
#include "health.h"
#include "status_led.h"


/* 看门狗超时（毫秒）。健康任务 500ms 一轮，2 秒留足余量 */
#define WDG_TIMEOUT_MS      2000U


int main(void)
{
    uint32_t cause;

    /*--------------------------------------------------------------------------
     * 0 NVIC 优先级分组（★ 必须最先，且必须是 Group_4）
     *------------------------------------------------------------------------*/
    NVIC_PriorityGroupConfig(NVIC_PriorityGroup_4);

    /*--------------------------------------------------------------------------
     * 1 时钟（必须最先）
     *------------------------------------------------------------------------*/
    (void)bsp_clock_init();

    /*--------------------------------------------------------------------------
     * 2 安全初始化：风扇关断、蜂鸣器静音、RS485 置接收
     *------------------------------------------------------------------------*/
    (void)bsp_gpio_init();

    /*--------------------------------------------------------------------------
     * 3 调试串口（之后 printf 才有输出）
     *------------------------------------------------------------------------*/
    (void)bsp_uart_init();

    printf("\r\n\r\n========================================\r\n");
    printf(" 仓储监控 STM32F407 从站（FreeRTOS 版）OTA固件测试\r\n");
    printf(" SYSCLK = %lu Hz\r\n", (unsigned long)SystemCoreClock);

    cause = bsp_clock_get_reset_cause();
    if ((cause & BSP_RESET_IWDG) != 0U)
    {
        printf(" 警告：上次是【看门狗复位】，说明程序跑飞过\r\n");
    }
    printf("========================================\r\n");

    /*--------------------------------------------------------------------------
     * 4 延时（DWT）+ 业务串口
     *------------------------------------------------------------------------*/
    (void)Delay_Init();
    (void)bsp_rs485_init(9600U);

    /*--------------------------------------------------------------------------
     * 5 I2C（BH1750）+ PWM（风扇）
     *------------------------------------------------------------------------*/
    (void)bsp_i2c_init();
    (void)bsp_pwm_init();

    /*--------------------------------------------------------------------------
     * 6 寄存器镜像 + 状态灯
     *------------------------------------------------------------------------*/
    reg_map_init();
    (void)status_led_init();

    /*--------------------------------------------------------------------------
     * 7 看门狗：只初始化并启动，真正喂狗在 task_health -> health_step 里
     *------------------------------------------------------------------------*/
    (void)watchdog_init(WDG_TIMEOUT_MS);

    /*--------------------------------------------------------------------------
     * 8 应用层初始化（★ 必须在建任务之前）
     *------------------------------------------------------------------------*/
    sensor_manager_init();
    actuator_manager_init();
    app_control_init();
    health_init();

    /* 四个模块都必须报心跳，否则不喂狗（多任务下这是最可靠的存活检测） */
    health_set_required(HEALTH_REQUIRE_ALL);

    /* 先喂一次，避免从 init 到第一次 health_step 之间被复位 */
    (void)watchdog_feed_now();

    /*--------------------------------------------------------------------------
     * 9 建 IPC（必须比建任务早，任务一起来就要用队列）
     *------------------------------------------------------------------------*/
    if (ipc_init() != pdPASS)
    {
        printf("[FATAL] IPC 创建失败：堆不够，加大 configTOTAL_HEAP_SIZE\r\n");
        for (;;) { }
    }

    /*--------------------------------------------------------------------------
     * 10 建任务
     *------------------------------------------------------------------------*/
    if (tasks_create_all() != pdPASS)
    {
        printf("[FATAL] 任务创建失败：堆不够，加大 configTOTAL_HEAP_SIZE\r\n");
        for (;;) { }
    }

    printf(" 5 个任务已创建（modbus/control/sensor/health/report），堆剩余 %lu 字节\r\n",
           (unsigned long)xPortGetFreeHeapSize());
    printf(" 启动调度器……\r\n\r\n");

    /*--------------------------------------------------------------------------
     * 11 启动调度器 —— 这一句之后 main 永远不会返回
     *------------------------------------------------------------------------*/
    vTaskStartScheduler();

    /* 走不到这里。走到说明堆连空闲任务都建不起来 */
    printf("[FATAL] 调度器启动失败（configTOTAL_HEAP_SIZE 太小）\r\n");
    for (;;) { }
}


/*==============================================================================
 * 断言失败钩子（FreeRTOSConfig.h 的 configASSERT 会调它）
 *==============================================================================*/
void vAssertCalled(const char *file, unsigned long line)
{
    printf("\r\n[ASSERT] %s:%lu\r\n", (file != NULL) ? file : "?", line);

    taskDISABLE_INTERRUPTS();
    for (;;) { }
}
