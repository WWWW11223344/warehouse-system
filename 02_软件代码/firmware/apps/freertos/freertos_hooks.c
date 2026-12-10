/*==============================================================================
 * freertos_hooks.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 内核钩子：栈溢出、堆分配失败
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/freertos/ · 二阶段
 * 作用：内核钩子：栈溢出、堆分配失败
 *
 * 【前置配置】（已在 FreeRTOSConfig.h 里打开）
 *     #define configCHECK_FOR_STACK_OVERFLOW   2
 *     #define configUSE_MALLOC_FAILED_HOOK     1
 *
 * 【为什么必须开栈溢出检查】
 *   栈溢出是 RTOS 头号杀手，症状是"随机死机、别的任务的变量被莫名改写"。
 *   方法 2 会在创建任务时把栈末尾填魔术字，切换时检查还在不在。
 *   不开这个检查，几乎无法定位这类问题。
 *
 * 【为什么钩子里不要试图恢复】
 *   栈已经写坏了，继续跑只会把内存搞得更乱。
 *   正确做法：把任务名打出来 + 快闪灯，等人按复位 ——
 *   至少你知道是哪个任务的栈给小了。
 *==============================================================================*/

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

#include "FreeRTOS.h"
#include "task.h"

#include "bsp_gpio.h"

/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名，不许直接写裸数字）
 *============================================================================*/
#define HOOK_BLINK_LOOPS_STACK   2000000U    /* 栈溢出后闪灯节奏（空转次数） */
#define HOOK_BLINK_LOOPS_HEAP    4000000U    /* 堆失败后闪灯节奏，比栈溢出更慢 */


/* 栈溢出被捕获：打印任务名 + 快闪运行灯（一眼看出是哪种故障） */
void vApplicationStackOverflowHook(TaskHandle_t xTask, char * pcTaskName)
{
    (void)xTask;

    printf("\r\n[FATAL] 栈溢出！任务名 = %s\r\n",
           (pcTaskName != NULL) ? pcTaskName : "?");
    printf("        把 tasks.h 里对应的 STACK_xxx 加大，然后重新编译\r\n");

    for (;;)
    {
        bsp_led_toggle();
        for (volatile uint32_t i = 0U; i < HOOK_BLINK_LOOPS_STACK; i++)
        {
            __NOP();
        }
    }
}


/* 堆分配失败：几乎总是 configTOTAL_HEAP_SIZE 给小了 */
void vApplicationMallocFailedHook(void)
{
    printf("\r\n[FATAL] 堆分配失败！configTOTAL_HEAP_SIZE 需要加大\r\n");
    printf("        当前配置 = 40KB，可考虑 48KB 或 56KB\r\n");

    for (;;)
    {
        bsp_led_toggle();
        for (volatile uint32_t i = 0U; i < HOOK_BLINK_LOOPS_HEAP; i++)
        {
            __NOP();
        }
    }
}
