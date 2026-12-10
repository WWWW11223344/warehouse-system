/*==============================================================================
 * diag_clock.c  —— 验证「正式时钟 + 正式串口驱动」
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 验证「正式时钟 + 正式串口驱动」
 * Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 【它解决什么问题】
 *   前面两个诊断已知：
 *     diag_simple.c（只用 HSI 16MHz + 直接摸寄存器）  -> 串口能通
 *     正式固件 main.c                                  -> 串口没输出
 *
 *   本程序把范围缩到最小：
 *     1. 调 bsp_clock_init()   —— 用正式时钟（HSE 8MHz + PLL -> 168MHz）
 *     2. 调 bsp_gpio_init()    —— 配 PA9/PA10 复用
 *     3. 调 bsp_uart_port_init(BSP_UART_DEBUG, 115200)  —— 正式串口驱动
 *     4. 死循环用【原始寄存器方式】发 'K'
 *
 *   然后先报告 SystemCoreClock 的值（用原始方式发，不依赖 printf）。
 *
 * 【判读】
 *   看到 SYSCLK=168000000 且满屏 'K'
 *       -> 时钟和串口驱动都对，问题在别处（后面第 5 步之后）
 *
 *   看到 SYSCLK=别的数字
 *       -> 时钟算错了（HSE_VALUE 宏的问题）
 *
 *   看到乱码
 *       -> 链路通但波特率不对（时钟频率和计算的不符）
 *
 *   什么都没有
 *       -> bsp_clock_init() 到串口配置之间有问题
 *
 * 【怎么用】
 *   main.c 里把 #define DIAG_MODE 改成 3，Rebuild -> 烧录 -> 按复位
 *==============================================================================*/

#include "stm32f4xx.h"
#include "stm32f4xx_rcc.h"
#include "stm32f4xx_usart.h"

#include "bsp_clock.h"
#include "bsp_gpio.h"
#include "bsp_uart.h"

#include <stdint.h>


/*------------------------------------------------------------------------------
 * 原始发送（直接摸 USART1 寄存器，不依赖 bsp_uart / printf）
 *------------------------------------------------------------------------------*/
static void raw_putc(uint8_t ch)
{
    uint32_t guard = 2000000U;
    while (((USART1->SR & USART_SR_TXE) == 0U) && (guard != 0U))
    {
        guard--;
    }
    USART1->DR = (uint32_t)ch;
}

static void raw_str(const char *s)
{
    while (*s != '\0')
    {
        raw_putc((uint8_t)*s);
        s++;
    }
}

/* 把一个无符号数转成十进制字符串发出去（不依赖 printf） */
static void raw_u32(uint32_t v)
{
    char     buf[12];
    int      i = 0;
    uint32_t t;

    if (v == 0U)
    {
        raw_putc((uint8_t)'0');
        return;
    }
    t = v;
    while ((t > 0U) && (i < 11))
    {
        buf[i] = (char)('0' + (t % 10U));
        t /= 10U;
        i++;
    }
    while (i > 0)
    {
        i--;
        raw_putc((uint8_t)buf[i]);
    }
}


int diag_clock_main(void)
{
    int      rc_clock;
    int      rc_uart;
    volatile uint32_t k;

    /*==========================================================================
     * 1. 先用 HSI 把串口配起来，作为"报告通道"
     *
     *    万一 bsp_clock_init() 把时钟搞坏了，至少这一步的输出能先出来。
     *    注意：这一步不配置 bsp_gpio（因为那会改 PA9/PA10 的配置）
     *========================================================================*/
    {
        uint32_t hsi_guard = 0U;
        RCC_HSICmd(ENABLE);
        while ((RCC_GetFlagStatus(RCC_FLAG_HSIRDY) == RESET) && (hsi_guard < 0x10000U))
        {
            hsi_guard++;
        }
    }

    /* 只配 USART1 的 GPIO 复用，用标准库 */
    {
        GPIO_InitTypeDef  gpio;
        USART_InitTypeDef usart;

        RCC_AHB1PeriphClockCmd(RCC_AHB1Periph_GPIOA, ENABLE);
        RCC_APB2PeriphClockCmd(RCC_APB2Periph_USART1, ENABLE);

        GPIO_PinAFConfig(GPIOA, GPIO_PinSource9,  GPIO_AF_USART1);
        GPIO_PinAFConfig(GPIOA, GPIO_PinSource10, GPIO_AF_USART1);

        gpio.GPIO_Pin   = GPIO_Pin_9 | GPIO_Pin_10;
        gpio.GPIO_Mode  = GPIO_Mode_AF;
        gpio.GPIO_Speed = GPIO_Speed_50MHz;
        gpio.GPIO_OType = GPIO_OType_PP;
        gpio.GPIO_PuPd  = GPIO_PuPd_UP;
        GPIO_Init(GPIOA, &gpio);

        /* ★ 按 HSI 16MHz 算波特率（保证这一段能看清） */
        usart.USART_BaudRate            = 115200U;
        usart.USART_WordLength          = USART_WordLength_8b;
        usart.USART_StopBits            = USART_StopBits_1;
        usart.USART_Parity              = USART_Parity_No;
        usart.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
        usart.USART_Mode                = USART_Mode_Rx | USART_Mode_Tx;
        USART_Init(USART1, &usart);
        USART_Cmd(USART1, ENABLE);
    }

    for (k = 0U; k < 2000000U; k++)
    {
        __NOP();
    }

    raw_str("\r\n\r\n=== diag_clock 开始 ===\r\n");
    raw_str("clock before init: SystemCoreClock=");
    raw_u32((uint32_t)SystemCoreClock);
    raw_str("\r\n");

    /*==========================================================================
     * 2. ★ 调正式时钟初始化（HSE 8MHz + PLL -> 168MHz）
     *========================================================================*/
    rc_clock = bsp_clock_init();

    /* 立刻用【正式驱动】重新配 USART1，让波特率跟上新时钟 */
    (void)bsp_gpio_init();
    rc_uart = bsp_uart_port_init(BSP_UART_DEBUG, 115200U);

    for (k = 0U; k < 1500000U; k++)
    {
        __NOP();
    }

    /*==========================================================================
     * 3. 报告结果（用原始方式发，不依赖 printf）
     *========================================================================*/
    raw_str("\r\n[A] after bsp_clock_init:\r\n");
    raw_str("    rc_clock   = ");
    raw_u32((uint32_t)(uint16_t)rc_clock);
    raw_str("\r\n    rc_uart    = ");
    raw_u32((uint32_t)(uint16_t)rc_uart);
    raw_str("\r\n    SystemCoreClock = ");
    raw_u32((uint32_t)SystemCoreClock);
    raw_str("  (expected 168000000)\r\n");

    /* 顺便报告 RCC 寄存器的实际值，用来判断 PLL 配置对不对 */
    raw_str("    RCC_PLLCFGR = 0x");
    {
        uint32_t v = RCC->PLLCFGR;
        int      n;
        for (n = 28; n >= 0; n -= 4)
        {
            uint32_t nib = (v >> (uint32_t)n) & 0xFU;
            raw_putc((uint8_t)((nib < 10U) ? ('0' + nib) : ('A' + nib - 10U)));
        }
    }
    raw_str("\r\n    RCC_CFGR    = 0x");
    {
        uint32_t v = RCC->CFGR;
        int      n;
        for (n = 28; n >= 0; n -= 4)
        {
            uint32_t nib = (v >> (uint32_t)n) & 0xFU;
            raw_putc((uint8_t)((nib < 10U) ? ('0' + nib) : ('A' + nib - 10U)));
        }
    }
    raw_str("\r\n");
    raw_str("=== 现在开始死循环发 'K' ===\r\n");

    /*==========================================================================
     * 4. 死循环发 'K'
     *========================================================================*/
    for (;;)
    {
        raw_putc((uint8_t)'K');
        for (k = 0U; k < 800000U; k++)
        {
            __NOP();
        }
    }
}
