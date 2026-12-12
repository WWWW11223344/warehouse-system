/*==============================================================================
 * app_control.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 规则实现：滞回(30/28°C) + 持续时间(3s/5s) + 告警状态机
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/app/ · 业务逻辑（与 RTOS 无关，纯回调式）
 * 作用：规则实现：滞回(30/28°C) + 持续时间(3s/5s) + 告警状态机
 *
 * 【只读快照 + 只下请求】不碰驱动，不碰寄存器值 —— 输出全交给 actuator_manager
 *==============================================================================*/

#include "app_control.h"
#include "sensor_manager.h"
#include "actuator_manager.h"
#include "status_led.h"
#include "reg_map.h"
#include "health.h"

#define APP_LAMP_HOLD_MS        1000U   /* 照明灯去抖：新状态要稳定 1s 才动作 */

/*==============================================================================
 * 状态
 *==============================================================================*/
static app_state_t s_state;
static uint8_t     s_high_timing;       /* 正在数"高温持续" */
static uint8_t     s_low_timing;
static uint32_t    s_high_since;
static uint32_t    s_low_since;
static uint16_t    s_alarm_count;

static uint8_t     s_lamp_on;           /* 照明灯当前下发状态 */
static uint8_t     s_lamp_pending;      /* 待确认的目标状态 */
static uint32_t    s_lamp_since;        /* 目标状态从何时开始 */


/*==============================================================================
 * 进入告警：蜂鸣器立刻响，并锁死
 *==============================================================================*/
static void enter_alarm(void)
{
    if (s_state != APP_STATE_ALARM)
    {
        s_alarm_count++;
    }
    s_state       = APP_STATE_ALARM;
    s_high_timing = 0U;                 /* 温控计时作废 */
    s_low_timing  = 0U;

    actuator_manager_set_alarm_lock(1U);                    /* 先锁，再下请求 */
    actuator_manager_request_buzzer(ACT_SRC_ALARM, 1U);
    actuator_manager_request_alarm_led(ACT_SRC_ALARM, 1U);
    reg_map_set_alarm(1U);                                  /* 上报 ALARM 位给主站 */
}


/*==============================================================================
 * 退出告警：只能由人工复位触发
 *==============================================================================*/
static void exit_alarm(void)
{
    s_state = APP_STATE_NORMAL;

    actuator_manager_set_alarm_lock(0U);
    actuator_manager_request_buzzer(ACT_SRC_ALARM, 0U);
    actuator_manager_request_alarm_led(ACT_SRC_ALARM, 0U);
    reg_map_set_alarm(0U);                                  /* 清 ALARM 位 */
}


/*==============================================================================
 * 初始化
 *==============================================================================*/
void app_control_init(void)
{
    s_state        = APP_STATE_NORMAL;
    s_high_timing  = 0U;
    s_low_timing   = 0U;
    s_high_since   = 0U;
    s_low_since    = 0U;
    s_alarm_count  = 0U;
    s_lamp_on      = 0U;
    s_lamp_pending = 0U;
    s_lamp_since   = 0U;
}


/*==============================================================================
 * 周期任务体
 *==============================================================================*/
void app_control_step(uint32_t now_ms)
{
    sensor_manager_snapshot_t snap;

    health_report(HEALTH_MOD_CONTROL, now_ms);

    if (sensor_manager_get_snapshot(&snap) != 0)
    {
        return;
    }

    /*--------------------------------------------------------------------------
     * 0) 在场指示联动：有人亮绿灯、无人灭（DS1 绿灯 = PF10）
     *
     * 放在所有 return 之前：消防告警、人工复位、温度无效这几个分支都会提前
     * return，照明不能跟着被跳过 —— 出事时更需要看清仓库。
     *
     * presence_valid=0 按【无人】处理：宁可灭灯，也不能因为雷达掉线让灯
     * 一直亮着骗人。
     *------------------------------------------------------------------------*/
    {
        uint8_t want = 0U;

        if ((snap.presence_valid != 0U) && (snap.presence != 0U))
        {
            want = 1U;
        }
        if (want != s_lamp_pending)
        {
            s_lamp_pending = want;
            s_lamp_since   = now_ms;
        }
        if ((s_lamp_pending != s_lamp_on)
            && ((uint32_t)(now_ms - s_lamp_since) >= APP_LAMP_HOLD_MS))
        {
            s_lamp_on = s_lamp_pending;
            actuator_manager_request_lamp(ACT_SRC_LOCAL, s_lamp_on);
        }
    }

    /*--------------------------------------------------------------------------
     * 1) 人工复位
     *
     * ★ 只在烟雾已消失时受理。烟雾还在就按复位，等于要求"把火警静音"——
     *   这里不受理（下一步会立刻重新进入告警，按了也没用，不如直接忽略）。
     *------------------------------------------------------------------------*/
    if (reg_map_take_alarm_reset() != 0)
    {
        if (snap.smoke == 0U)
        {
            exit_alarm();
        }
    }

    /*--------------------------------------------------------------------------
     * 2) 消防：最高优先级，烟雾=1 立即动作，不做任何延时确认
     *------------------------------------------------------------------------*/
    if (snap.smoke != 0U)
    {
        enter_alarm();
        return;                     /* 告警态冻结温控规则：风扇目标保持不动 */
    }

    /*--------------------------------------------------------------------------
     * 3) 烟雾已消失但还没人工复位：维持告警（告警必须人工确认）
     *------------------------------------------------------------------------*/
    if (s_state == APP_STATE_ALARM)
    {
        return;
    }

    /*--------------------------------------------------------------------------
     * 4) 温控滞回
     *
     * ★ 温度来自 WS231（RS485），没人注入时 temp_valid=0。
     *   此时宁可不动作 —— 占位值 0（0.0°C）会被当成"很冷"，
     *   反而把已经在转的风扇关掉，比不动作危险得多。
     *------------------------------------------------------------------------*/
    if (snap.temp_valid == 0U)
    {
        return;
    }

    if (snap.temp_x10 >= (int16_t)APP_TEMP_ON_X10)
    {
        s_low_timing = 0U;

        if (s_high_timing == 0U)
        {
            s_high_timing = 1U;
            s_high_since  = now_ms;
            s_state       = APP_STATE_HIGH_TEMP_PENDING;    /* 高温待确认 */
        }
        if ((uint32_t)(now_ms - s_high_since) >= APP_TEMP_ON_HOLD_MS)
        {
            actuator_manager_request_fan(ACT_SRC_LOCAL, 1U);
            s_state = APP_STATE_NORMAL;                     /* 风扇开了，回正常态 */
        }

    }
    else if (snap.temp_x10 <= (int16_t)APP_TEMP_OFF_X10)
    {
        s_high_timing = 0U;

        if (s_state == APP_STATE_HIGH_TEMP_PENDING)
        {
            s_state = APP_STATE_NORMAL;     /* 没数满 3s 就掉下来：取消待确认 */
        }
        if (s_low_timing == 0U)
        {
            s_low_timing = 1U;
            s_low_since  = now_ms;
        }
        if ((uint32_t)(now_ms - s_low_since) >= APP_TEMP_OFF_HOLD_MS)
        {
            actuator_manager_request_fan(ACT_SRC_LOCAL, 0U);
        }

    }
    else
    {
        /* 回差区间 28~30°C：保持现状，两个计时清零（不算"持续"） */
        s_high_timing = 0U;
        s_low_timing  = 0U;
        if (s_state == APP_STATE_HIGH_TEMP_PENDING)
        {
            s_state = APP_STATE_NORMAL;
        }
    }
}


/*==============================================================================
 * 查询
 *==============================================================================*/
app_state_t app_control_get_state(void)
{
    return s_state;
}

/*----------------------------------------------------------------------------
 * 函数名 : app_control_is_alarm
 * 功能   : 判断当前是否处于告警态
 * 参数   : 无
 * 返回   : 1 告警；0 正常
 *----------------------------------------------------------------------------*/
uint8_t app_control_is_alarm(void)
{
    return (s_state == APP_STATE_ALARM) ? 1U : 0U;
}

/*----------------------------------------------------------------------------
 * 函数名 : app_control_get_alarm_count
 * 功能   : 取累计告警次数
 * 参数   : 无
 * 返回   : 告警计数
 *----------------------------------------------------------------------------*/
uint16_t app_control_get_alarm_count(void)
{
    return s_alarm_count;
}
