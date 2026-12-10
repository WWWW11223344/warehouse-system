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


/*----------------------------------------------------------------------------
 * 函数名 : buzzer_init_dev
 * 功能   : 初始化蜂鸣器实例
 * 参数   : dev 设备指针
 * 返回   : BUZZER_OK 成功；BUZZER_ERR_PARAM/STATE 为错误码
 * 说明   : 上电立即静音，并把响铃时序参数恢复成头文件里的默认值
 *----------------------------------------------------------------------------*/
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


/*----------------------------------------------------------------------------
 * 函数名 : buzzer_beep_dev
 * 功能   : 请求响 times 声
 * 参数   : dev 设备指针；times 次数；on_ms 每声响多久；off_ms 每声间隔多久
 * 返回   : BUZZER_OK 成功；错误码见 buzzer.h
 * 说明   : 只登记次数，实际节奏交给 buzzer_poll_dev()；times 为 0 等价于常停
 *----------------------------------------------------------------------------*/
int buzzer_beep_dev(buzzer_t *dev, uint16_t times, uint32_t on_ms,
    uint32_t off_ms)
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


/*----------------------------------------------------------------------------
 * 函数名 : buzzer_poll_dev
 * 功能   : 推进响铃状态机，到点就切换输出电平
 * 参数   : dev 设备指针；now_ms 当前毫秒
 * 返回   : 1 本次改变了输出电平；0 无变化；负数为错误码
 * 说明   : 非阻塞，全靠 now_ms 差分计时，响几声是在这里记账的
 *----------------------------------------------------------------------------*/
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


/*----------------------------------------------------------------------------
 * 函数名 : buzzer_is_on_dev
 * 功能   : 查询蜂鸣器当前是否在响
 * 参数   : dev 设备指针
 * 返回   : 1 正在响；0 静音或指针为空
 * 说明   : 反映的是引脚实际电平，不是「还想不想响」
 *----------------------------------------------------------------------------*/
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

/*----------------------------------------------------------------------------
 * 函数名 : buzzer_set
 * 功能   : 单例接口：常响或常停
 * 参数   : on 非 0 常响，0 常停
 * 返回   : BUZZER_OK 成功；未初始化返回 BUZZER_ERR_STATE
 * 说明   : 会清掉待响次数，所以优先于 beep 的响铃队列
 *----------------------------------------------------------------------------*/
int buzzer_set(uint8_t on)
{
    if (s_singleton_ok == 0U)
    {
        return BUZZER_ERR_STATE;
    }
    return buzzer_set_dev(&s_singleton, on);
}

/*----------------------------------------------------------------------------
 * 函数名 : buzzer_beep
 * 功能   : 单例接口：响指定次数
 * 参数   : times 次数；on_ms 单声时长；off_ms 间隔时长
 * 返回   : BUZZER_OK 成功；未初始化返回 BUZZER_ERR_STATE
 * 说明   : 时长传 0 时用头文件里的默认值
 *----------------------------------------------------------------------------*/
int buzzer_beep(uint16_t times, uint32_t on_ms, uint32_t off_ms)
{
    if (s_singleton_ok == 0U)
    {
        return BUZZER_ERR_STATE;
    }
    return buzzer_beep_dev(&s_singleton, times, on_ms, off_ms);
}

/*----------------------------------------------------------------------------
 * 函数名 : buzzer_poll
 * 功能   : 单例接口：推进响铃状态机
 * 参数   : now_ms 当前毫秒
 * 返回   : 1 输出有变化；0 无变化；未初始化返回负错误码
 * 说明   : 必须被周期调用，否则只登记了次数却一声都不会响
 *----------------------------------------------------------------------------*/
int buzzer_poll(uint32_t now_ms)
{
    if (s_singleton_ok == 0U)
    {
        return BUZZER_ERR_STATE;
    }
    return buzzer_poll_dev(&s_singleton, now_ms);
}

/*----------------------------------------------------------------------------
 * 函数名 : buzzer_is_on
 * 功能   : 单例接口：查询是否在响
 * 参数   : 无
 * 返回   : 1 正在响；0 静音
 * 说明   : 单例未初始化时返回 0
 *----------------------------------------------------------------------------*/
uint8_t buzzer_is_on(void)
{
    return buzzer_is_on_dev(&s_singleton);
}
