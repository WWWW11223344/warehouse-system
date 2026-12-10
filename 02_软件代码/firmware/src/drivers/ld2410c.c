/*==============================================================================
 * ld2410c.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : LD2410C 驱动实现（OUT 引脚消抖 + 保持时间；UART 预留）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/drivers/ · 器件驱动（只管时序，不做判断）
 * 作用：LD2410C 驱动实现（OUT 引脚消抖 + 保持时间；UART 预留）
 *==============================================================================*/

#include "ld2410c.h"
#include "bsp_gpio.h"
#include "bsp_uart.h"


/*----------------------------------------------------------------------------
 * 函数名 : ld2410c_init
 * 功能   : 初始化毫米波人体存在模块
 * 参数   : dev 设备指针
 * 返回   : LD2410C_OK 成功；LD2410C_ERR_PARAM/STATE 为错误码
 * 说明   : 按引脚实际电平定初值，避免开机先报无人再跳有人（上层会看到一次假跳变）
 *----------------------------------------------------------------------------*/
/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名）
 *============================================================================*/
#define LD2410C_SCRATCH_LEN          64U       /* 抽干缓冲时一次读的字节数 */
#define LD2410C_DRAIN_ROUNDS         16U       /* 一次 poll 最多抽几轮，防止万一死循环 */

int ld2410c_init(ld2410c_t *dev)
{
    if (dev == NULL)
    {
        return LD2410C_ERR_PARAM;
    }
    if (bsp_gpio_is_ready() == 0U)
    {
        return LD2410C_ERR_STATE;       /* 先跑 bsp_gpio_init() */
    }

    dev->initialized        = 1U;
    dev->valid              = 1U;
    dev->error_count        = 0U;
    dev->consecutive_errors = 0U;

    /* 上电先按引脚实际电平定初值，别硬写 0：
     * 否则开机那一下会先报"无人"再跳"有人"，上层看到一次假跳变。 */
    dev->raw_level          = bsp_gpio_ld_out_read();
    dev->stable_level       = dev->raw_level;
    dev->pending_level      = dev->raw_level;
    dev->presence = (dev->raw_level == (uint8_t)LD2410C_OUT_ACTIVE_HIGH)
        ? 1U : 0U;

    dev->pending_since_ms   = 0U;
    dev->stable_since_ms    = 0U;
    dev->presence_since_ms  = 0U;

    dev->debounce_ms        = LD2410C_DEBOUNCE_MS;
    dev->hold_ms            = LD2410C_HOLD_MS;
    dev->sample_period_ms   = LD2410C_SAMPLE_PERIOD_MS;
    dev->last_sample_ms     = 0U;
    dev->change_count       = 0U;
    dev->glitch_count       = 0U;
    dev->glitch_window_ms   = 0U;
    dev->glitch_alarm       = 0U;

    /* UART 部分不清空：bind 可能已经在 init 之前调过 */
    dev->uart_dropped       = 0U;
    if (dev->uart_rx == NULL)
    {
        dev->uart_bound = 0U;
    }

    return LD2410C_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : ld2410c_set_timing
 * 功能   : 设置消抖时间与无人保持时间
 * 参数   : dev 设备指针；debounce_ms 消抖毫秒；hold_ms 无人保持毫秒
 * 返回   : LD2410C_OK 成功；LD2410C_ERR_PARAM 指针为空
 * 说明   : 传 0 表示该参数用默认值
 *----------------------------------------------------------------------------*/
int ld2410c_set_timing(ld2410c_t *dev, uint32_t debounce_ms, uint32_t hold_ms)
{
    if (dev == NULL)
    {
        return LD2410C_ERR_PARAM;
    }

    dev->debounce_ms = (debounce_ms != 0U) ? debounce_ms : LD2410C_DEBOUNCE_MS;
    dev->hold_ms     = (hold_ms != 0U) ? hold_ms : LD2410C_HOLD_MS;
    return LD2410C_OK;
}


/*==============================================================================
 * 周期：采样 -> 消抖 -> 保持 -> 抖动率检查
 *==============================================================================*/
int ld2410c_poll(ld2410c_t *dev, uint32_t now_ms)
{
    uint8_t raw;
    uint8_t changed = 0U;

    if (dev == NULL)
    {
        return LD2410C_ERR_PARAM;
    }
    if (dev->initialized == 0U)
    {
        return LD2410C_ERR_STATE;
    }

    /* 降采样：50ms 一次够了，没必要每个调度周期都读引脚 */
    if ((now_ms - dev->last_sample_ms) < dev->sample_period_ms)
    {
        return 0;
    }
    dev->last_sample_ms = now_ms;

    raw = bsp_gpio_ld_out_read();
    dev->raw_level = raw;

    /*---- 消抖：新电平要连续保持 debounce_ms 才认账 ----*/
    if (raw != dev->stable_level)
    {
        dev->glitch_count++;            /* 和稳定值不一致，先记一笔 */

        if (raw != dev->pending_level)
        {
            dev->pending_level    = raw;        /* 换了个方向，重新计时 */
            dev->pending_since_ms = now_ms;
        }
        else if ((now_ms - dev->pending_since_ms) >= dev->debounce_ms)
        {
            dev->stable_level    = raw;         /* 保持够久，认了 */
            dev->stable_since_ms = now_ms;
            dev->change_count++;
        }
        else
        {
            /* 还在观察窗口里，什么都不做 */
        }
    }
    else
    {
        dev->pending_level    = raw;            /* 回到稳定值，取消待定 */
        dev->pending_since_ms = now_ms;
    }

    /*---- 有人/无人：只在"有人 -> 无人"这个方向上加保持时间 ----*/
    if (dev->stable_level == (uint8_t)LD2410C_OUT_ACTIVE_HIGH)
    {
        if (dev->presence == 0U)
        {
            dev->presence = 1U;
            dev->presence_since_ms = dev->stable_since_ms;
            changed = 1U;
        }
    }
    else if (dev->presence != 0U)
    {
        if ((now_ms - dev->stable_since_ms) >= dev->hold_ms)
        {
            dev->presence = 0U;
            changed = 1U;
        }
    }
    else
    {
        /* 本来就是无人，稳定电平也是无人：什么都不用做 */
    }

    /*---- 抖动率：悬空/接触不良的引脚会疯狂翻转 ----*/
    if ((now_ms - dev->glitch_window_ms) >= LD2410C_GLITCH_WINDOW_MS)
    {
        if (dev->glitch_count > LD2410C_GLITCH_LIMIT)
        {
            dev->glitch_alarm = 1U;     /* 引脚疑似悬空/线掉了 */
            dev->valid = 0U;
            dev->error_count++;
            dev->consecutive_errors++;
        }
        else
        {
            dev->glitch_alarm = 0U;
            dev->valid = 1U;
            dev->consecutive_errors = 0U;
        }
        dev->glitch_count     = 0U;
        dev->glitch_window_ms = now_ms;
    }

    return (changed != 0U) ? 1 : 0;
}


/*==============================================================================
 * 查询
 *==============================================================================*/
int ld2410c_get_presence(const ld2410c_t *dev)
{
    if (dev == NULL)
    {
        return 0;
    }
    return (dev->presence != 0U) ? 1 : 0;
}


/*----------------------------------------------------------------------------
 * 函数名 : ld2410c_get_raw_level
 * 功能   : 取最近一次采样到的引脚原始电平
 * 参数   : dev 设备指针
 * 返回   : 0 或 1；指针为空返回 0
 * 说明   : 未经消抖，只用于排查抖动
 *----------------------------------------------------------------------------*/
uint8_t ld2410c_get_raw_level(const ld2410c_t *dev)
{
    if (dev == NULL)
    {
        return 0U;
    }
    return dev->raw_level;
}


/*----------------------------------------------------------------------------
 * 函数名 : ld2410c_get_presence_ms
 * 功能   : 取本次「有人」已经持续多久
 * 参数   : dev 设备指针；now_ms 当前毫秒
 * 返回   : 持续毫秒数；当前无人返回 0
 * 说明   : 可以直接当作停留时长统计用
 *----------------------------------------------------------------------------*/
uint32_t ld2410c_get_presence_ms(const ld2410c_t *dev, uint32_t now_ms)
{
    if ((dev == NULL) || (dev->presence == 0U))
    {
        return 0U;
    }
    return now_ms - dev->presence_since_ms;
}


/*==============================================================================
 * UART 预留
 *==============================================================================*/
int ld2410c_uart_bind(ld2410c_t *dev, ring_buffer_t *rx_ring)
{
    if (dev == NULL)
    {
        return LD2410C_ERR_PARAM;
    }

    dev->uart_rx    = rx_ring;
    dev->uart_bound = (rx_ring != NULL) ? 1U : 0U;
    return LD2410C_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : ld2410c_uart_poll
 * 功能   : 把模块串口缓冲里的数据抽干
 * 参数   : dev 设备指针；now_ms 当前毫秒（本版未使用）
 * 返回   : LD2410C_OK
 * 说明   : 第一版不解析协议，只保证缓冲不被灌满——环满了会被上层误报成传感器故障
 *----------------------------------------------------------------------------*/
int ld2410c_uart_poll(ld2410c_t *dev, uint32_t now_ms)
{
    uint8_t scratch[LD2410C_SCRATCH_LEN];
    uint32_t nbytes;
    uint32_t guard = 0U;

    (void)now_ms;

    if (dev == NULL)
    {
        return LD2410C_ERR_PARAM;
    }

    /* 第一版不解析协议，只把缓冲抽干。
     * 模块在 256000 下持续往外发，不抽干的话 256 字节的环几毫秒就满，
     * 然后上层的"接收溢出"会报成传感器故障 —— 那是假故障。 */
    while (guard < LD2410C_DRAIN_ROUNDS)
    {
        nbytes = bsp_uart_read(BSP_UART_SENSOR, scratch,
            (uint32_t)sizeof(scratch));
        if (nbytes == 0U)
        {
            break;
        }
        dev->uart_dropped += nbytes;
        guard++;
    }

    return LD2410C_OK;
}
