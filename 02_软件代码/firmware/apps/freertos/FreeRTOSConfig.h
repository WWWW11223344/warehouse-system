/*==============================================================================
 * FreeRTOSConfig.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : FreeRTOS 内核配置（针对 STM32F407ZGT6 @168MHz 定制）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/freertos/ · 二阶段（FreeRTOS 任务化）
 * 作用：FreeRTOS 内核配置（针对 STM32F407ZGT6 @168MHz 定制）
 *
 * 【为什么这份 config 放在应用层，而不是 third_party/FreeRTOS/include/】
 *   内核自带一份通用的，但那是别人的板子。本项目必须自己定：
 *   堆大小、优先级级数、tick 频率、assert 行为、任务名长度……
 *   放在应用层的好处是【升级内核时不会被覆盖】。
 *   ★ 所以拷内核时特意没拷它自带的 FreeRTOSConfig.h。
 *==============================================================================*/

#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

/*------------------------------------------------------------------------------
 * 中断向量映射（★ 这条最容易漏）
 *
 * 启动文件 startup_stm32f40_41xxx.s 里有【弱定义】的 SVC_Handler /
 * PendSV_Handler / SysTick_Handler（默认是 B . 死循环）。
 * port.c 里真正的实现叫 vPortSVCHandler / xPortPendSVHandler /
 * xPortSysTickHandler。用下面 3 个宏把它们对上，
 * 就不用再写一层跳转函数，也不会和别的 stm32f4xx_it.c 冲突。
 *------------------------------------------------------------------------------*/
#define vPortSVCHandler                    SVC_Handler
#define xPortPendSVHandler                 PendSV_Handler
#define xPortSysTickHandler                SysTick_Handler

/*------------------------------------------------------------------------------
 * 调度与内核
 *------------------------------------------------------------------------------*/
#define configUSE_PREEMPTION                    1   /* 抢占式调度 */
#define configUSE_TIME_SLICING                  1   /* 同优先级轮转 */
#define configUSE_PORT_OPTIMISED_TASK_SELECTION 1   /* 用 CLZ 指令选下一个任务（快） */
#define configUSE_TICKLESS_IDLE                 0   /* 不省电，本项目常供电 */
#define configCPU_CLOCK_HZ                      ( SystemCoreClock )
#define configTICK_RATE_HZ                      ( ( TickType_t ) 1000 )  /* 1ms 一个 tick */
#define configMAX_PRIORITIES                    ( 7 )   /* 0..6，够用且省 RAM */
#define configMINIMAL_STACK_SIZE                ( ( uint16_t ) 256 )  /* 空闲任务 1KB */
#define configMAX_TASK_NAME_LEN                 ( 12 )
#define configUSE_16_BIT_TICKS                  0
#define configIDLE_SHOULD_YIELD                 0
#define configUSE_TASK_NOTIFICATIONS            1
#define configTASK_NOTIFICATION_ARRAY_ENTRIES   1
#define configUSE_MUTEXES                       1
#define configUSE_RECURSIVE_MUTEXES             1
#define configUSE_COUNTING_SEMAPHORES           1
#define configUSE_QUEUE_SETS                    0
#define configQUEUE_REGISTRY_SIZE               8
#define configUSE_NEWLIB_REENTRANT              0
#define configENABLE_BACKWARD_COMPATIBILITY     1
#define configNUM_THREAD_LOCAL_STORAGE_POINTERS 0

/*------------------------------------------------------------------------------
 * 内存：用 heap_4（带碎片合并） + 40KB 堆
 *
 * RAM 一共 128KB。裸机版只用了 3.5KB，所以留给堆的余量很足。
 * 4 个任务栈 6KB + 队列 + 空闲/定时器任务 2KB ≈ 9KB，40KB 有 4 倍冗余。
 * 跑通后可以用 xPortGetFreeHeapSize() 看实际剩余，再收紧。
 *------------------------------------------------------------------------------*/
#define configSUPPORT_STATIC_ALLOCATION         0
#define configSUPPORT_DYNAMIC_ALLOCATION        1
#define configTOTAL_HEAP_SIZE                   ( ( size_t ) ( 40 * 1024 ) )
#define configAPPLICATION_ALLOCATED_HEAP        0

/*------------------------------------------------------------------------------
 * 钩子：栈溢出和堆失败【必须开】
 *   栈溢出是 RTOS 头号杀手，症状是"随机死机、变量被莫名改写"，
 *   不开检查几乎无法定位。方法 2 会检查栈末尾的魔术字。
 *   实现见 freertos_hooks.c。
 *------------------------------------------------------------------------------*/
#define configCHECK_FOR_STACK_OVERFLOW          2
#define configUSE_MALLOC_FAILED_HOOK            1
#define configUSE_IDLE_HOOK                     0
#define configUSE_TICK_HOOK                     0
#define configUSE_DAEMON_TASK_STARTUP_HOOK      0

/*------------------------------------------------------------------------------
 * 软件定时器：健康任务之外的小周期动作可以用它（不占独立栈）
 *------------------------------------------------------------------------------*/
#define configUSE_TIMERS                        1
#define configTIMER_TASK_PRIORITY               ( configMAX_PRIORITIES - 1 )
#define configTIMER_QUEUE_LENGTH                10
#define configTIMER_TASK_STACK_DEPTH            ( configMINIMAL_STACK_SIZE )

/*------------------------------------------------------------------------------
 * 统计/可视化：关掉，省 RAM
 *------------------------------------------------------------------------------*/
#define configGENERATE_RUN_TIME_STATS           0
#define configUSE_TRACE_FACILITY                0
#define configUSE_STATS_FORMATTING_FUNCTIONS    0

/*------------------------------------------------------------------------------
 * 中断优先级（★ 和 NVIC_PriorityGroup_4 配套，4 bit 抢占）
 *
 * STM32F4 有 4 位优先级（0~15，数值越小越紧急）。
 * FreeRTOS 的规定：
 *   凡是会调用 xxxFromISR() 的中断，优先级数值必须 >= 5（也就是 5~15）。
 *   数值 0~4 的中断【优先级高于内核临界区】，在里面调 FreeRTOS API 会破坏内核数据。
 *
 * 本项目实际情况：
 *   bsp_uart 的 USART1/2/3 中断优先级 = 1，但它们【只往环形缓冲写字节】，
 *   不调用任何 FreeRTOS API → 安全。
 *   ★ 如果以后想在串口 ISR 里用 vTaskNotifyGiveFromISR 唤醒任务，
 *     必须把 BSP_UART_IRQ_PRIORITY 改成 >= 5，否则会随机死机。
 *------------------------------------------------------------------------------*/
#define configPRIO_BITS                             4
#define configLIBRARY_LOWEST_INTERRUPT_PRIORITY     15
#define configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY 5

#define configKERNEL_INTERRUPT_PRIORITY \
    ( configLIBRARY_LOWEST_INTERRUPT_PRIORITY << ( 8 - configPRIO_BITS ) )
#define configMAX_SYSCALL_INTERRUPT_PRIORITY \
    ( configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY << ( 8 - configPRIO_BITS ) )

/*------------------------------------------------------------------------------
 * 断言：失败时打印文件行号再停机（实现见 main.c 的 vAssertCalled）
 *------------------------------------------------------------------------------*/
void vAssertCalled(const char *file, unsigned long line);
#define configASSERT( x ) \
    do { \
        if( ( x ) == 0 ) \
        { \
            vAssertCalled( __FILE__, __LINE__ ); \
        } \
    } while( 0 )

/*------------------------------------------------------------------------------
 * 按需打开的内核 API（不开就不会被编译进来，省 Flash）
 *------------------------------------------------------------------------------*/
#define INCLUDE_vTaskPrioritySet                1
#define INCLUDE_uxTaskPriorityGet               1
#define INCLUDE_vTaskDelete                     1
#define INCLUDE_vTaskSuspend                    1
#define INCLUDE_xTaskResumeFromISR              1
#define INCLUDE_vTaskDelayUntil                 1
#define INCLUDE_vTaskDelay                      1
#define INCLUDE_xTaskGetSchedulerState          1
#define INCLUDE_xTaskGetCurrentTaskHandle       1
#define INCLUDE_uxTaskGetStackHighWaterMark     1
#define INCLUDE_xTaskGetIdleTaskHandle          1
#define INCLUDE_eTaskGetState                   1
#define INCLUDE_xTimerPendFunctionCall          1
#define INCLUDE_pcTaskGetTaskName               1

/* 时钟频率：用 extern 声明，避免依赖 stm32f4xx.h 的包含顺序 */
extern uint32_t SystemCoreClock;

#endif /* FREERTOS_CONFIG_H */
