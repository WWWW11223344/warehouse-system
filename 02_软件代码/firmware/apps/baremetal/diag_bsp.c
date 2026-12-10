/*==============================================================================
 * diag_bsp.c  —— 二分法诊断：定位 bsp_xxx_init() 里哪个崩了
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 二分法诊断：定位 bsp_xxx_init() 里哪个崩了
 * Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 【背景】
 *   已知：
 *     模式 1（diag_simple.c）：HSE 168MHz + 直接配 USART1 + 发 'Z'  -> ? 正常
 *     模式 2（diag_min.c）  ：配 USART1 + 发标记 + 调一堆 bsp_xxx_init() -> ? 没输出
 *
 *   说明崩在 bsp_xxx_init() 链里。本程序用二分法逐个试。
 *
 * 【做法】
 *   用【模式 1 里已经验证过能工作的】USART1 配置（HSE 168MHz + 裸寄存器），
 *   然后在每个 bsp_xxx_init() 前后各发一个标记。
 *   因为基准通道是可靠的，所以卡在哪里一目了然。
 *
 * 【标记】
 *   0  -> 基准串口配好了（HSE 168MHz）
 *   1  -> 准备调 bsp_clock_init()    2 -> 它返回了
 *   3  -> 准备调 bsp_gpio_init()     4 -> 它返回了
 *   5  -> 准备调 Delay_Init()        6 -> 它返回了
 *   7  -> 准备调 bsp_uart_init()     8 -> 它返回了
 *   9  -> 准备调 bsp_rs485_init()    a -> 它返回了
 *   b  -> 准备调 bsp_i2c_init()      c -> 它返回了
 *   d  -> 准备调 bsp_pwm_init()      e -> 它返回了
 *   Z  -> 全部走通，死循环
 *
 * 【怎么用】
 *   main.c 里 #define DIAG_MODE 改成 4，Rebuild -> 烧录 -> 按复位
 *==============================================================================*/

#include "stm32f4xx.h"
#include "stm32f4xx_rcc.h"
#include "stm32f4xx_gpio.h"
#include "stm32f4xx_usart.h"
#include "stm32f4xx_flash.h"
#include "stm32f4xx_pwr.h"

#include "bsp_clock.h"
#include "bsp_gpio.h"
#include "bsp_uart.h"
#include "bsp_i2c.h"
#include "bsp_pwm.h"
#include "bsp_rs485.h"
#include "mcu_tick.h"

#include <stdint.h>


#define TICK_HSE_HZ     8000000U

/*------------------------------------------------------------------------------
 * 基准通道：完全照搬模式 1（diag_simple.c）里【已验证能工作】的写法
 *------------------------------------------------------------------------------*/
static int basis_clock_168(void)
{
    uint32_t loops = 0U;
    int      hse_ok;

    /* HSE 起振（带超时） */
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

    /* 分频 */
    RCC_HCLKConfig(RCC_SYSCLK_Div1);
    RCC_PCLK1Config(RCC_HCLK_Div4);
    RCC_PCLK2Config(RCC_HCLK_Div2);

    /* 电压 + Flash */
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

    /* PLL */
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
        RCC_PLLCmd(DISABLE);
        SystemCoreClock = 16000000U;
        return -2;
    }

    RCC_SYSCLKConfig(RCC_SYSCLKSource_PLLCLK);
    loops = 0U;
    while ((RCC_GetSYSCLKSource() != 0x08U) && (loops < 0x10000U))
    {
        loops++;
    }
    if (RCC_GetSYSCLKSource() != 0x08U)
    {
        SystemCoreClock = 16000000U;
        return -3;
    }

    SystemCoreClockUpdate();
    return (hse_ok != 0) ? 0 : -1;
}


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


/* 发一个字符 + 回车换行（裸寄存器，带超时） */
static void say(uint8_t ch)
{
    uint32_t g;

    g = 3000000U;
    while (((USART1->SR & USART_SR_TXE) == 0U) && (g != 0U))
    {
        g--;
    }
    USART1->DR = (uint32_t)ch;

    g = 3000000U;
    while (((USART1->SR & USART_SR_TXE) == 0U) && (g != 0U))
    {
        g--;
    }
    USART1->DR = (uint32_t)'\r';

    g = 3000000U;
    while (((USART1->SR & USART_SR_TXE) == 0U) && (g != 0U))
    {
        g--;
    }
    USART1->DR = (uint32_t)'\n';
}


int diag_bsp_main(void)
{
    volatile uint32_t k;

    /*==========================================================================
     * 1. 先把基准通道建起来（模式 1 已经验证过这套是能工作的）
     *========================================================================*/
    (void)basis_clock_168();
    basis_usart1();

    for (k = 0U; k < 300000U; k++)
    {
        __NOP();
    }
    say('0');     /* 基准通道 OK */

    /*==========================================================================
     * 2. 逐个调 bsp_xxx_init()，前后各发一个标记
     *========================================================================*/
    say('1');  (void)bsp_clock_init();       say('2');
    say('3');  (void)bsp_gpio_init();        say('4');
    say('5');  (void)Delay_Init();           say('6');
    say('7');  (void)bsp_uart_init();        say('8');
    say('9');  (void)bsp_rs485_init(9600U);  say('a');
    say('b');  (void)bsp_i2c_init();         say('c');
    say('d');  (void)bsp_pwm_init();         say('e');

    /*==========================================================================
     * 3. 全部走通
     *========================================================================*/
    for (;;)
    {
        say('Z');
        for (k = 0U; k < 2000000U; k++)
        {
            __NOP();
        }
    }
}
