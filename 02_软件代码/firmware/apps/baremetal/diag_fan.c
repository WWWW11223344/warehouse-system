/*==============================================================================
 * diag_fan.c  —— 风扇控制引脚扫描器
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 风扇控制引脚扫描器
 * Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 【为什么需要这个】
 *   风扇的控制引脚"待实测"：
 *     · 代码里配置的是 PB0（TIM3_CH3）
 *     · 但原理图上看到 PF11 标着 T_MOSI —— 可能是触摸屏 MOSI，也可能是风扇 MOS
 *     · 前面的测试现象："风扇一直转，不受 PWM 控制"
 *       → 怀疑引脚不对，或者极性反了
 *
 *   本程序把【候选引脚】一个个试，每个拉高 2 秒 / 拉低 2 秒，
 *   同时串口打印"正在试 XXX"。
 *   你只需要【盯着风扇】看哪个引脚能让它转 / 停。
 *
 * 【怎么用】
 *   main.c 里 #define DIAG_MODE 改成 8，Rebuild -> 烧录 -> 按复位
 *
 * 【接线要求】
 *   MOS 模块的【信号输入 / GATE / IN】接到【你正在测的那个引脚】
 *   或者：把 MOS 的输入固定在某个引脚，看下面哪一项能让它动
 *==============================================================================*/

#include "stm32f4xx.h"
#include "stm32f4xx_rcc.h"
#include "stm32f4xx_gpio.h"
#include "stm32f4xx_usart.h"
#include "stm32f4xx_flash.h"
#include "stm32f4xx_pwr.h"

#include "bsp_gpio.h"
#include "bsp_pwm.h"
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
 * 候选引脚
 *==============================================================================*/
typedef struct {
    GPIO_TypeDef       *port;
    uint16_t            pin;
    uint32_t            rcc;
    const char         *name;
} fan_cand_t;

static const fan_cand_t s_fan_cand[] = {
    { GPIOB, GPIO_Pin_0,  RCC_AHB1Periph_GPIOB, "PB0 " },   /* 代码里现在用的 */
    { GPIOF, GPIO_Pin_11, RCC_AHB1Periph_GPIOF, "PF11" },   /* T_MOSI 可疑 */
    { GPIOB, GPIO_Pin_5,  RCC_AHB1Periph_GPIOB, "PB5 " },
    { GPIOB, GPIO_Pin_3,  RCC_AHB1Periph_GPIOB, "PB3 " },
    { GPIOB, GPIO_Pin_4,  RCC_AHB1Periph_GPIOB, "PB4 " },
    { GPIOE, GPIO_Pin_5,  RCC_AHB1Periph_GPIOE, "PE5 " },
    { GPIOE, GPIO_Pin_6,  RCC_AHB1Periph_GPIOE, "PE6 " },
    { GPIOD, GPIO_Pin_13, RCC_AHB1Periph_GPIOD, "PD13" },
    { GPIOC, GPIO_Pin_6,  RCC_AHB1Periph_GPIOC, "PC6 " },
    { GPIOD, GPIO_Pin_12, RCC_AHB1Periph_GPIOD, "PD12" },
    { GPIOD, GPIO_Pin_14, RCC_AHB1Periph_GPIOD, "PD14" },
    { GPIOF, GPIO_Pin_2,  RCC_AHB1Periph_GPIOF, "PF2 " },
};

/* ★★ 注意：下面这些脚【故意不放进候选表】，因为已经分配给别的功能了：
 *     PF9 / PF10  → LED0 / LED1
 *     PF8         → BEEP（拉高会响蜂鸣器）
 *     PB1         → LD2410C 的 OUT（是输入，不能当输出驱动，否则两边对打）
 *     PB8         → 原来以为是 BEEP，保留在列表里也无害，但这里先去掉
 *     PB6 / PB7   → I2C（BH1750）
 *     PB10/PB11   → USART3（RS485）
 *     PA9/PA10    → USART1（调试串口）
 *     PA2/PA3     → USART2（LD2410C 串口）
 *     PB12        → RS485 DE
 *     PA13/PA14   → SWD 调试口（绝对不能动）
 *     PF6 / PF7   → GBC_KEY / LIGHT_SENSOR
 */
#define FAN_CAND_COUNT (sizeof(s_fan_cand) / sizeof(s_fan_cand[0]))


static void fan_cand_setup(const fan_cand_t *c)
{
    GPIO_InitTypeDef gi;

    RCC_AHB1PeriphClockCmd(c->rcc, ENABLE);

    /* 先写低电平，再配输出（避免毛刺） */
    GPIO_ResetBits(c->port, c->pin);

    gi.GPIO_Pin   = c->pin;
    gi.GPIO_Mode  = GPIO_Mode_OUT;
    gi.GPIO_OType = GPIO_OType_PP;
    gi.GPIO_Speed = GPIO_Speed_50MHz;
    gi.GPIO_PuPd  = GPIO_PuPd_NOPULL;
    GPIO_Init(c->port, &gi);
}


/*==============================================================================
 * 入口
 *==============================================================================*/
int diag_fan_main(void)
{
    volatile uint32_t k;

    basis_clock_168();
    basis_usart1();
    for (k = 0U; k < 300000U; k++)
    {
        __NOP();
    }

    (void)bsp_gpio_init();
    (void)Delay_Init();

    printf("\r\n\r\n=== diag_fan : 风扇控制引脚扫描器 ===\r\n");
    printf("SystemCoreClock = %lu Hz\r\n", (unsigned long)SystemCoreClock);

    printf("\r\n★ 接线要求：\r\n");
    printf("   MOS 模块的【信号输入/GATE/IN】接在你要测的引脚上\r\n");
    printf("   或者：MOS 输入固定在某个引脚，看下面哪一项能让风扇动\r\n");
    printf("\r\n★ 观察方法：盯着风扇，看哪个候选能让它【转】或【停】\r\n");
    printf("   每个候选：拉高 2 秒 → 拉低 2 秒 → 停 1 秒\r\n");
    printf("\r\n★ 3 秒后开始...\r\n\r\n");
    Delay_ms(3000U);

    for (;;)
    {
        for (uint32_t i = 0U; i < FAN_CAND_COUNT; i++)
        {
            const fan_cand_t *c = &s_fan_cand[i];

            watchdog_kick();

            fan_cand_setup(c);

            printf("  == 候选 %lu/%lu : %s ==\r\n",
                   (unsigned long)(i + 1U), (unsigned long)FAN_CAND_COUNT, c->name);

            printf("     拉【高】2 秒...  ");
            GPIO_SetBits(c->port, c->pin);
            for (uint32_t t = 0U; t < 40U; t++)
            {
                watchdog_kick();
                Delay_ms(50U);
            }
            printf("完成（风扇转了吗？）\r\n");

            printf("     拉【低】2 秒...  ");
            GPIO_ResetBits(c->port, c->pin);
            for (uint32_t t = 0U; t < 40U; t++)
            {
                watchdog_kick();
                Delay_ms(50U);
            }
            printf("完成（风扇停了吗？）\r\n");

            /* 释放这个引脚（改回浮空输入，避免继续影响） */
            {
                GPIO_InitTypeDef gi;
                gi.GPIO_Pin   = c->pin;
                gi.GPIO_Mode  = GPIO_Mode_IN;
                gi.GPIO_PuPd  = GPIO_PuPd_NOPULL;
                GPIO_Init(c->port, &gi);
            }

            for (uint32_t t = 0U; t < 20U; t++)
            {
                watchdog_kick();
                Delay_ms(50U);
            }
            printf("\r\n");
        }

        printf("========== 一轮扫完（%lu 个候选）==========\r\n",
               (unsigned long)FAN_CAND_COUNT);
        printf("请告诉我：\r\n");
        printf("  · 哪个候选【拉高】时风扇转？\r\n");
        printf("  · 哪个候选【拉低】时风扇转？\r\n");
        printf("  · 哪个候选【完全没反应】？\r\n");
        printf("\r\n5 秒后开始下一轮...\r\n\r\n");

        for (uint32_t t = 0U; t < 100U; t++)
        {
            watchdog_kick();
            Delay_ms(50U);
        }
    }
}
