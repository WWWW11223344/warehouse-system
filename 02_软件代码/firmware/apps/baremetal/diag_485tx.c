/*==============================================================================
 * diag_485tx.c  —— RS485 发送验证（只用万用表，不用找跳线/不用量贴片）
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : RS485 发送验证（只用万用表，不用找跳线/不用量贴片）
 * Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 【目的】
 *   确认 STM32 板子到底有没有把信号送到 RS485 端子上。
 *
 * 【背景】
 *   第 10 项里 bsp_rs485_send() 返回成功，但那只是说"函数没报错"，
 *   【不代表】数据真的上了总线。
 *
 *   本程序改成【连续发送】：
 *     每 200ms 发一帧，一直循环
 *     → 万用表能稳定量到电压变化（不用抓瞬间）
 *
 * 【怎么用】
 *   main.c 里 #define DIAG_MODE 改成 9，Rebuild -> 烧录 -> 按复位
 *
 * 【测量方法】
 *   ① 万用表打【直流电压 20V 档】（或 2V 档）
 *   ② 红表笔 → 板子 RS485 端子的 A（或你接适配器的那两个孔之一）
 *      黑表笔 → 板子 RS485 端子的 B（另一孔）
 *   ③ 看读数
 *
 * 【判读】
 *   电压在跳变（比如 1~3V 之间来回）→ ? 板子在驱动总线，"发"没问题
 *   电压一直是 2V 左右不动          → ★ 板子没在驱动 → 发送通路的驱动器没开
 *   电压一直是 0V                   → A/B 端子可能没接到芯片
 *
 * 【另一种更灵敏的量法：量 A 对 GND】
 *   在驱动器工作时，A 的电平会在 1V 和 3V 之间摆动
 *   量 A 对 GND：电压在 1~3.3V 之间跳 = 在发
 *               电压不动（比如恒 2V）  = 没在发
 *==============================================================================*/

#include "stm32f4xx.h"
#include "stm32f4xx_rcc.h"
#include "stm32f4xx_gpio.h"
#include "stm32f4xx_usart.h"
#include "stm32f4xx_flash.h"
#include "stm32f4xx_pwr.h"

#include "bsp_gpio.h"
#include "bsp_uart.h"
#include "bsp_rs485.h"
#include "mcu_tick.h"
#include "watchdog.h"

#include <stdio.h>
#include <stdint.h>


/*==============================================================================
 * 基准时钟：HSE 8MHz -> 168MHz
 *==============================================================================*/
static void basis_clock_168(void)
{
    uint32_t loops = 0U;
    int      hse_ok;

    RCC->CR |= RCC_CR_HSEON;
    while (((RCC->CR & RCC_CR_HSERDY) == 0U) && (loops < 0x0500U))
    {
        loops++;
    }
    hse_ok = ((RCC->CR & RCC_CR_HSERDY) != 0U) ? 1 : 0;
    if (hse_ok == 0)
    {
        RCC->CR &= ~RCC_CR_HSEON;
    }

    RCC_HCLKConfig(RCC_SYSCLK_Div1);
    RCC_PCLK1Config(RCC_HCLK_Div4);
    RCC_PCLK2Config(RCC_HCLK_Div2);

    RCC_APB1PeriphClockCmd(RCC_APB1Periph_PWR, ENABLE);
    PWR_MainRegulatorModeConfig(PWR_Regulator_Voltage_Scale1);
    loops = 0U;
    while ((PWR_GetFlagStatus(PWR_FLAG_VOSRDY) == RESET) && (loops < 0x100000U))
    {
        loops++;
    }

    FLASH_SetLatency(FLASH_Latency_5);
    FLASH_PrefetchBufferCmd(ENABLE);
    FLASH_InstructionCacheCmd(ENABLE);
    FLASH_DataCacheCmd(ENABLE);

    if (hse_ok != 0)
    {
        RCC_PLLConfig(RCC_PLLSource_HSE, 8U, 336U, 2U, 7U);
    }
    else
    {
        RCC_PLLConfig(RCC_PLLSource_HSI, 16U, 336U, 2U, 7U);
    }

    RCC_PLLCmd(ENABLE);
    loops = 0U;
    while (((RCC->CR & RCC_CR_PLLRDY) == 0U) && (loops < 0x10000U))
    {
        loops++;
    }
    if ((RCC->CR & RCC_CR_PLLRDY) == 0U)
    {
        SystemCoreClock = 16000000U; return;
    }

    RCC_SYSCLKConfig(RCC_SYSCLKSource_PLLCLK);
    loops = 0U;
    while ((RCC_GetSYSCLKSource() != 0x08U) && (loops < 0x10000U))
    {
        loops++;
    }

    SystemCoreClockUpdate();
}


/*==============================================================================
 * 基准串口：PA9/PA10 + USART1 @115200（给 printf 用）
 *==============================================================================*/
static void basis_usart1(void)
{
    GPIO_InitTypeDef  gpio;
    USART_InitTypeDef usart;

    RCC_AHB1PeriphClockCmd(RCC_AHB1Periph_GPIOA, ENABLE);
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_USART1, ENABLE);

    gpio.GPIO_Pin   = GPIO_Pin_9 | GPIO_Pin_10;
    gpio.GPIO_Mode  = GPIO_Mode_AF;
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    gpio.GPIO_OType = GPIO_OType_PP;
    gpio.GPIO_PuPd  = GPIO_PuPd_UP;
    GPIO_Init(GPIOA, &gpio);
    GPIO_PinAFConfig(GPIOA, GPIO_PinSource9,  GPIO_AF_USART1);
    GPIO_PinAFConfig(GPIOA, GPIO_PinSource10, GPIO_AF_USART1);

    usart.USART_BaudRate            = 115200U;
    usart.USART_WordLength          = USART_WordLength_8b;
    usart.USART_StopBits            = USART_StopBits_1;
    usart.USART_Parity              = USART_Parity_No;
    usart.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
    usart.USART_Mode                = USART_Mode_Rx | USART_Mode_Tx;
    USART_Init(USART1, &usart);

    (void)USART1->SR;
    (void)USART1->DR;
    USART_Cmd(USART1, ENABLE);
}


/*==============================================================================
 * 入口
 *==============================================================================*/
int diag_485tx_main(void)
{
    volatile uint32_t k;
    uint32_t sent = 0U;

    /* ★ 关键：发【全 0x00】的字节。
     *   0x00 = 起始位(低) + 8个数据位(全低) + 停止位(高)
     *        → 约 90% 的时间总线是【低】
     *   → 万用表看到的平均电压会【明显下降】
     *
     *   这样就能用万用表判断"驱动器到底有没有在工作"：
     *     发 0x00 时 A 电压明显下降 = 驱动器在工作 ?
     *     发 0x00 时 A 电压不动     = 驱动器没使能 ?
     *
     *   （之前发 0x55/0xAA 是 0/1 各半，平均电压和中点一样，
     *     万用表看不出来 —— 那是测量方法的问题，不是硬件的问题。）
     */
    static const uint8_t frame_a[8] = { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };
    static const uint8_t frame_b[8] = { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U };

    basis_clock_168();
    basis_usart1();
    for (k = 0U; k < 300000U; k++)
    {
        __NOP();
    }

    (void)bsp_gpio_init();
    (void)bsp_uart_init();
    (void)bsp_rs485_init(9600U);
    (void)Delay_Init();

    printf("\r\n\r\n=== diag_485tx : RS485 连续发送验证 ===\r\n");
    printf("SystemCoreClock = %lu Hz\r\n", (unsigned long)SystemCoreClock);
    printf("USART3 就绪 = %d\r\n", bsp_uart_is_ready(BSP_UART_BUS));
    printf("RS485 就绪  = %d\r\n", bsp_rs485_is_ready());

    printf("\r\n★ 现在开始【每 200ms 连续发一帧】，一直循环。\r\n");
    printf("\r\n★ 请用万用表测量（直流电压 20V 档）：\r\n");
    printf("   红表笔 → 板子 RS485 端子的 A\r\n");
    printf("   黑表笔 → 板子 RS485 端子的 B\r\n");
    printf("\r\n   ★ 更灵敏的量法：红笔量 A，黑笔量 GND\r\n");
    printf("      A 对 GND 在 1~3.3V 之间摆动 = 在发\r\n");
    printf("      A 对 GND 恒定不动           = 没在发\r\n\r\n");

    printf("【判读】\r\n");
    printf("  电压在跳变        -> ? 板子在驱动总线，发送通路正常\r\n");
    printf("  电压恒 2V 不动    -> ★ 驱动器没开（发不出去）\r\n");
    printf("  电压恒 0V         -> ★ A/B 端子没接到芯片\r\n\r\n");

    printf("3 秒后开始发送...\r\n\r\n");
    Delay_ms(3000U);

    for (;;)
    {
        const uint8_t *f = ((sent & 1U) == 0U) ? frame_a : frame_b;
        int rc;

        watchdog_kick();

        rc = bsp_rs485_send(f, 8U, 100U);
        sent++;

        if ((sent % 25U) == 1U)
        {
            printf("[第 %lu 帧] 持续发 0x00 中... (返回 %d)\r\n",
                   (unsigned long)sent, rc);
        }

        Delay_ms(200U);
    }
}
