/*==============================================================================
 * mosfet.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 风扇功率输出实现（开关 + 调速 + 关断时的电平回读自检）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/drivers/ · 器件驱动（只管时序，不做判断）
 * 作用：风扇功率输出实现（开关 + 调速 + 关断时的电平回读自检）
 *==============================================================================*/

#include "mosfet.h"
#include "bsp_gpio.h"


/*----------------------------------------------------------------------------
 * 函数名 : mosfet_init_dev
 * 功能   : 初始化风扇功率输出实例
 * 参数   : dev 设备指针
 * 返回   : MOSFET_OK 成功；MOSFET_ERR_PARAM/STATE 为错误码
 * 说明   : 先把占空比压到 0，上电就让风扇转起来是安全隐患
 *----------------------------------------------------------------------------*/
/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名）
 *============================================================================*/
#define MOSFET_DUTY_FULL             100U      /* 全速对应的占空比百分比 */

int mosfet_init_dev(mosfet_t *dev)
{
    if (dev == NULL)
    {
        return MOSFET_ERR_PARAM;
    }
    if (bsp_pwm_is_ready() == 0)
    {
        return MOSFET_ERR_STATE;        /* 先跑 bsp_pwm_init() */
    }

    /* ★ 先确保是关断态：bsp_pwm_init 里 CCR 已经是 0，这里再确认一次。
     *   上电就让风扇转起来是很糟糕的体验（也是安全隐患）。 */
    (void)bsp_pwm_set_duty(0U);

    dev->initialized        = 1U;
    dev->valid              = 1U;
    dev->error_count        = 0U;
    dev->consecutive_errors = 0U;
    dev->on                 = 0U;
    dev->duty               = 0U;
    dev->on_count           = 0U;
    dev->off_count          = 0U;
    dev->mismatch_count     = 0U;
    dev->last_change_ms     = 0U;

    return MOSFET_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : mosfet_set_duty_dev
 * 功能   : 设置风扇占空比
 * 参数   : dev 设备指针；duty_percent 0~100
 * 返回   : MOSFET_OK 成功；MOSFET_ERR_RANGE/STATE 为错误码
 * 说明   : 0 判为关断、非 0 判为开启，并分别累计开关次数
 *----------------------------------------------------------------------------*/
int mosfet_set_duty_dev(mosfet_t *dev, uint8_t duty_percent)
{
    int rc;

    if (dev == NULL)
    {
        return MOSFET_ERR_PARAM;
    }
    if (dev->initialized == 0U)
    {
        return MOSFET_ERR_STATE;
    }
    if (duty_percent > BSP_PWM_DUTY_MAX)
    {
        dev->error_count++;
        dev->consecutive_errors++;
        return MOSFET_ERR_RANGE;
    }

    rc = bsp_pwm_set_duty(duty_percent);
    if (rc != BSP_PWM_OK)
    {
        dev->error_count++;
        dev->consecutive_errors++;
        dev->valid = 0U;
        return (rc == BSP_PWM_ERR_RANGE) ? MOSFET_ERR_RANGE : MOSFET_ERR_STATE;
    }

    if ((duty_percent > 0U) && (dev->on == 0U))
    {
        dev->on = 1U;
        dev->on_count++;
    }
    else if ((duty_percent == 0U) && (dev->on != 0U))
    {
        dev->on = 0U;
        dev->off_count++;
    }

    dev->duty = duty_percent;
    dev->valid = 1U;
    dev->consecutive_errors = 0U;
    return MOSFET_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : mosfet_set_dev
 * 功能   : 开关风扇（全速或停转）
 * 参数   : dev 设备指针；on 非 0 全速，0 停转
 * 返回   : 同 mosfet_set_duty_dev()
 * 说明   : 内部换算成占空比 100 与 0 再走调速那一条路
 *----------------------------------------------------------------------------*/
int mosfet_set_dev(mosfet_t *dev, uint8_t on)
{
    if (on != 0U)
    {
        return mosfet_set_duty_dev(dev, MOSFET_DUTY_FULL);
    }
    return mosfet_set_duty_dev(dev, 0U);
}


/*==============================================================================
 * 输出回读自检
 *
 * ★ 关于"回读"的一个坑：PWM 在跑的时候引脚是 1kHz 的方波，
 *   随便读一次 IDR 得到 0 还是 1 完全看运气，拿它跟"应该为高"比对
 *   会一直误报。所以：
 *     · duty == 0  → 输出是静态电平，这时才做电平回读；
 *     · duty > 0   → 靠 bsp_pwm_poll() 查 CCR/CEN 来判断输出还在不在。
 *==============================================================================*/
int mosfet_poll_dev(mosfet_t *dev, uint32_t now_ms)
{
    int rc;
    uint8_t expect;

    (void)now_ms;

    if (dev == NULL)
    {
        return MOSFET_ERR_PARAM;
    }
    if (dev->initialized == 0U)
    {
        return MOSFET_ERR_STATE;
    }

    rc = bsp_pwm_poll(bsp_pwm_get(), now_ms);
    if (rc != 0)
    {
        dev->valid = 0U;
        dev->error_count++;
        dev->consecutive_errors++;
        return 1;
    }

    if (dev->duty == 0U)
    {
        /* 关断态应当是"非有效电平" */
        expect = (uint8_t)(1U - (uint8_t)MOSFET_ACTIVE_HIGH);
        if (bsp_gpio_pwr_out_level() != expect)
        {
            dev->mismatch_count++;
            dev->error_count++;
            dev->consecutive_errors++;
            dev->valid = 0U;
            return 1;
        }
    }

    dev->valid = 1U;
    dev->consecutive_errors = 0U;
    return 0;
}


/*----------------------------------------------------------------------------
 * 函数名 : mosfet_is_on_dev
 * 功能   : 查询风扇是否在转
 * 参数   : dev 设备指针
 * 返回   : 1 在转；0 停转或指针为空
 * 说明   : 判据是占空比非 0，不是回读引脚
 *----------------------------------------------------------------------------*/
uint8_t mosfet_is_on_dev(const mosfet_t *dev)
{
    if (dev == NULL)
    {
        return 0U;
    }
    return dev->on;
}


/*----------------------------------------------------------------------------
 * 函数名 : mosfet_get_duty_dev
 * 功能   : 取风扇当前占空比
 * 参数   : dev 设备指针
 * 返回   : 0~100；指针为空返回 0
 *----------------------------------------------------------------------------*/
uint8_t mosfet_get_duty_dev(const mosfet_t *dev)
{
    if (dev == NULL)
    {
        return 0U;
    }
    return dev->duty;
}

/*==============================================================================
 * 无参单例封装（应用层用）
 *
 * 应用层只关心"开/关风扇"，不想自己持有实例。
 * 这里用一个静态实例，引脚和极性都从 bsp_gpio.h / bsp_pwm.h 的宏来。
 * 原有的结构体指针 API 保留（*_dev 后缀），两套互不影响。
 *==============================================================================*/

static mosfet_t s_singleton;
static uint8_t  s_singleton_ok = 0U;

int mosfet_init(void)
{
    int rc = mosfet_init_dev(&s_singleton);
    s_singleton_ok = (rc == MOSFET_OK) ? 1U : 0U;
    return rc;
}

/*----------------------------------------------------------------------------
 * 函数名 : mosfet_set
 * 功能   : 单例接口：开关风扇
 * 参数   : on 非 0 全速，0 停转
 * 返回   : MOSFET_OK 成功；未初始化返回 MOSFET_ERR_STATE
 *----------------------------------------------------------------------------*/
int mosfet_set(uint8_t on)
{
    if (s_singleton_ok == 0U)
    {
        return MOSFET_ERR_STATE;
    }
    return mosfet_set_dev(&s_singleton, on);
}

/*----------------------------------------------------------------------------
 * 函数名 : mosfet_set_duty
 * 功能   : 单例接口：设置风扇占空比
 * 参数   : duty_percent 0~100
 * 返回   : MOSFET_OK 成功；未初始化返回 MOSFET_ERR_STATE
 *----------------------------------------------------------------------------*/
int mosfet_set_duty(uint8_t duty_percent)
{
    if (s_singleton_ok == 0U)
    {
        return MOSFET_ERR_STATE;
    }
    return mosfet_set_duty_dev(&s_singleton, duty_percent);
}

/*----------------------------------------------------------------------------
 * 函数名 : mosfet_poll
 * 功能   : 单例接口：输出自检
 * 参数   : now_ms 当前毫秒
 * 返回   : 0 正常；非 0 表示本次查出异常（已记账）
 * 说明   : 只有占空比为 0 时才回读引脚电平——PWM 在跑时引脚是方波，读一次没有意义
 *----------------------------------------------------------------------------*/
int mosfet_poll(uint32_t now_ms)
{
    if (s_singleton_ok == 0U)
    {
        return MOSFET_ERR_STATE;
    }
    return mosfet_poll_dev(&s_singleton, now_ms);
}

/*----------------------------------------------------------------------------
 * 函数名 : mosfet_is_on
 * 功能   : 单例接口：查询风扇是否在转
 * 参数   : 无
 * 返回   : 1 在转；0 停转
 *----------------------------------------------------------------------------*/
uint8_t mosfet_is_on(void)
{
    return mosfet_is_on_dev(&s_singleton);
}

/*----------------------------------------------------------------------------
 * 函数名 : mosfet_get_duty
 * 功能   : 单例接口：取当前占空比
 * 参数   : 无
 * 返回   : 0~100
 *----------------------------------------------------------------------------*/
uint8_t mosfet_get_duty(void)
{
    return mosfet_get_duty_dev(&s_singleton);
}
