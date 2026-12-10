/*==============================================================================
 * diag_485io.c  —— RS485 收发通路逐环诊断（模式 12）
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : RS485 收发通路逐环诊断（模式 12）
 * Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 【为什么写这个】
 *   现象：同一条总线上，WS231 能正常应答，STM32 不应答。
 *        → 总线、适配器都是好的，问题在 STM32 侧。
 *
 *   本程序把 STM32 侧的通路拆成 5 个环节，逐个验证：
 *
 *     ① USART2 是否初始化成功（波特率 9600）
 *     ② PG8（DE）方向脚是否存在、能否翻转
 *     ③ 接收通路：能不能收到主站发的字节（逐字节打印）
 *     ④ 分帧器：能不能把字节拼成合法的 Modbus 请求帧
 *     ⑤ 发送通路：发出去的响应，主站能不能收到
 *
 *   你只需要：
 *     · 窗口 A（板子，115200）看本程序的诊断输出
 *     · 窗口 B（适配器，9600，HEX发送）发 Modbus 请求
 *
 * 【怎么用】
 *   main.c 里 #define DIAG_MODE 改成 12，Rebuild -> 烧录 -> 按复位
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

#include "frame_parser.h"
#include "modbus_codec.h"
#include "modbus.h"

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
 * 基准串口 USART1（printf）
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
int diag_485io_main(void)
{
    volatile uint32_t k;
    static frame_parser_t parser;
    uint32_t total_rx = 0U;
    uint32_t frames  = 0U;

    basis_clock_168();

    (void)bsp_gpio_init();
    (void)bsp_uart_init();
    (void)bsp_rs485_init(9600U);
    basis_usart1();
    (void)Delay_Init();
    for (k = 0U; k < 300000U; k++)
    {
        __NOP();
    }

    printf("\r\n\r\n=== diag_485io : RS485 收发通路逐环诊断 ===\r\n");
    printf("SystemCoreClock = %lu Hz\r\n\r\n", (unsigned long)SystemCoreClock);

    /*==========================================================================
     * ① USART2（总线口）是否就绪
     *========================================================================*/
    printf("---------- 环节 1：USART2 初始化 ----------\r\n");
    printf("  bsp_uart_is_ready(BUS) = %d  (期望 1)\r\n",
           bsp_uart_is_ready(BSP_UART_BUS));
    printf("  RS485 就绪             = %d  (期望 1)\r\n",
           bsp_rs485_is_ready());
    printf("  端口应为 USART2 (PA2=TX / PA3=RX)，波特率 9600\r\n\r\n");

    /*==========================================================================
     * ② PG8（DE 方向脚）
     *========================================================================*/
    printf("---------- 环节 2：PG8（DE 方向脚）----------\r\n");
    printf("  协议里配的方向脚：PORT=GPIO%c PIN=%u\r\n",
           (BSP_RS485_DE_PORT == GPIOG) ? 'G' :
           (BSP_RS485_DE_PORT == GPIOB) ? 'B' : '?',
           (unsigned)((BSP_RS485_DE_PIN == GPIO_Pin_8) ? 8U : 0U));

    /* 主动翻转一次，看引脚电平会不会跟着变 */
    bsp_rs485_set_direction(0U);
    Delay_ms(20U);
    {
        uint8_t lv0 = bsp_gpio_rs485_de_level();
        bsp_rs485_set_direction(1U);
        Delay_ms(20U);
        {
            uint8_t lv1 = bsp_gpio_rs485_de_level();
            printf("  设接收 -> 引脚电平 = %u (期望 0)\r\n", (unsigned)lv0);
            printf("  设发送 -> 引脚电平 = %u (期望 1)\r\n", (unsigned)lv1);
            if ((lv0 == 0U) && (lv1 == 1U))
            {
                printf("  [OK]  方向脚能翻转\r\n");
            }
            else
            {
                printf("  [FAIL] 方向脚不能翻转 —— 检查 PG8 是否被别的外设占用\r\n");
            }
        }
    }
    bsp_rs485_set_direction(0U);
    printf("\r\n");

    /*==========================================================================
     * ③④⑤ 主循环：收字节 -> 打印 -> 分帧 -> 回显
     *========================================================================*/
    printf("---------- 环节 3/4/5：接收 / 分帧 / 发送 ----------\r\n");
    printf("  ★ 现在用【窗口 B（适配器，9600，HEX发送）】发 Modbus 请求：\r\n");
    printf("       01 03 00 00 00 0C 45 CF\r\n");
    printf("  ★ 本程序会把收到的每个字节打印出来（环节 3）。\r\n");
    printf("     如果能拼成合法帧，会打印帧内容（环节 4）。\r\n");
    printf("     然后回一个固定的测试响应（环节 5）。\r\n\r\n");

    (void)frame_parser_init(&parser);
    bsp_rs485_flush_rx();

    for (;;)
    {
        uint8_t  chunk[64];
        uint32_t got;
        uint32_t i;

        watchdog_kick();

        /* --- 环节 3：读串口 --- */
        got = bsp_rs485_recv(chunk, (uint32_t)sizeof(chunk));
        if (got > 0U)
        {
            total_rx += got;
            printf("[收到 %lu 字节, 累计 %lu] ", (unsigned long)got,
                   (unsigned long)total_rx);
            for (i = 0U; i < got; i++)
            {
                printf("%02X ", (unsigned)chunk[i]);
            }
            printf("\r\n");

            /* --- 环节 4：喂分帧器 --- */
            (void)frame_parser_feed(&parser, chunk, (size_t)got);
        }

        /* --- 环节 4：切帧 --- */
        {
            uint8_t  rx_frame[MODBUS_MAX_ADU_LENGTH];
            size_t   flen = 0U;

            while (frame_parser_next(&parser, rx_frame, sizeof(rx_frame), &flen) == FP_OK)
            {
                frames++;
                printf("\r\n★★ 环节 4：切出一个完整帧（%lu 字节）：\r\n   ",
                       (unsigned long)flen);
                for (i = 0U; i < flen; i++)
                {
                    printf("%02X ", (unsigned)rx_frame[i]);
                }
                printf("\r\n");

                if (flen >= 8U)
                {
                    printf("   地址 = %u, 功能码 = 0x%02X, 起始寄存器 = 0x%04X, 数量 = %u\r\n",
                           (unsigned)rx_frame[0], (unsigned)rx_frame[1],
                           (unsigned)(((uint16_t)rx_frame[2] << 8) | rx_frame[3]),
                           (unsigned)(((uint16_t)rx_frame[4] << 8) | rx_frame[5]));
                    printf("   CRC 校验 = %s\r\n",
                           modbus_check_crc(rx_frame, flen) ? "通过 ?" : "失败 ?");
                }

                /* --- 环节 5：回一个固定的测试响应 ---
                 *   不管请求什么，都回"读保持寄存器"的标准响应：
                 *     地址 01, 功能码 03, 字节数 0C, 12 个寄存器(填固定值), CRC
                 */
                {
                    uint8_t  resp[32];
                    size_t   rlen = 0U;

                    resp[0] = rx_frame[0];       /* 跟随请求的地址 */
                    resp[1] = 0x03U;
                    resp[2] = 0x18U;             /* 24 字节 = 12 个寄存器 */
                    for (i = 0U; i < 24U; i++)
                    {
                        resp[3U + i] = 0x00U;                     /* 全 0 */
                    }
                    /* 让 SEQ 寄存器有个明显的值，便于辨认 */
                    resp[3U + 22U] = 0xABU;
                    resp[3U + 23U] = 0xCDU;
                    rlen = 27U;                  /* 3 + 24 */
                    (void)modbus_append_crc(resp, rlen);
                    rlen += 2U;                  /* 29 */

                    printf("   环节 5：发送响应 %lu 字节: ", (unsigned long)rlen);
                    for (i = 0U; i < rlen; i++)
                    {
                        printf("%02X ", (unsigned)resp[i]);
                    }
                    printf("\r\n");

                    {
                        int rc = bsp_rs485_send(resp, (uint32_t)rlen, 100U);
                        printf("   bsp_rs485_send 返回 = %d (0=成功)\r\n\r\n", rc);
                    }
                }
            }
        }

        Delay_ms(5U);

        /* 每 10 秒报一次统计，确认程序还活着 */
        if ((total_rx == 0U) && ((frames == 0U)))
        {
            static uint32_t tick = 0U;
            tick++;
            if (tick >= 2000U)
            {
                tick = 0U;
                printf("[等待中] 还没收到任何字节。窗口 B 发：01 03 00 00 00 0C 45 CF\r\n");
            }
        }
    }
}
