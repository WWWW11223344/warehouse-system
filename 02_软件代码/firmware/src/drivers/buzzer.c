/*==============================================================================
 * buzzer.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 蜂鸣器驱动实现（响几声靠 poll 记账，不用 Delay 等）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/drivers/ · 器件驱动（只管时序，不做判断）
 * 作用：蜂鸣器驱动实现（响几声靠 poll 记账，不用 Delay 等）
 *==============================================================================*/

#include "buzzer.h"


static int apply(buzzer_t *dev, uint8_t on)
{
    dev->level = (on != 0U) ? 1U : 0U;
    bsp_gpio_buzzer_set(dev->level);
    return BUZZER_OK;
}


int buzzer_init_dev(buzzer_t *dev)
{
    if (dev == NULL)
    {
        return BUZZER_ERR_PARAM;
    }
    if (bsp_gpio_is_ready() == 0U)
    {
        return BUZZER_ERR_STATE;
    }

    dev->initialized        = 1U;
    dev->valid              = 1U;
    dev->error_count        = 0U;
    dev->consecutive_errors = 0U;
    dev->mode               = (uint8_t)BUZZER_MODE_OFF;
    dev->level              = 0U;
    dev->start_pending      = 0U;
    dev->beep_remain        = 0U;
    dev->on_ms              = BUZZER_BEEP_ON_MS;
    dev->off_ms             = BUZZER_BEEP_OFF_MS;
    dev->last_change_ms     = 0U;
    dev->beep_count         = 0U;

    (void)apply(dev, 0U);       /* 上电静音 */
    return BUZZER_OK;
}


int buzzer_set_dev(buzzer_t *dev, uint8_t on)
{
    if (dev == NULL)
    {
        return BUZZER_ERR_PARAM;
    }
    if (dev->initialized == 0U)
    {
        return BUZZER_ERR_STATE;
    }

    dev->beep_remain   = 0U;
    dev->start_pending = 0U;
    dev->mode = (on != 0U) ? (uint8_t)BUZZER_MODE_ON : (uint8_t)BUZZER_MODE_OFF;

    (void)apply(dev, on);
    dev->valid = 1U;
    dev->consecutive_errors = 0U;
    return BUZZER_OK;
}


int buzzer_beep_dev(buzzer_t *dev, uint16_t times, uint32_t on_ms, uint32_t off_ms)
{
    if (dev == NULL)
    {
        return BUZZER_ERR_PARAM;
    }
    if (dev->initialized == 0U)
    {
        return BUZZER_ERR_STATE;
    }
    if (times == 0U)
    {
        return buzzer_set_dev(dev, 0U);
    }

    dev->mode          = (uint8_t)BUZZER_MODE_BEEP;
    dev->beep_remain   = times;
    dev->on_ms         = (on_ms != 0U) ? on_ms : BUZZER_BEEP_ON_MS;
    dev->off_ms        = (off_ms != 0U) ? off_ms : BUZZER_BEEP_OFF_MS;
    dev->start_pending = 1U;            /* 第一声交给 poll 立刻开起来 */
    dev->level         = 0U;
    return BUZZER_OK;
}


int buzzer_poll_dev(buzzer_t *dev, uint32_t now_ms)
{
    uint32_t elapsed;

    if (dev == NULL)
    {
        return BUZZER_ERR_PARAM;
    }
    if (dev->initialized == 0U)
    {
        return BUZZER_ERR_STATE;
    }

    if (dev->mode != (uint8_t)BUZZER_MODE_BEEP)
    {
        dev->valid = 1U;
        dev->consecutive_errors = 0U;
        return 0;                       /* 常响/常停不需要时序 */
    }

    /* 第一声：立刻开始响 */
    if (dev->start_pending != 0U)
    {
        dev->start_pending = 0U;
        dev->beep_remain--;
        dev->last_change_ms = now_ms;
        dev->beep_count++;
        (void)apply(dev, 1U);
        return 1;
    }

    elapsed = now_ms - dev->last_change_ms;

    if (dev->level != 0U)
    {
        /* 这一声该停了 */
        if (elapsed >= dev->on_ms)
        {
            dev->last_change_ms = now_ms;
            (void)apply(dev, 0U);
            return 1;
        }
        return 0;
    }

    /* 静音中 */
    if (elapsed < dev->off_ms)
    {
        return 0;
    }

    if (dev->beep_remain > 0U)
    {
        dev->beep_remain--;
        dev->last_change_ms = now_ms;
        dev->beep_count++;
        (void)apply(dev, 1U);
        return 1;
    }

    /* 响完了：回到静音 */
    dev->mode = (uint8_t)BUZZER_MODE_OFF;
    dev->last_change_ms = now_ms;
    (void)apply(dev, 0U);
    return 1;
}


uint8_t buzzer_is_on_dev(const buzzer_t *dev)
{
    if (dev == NULL)
    {
        return 0U;
    }
    return dev->level;
}

/*==============================================================================
 * 无参单例封装（应用层用）
 *==============================================================================*/

static buzzer_t s_singleton;
static uint8_t  s_singleton_ok = 0U;

int buzzer_init(void)
{
    int rc = buzzer_init_dev(&s_singleton);
    s_singleton_ok = (rc == BUZZER_OK) ? 1U : 0U;
    return rc;
}

int buzzer_set(uint8_t on)
{
    if (s_singleton_ok == 0U)
    {
        return BUZZER_ERR_STATE;
    }
    return buzzer_set_dev(&s_singleton, on);
}

int buzzer_beep(uint16_t times, uint32_t on_ms, uint32_t off_ms)
{
    if (s_singleton_ok == 0U)
    {
        return BUZZER_ERR_STATE;
    }
    return buzzer_beep_dev(&s_singleton, times, on_ms, off_ms);
}

int buzzer_poll(uint32_t now_ms)
{
    if (s_singleton_ok == 0U)
    {
        return BUZZER_ERR_STATE;
    }
    return buzzer_poll_dev(&s_singleton, now_ms);
}

uint8_t buzzer_is_on(void)
{
    return buzzer_is_on_dev(&s_singleton);
}
