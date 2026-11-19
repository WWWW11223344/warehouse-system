/*==============================================================================
 * sensor_manager.c
 *
 * 所属：firmware/src/app/ · 业务逻辑（与 RTOS 无关，纯回调式）
 * 作用：采集管理实现：调驱动 -> 判有效性 -> 提交 reg_map
 *
 * 【分层】只用 drivers 的接口，不碰任何寄存器
 *==============================================================================*/

#include "sensor_manager.h"
#include "bh1750.h"
#include "ld2410c.h"
#include "reg_map.h"
#include "health.h"

/*==============================================================================
 * 状态
 *==============================================================================*/
static bh1750_t  s_light_dev;
static ld2410c_t s_presence_dev;
static sensor_manager_snapshot_t s_snap;

static uint8_t s_light_fail;        /* 光照连续失败次数 */
static uint8_t s_presence_fail;


/*==============================================================================
 * 故障码只有一个寄存器，多个模块都会写它 —— 只清自己登记的那个
 *==============================================================================*/
static void fault_clear_if_mine(uint16_t mine)
{
    uint16_t cur = FAULT_NONE;

    if (reg_map_read(REG_FAULT_CODE, &cur) != 0) {
        return;
    }
    if (cur == mine) {
        reg_map_set_fault(FAULT_NONE);
    }
}


/*==============================================================================
 * 提交给协议层
 *
 * ★ SENSOR_OK 只由本机两个传感器决定：温湿度/烟雾来自 WS231，
 *   把它们也算进去的话这一位永远置不上（本机根本采不到）。
 *==============================================================================*/
static void commit(void)
{
    uint16_t bits = 0U;

    if ((s_snap.light_valid != 0U) && (s_snap.presence_valid != 0U)) {
        bits |= REG_STATUS_SENSOR_OK;
    }
    s_snap.status_bits = bits;

    reg_map_commit_sensors(s_snap.light, s_snap.presence, s_snap.temp_x10,
                           s_snap.humidity, s_snap.smoke, (int)bits);
}


/*==============================================================================
 * 初始化
 *==============================================================================*/
void sensor_manager_init(void)
{
    s_snap.light          = 0U;
    s_snap.presence       = 0U;
    s_snap.temp_x10       = 0;          /* 占位：等 WS231 数据注入 */
    s_snap.humidity       = 0U;
    s_snap.smoke          = 0U;
    s_snap.light_valid    = 0U;
    s_snap.presence_valid = 0U;
    s_snap.temp_valid     = 0U;
    s_snap.smoke_valid    = 0U;
    s_snap.status_bits    = 0U;
    s_snap.light_errors   = 0U;
    s_snap.presence_errors = 0U;

    s_light_fail    = 0U;
    s_presence_fail = 0U;

    (void)bh1750_init(&s_light_dev);
    (void)ld2410c_init(&s_presence_dev);

    commit();       /* 先提交一次，避免主站读到未初始化值 */
}


/*==============================================================================
 * 周期任务体
 *==============================================================================*/
void sensor_manager_step(uint32_t now_ms)
{
    int r;

    health_report(HEALTH_MOD_SENSOR, now_ms);

    /*--------------------------------------------------------------------------
     * 光照：poll 是非阻塞的
     *   0  = 有新数据
     *   -2 = 还在测量（正常状态，不算失败，valid 保持原样，否则状态位会抖）
     *------------------------------------------------------------------------*/
    r = bh1750_poll(&s_light_dev, now_ms);

    if (r == 0) {
        s_snap.light       = bh1750_get_lux(&s_light_dev);
        s_snap.light_valid = 1U;
        s_light_fail       = 0U;
        /* 驱动自己也说健康了才清故障码，免得刚恢复就抖回去 */
        if (bh1750_is_healthy(&s_light_dev)) {
            fault_clear_if_mine(FAULT_LIGHT_SENSOR);
        }
    } else if ((r < 0) && (r != -2)) {
        s_snap.light_errors++;
        s_snap.light_valid = 0U;        /* ★ 值保留上次的，只标为不可信 */
        if (s_light_fail < 0xFFU) {
            s_light_fail++;
        }
        if (s_light_fail >= SENSOR_FAIL_THRESHOLD) {
            reg_map_set_fault(FAULT_LIGHT_SENSOR);
        }
    } else {
        /* r > 0：本轮没新数据；r == -2：测量中。都保持现状 */
    }

    /*--------------------------------------------------------------------------
     * 人体存在
     *------------------------------------------------------------------------*/
    r = ld2410c_poll(&s_presence_dev, now_ms);

    if (r >= 0) {
        s_snap.presence       = (ld2410c_get_presence(&s_presence_dev) != 0) ? 1U : 0U;
        s_snap.presence_valid = 1U;
        s_presence_fail       = 0U;
        fault_clear_if_mine(FAULT_PRESENCE_SENSOR);
    } else {
        s_snap.presence_errors++;
        s_snap.presence_valid = 0U;
        if (s_presence_fail < 0xFFU) {
            s_presence_fail++;
        }
        if (s_presence_fail >= SENSOR_FAIL_THRESHOLD) {
            reg_map_set_fault(FAULT_PRESENCE_SENSOR);
        }
    }

    commit();
}


/*==============================================================================
 * 快照
 *==============================================================================*/
int sensor_manager_get_snapshot(sensor_manager_snapshot_t *out)
{
    if (out == NULL) {
        return -1;
    }
    *out = s_snap;
    return 0;
}


/*==============================================================================
 * WS231 数据注入（RS485 那条链路的出口，或网关下发）
 *==============================================================================*/
void sensor_manager_set_temp_humidity(int16_t temp_x10, uint16_t humidity)
{
    s_snap.temp_x10   = temp_x10;
    s_snap.humidity   = humidity;
    s_snap.temp_valid = 1U;
    commit();
}

void sensor_manager_set_smoke(uint16_t smoke)
{
    s_snap.smoke       = (smoke != 0U) ? 1U : 0U;
    s_snap.smoke_valid = 1U;
    commit();
}
