/*==============================================================================
 * diag_de.c  —— RS485 方向引脚（DE）全引脚扫描器
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : RS485 方向引脚（DE）全引脚扫描器
 * Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 【背景】
 *   实测发现：板子连续发送时，RS485 端子的 A 对 GND 电压【纹丝不动】
 *     → 驱动器（DE）从来没被使能 → 板子发不出任何数据
 *
 *   之前只试了 5 个候选脚（PB12/PD7/PA1/PD4/PC8），没找到。
 *   这次把 F407 上【所有没被占用的 GPIO】都试一遍。
 *
 * 【做法】
 *   本程序一边【每 100ms 发一帧 RS485 数据】，
 *   一边把候选引脚逐个【拉高 2 秒 / 拉低 2 秒】，
 *   串口打印当前在试哪个脚。
 *
 *   你只需要：
 *     万用表黑笔 → GND，红笔 → RS485 端子的 A
 *     盯着电压：哪个引脚被"拉高"时 A 开始【跳动】→ 那就是 DE
 *
 * 【怎么用】
 *   main.c 里 #define DIAG_MODE 改成 10，Rebuild -> 烧录 -> 按复位
 *
 * 【注意】
 *   候选表里【故意排除】了已占用的引脚（串口/I2C/SWD/传感器等），
 *   避免把外设搞乱。详见下面的注释。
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
 * 基准串口 USART1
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
 * 候选 DE 引脚
 *
 * ★★ 故意排除的引脚（不能动）：
 *      PA0            -> 用户按键 WK_UP
 *      PA2/PA3        -> USART2（LD2410C）     ★ 敏感
 *      PA9/PA10       -> USART1（调试串口）    ★ 会砸掉 printf
 *      PA11/PA12      -> USB
 *      PA13/PA14      -> SWD 调试口（动了就失联）
 *      PA15/PA4/PA5/PA7 -> SPI1（W25Q128 用 PA4~PA7，保守起见不动）
 *      PB0/PB1        -> 风扇 PWM / LD2410C OUT
 *      PB6/PB7        -> I2C1（BH1750）
 *      PB10/PB11      -> USART3（RS485 自己）  ★ 绝对不能动
 *      PB12/PB13      -> CAN2（原理图标注）
 *      PF7            -> LIGHT_SENSOR
 *      PF8            -> BEEP
 *      PF9/PF10       -> LED0/LED1
 *      PF11           -> T_MOSI（触摸屏）
 *      PC13~PC15      -> 板上按钮/晶振区，保守不动
 *      PH0/PH1        -> 外部晶振
 *==============================================================================*/
typedef struct {
    GPIO_TypeDef *port;
    uint16_t      pin;
    uint32_t      rcc;
    const char   *name;
} de_cand_t;

static const de_cand_t s_de_cand[] = {
    /* ★★★ 参考例程 16_RS485 明确写了：PG8 = RS485 读写使能 RE ★★★
     *     //PA3--》RX；PA2--》TX；PG8--》读写使能RE
     *     发送时 GPIO_SetBits(GPIOG, GPIO_Pin_8)
     *     接收时 GPIO_ResetBits(GPIOG, GPIO_Pin_8)
     *   ★ 放在第一位，一上电就能验证
     */
    { GPIOG, GPIO_Pin_8,  RCC_AHB1Periph_GPIOG, "PG8*" },

    /* --- Port A（排除 PA0/2/3/4/5/6/7/9/10/11/12/13/14/15）--- */
    { GPIOA, GPIO_Pin_1,  RCC_AHB1Periph_GPIOA, "PA1 " },
    { GPIOA, GPIO_Pin_8,  RCC_AHB1Periph_GPIOA, "PA8 " },
    /* --- Port B（排除 PB0/1/6/7/10/11/12/13）--- */
    { GPIOB, GPIO_Pin_2,  RCC_AHB1Periph_GPIOB, "PB2 " },
    { GPIOB, GPIO_Pin_3,  RCC_AHB1Periph_GPIOB, "PB3 " },
    { GPIOB, GPIO_Pin_4,  RCC_AHB1Periph_GPIOB, "PB4 " },
    { GPIOB, GPIO_Pin_5,  RCC_AHB1Periph_GPIOB, "PB5 " },
    { GPIOB, GPIO_Pin_8,  RCC_AHB1Periph_GPIOB, "PB8 " },
    { GPIOB, GPIO_Pin_9,  RCC_AHB1Periph_GPIOB, "PB9 " },
    { GPIOB, GPIO_Pin_14, RCC_AHB1Periph_GPIOB, "PB14" },
    { GPIOB, GPIO_Pin_15, RCC_AHB1Periph_GPIOB, "PB15" },
    /* --- Port C --- */
    { GPIOC, GPIO_Pin_0,  RCC_AHB1Periph_GPIOC, "PC0 " },
    { GPIOC, GPIO_Pin_1,  RCC_AHB1Periph_GPIOC, "PC1 " },
    { GPIOC, GPIO_Pin_2,  RCC_AHB1Periph_GPIOC, "PC2 " },
    { GPIOC, GPIO_Pin_3,  RCC_AHB1Periph_GPIOC, "PC3 " },
    { GPIOC, GPIO_Pin_4,  RCC_AHB1Periph_GPIOC, "PC4 " },
    { GPIOC, GPIO_Pin_5,  RCC_AHB1Periph_GPIOC, "PC5 " },
    { GPIOC, GPIO_Pin_6,  RCC_AHB1Periph_GPIOC, "PC6 " },
    { GPIOC, GPIO_Pin_7,  RCC_AHB1Periph_GPIOC, "PC7 " },
    { GPIOC, GPIO_Pin_8,  RCC_AHB1Periph_GPIOC, "PC8 " },
    { GPIOC, GPIO_Pin_9,  RCC_AHB1Periph_GPIOC, "PC9 " },
    { GPIOC, GPIO_Pin_10, RCC_AHB1Periph_GPIOC, "PC10" },
    { GPIOC, GPIO_Pin_11, RCC_AHB1Periph_GPIOC, "PC11" },
    { GPIOC, GPIO_Pin_12, RCC_AHB1Periph_GPIOC, "PC12" },
    /* --- Port D --- */
    { GPIOD, GPIO_Pin_0,  RCC_AHB1Periph_GPIOD, "PD0 " },
    { GPIOD, GPIO_Pin_1,  RCC_AHB1Periph_GPIOD, "PD1 " },
    { GPIOD, GPIO_Pin_2,  RCC_AHB1Periph_GPIOD, "PD2 " },
    { GPIOD, GPIO_Pin_3,  RCC_AHB1Periph_GPIOD, "PD3 " },
    { GPIOD, GPIO_Pin_4,  RCC_AHB1Periph_GPIOD, "PD4 " },
    { GPIOD, GPIO_Pin_5,  RCC_AHB1Periph_GPIOD, "PD5 " },
    { GPIOD, GPIO_Pin_6,  RCC_AHB1Periph_GPIOD, "PD6 " },
    { GPIOD, GPIO_Pin_7,  RCC_AHB1Periph_GPIOD, "PD7 " },
    { GPIOD, GPIO_Pin_8,  RCC_AHB1Periph_GPIOD, "PD8 " },
    { GPIOD, GPIO_Pin_9,  RCC_AHB1Periph_GPIOD, "PD9 " },
    { GPIOD, GPIO_Pin_10, RCC_AHB1Periph_GPIOD, "PD10" },
    { GPIOD, GPIO_Pin_11, RCC_AHB1Periph_GPIOD, "PD11" },
    { GPIOD, GPIO_Pin_12, RCC_AHB1Periph_GPIOD, "PD12" },
    { GPIOD, GPIO_Pin_13, RCC_AHB1Periph_GPIOD, "PD13" },
    { GPIOD, GPIO_Pin_14, RCC_AHB1Periph_GPIOD, "PD14" },
    { GPIOD, GPIO_Pin_15, RCC_AHB1Periph_GPIOD, "PD15" },
    /* --- Port E --- */
    { GPIOE, GPIO_Pin_0,  RCC_AHB1Periph_GPIOE, "PE0 " },
    { GPIOE, GPIO_Pin_1,  RCC_AHB1Periph_GPIOE, "PE1 " },
    { GPIOE, GPIO_Pin_2,  RCC_AHB1Periph_GPIOE, "PE2 " },
    { GPIOE, GPIO_Pin_3,  RCC_AHB1Periph_GPIOE, "PE3 " },
    { GPIOE, GPIO_Pin_4,  RCC_AHB1Periph_GPIOE, "PE4 " },
    { GPIOE, GPIO_Pin_5,  RCC_AHB1Periph_GPIOE, "PE5 " },
    { GPIOE, GPIO_Pin_6,  RCC_AHB1Periph_GPIOE, "PE6 " },
    { GPIOE, GPIO_Pin_7,  RCC_AHB1Periph_GPIOE, "PE7 " },
    { GPIOE, GPIO_Pin_8,  RCC_AHB1Periph_GPIOE, "PE8 " },
    { GPIOE, GPIO_Pin_9,  RCC_AHB1Periph_GPIOE, "PE9 " },
    { GPIOE, GPIO_Pin_10, RCC_AHB1Periph_GPIOE, "PE10" },
    { GPIOE, GPIO_Pin_11, RCC_AHB1Periph_GPIOE, "PE11" },
    { GPIOE, GPIO_Pin_12, RCC_AHB1Periph_GPIOE, "PE12" },
    { GPIOE, GPIO_Pin_13, RCC_AHB1Periph_GPIOE, "PE13" },
    { GPIOE, GPIO_Pin_14, RCC_AHB1Periph_GPIOE, "PE14" },
    { GPIOE, GPIO_Pin_15, RCC_AHB1Periph_GPIOE, "PE15" },
    /* --- Port F（排除 PF7/8/9/10/11）--- */
    { GPIOF, GPIO_Pin_0,  RCC_AHB1Periph_GPIOF, "PF0 " },
    { GPIOF, GPIO_Pin_1,  RCC_AHB1Periph_GPIOF, "PF1 " },
    { GPIOF, GPIO_Pin_2,  RCC_AHB1Periph_GPIOF, "PF2 " },
    { GPIOF, GPIO_Pin_3,  RCC_AHB1Periph_GPIOF, "PF3 " },
    { GPIOF, GPIO_Pin_4,  RCC_AHB1Periph_GPIOF, "PF4 " },
    { GPIOF, GPIO_Pin_5,  RCC_AHB1Periph_GPIOF, "PF5 " },
    { GPIOF, GPIO_Pin_6,  RCC_AHB1Periph_GPIOF, "PF6 " },
    { GPIOF, GPIO_Pin_12, RCC_AHB1Periph_GPIOF, "PF12" },
    { GPIOF, GPIO_Pin_13, RCC_AHB1Periph_GPIOF, "PF13" },
    { GPIOF, GPIO_Pin_14, RCC_AHB1Periph_GPIOF, "PF14" },
    { GPIOF, GPIO_Pin_15, RCC_AHB1Periph_GPIOF, "PF15" },
    /* --- Port G --- */
    { GPIOG, GPIO_Pin_0,  RCC_AHB1Periph_GPIOG, "PG0 " },
    { GPIOG, GPIO_Pin_1,  RCC_AHB1Periph_GPIOG, "PG1 " },
    { GPIOG, GPIO_Pin_2,  RCC_AHB1Periph_GPIOG, "PG2 " },
    { GPIOG, GPIO_Pin_3,  RCC_AHB1Periph_GPIOG, "PG3 " },
    { GPIOG, GPIO_Pin_4,  RCC_AHB1Periph_GPIOG, "PG4 " },
    { GPIOG, GPIO_Pin_5,  RCC_AHB1Periph_GPIOG, "PG5 " },
    { GPIOG, GPIO_Pin_6,  RCC_AHB1Periph_GPIOG, "PG6 " },
    { GPIOG, GPIO_Pin_7,  RCC_AHB1Periph_GPIOG, "PG7 " },
    { GPIOG, GPIO_Pin_8,  RCC_AHB1Periph_GPIOG, "PG8 " },
    { GPIOG, GPIO_Pin_9,  RCC_AHB1Periph_GPIOG, "PG9 " },
    { GPIOG, GPIO_Pin_10, RCC_AHB1Periph_GPIOG, "PG10" },
    { GPIOG, GPIO_Pin_11, RCC_AHB1Periph_GPIOG, "PG11" },
    { GPIOG, GPIO_Pin_12, RCC_AHB1Periph_GPIOG, "PG12" },
    { GPIOG, GPIO_Pin_13, RCC_AHB1Periph_GPIOG, "PG13" },
    { GPIOG, GPIO_Pin_14, RCC_AHB1Periph_GPIOG, "PG14" },
    { GPIOG, GPIO_Pin_15, RCC_AHB1Periph_GPIOG, "PG15" },
};

#define DE_CAND_COUNT (sizeof(s_de_cand) / sizeof(s_de_cand[0]))


static void cand_setup_output(const de_cand_t *c)
{
    GPIO_InitTypeDef gi;

    RCC_AHB1PeriphClockCmd(c->rcc, ENABLE);

    GPIO_ResetBits(c->port, c->pin);

    gi.GPIO_Pin   = c->pin;
    gi.GPIO_Mode  = GPIO_Mode_OUT;
    gi.GPIO_OType = GPIO_OType_PP;
    gi.GPIO_Speed = GPIO_Speed_2MHz;
    gi.GPIO_PuPd  = GPIO_PuPd_NOPULL;
    GPIO_Init(c->port, &gi);
}

static void cand_release(const de_cand_t *c)
{
    GPIO_InitTypeDef gi;

    gi.GPIO_Pin   = c->pin;
    gi.GPIO_Mode  = GPIO_Mode_IN;
    gi.GPIO_PuPd  = GPIO_PuPd_NOPULL;
    gi.GPIO_Speed = GPIO_Speed_2MHz;
    GPIO_Init(c->port, &gi);
}


/*==============================================================================
 * 入口
 *==============================================================================*/
int diag_de_main(void)
{
    volatile uint32_t k;
    static const uint8_t fa[8] = { 0x55U, 0x55U, 0x55U, 0x55U, 0x55U, 0x55U, 0x55U, 0x55U };
    static const uint8_t fb[8] = { 0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU, 0xAAU };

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

    printf("\r\n\r\n=== diag_de : RS485 DE 全引脚扫描 ===\r\n");
    printf("SystemCoreClock = %lu Hz\r\n", (unsigned long)SystemCoreClock);
    printf("候选引脚数量 = %lu\r\n", (unsigned long)DE_CAND_COUNT);

    printf("\r\n★ 测量准备：\r\n");
    printf("   万用表【直流电压 20V 档】\r\n");
    printf("   黑笔 -> 板子 GND\r\n");
    printf("   红笔 -> RS485 端子的 A\r\n");
    printf("\r\n★ 本程序会一边发数据、一边逐个引脚拉高拉低。\r\n");
    printf("   哪个引脚被【拉高】时，A 的电压开始【跳动】\r\n");
    printf("   -> ★ 那个就是真正的 DE 引脚！\r\n\r\n");
    printf("3 秒后开始...\r\n\r\n");
    Delay_ms(3000U);

    for (;;)
    {
        for (uint32_t i = 0U; i < DE_CAND_COUNT; i++)
        {
            const de_cand_t *c = &s_de_cand[i];

            watchdog_kick();

            cand_setup_output(c);

            printf("== 候选 %lu/%lu : %s ==\r\n",
                   (unsigned long)(i + 1U), (unsigned long)DE_CAND_COUNT, c->name);

            /* --- 拉高 2 秒，期间持续发数据 --- */
            printf("   拉【高】2 秒 (A 的电压在跳吗?) ...  ");
            GPIO_SetBits(c->port, c->pin);
            for (uint32_t t = 0U; t < 20U; t++)
            {
                watchdog_kick();
                (void)bsp_rs485_send(((t & 1U) == 0U) ? fa : fb, 8U, 50U);
                Delay_ms(100U);
            }
            printf("完\r\n");

            /* --- 拉低 2 秒，期间持续发数据 --- */
            printf("   拉【低】2 秒 (A 的电压在跳吗?) ...  ");
            GPIO_ResetBits(c->port, c->pin);
            for (uint32_t t = 0U; t < 20U; t++)
            {
                watchdog_kick();
                (void)bsp_rs485_send(((t & 1U) == 0U) ? fa : fb, 8U, 50U);
                Delay_ms(100U);
            }
            printf("完\r\n\r\n");

            cand_release(c);
        }

        printf("========== 一轮扫完（%lu 个候选）==========\r\n",
               (unsigned long)DE_CAND_COUNT);
        printf("请告诉我：哪个候选在【拉高】时 A 的电压开始跳动？\r\n");
        printf("\r\n8 秒后开始下一轮...\r\n\r\n");
        for (uint32_t t = 0U; t < 80U; t++)
        {
            watchdog_kick(); Delay_ms(100U);
        }
    }
}
