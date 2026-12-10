/*==============================================================================
 * diag_rs485.c  —— RS485 回环自测（不需要 USB 转 RS485 适配器）
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : RS485 回环自测（不需要 USB 转 RS485 适配器）
 * Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 【目的】
 *   把"板子的 RS485 有问题"和"PC 适配器/接线有问题"分开。
 *
 * 【原理】
 *   SP3485 收发器有个特性：发送时如果接收器还开着（/RE = 0），
 *   它会把自己驱动到总线上的差分信号【读回来】。
 *
 *   利用这一点：
 *     ① 用一根线把板子的 A 和 B【短接】（自环）
 *     ② DE 拉高（发送态）→ 发 8 字节 → 等 TC
 *     ③ DE 拉低（接收态）
 *     ④ 检查 USART3 的接收缓冲里有没有收到刚才发的内容
 *
 *   ★ 收到了  → 板子的 SP3485 + USART3 收发链路【完全正常】
 *   ★ 收不到  → 问题在板子（SP3485 / USART3 / 引脚 / DE）
 *
 * 【怎么用】
 *   main.c 里 #define DIAG_MODE 改成 7，Rebuild -> 烧录 -> 按复位
 *
 * 【测试前】
 *   用一根杜邦线把板子 RS485 端子的 A 和 B 短接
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
int diag_rs485_main(void)
{
    volatile uint32_t k;
    uint32_t pass = 0U;
    uint32_t fail = 0U;

    /* 测试用的一帧（Modbus 读保持寄存器，8 字节） */
    static const uint8_t tx_frame[8] = {
        0x01U, 0x03U, 0x00U, 0x00U, 0x00U, 0x06U, 0xC5U, 0xC8U
    };

    /*==========================================================================
     * 1. 时钟 + 调试串口
     *========================================================================*/
    basis_clock_168();
    basis_usart1();
    for (k = 0U; k < 300000U; k++)
    {
        __NOP();
    }

    printf("\r\n\r\n=== diag_rs485 : RS485 回环自测 ===\r\n");
    printf("SystemCoreClock = %lu Hz\r\n", (unsigned long)SystemCoreClock);

    /*==========================================================================
     * 2. GPIO + 三个串口 + RS485
     *========================================================================*/
    (void)bsp_gpio_init();
    (void)bsp_uart_init();
    (void)bsp_rs485_init(9600U);
    (void)Delay_Init();

    printf("\r\n初始化完成：\r\n");
    printf("  USART3 就绪 = %d\r\n", bsp_uart_is_ready(BSP_UART_BUS));
    printf("  RS485 就绪  = %d\r\n", bsp_rs485_is_ready());

    printf("\r\n★ 开始之前请确认：\r\n");
    printf("   把板子 RS485 端子的【A 和 B 用一根线短接】\r\n");
    printf("   （这就是自环，让板子自己发自己收）\r\n");
    printf("\r\n3 秒后开始，共测 5 轮...\r\n\r\n");
    Delay_ms(3000U);

    /*==========================================================================
     * 3. 循环测试：每轮 发 8 字节 → 收回来对比
     *========================================================================*/
    for (uint32_t round = 1U; round <= 5U; round++)
    {
        uint8_t  rx[64];
        uint32_t got = 0U;
        uint32_t waited;
        int      rc;

        watchdog_kick();

        /* --- 清空接收缓冲，避免上一轮的残留 --- */
        bsp_rs485_flush_rx();

        /* --- 发送 --- */
        printf("[第 %lu 轮] 发送 %u 字节: ", (unsigned long)round,
               (unsigned)sizeof(tx_frame));
        for (uint32_t i = 0U; i < sizeof(tx_frame); i++)
        {
            printf("%02X ", (unsigned)tx_frame[i]);
        }
        printf("\r\n");

        rc = bsp_rs485_send(tx_frame, (uint32_t)sizeof(tx_frame), 100U);
        printf("           发送返回 = %d（0 = 成功）\r\n", rc);

        /* --- 等接收：最多 300ms --- */
        for (waited = 0U; waited < 300U; waited += 10U)
        {
            uint32_t n;

            watchdog_kick();

            n = bsp_rs485_recv(rx + got, (uint32_t)(sizeof(rx) - got));
            got += n;

            if (got >= sizeof(tx_frame))
            {
                break;
            }
            Delay_ms(10U);
        }

        /* --- 对比 --- */
        printf("           收到 %lu 字节", (unsigned long)got);
        if (got > 0U)
        {
            printf(": ");
            for (uint32_t i = 0U; (i < got) && (i < 16U); i++)
            {
                printf("%02X ", (unsigned)rx[i]);
            }
        }
        printf("\r\n");

        if ((got == sizeof(tx_frame)) &&
            (rx[0] == tx_frame[0]) && (rx[1] == tx_frame[1]) &&
            (rx[2] == tx_frame[2]) && (rx[3] == tx_frame[3]) &&
            (rx[4] == tx_frame[4]) && (rx[5] == tx_frame[5]) &&
            (rx[6] == tx_frame[6]) && (rx[7] == tx_frame[7])) {
            printf("           ★ 回环成功！收发完全一致\r\n\r\n");
            pass++;
        }
        else if (got > 0U)
        {
            printf("           ★ 收到了，但内容和发送的不一致\r\n\r\n");
            fail++;
        }
        else
        {
            printf("           ★ 一个字节都没收到\r\n\r\n");
            fail++;
        }

        Delay_ms(500U);
    }

    /*==========================================================================
     * 4. 结论
     *========================================================================*/
    printf("========================================\r\n");
    printf(" 回环自测结果：成功 %lu 轮 / 失败 %lu 轮\r\n",
           (unsigned long)pass, (unsigned long)fail);

    if (pass == 5U)
    {
        printf("\r\n ★★★ 板子的 RS485 完全正常！\r\n");
        printf("     SP3485 + USART3 + DE 方向控制 都没问题。\r\n");
        printf("     → 之前第 10 项收不到，问题在【PC 适配器 / A-B 接线 / 总线】那一侧。\r\n");
    }
    else if (pass > 0U)
    {
        printf("\r\n ★ 部分成功（%lu/5）—— 可能是接触不良或总线干扰\r\n",
               (unsigned long)pass);
        printf("     检查 A-B 短接线是否插紧。\r\n");
    }
    else
    {
        printf("\r\n ★ 全部失败 —— 问题在【板子】这一侧，排查顺序：\r\n");
        printf("     1) A 和 B 真的短接了吗？（用万用表通断档量）\r\n");
        printf("     2) P3 跳线在不在 RS485 一侧？\r\n");
        printf("     3) SP3485（U3）芯片是否正常供电（VCC 引脚 3.3V）\r\n");
        printf("     4) USART3 引脚 PB10(TX)/PB11(RX) 有没有接错\r\n");
    }
    printf("========================================\r\n\r\n");

    /*==========================================================================
     * 5. 之后每秒打印一次状态，方便反复看
     *========================================================================*/
    for (;;)
    {
        watchdog_kick();
        printf("[仍在运行] 可用 r 键重测（如果你回到自测菜单）\r\n");
        Delay_ms(5000U);
    }
}
