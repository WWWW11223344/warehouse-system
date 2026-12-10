/*==============================================================================
 * bsp_gpio.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 引脚集中初始化（上电安全电平优先）+ 输出语义接口
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/bsp/ · 板级支持（严禁出现业务词）
 * 作用：引脚集中初始化（上电安全电平优先）+ 输出语义接口
 *==============================================================================*/

#include "bsp_gpio.h"
#include "stm32f4xx_rcc.h"
#include "stm32f4xx_gpio.h"


/* 各输出的逻辑状态影子（"开"=1，与电平无关） */
static uint8_t s_led_on[BSP_LED_COUNT] = { 0U, 0U };
static uint8_t s_pwr_on      = 0U;
static uint8_t s_buzzer_on   = 0U;
static uint8_t s_de_on       = 0U;
static uint8_t s_pwr_af_owned = 0U;   /* PB0 是否已交给 TIM3 AF */
static uint8_t s_ready       = 0U;


/* 按极性把逻辑状态换算成引脚电平 */
static uint8_t level_of(uint8_t on, uint8_t active_high)
{
    if (on != 0U)
    {
        return active_high;
    }
    return (uint8_t)(1U - active_high);
}


/*----------------------------------------------------------------------------
 * 函数名 : write_level
 * 功能   : 按逻辑电平写引脚
 * 参数   : port 端口；pin 引脚；level 非 0 为高
 * 返回   : 无
 *----------------------------------------------------------------------------*/
static void write_level(GPIO_TypeDef *port, uint16_t pin, uint8_t level)
{
    if (level != 0U)
    {
        GPIO_SetBits(port, pin);
    }
    else
    {
        GPIO_ResetBits(port, pin);
    }
}


/*==============================================================================
 * 上电安全初始化
 *==============================================================================*/
int bsp_gpio_init(void)
{
    GPIO_InitTypeDef gpio;

    RCC_AHB1PeriphClockCmd(RCC_AHB1Periph_GPIOB | RCC_AHB1Periph_GPIOD |
                           RCC_AHB1Periph_GPIOF | RCC_AHB1Periph_GPIOG, ENABLE);  /* GPIOG: RS485 DE(PG8) */

    /*==========================================================================
     * ★ 顺序不能反：先把 ODR 写成安全电平，再把 MODER 配成输出。
     *
     *   反过来的话，MODER 一改成输出，引脚立刻输出复位默认电平（0），
     *   如果 MOS 是低电平导通，风扇就会"抖一转"；蜂鸣器还可能"嘀"一声。
     *   先写 ODR 的话，从输入切到输出的瞬间引脚直接就是安全值，没有毛刺。
     *========================================================================*/
    write_level(BSP_LED_RUN_PORT, BSP_LED_RUN_PIN,
        level_of(0U, BSP_LED_ACTIVE_HIGH));
    write_level(BSP_LED_FAULT_PORT, BSP_LED_FAULT_PIN,
        level_of(0U, BSP_LED_ACTIVE_HIGH));
    write_level(BSP_PWR_OUT_PORT, BSP_PWR_OUT_PIN,
        level_of(0U, BSP_PWR_OUT_ACTIVE_HIGH));
    write_level(BSP_BUZZER_PORT, BSP_BUZZER_PIN,
        level_of(0U, BSP_BUZZER_ACTIVE_HIGH));
    write_level(BSP_RS485_DE_PORT, BSP_RS485_DE_PIN,
        level_of(0U, BSP_RS485_DE_ACTIVE_HIGH));

    /* 推挽输出，50MHz（这几个脚都不需要更快） */
    gpio.GPIO_Mode  = GPIO_Mode_OUT;
    gpio.GPIO_OType = GPIO_OType_PP;
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    gpio.GPIO_PuPd  = GPIO_PuPd_NOPULL;

    gpio.GPIO_Pin = BSP_LED_RUN_PIN | BSP_LED_FAULT_PIN;
    GPIO_Init(BSP_LED_RUN_PORT, &gpio);          /* 两颗灯同在 GPIOF */

    gpio.GPIO_Pin = BSP_PWR_OUT_PIN;
    GPIO_Init(BSP_PWR_OUT_PORT, &gpio);

    gpio.GPIO_Pin = BSP_BUZZER_PIN;
    GPIO_Init(BSP_BUZZER_PORT, &gpio);

    /* ★ RS485 方向控制脚（参考例程确认：PG8，高=发送 低=接收） */
    GPIO_Init(BSP_RS485_DE_PORT, &gpio);

    /*==========================================================================
     * 传感器 OUT 是输入：模块没插时引脚悬空会乱跳，用下拉让它读 0（无人）。
     * "传感器不在"时报"无人"是安全侧，报"有人"会让空调/灯一直开着。
     *========================================================================*/
    gpio.GPIO_Mode = GPIO_Mode_IN;
    gpio.GPIO_PuPd = GPIO_PuPd_DOWN;
    gpio.GPIO_Pin  = BSP_LD_OUT_PIN;
    GPIO_Init(BSP_LD_OUT_PORT, &gpio);

    s_ready = 1U;
    return BSP_GPIO_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_gpio_is_ready
 * 功能   : 判断引脚初始化是否完成
 * 参数   : 无
 * 返回   : 1 已完成；0 未完成
 *----------------------------------------------------------------------------*/
uint8_t bsp_gpio_is_ready(void)
{
    return s_ready;
}


/*==============================================================================
 * 指示灯
 *==============================================================================*/
void bsp_gpio_led_set(bsp_led_id_t id, uint8_t on)
{
    uint8_t level = (on != 0U) ? 1U : 0U;
    //枚举类型可能是有符号的，要进行强制类型转换
    if ((uint32_t)id >= (uint32_t)BSP_LED_COUNT)
    {
        return;
    }
    //记录状态
    s_led_on[id] = level;

    if (id == BSP_LED_RUN)
    {
        write_level(BSP_LED_RUN_PORT, BSP_LED_RUN_PIN,
            level_of(level, BSP_LED_ACTIVE_HIGH));
    }
    else
    {
        write_level(BSP_LED_FAULT_PORT, BSP_LED_FAULT_PIN,
            level_of(level, BSP_LED_ACTIVE_HIGH));
    }
}

//翻转指定LED状态
void bsp_gpio_led_toggle(bsp_led_id_t id)
{
    if ((uint32_t)id >= (uint32_t)BSP_LED_COUNT)
    {
        return;
    }
    bsp_gpio_led_set(id, (uint8_t)(s_led_on[id] == 0U ? 1U : 0U));
}

//获取LED当前电平状态
uint8_t bsp_gpio_led_get(bsp_led_id_t id)
{
    if ((uint32_t)id >= (uint32_t)BSP_LED_COUNT)
    {
        return 0U;
    }
    return s_led_on[id];
}

//心跳灯翻转
//心跳灯“按固定频率闪烁的LED”用来证明程序还活着
void bsp_led_toggle(void)
{
    bsp_gpio_led_toggle(BSP_LED_RUN);
}


/*==============================================================================
 * 功率输出
 *==============================================================================*/
//控制“输出电源”（PWR_OUT）引脚开关
int bsp_gpio_pwr_out_set(uint8_t on)
{
    //s_ready表示BSP GPIO模块已经初始化
    if (s_ready == 0U)
    {
        return BSP_GPIO_ERR_STATE;
    }

    /* PB0 已经切成 TIM3 的 AF2，ODR 不再是输出源 */
    //这个全局标志记录PB0是否被TIM3接管
    if (s_pwr_af_owned != 0U)
    {
        return BSP_GPIO_ERR_STATE;
    }
    //记录状态
    s_pwr_on = (on != 0U) ? 1U : 0U;
    write_level(BSP_PWR_OUT_PORT, BSP_PWR_OUT_PIN,
                level_of(s_pwr_on, BSP_PWR_OUT_ACTIVE_HIGH));
    return BSP_GPIO_OK;     //成功0，失败1
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_gpio_pwr_out_level
 * 功能   : 读电源输出脚的实际电平
 * 参数   : 无
 * 返回   : 0 低；1 高
 * 说明   : 读 IDR 而不是 ODR：AF 模式下 ODR 与引脚实际电平无关
 *----------------------------------------------------------------------------*/
uint8_t bsp_gpio_pwr_out_level(void)
{
    /* 读 IDR 而不是 ODR：AF 模式下 ODR 与引脚实际电平无关 */
    return (uint8_t)GPIO_ReadInputDataBit(BSP_PWR_OUT_PORT, BSP_PWR_OUT_PIN);
}


void bsp_gpio_pwr_out_claim_af(void)
{
    s_pwr_af_owned = 1U;
}


/*==============================================================================
 * 蜂鸣器
 *==============================================================================*/
void bsp_gpio_buzzer_set(uint8_t on)
{
    s_buzzer_on = (on != 0U) ? 1U : 0U;
    write_level(BSP_BUZZER_PORT, BSP_BUZZER_PIN,
                level_of(s_buzzer_on, BSP_BUZZER_ACTIVE_HIGH));
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_gpio_buzzer_get
 * 功能   : 取蜂鸣器的逻辑状态
 * 参数   : 无
 * 返回   : 1 响；0 静音
 *----------------------------------------------------------------------------*/
uint8_t bsp_gpio_buzzer_get(void)
{
    return s_buzzer_on;
}


/*==============================================================================
 * RS485 方向
 *==============================================================================*/
void bsp_gpio_rs485_de_set(uint8_t enable)
{
    /* ★ PG8：高 = 发送，低 = 接收（参考例程 16_RS485 确认） */
    s_de_on = (enable != 0U) ? 1U : 0U;
    write_level(BSP_RS485_DE_PORT, BSP_RS485_DE_PIN,
                level_of(s_de_on, BSP_RS485_DE_ACTIVE_HIGH));
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_gpio_rs485_de_get
 * 功能   : 取 RS485 方向的逻辑状态
 * 参数   : 无
 * 返回   : 1 发送；0 接收
 *----------------------------------------------------------------------------*/
uint8_t bsp_gpio_rs485_de_get(void)
{
    return s_de_on;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_gpio_rs485_de_level
 * 功能   : 读 DE 引脚的实际电平
 * 参数   : 无
 * 返回   : 0 低；1 高
 *----------------------------------------------------------------------------*/
uint8_t bsp_gpio_rs485_de_level(void)
{
    return (uint8_t)GPIO_ReadInputDataBit(BSP_RS485_DE_PORT, BSP_RS485_DE_PIN);
}


/*==============================================================================
 * 传感器 OUT
 *==============================================================================*/
uint8_t bsp_gpio_ld_out_read(void)
{
    return (uint8_t)GPIO_ReadInputDataBit(BSP_LD_OUT_PORT, BSP_LD_OUT_PIN);
}
