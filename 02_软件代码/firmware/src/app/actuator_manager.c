/*==============================================================================
 * actuator_manager.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 执行器实现：请求 -> 校验 -> 调驱动 -> 同步 reg_map
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/app/ · 业务逻辑（与 RTOS 无关，纯回调式）
 * 作用：执行器实现：请求 -> 校验 -> 调驱动 -> 同步 reg_map
 *
 * 【分层】只调 drivers 的 mosfet/buzzer，寄存器操作全部走 reg_map
 *==============================================================================*/

#include "actuator_manager.h"
#include "mosfet.h"
#include "buzzer.h"
#include "reg_map.h"
#include "health.h"

/*==============================================================================
 * 状态
 *==============================================================================*/
static uint8_t  s_fan_target;
static uint8_t  s_fan_actual;
static uint8_t  s_fan_hold_started;     /* 0 = 还没动过，第一次改变不设门槛 */
static uint32_t s_fan_changed_ms;

static uint8_t  s_buzzer_target;
static uint8_t  s_buzzer_actual;

static uint8_t  s_alarm_lock;           /* 1 = 告警中，云端的关命令一律忽略 */
static uint8_t  s_fan_ok;               /* mosfet 初始化失败就不再驱动它 */


/*==============================================================================
 * 初始化：★ 上电先把输出给到"关"再让驱动去配模式，避免上电瞬间风扇转一下
 *==============================================================================*/
void actuator_manager_init(void)
{
    s_fan_target        = 0U;
    s_fan_actual        = 0U;
    s_fan_hold_started  = 0U;
    s_fan_changed_ms    = 0U;
    s_buzzer_target     = 0U;
    s_buzzer_actual     = 0U;
    s_alarm_lock        = 0U;

    s_fan_ok = (mosfet_init() == 0) ? 1U : 0U;
    (void)buzzer_init();

    if (s_fan_ok != 0U)
    {
        mosfet_set(0U);
    }
    else
    {
        /* 功率输出没配上，报风扇故障（否则主站查不出为什么风扇不动） */
        reg_map_set_fault(FAULT_FAN);
    }
    buzzer_set(0U);

    reg_map_commit_fan_state(0U);
}


/*==============================================================================
 * 请求：目标态
 *==============================================================================*/
void actuator_manager_request_fan(actuator_src_t src, uint8_t on)
{
    /* 告警期间冻结：温控和云端都改不了风扇（消防 > 温控 > 云端） */
    if ((s_alarm_lock != 0U) && (src != ACT_SRC_ALARM))
    {
        return;
    }
    s_fan_target = (on != 0U) ? 1U : 0U;
}

/*----------------------------------------------------------------------------
 * 函数名 : actuator_manager_request_buzzer
 * 功能   : 请求切换蜂鸣器状态
 * 参数   : src 请求来源；on 非 0 为响
 * 返回   : 无
 * 说明   : 告警锁定期间，非告警来源关不掉蜂鸣器
 *----------------------------------------------------------------------------*/
void actuator_manager_request_buzzer(actuator_src_t src, uint8_t on)
{
    if ((s_alarm_lock != 0U) && (src != ACT_SRC_ALARM))
    {
        return;     /* ★ 告警态下云端命令关不掉蜂鸣器 */
    }
    s_buzzer_target = (on != 0U) ? 1U : 0U;
}

void actuator_manager_set_alarm_lock(uint8_t lock)
{
    s_alarm_lock = (lock != 0U) ? 1U : 0U;
}


/*==============================================================================
 * 周期任务体
 *==============================================================================*/
void actuator_manager_step(uint32_t now_ms)
{
    uint8_t cmd = 0U;

    health_report(HEALTH_MOD_ACTUATOR, now_ms);

    /*--------------------------------------------------------------------------
     * 1) 取云端命令
     *    协议层只置标志不干活，这里取走并转成"请求"
     *------------------------------------------------------------------------*/
    if (reg_map_take_fan_cmd(&cmd) != 0)
    {
        actuator_manager_request_fan(ACT_SRC_CLOUD, cmd);
    }
    if (reg_map_take_buzzer_cmd(&cmd) != 0)
    {
        actuator_manager_request_buzzer(ACT_SRC_CLOUD, cmd);
    }

    /*--------------------------------------------------------------------------
     * 2) 蜂鸣器：立即跟随，不设保持时间（火警抢时间）
     *------------------------------------------------------------------------*/
    if (s_buzzer_target != s_buzzer_actual)
    {
        buzzer_set(s_buzzer_target);
        s_buzzer_actual = s_buzzer_target;
    }

    /*--------------------------------------------------------------------------
     * 3) 风扇：目标态和实际态不同才动，且距上次改变要够 5 秒
     *------------------------------------------------------------------------*/
    if ((s_fan_target != s_fan_actual) && (s_fan_ok != 0U))
    {
        if ((s_fan_hold_started == 0U) ||
            ((uint32_t)(now_ms - s_fan_changed_ms) >= ACTUATOR_FAN_HOLD_MS)) {

            mosfet_set(s_fan_target);
            s_fan_actual       = s_fan_target;
            s_fan_changed_ms   = now_ms;
            s_fan_hold_started = 1U;

            /* 实际态只有真正切过硬件才回写：主站读到的才是真相 */
            reg_map_commit_fan_state(s_fan_actual);
        }
    }
}


/*==============================================================================
 * 查询
 *==============================================================================*/
uint8_t actuator_manager_get_fan_target(void)
{
    return s_fan_target;
}

/*----------------------------------------------------------------------------
 * 函数名 : actuator_manager_get_fan_actual
 * 功能   : 取风扇的实际状态
 * 参数   : 无
 * 返回   : 1 转；0 停
 * 说明   : 实际态可能滞后于目标态
 *----------------------------------------------------------------------------*/
uint8_t actuator_manager_get_fan_actual(void)
{
    return s_fan_actual;
}

/*----------------------------------------------------------------------------
 * 函数名 : actuator_manager_get_buzzer_actual
 * 功能   : 取蜂鸣器的实际状态
 * 参数   : 无
 * 返回   : 1 响；0 静音
 *----------------------------------------------------------------------------*/
uint8_t actuator_manager_get_buzzer_actual(void)
{
    return s_buzzer_actual;
}
