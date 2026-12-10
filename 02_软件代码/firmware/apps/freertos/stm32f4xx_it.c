/*==============================================================================
 * stm32f4xx_it.c  （FreeRTOS 版）
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 只保留【异常处理函数】，死机时把关键寄存器打出来
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/freertos/ · 二阶段
 * 作用：只保留【异常处理函数】，死机时把关键寄存器打出来
 *
 * 【和裸机版的区别】
 *   裸机版的 stm32f4xx_it.c 定义了 SysTick_Handler（调 sched_tick_isr）。
 *   RTOS 版【绝对不能】再定义 SysTick_Handler ——
 *   它已被 FreeRTOSConfig.h 里的 xPortSysTickHandler 映射接管，
 *   再定义一次就是重复符号，链接直接失败。
 *   SVC_Handler / PendSV_Handler 同理，也交给 port.c。
 *
 * 【USART 中断在哪】
 *   USART1/2/3 的 IRQHandler 定义在 bsp_uart.c 里（驱动自己管自己的中断）。
 *   EXTI / TIM 本项目没用到，留启动文件的弱定义即可。
 *==============================================================================*/

#include "stm32f4xx.h"
#include <stdio.h>


typedef struct
{
    uint32_t r0;
    uint32_t r1;
    uint32_t r2;
    uint32_t r3;
    uint32_t r12;
    uint32_t lr;
    uint32_t pc;
    uint32_t psr;
} exception_frame_t;


/*----------------------------------------------------------------------------
 * 函数名 : fault_report
 * 功能   : 打印异常现场的关键寄存器
 * 参数   : name 异常名；f 入栈帧指针
 * 返回   : 无
 * 说明   : 按 Cortex-M 自动入栈顺序 R0 R1 R2 R3 R12 LR PC xPSR 输出，便于定位死机点
 *----------------------------------------------------------------------------*/
static void fault_report(const char *name, const exception_frame_t *f)
{
    printf("\r\n[FATAL] %s\r\n", (name != 0) ? name : "?");

    if (f != 0)
    {
        /* Cortex-M 异常自动入栈顺序：R0 R1 R2 R3 R12 LR PC xPSR */
        printf("  R0 =0x%08lX  R1 =0x%08lX  R2 =0x%08lX  R3 =0x%08lX\r\n",
               (unsigned long)f->r0, (unsigned long)f->r1,
               (unsigned long)f->r2, (unsigned long)f->r3);
        printf("  R12=0x%08lX  LR =0x%08lX  PC =0x%08lX  PSR=0x%08lX\r\n",
               (unsigned long)f->r12, (unsigned long)f->lr,
               (unsigned long)f->pc, (unsigned long)f->psr);
    }
    printf("  CFSR=0x%08lX  HFSR=0x%08lX  MMFAR=0x%08lX  BFAR=0x%08lX\r\n",
           (unsigned long)SCB->CFSR, (unsigned long)SCB->HFSR,
           (unsigned long)SCB->MMFAR, (unsigned long)SCB->BFAR);
    printf("  停在异常处理里，按复位重启\r\n");
}


/*----------------------------------------------------------------------------
 * 函数名 : NMI_Handler
 * 功能   : 不可屏蔽中断入口
 * 参数   : 无
 * 返回   : 无
 * 说明   : 转 fault_report 打印现场
 *----------------------------------------------------------------------------*/
void NMI_Handler(void)
{
    fault_report("NMI", 0);
    for (;;) { }
}


/*----------------------------------------------------------------------------
 * 函数名 : HardFault_Handler
 * 功能   : 硬件错误异常入口
 * 参数   : 无
 * 返回   : 无
 * 说明   : 转 fault_report 打印现场后死循环
 *----------------------------------------------------------------------------*/
void HardFault_Handler(void)
{
    /* 【关于 MSP / PSP】
     *   如果异常发生在 main 的上下文（还没启动调度器），栈帧在 MSP 上；
     *   如果发生在某个任务里，栈帧在 PSP 上。
     *   要区分两者必须在汇编里读 EXC_RETURN(LR) 的 bit2 ——
     *   而 armcc 的 __asm{ } 里读 LR 牵扯到寄存器分配，容易出岔子。
     *
     * 这里统一按 MSP 取栈帧：定位问题主要靠下面这几个寄存器，
     *   即使栈帧取错，CFSR/HFSR/MMFAR/BFAR 依然是准的：
     *     CFSR  具体是哪类错误（位域）
     *     HFSR  HardFault 的根因（FORCED 位说明是被升级上来的）
     *     MMFAR/BFAR  出错的地址
     *
     * ★ 要精确区分 MSP/PSP，可以另写一个 __asm void 的跳板函数
     *   （读出 LR 判断 bit2 后 B 到 C 处理函数），本项目暂不需要。
     */
    fault_report("HardFault", (const exception_frame_t *)__get_MSP());
    for (;;) { }
}


/*----------------------------------------------------------------------------
 * 函数名 : MemManage_Handler
 * 功能   : 存储器管理异常入口
 * 参数   : 无
 * 返回   : 无
 * 说明   : 转 fault_report 打印现场
 *----------------------------------------------------------------------------*/
void MemManage_Handler(void)
{
    fault_report("MemManage（越界/保护）", (const exception_frame_t *)__get_MSP());
    for (;;) { }
}


/*----------------------------------------------------------------------------
 * 函数名 : BusFault_Handler
 * 功能   : 总线错误异常入口
 * 参数   : 无
 * 返回   : 无
 * 说明   : 转 fault_report 打印现场
 *----------------------------------------------------------------------------*/
void BusFault_Handler(void)
{
    fault_report("BusFault（总线错误）", (const exception_frame_t *)__get_MSP());
    for (;;) { }
}


/*----------------------------------------------------------------------------
 * 函数名 : UsageFault_Handler
 * 功能   : 用法错误异常入口
 * 参数   : 无
 * 返回   : 无
 * 说明   : 转 fault_report 打印现场
 *----------------------------------------------------------------------------*/
void UsageFault_Handler(void)
{
    fault_report("UsageFault（非法指令/未对齐）",
        (const exception_frame_t *)__get_MSP());
    for (;;) { }
}


/*----------------------------------------------------------------------------
 * 函数名 : DebugMon_Handler
 * 功能   : 调试监控异常入口
 * 参数   : 无
 * 返回   : 无
 *----------------------------------------------------------------------------*/
void DebugMon_Handler(void)
{
    for (;;) { }
}
