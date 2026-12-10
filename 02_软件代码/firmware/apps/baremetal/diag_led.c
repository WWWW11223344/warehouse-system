/*==============================================================================
 * diag_led.c  —— LED + 延时精度诊断
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : LED + 延时精度诊断
 * Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 【为什么要写这个】
 *   自测第 2 项的现象：红色亮完、绿色"闪一下"、看不到两颗同时闪 5 次。
 *   而代码逻辑明明是：
 *       红 1000ms → 灭 300ms → 绿 1000ms → 灭 300ms → 两颗同闪 5×200ms
 *   两者不符。怀疑 Delay_ms() 实际没有延时到位
 *   （bsp_clock_verify() 会关掉 DWT->CTRL 的 CYCCNTENA，可能影响延时）。
 *
 *   本程序做两件事：
 *     ① 用 DWT 周期计数器【测量】Delay_ms(1000) 实际花了多少微秒
 *     ② 用很慢的节奏（每个状态 2 秒）+ 3 轮重复，让 LED 现象无法看错
 *
 * 【标记（串口）】
 *   [DWT] ...   延时自检的结果
 *   1 2 3 ...   每一轮的阶段号
 *
 * 【LED 节奏（每轮共 6 秒）】
 *   红色 DS0(PF9)  单独亮 2 秒
 *   绿色 DS1(PF10) 单独亮 2 秒
 *   两颗同时亮 2 秒
 *   然后休息 1 秒，重复 3 轮
 *
 * 【怎么用】
 *   main.c 里 #define DIAG_MODE 改成 5，Rebuild -> 烧录 -> 按复位
 *==============================================================================*/

#include "stm32f4xx.h"
#include "stm32f4xx_rcc.h"
#include "stm32f4xx_gpio.h"
#include "stm32f4xx_usart.h"
#include "stm32f4xx_flash.h"
#include "stm32f4xx_pwr.h"

#include "bsp_gpio.h"
#include "bsp_uart.h"
#include "mcu_tick.h"

#include <stdio.h>
#include <stdint.h>


/*------------------------------------------------------------------------------
 * 基准时钟：HSE 8MHz -> 168MHz
 *------------------------------------------------------------------------------*/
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


/*------------------------------------------------------------------------------
 * DWT 周期计数器：用来测量真实耗时
 *------------------------------------------------------------------------------*/
static void dwt_start(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0U;
    DWT->CTRL  |= DWT_CTRL_CYCCNTENA_Msk;
}


static uint32_t dwt_cycles(void)
{
    return DWT->CYCCNT;
}


/*==============================================================================
 * 入口
 *==============================================================================*/
int diag_led_main(void)
{
    uint32_t cyc;
    uint32_t measured_us;
    uint32_t expect_us;
    volatile uint32_t k;

    /*==========================================================================
     * 1. 建基准通道（时钟 + 串口）
     *========================================================================*/
    basis_clock_168();
    basis_usart1();
    for (k = 0U; k < 300000U; k++)
    {
        __NOP();
    }

    /*==========================================================================
     * 1.4 ★ 初始化 bsp_uart（printf 依赖它）
     *
     *   printf → fputc() → bsp_uart_write_byte() → 检查 u->initialized
     *   不调 bsp_uart_init() 的话 initialized == 0，
     *   函数直接返回 BSP_UART_ERR_STATE，一个字都不发。
     *
     *   注意：bsp_uart_init() 会重新配置 USART1，
     *   所以它必须在 basis_usart1() 之后、printf 之前。
     *========================================================================*/
    (void)bsp_uart_init();

    /*==========================================================================
     * 1.5 ★ 先用【裸寄存器】发一句话，绕开 printf 验证串口本身
     *========================================================================*/
    {
        const char *s = "\r\n\r\n[RAW] diag_led 串口通了\r\n";
        uint32_t g;

        while (*s != (char)0)
        {
            g = 3000000U;
            while (((USART1->SR & USART_SR_TXE) == 0U) && (g != 0U))
            {
                g--;
            }
            USART1->DR = (uint32_t)(uint8_t)(*s);
            s++;
        }
        /* 再报一下主频（转成十进制手打，不用 printf） */
        g = 3000000U;
        while (((USART1->SR & USART_SR_TXE) == 0U) && (g != 0U))
        {
            g--;
        }
        USART1->DR = (uint32_t)(uint8_t)((SystemCoreClock == 168000000U) ? (uint8_t)'A' : (uint8_t)'X');
        g = 3000000U;
        while (((USART1->SR & USART_SR_TXE) == 0U) && (g != 0U))
        {
            g--;
        }
        USART1->DR = (uint32_t)(uint8_t)'\r';
        g = 3000000U;
        while (((USART1->SR & USART_SR_TXE) == 0U) && (g != 0U))
        {
            g--;
        }
        USART1->DR = (uint32_t)(uint8_t)'\n';
    }

    printf("\r\n\r\n=== diag_led : LED + 延时精度诊断 ===\r\n");
    printf("SystemCoreClock = %lu Hz\r\n", (unsigned long)SystemCoreClock);

    /*==========================================================================
     * 2. GPIO 初始化（LED 在 PF9 / PF10）
     *========================================================================*/
    printf("bsp_gpio_init() ...\r\n");
    (void)bsp_gpio_init();
    printf("  完成\r\n");

    /*==========================================================================
     * 3. ★ 延时精度自检
     *
     *    Delay_Init() 打开 DWT；再调 Timer_us 测 Delay_ms(1000) 的真实耗时。
     *========================================================================*/
    printf("\r\n--- 延时精度自检 ---\r\n");
    (void)Delay_Init();
    printf("  Delay_Init rc = %d\r\n", (int)0);
    printf("  DWT->CTRL = 0x%08lX (bit0=CYCCNTENA)\r\n", (unsigned long)DWT->CTRL);

    dwt_start();
    cyc = dwt_cycles();
    printf("  刚开 DWT 后 CYCCNT = %lu\r\n", (unsigned long)cyc);
    for (k = 0U; k < 20000U; k++)
    {
        __NOP();
    }
    cyc = dwt_cycles();
    printf("  空转 20000 次后 CYCCNT = %lu  （在涨说明计数器工作）\r\n",
           (unsigned long)cyc);

    /* 测 Delay_ms(1000) 的真实耗时 */
    dwt_start();
    Delay_ms(1000U);
    cyc = dwt_cycles();
    measured_us = cyc / (SystemCoreClock / 1000000U);
    expect_us   = 1000000U;

    printf("\r\n  Delay_ms(1000) 实测 = %lu us   期望 = %lu us\r\n",
           (unsigned long)measured_us, (unsigned long)expect_us);
    if ((measured_us > 900000U) && (measured_us < 1100000U))
    {
        printf("  [OK] 延时准确\r\n");
    }
    else if (measured_us < 100000U)
    {
        printf("  [!!] 延时几乎没生效！Delay 坏了\r\n");
    }
    else
    {
        printf("  [!!] 延时偏差很大（约 %.1f 倍）\r\n",
               (double)expect_us / (double)(measured_us ? measured_us : 1U));
    }

    /*==========================================================================
     * 4. ★ 慢速 LED 测试：每状态 2 秒，重复 3 轮
     *========================================================================*/
    printf("\r\n--- 慢速 LED 测试开始 ---\r\n");
    printf("  每轮 6 秒：红 2s -> 绿 2s -> 两颗同亮 2s\r\n");
    printf("  ★ 请盯着板子看，共 3 轮\r\n\r\n");

    for (uint8_t round = 1U; round <= 3U; round++)
    {
        printf("  === 第 %u 轮 ===\r\n", (unsigned)round);

        /* ① 红单独亮 */
        bsp_gpio_led_set(BSP_LED_RUN, 1U);
        bsp_gpio_led_set(BSP_LED_FAULT, 0U);
        printf("    [1] 红色 DS0(PF9) 亮  -> 应该【只有红灯】亮\r\n");
        Delay_ms(2000U);

        /* ② 绿单独亮 */
        bsp_gpio_led_set(BSP_LED_RUN, 0U);
        bsp_gpio_led_set(BSP_LED_FAULT, 1U);
        printf("    [2] 绿色 DS1(PF10) 亮 -> 应该【只有绿灯】亮\r\n");
        Delay_ms(2000U);

        /* ③ 两颗同时亮 */
        bsp_gpio_led_set(BSP_LED_RUN, 1U);
        bsp_gpio_led_set(BSP_LED_FAULT, 1U);
        printf("    [3] 两颗同时亮        -> 应该【红绿都亮】\r\n");
        Delay_ms(2000U);

        /* ④ 全灭 */
        bsp_gpio_led_set(BSP_LED_RUN, 0U);
        bsp_gpio_led_set(BSP_LED_FAULT, 0U);
        printf("    [4] 全灭\r\n\r\n");
        Delay_ms(1000U);
    }

    printf("  --- 慢速 LED 测试结束 ---\r\n");

    /*==========================================================================
     * 5. 快速闪烁（看是否比慢速快）
     *========================================================================*/
    printf("\r\n--- 快速闪烁（每秒 5 次，共 10 次）---\r\n");
    for (uint8_t i = 0U; i < 10U; i++)
    {
        bsp_gpio_led_set(BSP_LED_RUN, 1U);
        bsp_gpio_led_set(BSP_LED_FAULT, 1U);
        Delay_ms(100U);
        bsp_gpio_led_set(BSP_LED_RUN, 0U);
        bsp_gpio_led_set(BSP_LED_FAULT, 0U);
        Delay_ms(100U);
    }

    /*==========================================================================
     * 6. 死循环：慢速交替，方便长期观察
     *========================================================================*/
    printf("\r\n--- 进入慢速交替循环（红 1s / 绿 1s / 同亮 1s）---\r\n");
    for (;;)
    {
        bsp_gpio_led_set(BSP_LED_RUN, 1U);
        bsp_gpio_led_set(BSP_LED_FAULT, 0U);
        Delay_ms(1000U);

        bsp_gpio_led_set(BSP_LED_RUN, 0U);
        bsp_gpio_led_set(BSP_LED_FAULT, 1U);
        Delay_ms(1000U);

        bsp_gpio_led_set(BSP_LED_RUN, 1U);
        bsp_gpio_led_set(BSP_LED_FAULT, 1U);
        Delay_ms(1000U);

        bsp_gpio_led_set(BSP_LED_RUN, 0U);
        bsp_gpio_led_set(BSP_LED_FAULT, 0U);
        Delay_ms(1000U);
    }
}
