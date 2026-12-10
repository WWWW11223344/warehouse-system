/*==============================================================================
 * diag_ld2410.c  —— LD2410C 人体雷达 · 串口诊断（干净版）
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : LD2410C 人体雷达 · 串口诊断（干净版）
 * Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 【实测得到的帧格式】
 *   F4 F3 F2 F1 0D 00 02 AA 03 1E 00 64 1E 00 64 00 00 55 00 F8 F7 F6 F5
 *   ├─ 帧头 ─┤ ├长┤ ├─ 载荷 ──────────────────────────────┤ ├─ 帧尾 ─┤
 *
 *   帧头(4):  F4 F3 F2 F1
 *   长度(2):  0D 00  = 13（小端）= 载荷字节数
 *   载荷:     02 AA 03 1E 00 64 1E 00 64 00 00 55 00
 *             [0]=02        帧类型（目标数据）
 *             [1]=AA        固定
 *             [2]=03        目标状态 0=无人 1=移动 2=静止 3=移动+静止
 *             [3..4]=1E 00  移动目标距离（小端，cm）
 *             [5..6]=64 00  移动目标能量
 *             [7..8]=1E 00  静止目标距离
 *             [9..10]=64 00 静止目标能量
 *             [11..12]=55 00 探测距离
 *   帧尾(4):  F8 F7 F6 F5
 *
 *   ★ 整帧长度 = 4 + 2 + 13 + 4 = 23 字节
 *
 * 【设计原则：一次只做一件事】
 *   ① 只从 USART3（PB10/PB11）读字节，存进一个【512 字节的线性缓冲】
 *   ② 缓冲满了就整体前移（丢掉最旧的），保证新数据一定能进来
 *   ③ 在缓冲里找帧头 → 校验长度和帧尾 → 解析打印
 *   ④ 每秒打印一次统计，方便判断卡在哪一步
 *
 * 【怎么用】
 *   main.c 里 #define DIAG_MODE 改成 6，Rebuild -> 烧录 -> 按复位
 *==============================================================================*/

#include "stm32f4xx.h"
#include "stm32f4xx_rcc.h"
#include "stm32f4xx_gpio.h"
#include "stm32f4xx_usart.h"
#include "stm32f4xx_flash.h"
#include "stm32f4xx_pwr.h"

#include "bsp_gpio.h"
#include "bsp_uart.h"
#include "ld2410c.h"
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
 * 线性缓冲（不用环形，避免指针绕圈带来的困惑）
 *==============================================================================*/
#define LBUF_SIZE   512U

static uint8_t  s_lbuf[LBUF_SIZE];
static uint32_t s_len = 0U;                 /* 缓冲里现有多少字节 */

static uint32_t s_rx_total     = 0U;        /* 累计收到 */
static uint32_t s_frames_ok    = 0U;        /* 校验通过的帧 */
static uint32_t s_frames_target= 0U;        /* 目标数据帧 */
static uint32_t s_tail_bad     = 0U;        /* 帧尾不对 */
static uint32_t s_scan_pass    = 0U;        /* 扫描轮数 */


/* 把新数据追加到缓冲末尾；不够就整体前移 */
static void lbuf_append(const uint8_t *p, uint32_t n)
{
    if (n >= LBUF_SIZE)
    {
        /* 新数据比缓冲还大：只留最后 LBUF_SIZE 字节 */
        p += (n - LBUF_SIZE);
        n  = LBUF_SIZE;
        s_len = 0U;
    }

    /* 空间不够就前移 */
    while ((s_len + n) > LBUF_SIZE)
    {
        uint32_t move = (s_len + n) - LBUF_SIZE;
        if (move > s_len)
        {
            move = s_len;
        }
        for (uint32_t i = 0U; (i + move) < s_len; i++)
        {
            s_lbuf[i] = s_lbuf[i + move];
        }
        s_len -= move;
    }

    for (uint32_t i = 0U; i < n; i++)
    {
        s_lbuf[s_len + i] = p[i];
    }
    s_len += n;
}

/* 丢掉前 n 字节 */
static void lbuf_drop(uint32_t n)
{
    if (n >= s_len)
    {
        s_len = 0U;
        return;
    }
    for (uint32_t i = 0U; (i + n) < s_len; i++)
    {
        s_lbuf[i] = s_lbuf[i + n];
    }
    s_len -= n;
}


/*==============================================================================
 * 从 USART3（PB10/PB11）抽数据
 *==============================================================================*/
static uint32_t pull_uart(void)
{
    uint8_t  tmp[128];
    uint32_t n = bsp_uart_read(BSP_UART_SENSOR, tmp, (uint32_t)sizeof(tmp));

    if (n > 0U)
    {
        lbuf_append(tmp, n);
        s_rx_total += n;
    }
    return n;
}


/*==============================================================================
 * 入口
 *==============================================================================*/
int diag_ld2410_main(void)
{
    volatile uint32_t k;
    uint32_t tick = 0U;

    /*==========================================================================
     * 1. 时钟 + 调试串口 + GPIO + 三串口
     *========================================================================*/
    basis_clock_168();
    basis_usart1();
    for (k = 0U; k < 300000U; k++)
    {
        __NOP();
    }

    printf("\r\n\r\n=== diag_ld2410 (clean) ===\r\n");
    printf("SystemCoreClock = %lu Hz\r\n", (unsigned long)SystemCoreClock);

    (void)bsp_gpio_init();
    (void)bsp_uart_init();
    (void)Delay_Init();

    printf("USART3(PB10/PB11) 就绪 = %d, 波特率 = %lu\r\n",
           bsp_uart_is_ready(BSP_UART_SENSOR),
           (unsigned long)LD2410C_UART_BAUD);
    printf("接线: VCC->5V, GND->GND, TX->PA3, RX->PA2\r\n");
    printf("\r\n开始接收...\r\n\r\n");

    bsp_uart_flush_rx(BSP_UART_SENSOR);

    /*==========================================================================
     * 2. 主循环
     *========================================================================*/
    for (;;)
    {
        watchdog_kick();

        (void)pull_uart();

        /* ---- 在缓冲里找帧头 F4 F3 F2 F1 ---- */
        {
            uint32_t i;
            uint32_t found = 0U;

            for (i = 0U; (i + 3U) < s_len; i++)
            {
                if ((s_lbuf[i]      == 0xF4U) && (s_lbuf[i + 1U] == 0xF3U) &&
                    (s_lbuf[i + 2U] == 0xF2U) && (s_lbuf[i + 3U] == 0xF1U)) {
                    found = 1U;
                    break;
                }
            }

            if (found == 0U)
            {
                /* 没找到：留最后 3 字节（可能是被截断的帧头），其余丢掉 */
                if (s_len > 3U)
                {
                    lbuf_drop(s_len - 3U);
                }
            }
            else
            {
                /* 丢掉帧头之前的垃圾 */
                if (i > 0U)
                {
                    lbuf_drop(i);
                }

                /* 帧头 4 + 长度 2 = 6 */
                if (s_len < 6U)
                {
                    /* 等更多数据 */
                }
                else
                {
                    uint32_t len = (uint32_t)s_lbuf[4] |
                                   ((uint32_t)s_lbuf[5] << 8);

                    if ((len == 0U) || (len > 200U))
                    {
                        lbuf_drop(1U);          /* 假帧头 */
                    }
                    else if (s_len < (6U + len + 4U))
                    {
                        /* 等更多数据 */
                    } else if ((s_lbuf[6U + len]      != 0xF8U) ||
                               (s_lbuf[6U + len + 1U] != 0xF7U) ||
                               (s_lbuf[6U + len + 2U] != 0xF6U) ||
                               (s_lbuf[6U + len + 3U] != 0xF5U)) {
                        s_tail_bad++;
                        lbuf_drop(1U);          /* 帧尾不对，丢 1 字节重找 */
                    }
                    else
                    {
                        /* ★ 校验通过 */
                        s_frames_ok++;

                        if ((len >= 13U) && (s_lbuf[6U] == 0x02U))
                        {
                            /* ★ 字段位置（已用"打印整帧字节"实测核对）：
                             *
                             *   整帧 = 帧头4 + 长度2 + 载荷13 + 帧尾4 = 23 字节
                             *
                             *   [0..3]   F4 F3 F2 F1   帧头
                             *   [4..5]   0D 00         长度 = 13（小端）
                             *   [6]      02            帧类型（目标数据）
                             *   [7]      AA            固定
                             *   [8]      03            目标状态 0=无人 1=移动 2=静止 3=移动+静止
                             *   [9..10]  1E 00         移动距离（2 字节，小端）
                             *   [11]     64            移动能量（★ 1 字节！）
                             *   [12..13] 1E 00         静止距离（2 字节，小端）
                             *   [14]     64            静止能量（★ 1 字节！）
                             *   [15..16] 00 00         保留
                             *   [17..18] 55 00         探测距离（2 字节，小端）
                             *   [19..22] F8 F7 F6 F5   帧尾
                             *
                             *   实测值：状态3 / 移动30cm·100 / 静止30cm·100 / 探测85cm
                             *
                             *   ★ 踩过的坑：能量是 1 字节，一开始当成了 2 字节，
                             *     结果 0x1E64 = 7780（把下一个字段的首字节串进来了）。
                             */
                            uint8_t  state = s_lbuf[8];
                            uint16_t mv_d  = (uint16_t)s_lbuf[9]  |
                                             ((uint16_t)s_lbuf[10] << 8);
                            uint8_t  mv_e  = s_lbuf[11];
                            uint16_t st_d  = (uint16_t)s_lbuf[12] |
                                             ((uint16_t)s_lbuf[13] << 8);
                            uint8_t  st_e  = s_lbuf[14];
                            uint16_t det   = (uint16_t)s_lbuf[17] |
                                             ((uint16_t)s_lbuf[18] << 8);
                            const char *st;

                            s_frames_target++;

                            switch (state)
                            {
                            case 0U: st = "无人";              break;
                            case 1U: st = "有人-移动";          break;
                            case 2U: st = "有人-静止";          break;
                            case 3U: st = "有人-移动+静止";     break;
                            default: st = "未知";               break;
                            }

                            printf(">>> %s | 移动 %u cm/%u | 静止 %u cm/%u | 探测 %u cm\r\n",
                                   st,
                                   (unsigned)mv_d, (unsigned)mv_e,
                                   (unsigned)st_d, (unsigned)st_e,
                                   (unsigned)det);

                            /* ★ 调试：打印整帧每个字节的下标和值（前 3 帧） */
                            {
                                static uint32_t dbg_n = 0U;
                                if (dbg_n < 3U)
                                {
                                    dbg_n++;
                                    printf("    [整帧] 共 %u 字节\r\n",
                                           (unsigned)(6U + len + 4U));
                                    for (uint32_t j = 0U; j < (6U + len + 4U); j++)
                                    {
                                        printf("      [%02lu] = %02X\r\n",
                                               (unsigned long)j,
                                               (unsigned)s_lbuf[j]);
                                    }
                                }
                            }
                        }

                        /* 整帧丢掉 */
                        lbuf_drop(6U + len + 4U);
                    }
                }
            }
        }

        /* ---- 每秒打印一次统计 ---- */
        tick++;
        if (tick >= 50U)
        {
            tick = 0U;
            s_scan_pass++;

            printf("[%lu s] 收到 %lu 字节 | 缓冲 %lu | 帧 %lu | 目标帧 %lu | 帧尾坏 %lu\r\n",
                   (unsigned long)s_scan_pass,
                   (unsigned long)s_rx_total,
                   (unsigned long)s_len,
                   (unsigned long)s_frames_ok,
                   (unsigned long)s_frames_target,
                   (unsigned long)s_tail_bad);

            if (s_rx_total == 0U)
            {
                printf("   ★ 一个字节都没收到：查 VCC(5V) / TX->PA3 / GND\r\n");
            }
            else if (s_frames_ok == 0U)
            {
                printf("   收到数据但没找到合法帧，缓冲前 16 字节: ");
                for (uint32_t j = 0U; (j < 16U) && (j < s_len); j++)
                {
                    printf("%02X ", (unsigned)s_lbuf[j]);
                }
                printf("\r\n");
            }
        }

        Delay_ms(20U);
    }
}
