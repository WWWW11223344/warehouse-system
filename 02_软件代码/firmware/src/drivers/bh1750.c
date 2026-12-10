/*==============================================================================
 * bh1750.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : BH1750 光照传感器驱动实现（连续高分辨率，非阻塞读数）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/drivers/ · 器件驱动（只管时序，不做判断）
 * 作用：BH1750 光照传感器驱动实现（连续高分辨率，非阻塞读数）
 *==============================================================================*/

#include "bh1750.h"
#include "bsp_i2c.h"


/* 指令集（BH1750 没有寄存器地址，写一个字节就是命令） */
#define BH1750_CMD_POWER_ON     0x01U
#define BH1750_CMD_POWER_OFF    0x00U
#define BH1750_CMD_RESET        0x07U
#define BH1750_CMD_CONT_H_RES   0x10U   /* 连续高分辨率，1lx，约 120ms 一次 */

/* 原始值 0xFFFF = 溢出/未测完，不是光照 */
#define BH1750_RAW_OVERFLOW     0xFFFFU

/* 连续错误低于这个数就算"还能信"（真正的故障判定在 app 层） */
#define BH1750_HEALTHY_MAX_CONSEC   3U


/* 发一条单字节命令 */
static int send_cmd(bh1750_t *dev, uint8_t cmd)
{
    return bsp_i2c_write(dev->addr, &cmd, 1U);
}


/*==============================================================================
 * 起一次测量：上电 -> 复位 -> 连续高分辨率，然后记账等 ≥120ms
 *
 * ★ 这里是"下命令"，不是"等结果"：等待交给 poll，绝不 Delay。
 *==============================================================================*/
static int sensor_start(bh1750_t *dev, uint32_t now_ms)
{
    int rc;

    rc = send_cmd(dev, BH1750_CMD_POWER_ON);
    if (rc != BSP_I2C_OK)
    {
        return rc;
    }

    rc = send_cmd(dev, BH1750_CMD_RESET);
    if (rc != BSP_I2C_OK)
    {
        return rc;
    }

    rc = send_cmd(dev, BH1750_CMD_CONT_H_RES);
    if (rc != BSP_I2C_OK)
    {
        return rc;
    }

    dev->ready_at_ms = now_ms + BH1750_MEASURE_WAIT_MS;
    dev->state = (uint8_t)BH1750_STATE_SETTLING;
    return BSP_I2C_OK;
}


/*==============================================================================
 * 失败记账
 *
 * 连错若干次就重下初始化命令：器件掉电重启、I2C 卡过之后，
 * 光发读命令它是不会回话的，必须先把它拉回连续测量模式。
 * ★ consecutive_errors 不清零 —— 上层就是用"连续失败 ≥3 次"判故障的。
 *==============================================================================*/
static void on_error(bh1750_t *dev, uint32_t now_ms, int err)
{
    dev->last_error = (int32_t)err;
    dev->error_count++;
    dev->consecutive_errors++;
    dev->valid = 0U;

    if ((dev->consecutive_errors % BH1750_RECOVER_AFTER_ERRORS) == 0U)
    {
        if (sensor_start(dev, now_ms) == BSP_I2C_OK)
        {
            dev->recover_count++;
        }
    }
}


/*==============================================================================
 * 读一次（非阻塞，读的是器件"现在"的最新值）
 *==============================================================================*/
static int read_now(bh1750_t *dev, uint32_t now_ms)
{
    uint8_t buf[2];
    int rc;

    /* ★ 这里必须是 read_direct，不能是 read_regs：
     *   BH1750 根本没有"寄存器地址"这一层，时序就是
     *   START + 地址+读 + 读 2 字节 + STOP。
     *   多发一个字节它会不认，读回来是 0xFFFF。 */
    rc = bsp_i2c_read_direct(dev->addr, buf, 2U);
    if (rc != BSP_I2C_OK)
    {
        on_error(dev, now_ms, rc);
        return BH1750_ERR_I2C;
    }

    dev->raw = (uint16_t)(((uint16_t)buf[0] << 8) | (uint16_t)buf[1]);

    if (dev->raw == BH1750_RAW_OVERFLOW)
    {
        on_error(dev, now_ms, BH1750_ERR_DATA);
        return BH1750_ERR_DATA;
    }

    /* lux = 原始值 / 1.2，改成整数运算就是 *5/6（不用浮点，也不用除法器） */
    dev->lux = (uint16_t)(((uint32_t)dev->raw * 5U) / 6U);

    dev->valid = 1U;
    dev->consecutive_errors = 0U;
    dev->ok_count++;
    dev->last_ok_ms = now_ms;
    dev->last_error = 0;

    /* ★★ 2026-10-10 修复：这里原来写的是 `return 1;`
     *
     *   但本驱动头文件【明确约定】：
     *       #define BH1750_OK   0    // poll 返回 0 = 读到新数据了
     *       "返回：0 = 读到新数据；BH1750_BUSY = 还在测量；其他负数 = 错误。"
     *
     *   返回 1 的后果（sensor_manager.c 按约定判断 r == 0）：
     *       if (r == 0)                    → 不成立
     *       else if (r < 0 && r != -2)     → 也不成立
     *       else                           → 每次走这里，"保持现状"
     *   → light_valid 永远是 0 → 光照永远读不到（显示 0 lx(旧)）
     *
     *   ★ 自测（hw_selftest.c）之所以正常，是因为它【忽略 poll 的返回值】，
     *     改用 bh1750_read() + valid 标志判断 —— 所以掩盖了这个 Bug。
     *
     *   这是本项目"返回值语义不一致"类错误的第三次：
     *     ① bsp_uart_read_byte() == 1（应为 == BSP_UART_OK）
     *     ② bsp_rs485_send() == 8（应为 == BSP_RS485_OK）
     *     ③ 本次：read_now() return 1（应为 return BH1750_OK）
     */
    return BH1750_OK;
}


/*==============================================================================
 * 初始化
 *==============================================================================*/
int bh1750_init(bh1750_t *dev)
{
    int rc;

    if (dev == NULL)
    {
        return BH1750_ERR_PARAM;
    }
    if (bsp_i2c_is_ready() == 0)
    {
        return BH1750_ERR_STATE;        /* 先跑 bsp_i2c_init() */
    }

    dev->initialized        = 1U;
    dev->valid              = 0U;
    dev->error_count        = 0U;
    dev->consecutive_errors = 0U;
    dev->raw                = 0U;
    dev->lux                = 0U;
    dev->ok_count           = 0U;
    dev->recover_count      = 0U;
    dev->state              = (uint8_t)BH1750_STATE_SETTLING;
    dev->last_try_ms        = 0U;
    dev->last_ok_ms         = 0U;
    dev->ready_at_ms        = 0U;
    dev->interval_ms        = BH1750_READ_INTERVAL_MS;
    dev->addr               = BH1750_I2C_ADDR;
    dev->last_error         = 0;

    rc = sensor_start(dev, 0U);
    if (rc != BSP_I2C_OK)
    {
        /* 器件不在：照样"就绪"，把故障交给上层（valid=0 + 连续错误计数） */
        dev->consecutive_errors = 1U;
        dev->error_count        = 1U;
        dev->last_error         = (int32_t)rc;
        dev->ready_at_ms        = BH1750_MEASURE_WAIT_MS;
    }

    return BH1750_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : bh1750_trigger
 * 功能   : 手动触发一次测量：重新下发上电/复位/连续高分辨率三条命令
 * 参数   : dev 设备指针；now_ms 当前毫秒
 * 返回   : BH1750_OK 成功；BH1750_ERR_PARAM/STATE/I2C 为错误码
 * 说明   : 只下命令不等结果，结果由 bh1750_poll() 在 120ms 后取
 *----------------------------------------------------------------------------*/
int bh1750_trigger(bh1750_t *dev, uint32_t now_ms)
{
    if (dev == NULL)
    {
        return BH1750_ERR_PARAM;
    }
    if (dev->initialized == 0U)
    {
        return BH1750_ERR_STATE;
    }

    if (sensor_start(dev, now_ms) != BSP_I2C_OK)
    {
        return BH1750_ERR_I2C;
    }
    return BH1750_OK;
}


/*==============================================================================
 * 周期
 *==============================================================================*/
int bh1750_poll(bh1750_t *dev, uint32_t now_ms)
{
    if (dev == NULL)
    {
        return BH1750_ERR_PARAM;
    }
    if (dev->initialized == 0U)
    {
        return BH1750_ERR_STATE;
    }

    if (dev->state == (uint8_t)BH1750_STATE_SETTLING)
    {
        /* 用有符号差值判"到点了没"：计数器回绕时也不会算错 */
        if ((int32_t)(now_ms - dev->ready_at_ms) < 0)
        {
            return BH1750_BUSY;         /* 还在等转换，先干别的去 */
        }
        dev->state = (uint8_t)BH1750_STATE_READY;
        dev->last_try_ms = now_ms;
        return BH1750_BUSY;
    }

    if (dev->state != (uint8_t)BH1750_STATE_READY)
    {
        return BH1750_BUSY;
    }

    if ((now_ms - dev->last_try_ms) < dev->interval_ms)
    {
        return BH1750_BUSY;             /* 还没到下一次读的时间 */
    }
    dev->last_try_ms = now_ms;

    return read_now(dev, now_ms);
}


/*==============================================================================
 * 查询
 *==============================================================================*/
int bh1750_read(bh1750_t *dev, uint16_t *lux)
{
    if ((dev == NULL) || (lux == NULL))
    {
        return BH1750_ERR_PARAM;
    }
    if (dev->valid == 0U)
    {
        return BH1750_ERR_STATE;        /* 没有有效值，lux 里只有旧值 */
    }

    *lux = dev->lux;
    return BH1750_OK;
}


uint8_t bh1750_is_valid(const bh1750_t *dev)
{
    if (dev == NULL)
    {
        return 0U;
    }
    return dev->valid;
}


/*----------------------------------------------------------------------------
 * 函数名 : bh1750_get_lux
 * 功能   : 取最近一次转换成功的光照值
 * 参数   : dev 设备指针
 * 返回   : 光照值 lx；指针为空返回 0
 * 说明   : 不做有效性判断，要判有效性请用 bh1750_is_valid() 或 bh1750_is_healthy()
 *----------------------------------------------------------------------------*/
uint16_t bh1750_get_lux(const bh1750_t *dev)
{
    if (dev == NULL)
    {
        return 0U;
    }
    return dev->lux;
}


/* 健康 = 有有效值 且 连续错误没到阈值。
 * ★ 这里只是"还能不能信这个值"的查询，不是业务故障判定：
 *   到底几次失败算故障（连续 3 次）由 app 层的 sensor_manager 决定。 */
uint8_t bh1750_is_healthy(const bh1750_t *dev)
{
    if (dev == NULL)
    {
        return 0U;
    }
    if (dev->valid == 0U)
    {
        return 0U;
    }
    return (dev->consecutive_errors < BH1750_HEALTHY_MAX_CONSEC) ? 1U : 0U;
}
