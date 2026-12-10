/*==============================================================================
 * diag_simple.c  —— 最小串口诊断（用正式时钟 HSE 168MHz）
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 最小串口诊断（用正式时钟 HSE 168MHz）
 * Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 【用途】
 *   验证「串口硬件 + 时钟」这一条最基本的链路。
 *
 *   已经确认的事实：
 *     例程（HSE 8MHz -> PLL -> 168MHz，USART1 115200）：完全正常，回显 hello 正确
 *     本程序早期版本（HSI 16MHz，USART1 115200）：能发但内容不对（丢字节）
 *
 *   => 问题在 HSI 的精度（内部 RC 振荡器 ±1%），115200 下容易出错。
 *
 *   本版本改用【和例程完全一样的时钟配置】：
 *     HSE 8MHz / PLLM(8) * PLLN(336) / PLLP(2) = 168MHz
 *     AHB = 168MHz, APB1 = 42MHz(÷4), APB2 = 84MHz(÷2)
 *     Flash 5 等待周期
 *     USART1 挂 APB2 = 84MHz -> 115200
 *
 *   不调用任何 bsp_xxx 函数，不依赖 printf。
 *   死循环发 'Z'，每 0.5 秒一个，方便观察。
 *
 * 【判读】
 *   满屏 'Z'   -> 时钟 + 串口都对
 *   乱码       -> 时钟或波特率不对
 *   什么都没有 -> 完全没跑起来
 *
 * 【怎么用】
 *   main.c 里把 #define DIAG_MODE 改成 1，Rebuild -> 烧录 -> 按复位
 *==============================================================================*/

#include "stm32f4xx.h"
#include "stm32f4xx_rcc.h"
#include "stm32f4xx_gpio.h"
#include "stm32f4xx_usart.h"
#include "stm32f4xx_flash.h"
#include "stm32f4xx_pwr.h"

#include <stdint.h>


#define DIAG_HSE_VALUE      8000000U     /* 板载晶振 8MHz */

/*------------------------------------------------------------------------------
 * 等 HSE 起振（带超时）
 *------------------------------------------------------------------------------*/
static int diag_hse_start(void)
{
    uint32_t loops = 0U;

    RCC->CR |= RCC_CR_HSEON;
    while (((RCC->CR & RCC_CR_HSERDY) == 0U) && (loops < 0x0500U))
    {
        loops++;
    }
    if ((RCC->CR & RCC_CR_HSERDY) == 0U)
    {
        RCC->CR &= ~RCC_CR_HSEON;
        return 0;
    }
    return 1;
}


/*------------------------------------------------------------------------------
 * 时钟配置：HSE 8MHz -> 168MHz
 *
 * 严格照 bsp_clock.c / 例程的顺序来
 *------------------------------------------------------------------------------*/
static int diag_clock_168(void)
{
    int      hse_ok;
    uint32_t loops;

    /* 1. 开 HSE */
    hse_ok = diag_hse_start();

    /* 2. AHB/APB 分频 */
    RCC_HCLKConfig(RCC_SYSCLK_Div1);     /* AHB  = 168MHz */
    RCC_PCLK1Config(RCC_HCLK_Div4);      /* APB1 =  42MHz */
    RCC_PCLK2Config(RCC_HCLK_Div2);      /* APB2 =  84MHz */

    /* 3. 电压调节 + Flash */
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

    /* 4. PLL：8MHz / 8 * 336 / 2 = 168MHz */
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
        return -2;
    }

    /* 5. 切到 PLL */
    RCC_SYSCLKConfig(RCC_SYSCLKSource_PLLCLK);
    loops = 0U;
    while ((RCC_GetSYSCLKSource() != 0x08U) && (loops < 0x10000U))
    {
        loops++;
    }
    if (RCC_GetSYSCLKSource() != 0x08U)
    {
        return -3;
    }

    /* 6. 更新 SystemCoreClock（波特率靠它算） */
    SystemCoreClockUpdate();

    return (hse_ok != 0) ? 0 : -1;
}


/*------------------------------------------------------------------------------
 * 简单的忙等延时（不依赖任何外部实现）
 *------------------------------------------------------------------------------*/
static void diag_delay(volatile uint32_t loops)
{
    while (loops-- != 0U)
    {
        __NOP();
    }
}


/*------------------------------------------------------------------------------
 * 入口（函数名不叫 main，避免和 main.c 冲突）
 *------------------------------------------------------------------------------*/
int diag_simple_main(void)
{
    GPIO_InitTypeDef  gpio;
    USART_InitTypeDef usart;
    int               rc;
    volatile uint32_t k;

    /*==========================================================================
     * 1. 时钟：HSE 8MHz -> 168MHz
     *========================================================================*/
    rc = diag_clock_168();
    (void)rc;   /* rc: 0=HSE成功 -1=回退HSI -2=PLL没锁 -3=切换失败 */

    /*==========================================================================
     * 2. 配 PA9(USART1_TX) + PA10(USART1_RX)
     *    ★ 和例程一样：先 GPIO_Init，再 PinAFConfig
     *========================================================================*/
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

    /*==========================================================================
     * 3. USART1：115200 8N1
     *    USART1 挂 APB2 = 84MHz，标准库按 SystemCoreClock 算 BRR
     *========================================================================*/
    usart.USART_BaudRate            = 115200U;
    usart.USART_WordLength          = USART_WordLength_8b;
    usart.USART_StopBits            = USART_StopBits_1;
    usart.USART_Parity              = USART_Parity_No;
    usart.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
    usart.USART_Mode                = USART_Mode_Rx | USART_Mode_Tx;
    USART_Init(USART1, &usart);

    /* 清上电残留标志：先 SR 再 DR */
    (void)USART1->SR;
    (void)USART1->DR;

    USART_Cmd(USART1, ENABLE);

    /*==========================================================================
     * 4. 先发一句"我起来了"，用来确认时钟和串口都对
     *========================================================================*/
    diag_delay(2000000U);

    {
        const char *s = "\r\n\r\n=== diag_simple (HSE 168MHz) ===\r\n";
        while (*s != '\0')
        {
            while ((USART1->SR & USART_SR_TXE) == 0U) { }
            USART1->DR = (uint32_t)(*s);
            s++;
        }
    }

    /*==========================================================================
     * 5. 死循环发 'Z'
     *    每约 0.5 秒一个，方便看"有没有在发"
     *========================================================================*/
    for (;;)
    {
        while ((USART1->SR & USART_SR_TXE) == 0U) { }
        USART1->DR = (uint32_t)'Z';

        for (k = 0U; k < 2000000U; k++)
        {
            __NOP();
        }
    }
}
