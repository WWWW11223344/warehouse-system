/*==============================================================================
 * diag_485all.c  —— RS485 全组合扫描（串口 × 方向脚）
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : RS485 全组合扫描（串口 × 方向脚）
 * Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 【为什么写这个】
 *   参考例程 16_RS485 用的是：
 *        USART2 (PA2/PA3)  +  PG8 做方向控制
 *   我们项目一直用的是：
 *        USART3 (PB10/PB11) + PB12（后来改 PG8）
 *
 *   ★ 那板载 SP3485 到底接哪个串口？P3 跳线是不是在切换？
 *   ★ 与其继续猜，不如把所有组合【一次性都试一遍】。
 *
 * 【做法】
 *   对每一组 (串口, 方向脚)：
 *       ① 初始化那个串口（9600 8N1）
 *       ② 把方向脚拉高（发送态）
 *       ③ 发 8 个字节 0x00
 *       ④ 把方向脚拉低（接收态）
 *       ⑤ 停 1 秒
 *
 *   你只用万用表量【RS485 端子的 A 对 GND】：
 *       哪一组跑的时候电压明显变化 → ★ 就是它！
 *
 *   同时串口会打印"正在试 XXX"。
 *
 * 【怎么用】
 *   main.c 里 #define DIAG_MODE 改成 11，Rebuild -> 烧录 -> 按复位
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
#include "watchdog.h"

#include <stdio.h>
#include <stdint.h>


/*==============================================================================
 * 基准时钟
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
 * 调试串口 USART1（printf）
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



/* 裸发送（轮询 TXE + 等 TC） */
static void raw_send(USART_TypeDef *inst, const uint8_t *buf, uint32_t len)
{
    uint32_t i;
    volatile uint32_t guard;

    for (i = 0U; i < len; i++)
    {
        guard = 0U;
        while (((inst->SR & USART_FLAG_TXE) == 0U) && (guard < 200000U))
        {
            guard++;
        }
        inst->DR = buf[i];
    }
    guard = 0U;
    while (((inst->SR & USART_FLAG_TC) == 0U) && (guard < 2000000U))
    {
        guard++;
    }
}


/*==============================================================================
 * 方向脚候选
 *==============================================================================*/
typedef struct {
    GPIO_TypeDef *port;
    uint16_t      pin;
    uint32_t      rcc;
    const char   *name;
} dir_cand_t;

static const dir_cand_t s_dir[] = {
    { GPIOG, GPIO_Pin_8,  RCC_AHB1Periph_GPIOG, "PG8 " },   /* 参考例程确认 */
    { GPIOB, GPIO_Pin_12, RCC_AHB1Periph_GPIOB, "PB12" },   /* 原代码用的 */
};
#define DIR_COUNT (sizeof(s_dir) / sizeof(s_dir[0]))


static void dir_init(const dir_cand_t *d)
{
    GPIO_InitTypeDef gi;

    RCC_AHB1PeriphClockCmd(d->rcc, ENABLE);
    GPIO_ResetBits(d->port, d->pin);
    gi.GPIO_Pin   = d->pin;
    gi.GPIO_Mode  = GPIO_Mode_OUT;
    gi.GPIO_OType = GPIO_OType_PP;
    gi.GPIO_Speed = GPIO_Speed_50MHz;
    gi.GPIO_PuPd  = GPIO_PuPd_NOPULL;
    GPIO_Init(d->port, &gi);
}


/*==============================================================================
 * 入口
 *==============================================================================*/
int diag_485all_main(void)
{
    volatile uint32_t k;
    static const uint8_t five5[8] = {0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U};
    uint32_t round = 0U;

    basis_clock_168();
    basis_usart1();

    /* ★★ 必须调这个！
     *   printf 走的是 bsp_uart_write_byte(BSP_UART_DEBUG, ...)，
     *   而它内部要检查 bsp_uart_t 的 initialized 标志。
     *   只裸配 USART1 寄存器是不够的 —— BSP 层不知道它已经好了，
     *   于是 printf 全部静默丢弃（一个字都不打印）。
     *   教训：用 BSP 的 printf，就必须先跑 BSP 的 uart 初始化。 */
    (void)bsp_gpio_init();
    (void)bsp_uart_init();

    for (k = 0U; k < 300000U; k++)
    {
        __NOP();
    }
    (void)Delay_Init();

    printf("\r\n\r\n=== diag_485all : RS485 全组合扫描 ===\r\n");
    printf("SystemCoreClock = %lu Hz\r\n", (unsigned long)SystemCoreClock);

    printf("\r\n★ 测量准备：\r\n");
    printf("   万用表【直流电压 20V 档】\r\n");
    printf("   黑笔 -> GND，红笔 -> RS485 端子的 A\r\n");
    printf("\r\n★ 会依次试 4 种组合（2 个串口 x 2 个方向脚）：\r\n");
    printf("   每组：方向脚拉高 -> 发 8 个 0x00 -> 方向脚拉低 -> 停 2 秒\r\n");
    printf("\r\n★ 哪一组跑的时候 A 的电压【明显变化】-> 就是它！\r\n\r\n");
    printf("3 秒后开始...\r\n\r\n");
    Delay_ms(3000U);

    for (;;)
    {
        round++;

        for (uint32_t u = 0U; u < 2U; u++)
        {
            for (uint32_t d = 0U; d < DIR_COUNT; d++)
            {
                USART_TypeDef *inst;
                const char    *uname;

                watchdog_kick();

                if (u == 0U)
                {
                    /* 用 BSP 层的串口初始化，这样 BSP 的"已初始化"标志也是对的 */
                    (void)bsp_uart_port_init(BSP_UART_SENSOR, 9600U);   /* USART2 PA2/PA3 */
                    inst = USART2; uname = "USART2(PA2/PA3)";
                }
                else
                {
                    (void)bsp_uart_port_init(BSP_UART_BUS, 9600U);      /* USART3 PB10/PB11 */
                    inst = USART3; uname = "USART3(PB10/PB11)";
                }

                dir_init(&s_dir[d]);

                printf("== 第 %lu 轮 组合 %lu/4 : %s + %s ==\r\n",
                       (unsigned long)round,
                       (unsigned long)(u * DIR_COUNT + d + 1U),
                       uname, s_dir[d].name);

                /* 方向脚拉高（发送态） */
                printf("   %s 拉【高】，发 8 个 0x00 ...  ", s_dir[d].name);
                GPIO_SetBits(s_dir[d].port, s_dir[d].pin);
                Delay_ms(100U);

                /* 连续发 2 秒（让万用表有时间看平均电压） */
                for (uint32_t t = 0U; t < 40U; t++)
                {
                    watchdog_kick();
                    raw_send(inst, five5, 8U);
                    Delay_ms(50U);
                }
                printf("完\r\n");

                /* 方向脚拉低（接收态） */
                GPIO_ResetBits(s_dir[d].port, s_dir[d].pin);
                printf("   %s 拉【低】，停 2 秒（对比 A 的电压）...\r\n", s_dir[d].name);
                for (uint32_t t = 0U; t < 20U; t++)
                {
                    watchdog_kick(); Delay_ms(100U);
                }
                printf("\r\n");
            }
        }

        printf("========== 一轮扫完 ==========\r\n");
        printf("★ 请告诉我：哪个组合在【拉高】时 A 的电压明显变化？\r\n");
        printf("   （拉低时应该回到 2.4V 左右）\r\n");
        printf("\r\n8 秒后开始下一轮...\r\n\r\n");
        for (uint32_t t = 0U; t < 80U; t++)
        {
            watchdog_kick(); Delay_ms(100U);
        }
    }
}
