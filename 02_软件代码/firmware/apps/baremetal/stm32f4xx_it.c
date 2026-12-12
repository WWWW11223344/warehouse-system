/**
  ******************************************************************************
  * @file    Project/STM32F4xx_StdPeriph_Templates/stm32f4xx_it.c
  * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
  * Author   : WXY666
  * Version  : V1.0
  * Date     : 2026-12-10
  * Function : STM32F4xx 异常/外设中断服务函数（ST 标准外设库模板）
  * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
  *
  * @author  MCD Application Team
  * @version V1.4.0
  * @date    04-August-2014
  * @brief   Main Interrupt Service Routines.
  *          This file provides template for all exceptions handler and
  *          peripherals interrupt service routine.
  ******************************************************************************
  * @attention
  *
  * <h2><center>&copy; COPYRIGHT 2014 STMicroelectronics</center></h2>
  *
  * Licensed under MCD-ST Liberty SW License Agreement V2, (the "License");
  * You may not use this file except in compliance with the License.
  * You may obtain a copy of the License at:
  *
  *        http://www.st.com/software_license_agreement_liberty_v2
  *
  * Unless required by applicable law or agreed to in writing, software
  * distributed under the License is distributed on an "AS IS" BASIS,
  * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
  * See the License for the specific language governing permissions and
  * limitations under the License.
  *
  ******************************************************************************
  */

/* Includes ------------------------------------------------------------------*/
#include "stm32f4xx_it.h"
#include "scheduler.h"     /* sched_tick_isr()：1ms 节拍 */


/** @addtogroup Template_Project
  * @{
  */

/* Private typedef -----------------------------------------------------------*/
/* Private define ------------------------------------------------------------*/
/* Private macro -------------------------------------------------------------*/
/* Private variables ---------------------------------------------------------*/
/* Private function prototypes -----------------------------------------------*/
/* Private functions ---------------------------------------------------------*/

/******************************************************************************/
/*            Cortex-M4 Processor Exceptions Handlers                         */
/******************************************************************************/


__IO uint16_t IC1Value = 0U;    /* TIM8 通道 1 捕获值 */
__IO uint16_t IC2Value = 0U;    /* TIM8 通道 2 捕获值 */

__IO float DutyCycle = 0.0f;    /* 脉宽（占空比） */
__IO float Frequency = 0.0f;    /* 频率 */

/*==============================================================================
 * TIM8 捕获中断
 *
 * ★ 原模板是"输入捕获测频率"实验用的。
 *   本工程不用 TIM8；而且它里面算了 DutyCycle/Frequency，
 *   那些全局变量现在已经没用了。
 *   这里保留结构但只清标志，不做运算（避免无意义的工作和潜在的浮点异常）。
 *==============================================================================*/
void TIM8_CC_IRQHandler(void)
{
    if (TIM_GetITStatus(TIM8, TIM_IT_CC1) == SET)
    {
        TIM_ClearITPendingBit(TIM8, TIM_IT_CC1);
        (void)TIM_GetCapture1(TIM8);
        (void)TIM_GetCapture2(TIM8);
    }
}


















/**
  * @brief  定时器6中断服务函数
  * @note
  * @param  void
  * @retval None
  */
/*==============================================================================
 * TIM6 中断
 *
 * ★ 原模板在这里翻转 PF9（运行灯）做定时器实验。
 *   本工程不用 TIM6，但因为 NVIC 中断使能位在复位后是清掉的、
 *   而 TIM6 也没被本工程使能，所以正常情况下不会进来。
 *   保险起见：这里只清标志，不动 LED（避免和 status_led 抢同一个灯）。
 *==============================================================================*/
void TIM6_DAC_IRQHandler(void)
{
    if (TIM_GetITStatus(TIM6, TIM_IT_Update) == SET)
    {
        TIM_ClearITPendingBit(TIM6, TIM_IT_Update);
        /* 本工程不用 TIM6，不动任何外设 */
    }
}






/**
  * @brief  外部中断线路2的中断服务函数
  * @note   按键PE2产生一次中断，则执行一次本函数
  * @param  void
  * @retval None
  */
/*==============================================================================
 * EXTI2 中断
 *
 * ★★ 这里原本有一句 while(1) 死循环（原工程模板是"按键中断实验"用的），
 *    后果：只要 EXTI2 触发一次，程序就永远停在这个中断里，
 *          主程序再也不执行 —— 表现为"下载成功但什么都不输出"。
 *
 *    已删除。中断服务函数的铁律：只做最少的事，然后立刻返回。
 *==============================================================================*/
void EXTI2_IRQHandler(void)
{
    if (EXTI_GetITStatus(EXTI_Line2) == SET)
    {
        EXTI_ClearITPendingBit(EXTI_Line2);   /* ★ 先清标志再干活，保证一定能退出 */
        /* 本工程没用到 EXTI2，这里什么都不做 */
    }
}

void EXTI3_IRQHandler(void)
{

    if(EXTI_GetITStatus(EXTI_Line3) == SET)
    {
        /* 2026-12-11 删除模板残留：
         * 这里原来有一句 GPIO_ToggleBits(GPIOF, GPIO_Pin_9)，
         * 会把 DS0 红灯抢去当闪灯，导致在场/告警灯控无法稳定点亮。
         * 本工程没有使能 EXTI3，这句属于死代码，留着只会误伤灯控。 */

        /* Clear the EXTI line 0 pending bit */
        EXTI_ClearITPendingBit(EXTI_Line3);
    }
}
/*

中断标志位是满足中断条件的象征，当我们配置好中断发生的条件，
一旦遇到中断标志位有效，就说明该执行中断服务函数了。
如果我们不手动的清除中断标志位，
那么系统会默认中断条件一直满足那就会一直执行中断服务函数跳不出来了。

*/


/**
  * @brief  This function handles NMI exception.
  * @param  None
  * @retval None
  */
void NMI_Handler(void)
{
}

/**
  * @brief  This function handles Hard Fault exception.
  * @param  None
  * @retval None
  */
void HardFault_Handler(void)
{
    /* Go to infinite loop when Hard Fault exception occurs */
    while (1)
    {
  }
}

/**
  * @brief  This function handles Memory Manage exception.
  * @param  None
  * @retval None
  */
void MemManage_Handler(void)
{
    /* Go to infinite loop when Memory Manage exception occurs */
    while (1)
    {
  }
}

/**
  * @brief  This function handles Bus Fault exception.
  * @param  None
  * @retval None
  */
void BusFault_Handler(void)
{
    /* Go to infinite loop when Bus Fault exception occurs */
    while (1)
    {
  }
}

/**
  * @brief  This function handles Usage Fault exception.
  * @param  None
  * @retval None
  */
void UsageFault_Handler(void)
{
    /* Go to infinite loop when Usage Fault exception occurs */
    while (1)
    {
  }
}

/**
  * @brief  This function handles SVCall exception.
  * @param  None
  * @retval None
  */
//void SVC_Handler(void)
//{
//}

/**
  * @brief  This function handles Debug Monitor exception.
  * @param  None
  * @retval None
  */
void DebugMon_Handler(void)
{
}

/**
  * @brief  This function handles PendSVC exception.
  * @param  None
  * @retval None
  */
//void PendSV_Handler(void)
//{
//}

/**
  * @brief  This function handles SysTick Handler.
  * @param  None
  * @retval None
  */
/*------------------------------------------------------------------------------
  * 1ms 节拍中断
  *
  * ★ 这一句是软件调度器的心跳。没有它，所有周期任务都不会执行。
  *   配置方式（在 main.c 里）：
  *       SysTick_Config(SystemCoreClock / 1000U);    // 1ms
  *
  * 【中断里只做一件事】递增计数并把到期任务标 pending，
  * 真正的任务执行在主循环的 sched_run() 里。
  *------------------------------------------------------------------------*/
void SysTick_Handler(void)
{
    sched_tick_isr();
}

/******************************************************************************/
/*                 STM32F4xx Peripherals Interrupt Handlers                   */
/*  Add here the Interrupt Handler for the used peripheral(s) (PPP), for the  */
/*  available peripheral interrupt handler's name please refer to the startup */
/*  file (startup_stm32f4xx.s).                                               */
/******************************************************************************/

/**
  * @brief  This function handles PPP interrupt request.
  * @param  None
  * @retval None
  */
/*void PPP_IRQHandler(void)
{
}*/

/**
  * @}
  */


/************************ (C) COPYRIGHT STMicroelectronics *****END OF FILE****/
