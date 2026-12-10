/*==============================================================================
 * stm32f4xx_it.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 中断函数声明
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/freertos/ · 二阶段
 * 作用：中断函数声明
 *==============================================================================*/

#ifndef __STM32F4XX_IT_H__
#define __STM32F4XX_IT_H__

#ifdef __cplusplus
extern "C" {
#endif

/* Cortex-M4 内核异常 */
void NMI_Handler(void);
void HardFault_Handler(void);
void MemManage_Handler(void);
void BusFault_Handler(void);
void UsageFault_Handler(void);
void SVC_Handler(void);
void DebugMon_Handler(void);
void PendSV_Handler(void);
void SysTick_Handler(void);

/* 外设中断 */
void EXTI2_IRQHandler(void);
void EXTI3_IRQHandler(void);
void TIM6_DAC_IRQHandler(void);
void TIM8_CC_IRQHandler(void);

#ifdef __cplusplus
}
#endif

#endif /* __STM32F4XX_IT_H__ */
