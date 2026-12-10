/*==============================================================================
 * led.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 板载 LED 驱动实现（引脚语义全部走 bsp_gpio）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/drivers/ · 器件驱动（只管时序，不做判断）
 * 作用：板载 LED 驱动实现（引脚语义全部走 bsp_gpio）
 *==============================================================================*/

#include "led.h"
#include "bsp_gpio.h"


static led_status_t s_led;


/* 本层的编号 -> BSP 的编号 */
static int to_bsp_id(led_id_t id, bsp_led_id_t *out)
{
    if (out == NULL)
    {
        return LED_ERR_PARAM;
    }

    if (id == LED_ID_RUN)
    {
        *out = BSP_LED_RUN;
        return LED_OK;
    }
    if (id == LED_ID_FAULT)
    {
        *out = BSP_LED_FAULT;
        return LED_OK;
    }
    return LED_ERR_PARAM;
}


int led_init(void)
{
    if (bsp_gpio_is_ready() == 0U)
    {
        return LED_ERR_STATE;       /* 引脚没初始化，先跑 bsp_gpio_init() */
    }

    /* 上电默认全灭：故障灯亮着会让人以为真出了事 */
    bsp_gpio_led_set(BSP_LED_RUN, 0U);
    bsp_gpio_led_set(BSP_LED_FAULT, 0U);

    s_led.initialized        = 1U;
    s_led.valid              = 1U;
    s_led.error_count        = 0U;
    s_led.consecutive_errors = 0U;
    s_led.on_mask            = 0U;
    s_led.toggle_count       = 0U;

    return LED_OK;
}


void LED_Init(void)
{
    (void)led_init();
}


int led_set(led_id_t id, uint8_t on)
{
    bsp_led_id_t bsp_id;

    if (to_bsp_id(id, &bsp_id) != LED_OK)
    {
        s_led.error_count++;
        s_led.consecutive_errors++;
        return LED_ERR_PARAM;
    }

    bsp_gpio_led_set(bsp_id, on);

    if (on != 0U)
    {
        s_led.on_mask |= (uint32_t)(1UL << (uint32_t)id);
    }
    else
    {
        s_led.on_mask &= ~((uint32_t)(1UL << (uint32_t)id));
    }

    s_led.valid = 1U;
    s_led.consecutive_errors = 0U;
    return LED_OK;
}


int led_on(led_id_t id)
{
    return led_set(id, 1U);
}


int led_off(led_id_t id)
{
    return led_set(id, 0U);
}


int led_toggle(led_id_t id)
{
    if ((uint32_t)id >= (uint32_t)LED_ID_COUNT)
    {
        return led_set(id, 0U);         /* 走统一的参数检查 */
    }

    s_led.toggle_count++;

    if (led_is_on(id) != 0U)
    {
        return led_set(id, 0U);
    }
    return led_set(id, 1U);
}


uint8_t led_is_on(led_id_t id)
{
    if ((uint32_t)id >= (uint32_t)LED_ID_COUNT)
    {
        return 0U;
    }
    return (uint8_t)((s_led.on_mask & (uint32_t)(1UL << (uint32_t)id)) != 0U ? 1U : 0U);
}


const led_status_t *led_get_status(void)
{
    return &s_led;
}
