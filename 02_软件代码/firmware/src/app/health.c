/*==============================================================================
 * health.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 心跳实现：各任务上报 -> 汇总检查 -> 喂狗或置故障
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/app/ · 业务逻辑（与 RTOS 无关，纯回调式）
 * 作用：心跳实现：各任务上报 -> 汇总检查 -> 喂狗或置故障
 *
 * 【时序要求】health_step 必须排在所有任务之后（主循环里最后跑），
 *   否则它检查到的是上一轮的心跳，会晚一个周期才发现卡死。
 *==============================================================================*/

#include "health.h"
#include "reg_map.h"
#include "watchdog.h"
#include "status_led.h"

/*==============================================================================
 * 状态
 *==============================================================================*/
static uint32_t s_last_report[HEALTH_MOD_COUNT];
static uint8_t  s_reported[HEALTH_MOD_COUNT];
static uint32_t s_required;
static uint8_t  s_ok;
static uint32_t s_timeout_count;
static uint8_t  s_boot_iwdg;


/*==============================================================================
 * 心跳故障的清除：只在故障码还是自己登记的 WATCHDOG 时才清
 *==============================================================================*/
static void watchdog_fault_clear(void)
{
    uint16_t cur = FAULT_NONE;

    if (reg_map_read(REG_FAULT_CODE, &cur) != 0)
    {
        return;
    }
    if (cur == FAULT_WATCHDOG)
    {
        reg_map_set_fault(FAULT_NONE);
    }
}


/*==============================================================================
 * 初始化
 *==============================================================================*/
void health_init(void)
{
    for (uint32_t i = 0U; i < HEALTH_MOD_COUNT; i++)
    {
        s_last_report[i] = 0U;
        s_reported[i]    = 0U;
    }
    s_required      = HEALTH_REQUIRE_DEFAULT;
    s_ok            = 0U;
    s_timeout_count = 0U;

    /* ★ 上电读一次：1 说明上次是跑飞被看门狗救回来的，值得打印出来查 */
    s_boot_iwdg = watchdog_was_reset();
}


/*==============================================================================
 * 上报
 *==============================================================================*/
void health_report(health_module_t id, uint32_t now_ms)
{
    if ((uint32_t)id >= HEALTH_MOD_COUNT)
    {
        return;
    }
    s_last_report[id] = now_ms;
    s_reported[id]    = 1U;             /* 报过一次才算"接入调度" */
}


/*==============================================================================
 * 设置必需模块
 *==============================================================================*/
void health_set_required(uint32_t mask)
{
    s_required = mask & HEALTH_REQUIRE_ALL;
}


/*==============================================================================
 * 周期任务体
 *==============================================================================*/
void health_step(uint32_t now_ms)
{
    uint8_t all_fresh = 1U;

    /* 2026-12-11 删除：这里原来每 500ms 调一次 status_led_heartbeat()，
     * 把 RUN 灯翻来翻去。而 RUN 灯（DS1 绿灯 PF10）已改作在场指示灯，
     * 心跳会让它一直闪，故取消。系统存活由 5 秒一行的串口日志体现。 */

    for (uint32_t i = 0U; i < HEALTH_MOD_COUNT; i++)
    {
        if ((s_required & (1U << i)) == 0U)
        {
            continue;                   /* 没要求它报，跳过 */
        }
        /* 一次都没报过（上电初期）也算超时：宁可不喂狗，等它第一次报 */
        if (s_reported[i] == 0U)
        {
            all_fresh = 0U;
            break;
        }
        /* ★ 有符号差值，回绕安全 */
        if ((int32_t)(now_ms - s_last_report[i]) > (int32_t)HEALTH_TIMEOUT_MS)
        {
            all_fresh = 0U;
            break;
        }
    }

    if (all_fresh != 0U)
    {
        s_ok = 1U;
        watchdog_fault_clear();
        watchdog_feed(now_ms);
    }
    else
    {
        s_ok = 0U;
        s_timeout_count++;

        /* ★ 置故障码 + 停止喂狗：让 IWDG 到点复位，把卡死的系统拉回来。
         *   故障码是给主站看的，复位后主站读到 FAULT_WATCHDOG 才知道原因。 */
        reg_map_set_fault(FAULT_WATCHDOG);
    }
}


/*==============================================================================
 * 查询
 *==============================================================================*/
uint8_t health_is_ok(void)
{
    return s_ok;
}

/*----------------------------------------------------------------------------
 * 函数名 : health_get_timeout_count
 * 功能   : 取任务超时累计次数
 * 参数   : 无
 * 返回   : 超时计数
 *----------------------------------------------------------------------------*/
uint32_t health_get_timeout_count(void)
{
    return s_timeout_count;
}

/*----------------------------------------------------------------------------
 * 函数名 : health_last_boot_was_watchdog
 * 功能   : 判断上次复位是否由看门狗引起
 * 参数   : 无
 * 返回   : 1 是；0 否
 * 说明   : 用于上电后上报异常重启，区分掉电与跑飞
 *----------------------------------------------------------------------------*/
uint8_t health_last_boot_was_watchdog(void)
{
    return s_boot_iwdg;
}
