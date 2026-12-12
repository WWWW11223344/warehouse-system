/*==============================================================================
 * status_led.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 心跳闪灯 + 闪码实现（全部靠 now_ms 对时间，绝不 Delay）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/drivers/ · 器件驱动（只管时序，不做判断）
 * 作用：心跳闪灯 + 闪码实现（全部靠 now_ms 对时间，绝不 Delay）
 *==============================================================================*/

#include "status_led.h"
#include "led.h"
#include "bsp_gpio.h"


/*----------------------------------------------------------------------------
 * 函数名 : status_led_init_dev
 * 功能   : 初始化状态灯实例
 * 参数   : dev 设备指针
 * 返回   : STATUS_LED_OK 成功；STATUS_LED_ERR_PARAM/STATE 为错误码
 * 说明   : 清零心跳与闪码记账，两只灯先全灭
 *----------------------------------------------------------------------------*/
/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名）
 *============================================================================*/
#define STATUS_LED_HEARTBEAT_MIN_MS  50U       /* 心跳周期下限，再小会把调度周期压得没余量 */

int status_led_init_dev(status_led_t *dev)
{
    if (dev == NULL)
    {
        return STATUS_LED_ERR_PARAM;
    }
    if (bsp_gpio_is_ready() == 0U)
    {
        return STATUS_LED_ERR_STATE;
    }

    dev->initialized        = 1U;
    dev->valid              = 1U;
    dev->error_count        = 0U;
    dev->consecutive_errors = 0U;

    dev->heartbeat_enabled  = 1U;
    dev->heartbeat_ms       = STATUS_LED_HEARTBEAT_MS;
    dev->last_beat_ms       = 0U;
    dev->beat_level         = 0U;
    dev->beat_count         = 0U;

    dev->blink_code         = 0U;
    dev->blink_index        = 0U;
    dev->blink_level        = 0U;
    dev->blink_rest         = 0U;
    dev->last_blink_ms      = 0U;

    (void)led_off(LED_ID_RUN);
    (void)led_off(LED_ID_FAULT);
    return STATUS_LED_OK;
}


/*==============================================================================
 * 心跳
 *
 * ★ 用 now_ms 对时间，不在驱动里 Delay：Delay 会把整个调度周期拖长，
 *   别的任务（串口轮询、采集）就跟着抖。
 *==============================================================================*/
static uint8_t beat_step(status_led_t *dev, uint32_t now_ms)
{
    if (dev->heartbeat_enabled == 0U)
    {
        return 0U;
    }
    if ((now_ms - dev->last_beat_ms) < dev->heartbeat_ms)
    {
        return 0U;
    }

    dev->last_beat_ms = now_ms;
    (void)led_toggle(LED_ID_RUN);
    dev->beat_level = (uint8_t)((dev->beat_level == 0U) ? 1U : 0U);
    dev->beat_count++;
    return 1U;
}


/*==============================================================================
 * 闪码
 *
 * 节奏：亮 120ms → 灭 280ms，重复 blink_code 次 → 长歇 1200ms → 再来一组
 *==============================================================================*/
static uint8_t blink_step(status_led_t *dev, uint32_t now_ms)
{
    uint32_t elapsed = now_ms - dev->last_blink_ms;

    if (dev->blink_code == 0U)
    {
        if (dev->blink_level != 0U)
        {
            (void)led_off(LED_ID_FAULT);
            dev->blink_level = 0U;
            return 1U;
        }
        return 0U;
    }

    if (dev->blink_rest != 0U)
    {
        if (elapsed >= STATUS_LED_BLINK_GAP_MS)
        {
            dev->blink_rest  = 0U;
            dev->blink_index = 0U;
            dev->last_blink_ms = now_ms;
            (void)led_on(LED_ID_FAULT);
            dev->blink_level = 1U;
            return 1U;
        }
        return 0U;
    }

    if (dev->blink_level != 0U)
    {
        /* 亮够了 -> 灭，本组计数 +1 */
        if (elapsed >= STATUS_LED_BLINK_ON_MS)
        {
            (void)led_off(LED_ID_FAULT);
            dev->blink_level = 0U;
            dev->blink_index++;
            dev->last_blink_ms = now_ms;
            return 1U;
        }
        return 0U;
    }

    /* 灭着 */
    if (elapsed < STATUS_LED_BLINK_OFF_MS)
    {
        return 0U;
    }

    dev->last_blink_ms = now_ms;

    if (dev->blink_index >= dev->blink_code)
    {
        dev->blink_rest = 1U;           /* 一组闪完，长歇 */
        return 1U;
    }

    (void)led_on(LED_ID_FAULT);
    dev->blink_level = 1U;
    return 1U;
}


/*----------------------------------------------------------------------------
 * 函数名 : status_led_poll_dev
 * 功能   : 推进心跳与闪码两个状态机
 * 参数   : dev 设备指针；now_ms 当前毫秒
 * 返回   : 1 本周期输出有变化；0 无变化；负数为错误码
 * 说明   : 全部用 now_ms 计时，驱动里不 Delay——Delay 会拖长整个调度周期
 *----------------------------------------------------------------------------*/
int status_led_poll_dev(status_led_t *dev, uint32_t now_ms)
{
    uint8_t changed = 0U;

    if (dev == NULL)
    {
        return STATUS_LED_ERR_PARAM;
    }
    if (dev->initialized == 0U)
    {
        return STATUS_LED_ERR_STATE;
    }

    if (beat_step(dev, now_ms) != 0U)
    {
        changed = 1U;
    }
    if (blink_step(dev, now_ms) != 0U)
    {
        changed = 1U;
    }

    dev->valid = 1U;
    dev->consecutive_errors = 0U;
    return (changed != 0U) ? 1 : 0;
}


/*----------------------------------------------------------------------------
 * 函数名 : status_led_set_heartbeat
 * 功能   : 设置心跳周期
 * 参数   : dev 设备指针；heartbeat_ms 心跳毫秒
 * 返回   : STATUS_LED_OK 成功；STATUS_LED_ERR_PARAM 指针为空
 * 说明   : 非 0 时下限压到 50ms（再小会把调度周期压得没余量）；传 0 表示关掉心跳
 *----------------------------------------------------------------------------*/
int status_led_set_heartbeat(status_led_t *dev, uint32_t heartbeat_ms)
{
    if (dev == NULL)
    {
        return STATUS_LED_ERR_PARAM;
    }

    /* 太小的心跳周期会把调度周期压得没有余量，给个下限 */
    if ((heartbeat_ms != 0U) && (heartbeat_ms < STATUS_LED_HEARTBEAT_MIN_MS))
    {
        heartbeat_ms = STATUS_LED_HEARTBEAT_MIN_MS;
    }

    dev->heartbeat_ms      = heartbeat_ms;
    dev->heartbeat_enabled = (heartbeat_ms != 0U) ? 1U : 0U;
    dev->last_beat_ms      = 0U;
    return STATUS_LED_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : status_led_hold_run
 * 功能   : 让运行灯常亮或常灭（接管心跳）
 * 参数   : dev 设备指针；on 非 0 常亮，0 常灭
 * 返回   : LED_OK 成功；负数为错误码
 * 说明   : 会先关掉心跳，否则两处抢同一个灯会变成乱闪
 *----------------------------------------------------------------------------*/
int status_led_hold_run(status_led_t *dev, uint8_t on)
{
    if (dev == NULL)
    {
        return STATUS_LED_ERR_PARAM;
    }

    dev->heartbeat_enabled = 0U;
    dev->beat_level = (on != 0U) ? 1U : 0U;
    return led_set(LED_ID_RUN, on);
}


/*----------------------------------------------------------------------------
 * 函数名 : status_led_set_blink_code
 * 功能   : 设置故障灯闪几下
 * 参数   : dev 设备指针；code 次数
 * 返回   : STATUS_LED_OK 成功；STATUS_LED_ERR_PARAM 指针为空
 * 说明   : 换次数立即从头闪，否则用户看到的是半截次数没法数；code 为 0 表示常灭
 *----------------------------------------------------------------------------*/
int status_led_set_blink_code(status_led_t *dev, uint16_t code)
{
    if (dev == NULL)
    {
        return STATUS_LED_ERR_PARAM;
    }

    /* 换了次数就从头开始闪，否则用户看到的次数会是半截的，没法数 */
    dev->blink_code    = code;
    dev->blink_index   = 0U;
    dev->blink_rest    = 0U;
    dev->last_blink_ms = 0U;

    if (code == 0U)
    {
        (void)led_off(LED_ID_FAULT);
        dev->blink_level = 0U;
    }
    return STATUS_LED_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : status_led_get_beat_level
 * 功能   : 取心跳当前电平
 * 参数   : dev 设备指针
 * 返回   : 0 或 1；指针为空返回 0
 *----------------------------------------------------------------------------*/
uint8_t status_led_get_beat_level(const status_led_t *dev)
{
    if (dev == NULL)
    {
        return 0U;
    }
    return dev->beat_level;
}


/*----------------------------------------------------------------------------
 * 函数名 : status_led_get_blink_code
 * 功能   : 取当前闪码次数
 * 参数   : dev 设备指针
 * 返回   : 次数；指针为空返回 0
 *----------------------------------------------------------------------------*/
uint16_t status_led_get_blink_code(const status_led_t *dev)
{
    if (dev == NULL)
    {
        return 0U;
    }
    return dev->blink_code;
}

/*==============================================================================
 * 应用层便捷接口
 *
 * 单例封装：应用层不想持有 status_led_t 实例。
 * set_alarm(on)：告警时故障灯闪 3 下；解除时常灭。
 * heartbeat(now_ms)：运行灯 500ms 翻转一次，证明程序还在跑。
 *==============================================================================*/

static status_led_t s_singleton;
static uint8_t      s_singleton_ok = 0U;


/* 没人显式调过 status_led_init() 就自己补一次。
 * ★ 心跳是"程序还活着"的唯一肉眼指示，不该因为 App 漏了一行 init
 *   就彻底不亮 —— 那种故障比灯不亮本身还难查。 */
static void singleton_ensure(void)
{
    if ((s_singleton_ok == 0U) && (bsp_gpio_is_ready() != 0U))
    {
        if (status_led_init_dev(&s_singleton) == STATUS_LED_OK)
        {
            s_singleton_ok = 1U;
        }
    }
}


/*----------------------------------------------------------------------------
 * 函数名 : status_led_init
 * 功能   : 单例接口：初始化状态灯
 * 参数   : 无
 * 返回   : STATUS_LED_OK 成功；STATUS_LED_ERR_STATE 引脚未就绪
 *----------------------------------------------------------------------------*/
int status_led_init(void)
{
    int rc = status_led_init_dev(&s_singleton);
    s_singleton_ok = (rc == STATUS_LED_OK) ? 1U : 0U;
    return rc;
}


/*----------------------------------------------------------------------------
 * 函数名 : status_led_poll
 * 功能   : 单例接口：推进状态机
 * 参数   : now_ms 当前毫秒
 * 返回   : 1 有变化；0 无变化；未初始化返回负错误码
 * 说明   : 没人调过 init 时会自动补一次，心跳是「程序还活着」的唯一肉眼指示
 *----------------------------------------------------------------------------*/
int status_led_poll(uint32_t now_ms)
{
    singleton_ensure();
    if (s_singleton_ok == 0U)
    {
        return STATUS_LED_ERR_STATE;
    }
    return status_led_poll_dev(&s_singleton, now_ms);
}


/*----------------------------------------------------------------------------
 * 函数名 : status_led_set_alarm
 * 功能   : 单例接口：设置告警状态
 * 参数   : on 非 0 告警，0 解除
 * 返回   : STATUS_LED_OK 成功；未初始化返回负错误码
 * 说明   : 告警时故障灯闪 3 下，解除时常灭
 *----------------------------------------------------------------------------*/
int status_led_set_alarm(uint8_t on)
{
    singleton_ensure();
    if (s_singleton_ok == 0U)
    {
        return STATUS_LED_ERR_STATE;
    }
    /* 闪 3 下表示"有告警"，0 表示常灭 */
    return status_led_set_blink_code(&s_singleton, (on != 0U) ? 3U : 0U);
}


int status_led_heartbeat(uint32_t now_ms)
{
    singleton_ensure();
    if (s_singleton_ok == 0U)
    {
        return STATUS_LED_ERR_STATE;
    }

    /* ★ 复用 poll 那套心跳记账（dev->last_beat_ms），不要再存一个静态时间：
     *   否则 App 同时调 heartbeat() 和 poll() 时，运行灯会翻倍快地闪。 */
    (void)beat_step(&s_singleton, now_ms);
    return STATUS_LED_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : status_led_disable_heartbeat
 * 功能   : 单例接口：停掉运行灯心跳
 * 参数   : 无
 * 返回   : STATUS_LED_OK 成功；未初始化返回负错误码
 * 说明   : 运行灯 PF9 在本项目里复用作仓库照明灯（有人亮/无人灭），
 *            不能再让心跳翻转它，否则两边抢同一个引脚。
 *----------------------------------------------------------------------------*/
int status_led_disable_heartbeat(void)
{
    singleton_ensure();
    if (s_singleton_ok == 0U)
    {
        return STATUS_LED_ERR_STATE;
    }
    return status_led_set_heartbeat(&s_singleton, 0U);
}
