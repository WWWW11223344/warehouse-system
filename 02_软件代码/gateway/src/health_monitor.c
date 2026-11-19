/*==============================================================================
 * health_monitor.c
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：健康监控实现（只报上升沿，避免告警刷屏）
 *==============================================================================*/

#include "health_monitor.h"
#include "logger.h"

#include <stdio.h>
#include <string.h>

#define HEALTH_MOD "health"


int health_monitor_init(health_monitor_t *hm, const health_config_t *cfg)
{
    if (hm == NULL) {
        return GW_ERR_PARAM;
    }
    memset(hm, 0, sizeof(*hm));
    if (cfg != NULL) {
        hm->cfg = *cfg;
    }
    if (hm->cfg.period_ms == 0U) {
        hm->cfg.period_ms = 5000U;
    }
    if (hm->cfg.poll_stall_ms == 0U) {
        hm->cfg.poll_stall_ms = 15000U;
    }
    if (hm->cfg.mqtt_down_warn_ms == 0U) {
        hm->cfg.mqtt_down_warn_ms = 30000U;
    }
    return GW_OK;
}


void health_monitor_set_event_hook(health_monitor_t *hm, health_event_fn fn, void *ctx)
{
    if (hm == NULL) {
        return;
    }
    hm->on_event     = fn;
    hm->on_event_ctx = ctx;
}


void health_monitor_beat(health_monitor_t *hm, uint8_t bit)
{
    if (hm == NULL) {
        return;
    }
    hm->last_heartbeat |= bit;
}


/*------------------------------------------------------------------------------
 * 产生告警事件
 *
 * ★ 只在"从正常变成异常"时报一次（上升沿）。
 *   否则每 5 秒体检一次就会每 5 秒报一条，日志和 MQTT 会被刷爆。
 *------------------------------------------------------------------------------*/
static int health_alarm(health_monitor_t *hm, uint8_t item, uint8_t level,
                        uint16_t code, const char *msg)
{
    gw_event_t ev;

    if (item >= HEALTH_MAX_ITEMS) {
        return 0;
    }
    if (hm->active[item] != 0U) {
        return 0;               /* 已经在告警中，不重复报 */
    }
    hm->active[item] = 1U;
    hm->alarms_by_item[item]++;
    hm->total_alarms++;

    memset(&ev, 0, sizeof(ev));
    ev.ts_ms       = gw_now_ms();
    ev.level       = level;
    ev.device_addr = GW_ADDR_GATEWAY;   /* 0 = 网关自身的问题 */
    ev.code        = code;
    (void)snprintf(ev.msg, sizeof(ev.msg), "%s", (msg != NULL) ? msg : "");

    LOG_WARN(HEALTH_MOD, GW_OK, "健康告警[%u]: %s", item, ev.msg);
    if (hm->on_event != NULL) {
        hm->on_event(&ev, hm->on_event_ctx);
    }
    return 1;
}


static void health_recover(health_monitor_t *hm, uint8_t item)
{
    if (hm == NULL || item >= HEALTH_MAX_ITEMS) {
        return;
    }
    if (hm->active[item] != 0U) {
        hm->active[item] = 0U;
        LOG_INFO(HEALTH_MOD, GW_OK, "健康项 %u 已恢复", item);
    }
}


/*------------------------------------------------------------------------------
 * 通用判据：超过 limit 没动静就告警，恢复就清标志
 *------------------------------------------------------------------------------*/
static int check_stall(health_monitor_t *hm, uint8_t item, uint16_t code,
                       uint64_t now_ms, uint64_t since_ms, uint32_t limit_ms,
                       const char *label)
{
    char msg[GW_EVENT_MSG_LEN];

    if (since_ms == 0U) {
        /* 从来没成功过（刚启动）：不告警，否则开机头 15 秒全是红灯 */
        return 0;
    }
    if (now_ms >= since_ms && (now_ms - since_ms) > limit_ms) {
        (void)snprintf(msg, sizeof(msg), "%s 已 %llu ms 无进展（阈值 %u ms）",
                       label, (unsigned long long)(now_ms - since_ms), (unsigned)limit_ms);
        return health_alarm(hm, item, (uint8_t)LOG_LEVEL_ERROR, code, msg);
    }
    health_recover(hm, item);
    return 0;
}


int health_monitor_tick(health_monitor_t *hm, const health_input_t *in)
{
    int      alarms = 0;

    if (hm == NULL || in == NULL) {
        return GW_ERR_PARAM;
    }
    if (hm->last_check_ms != 0U &&
        in->now_ms < hm->last_check_ms + (uint64_t)hm->cfg.period_ms) {
        return 0;               /* 还没到体检时间 */
    }
    hm->last_check_ms = in->now_ms;
    hm->total_checks++;

    /* ---- ① 轮询停了 ---- */
    alarms += check_stall(hm, HEALTH_ITEM_POLL, GW_EVT_HEALTH,
                          in->now_ms, in->last_poll_ok_ms,
                          hm->cfg.poll_stall_ms, "Modbus 轮询");

    /* ---- ② 命令队列堆积 ---- */
    if (in->cmd_queue_depth > hm->cfg.queue_warn_depth) {
        char msg[GW_EVENT_MSG_LEN];
        (void)snprintf(msg, sizeof(msg), "命令队列深度 %u/%u 超过阈值 %u",
                       in->cmd_queue_depth, in->cmd_queue_cap, hm->cfg.queue_warn_depth);
        alarms += health_alarm(hm, HEALTH_ITEM_QUEUE, (uint8_t)LOG_LEVEL_WARN,
                               GW_EVT_QUEUE_FULL, msg);
    } else {
        health_recover(hm, HEALTH_ITEM_QUEUE);
    }

    /* ---- ③ 存储 ---- */
    if (in->storage_disk_full > 0U) {
        alarms += health_alarm(hm, HEALTH_ITEM_STORAGE, (uint8_t)LOG_LEVEL_ERROR,
                               GW_EVT_DISK_FULL, "存储磁盘满，数据可能已丢失");
    } else if (in->storage_dropped > 0U) {
        alarms += health_alarm(hm, HEALTH_ITEM_STORAGE, (uint8_t)LOG_LEVEL_WARN,
                               GW_EVT_DB_ERROR, "存储存在写入失败");
    } else {
        health_recover(hm, HEALTH_ITEM_STORAGE);
    }

    /* ---- ④ MQTT 长时间断开 ---- */
    if (in->mqtt_connected == 0U && in->mqtt_down_since_ms != 0U &&
        in->now_ms >= in->mqtt_down_since_ms &&
        (in->now_ms - in->mqtt_down_since_ms) > hm->cfg.mqtt_down_warn_ms) {
        char msg[GW_EVENT_MSG_LEN];
        (void)snprintf(msg, sizeof(msg), "MQTT 已断开 %llu ms",
                       (unsigned long long)(in->now_ms - in->mqtt_down_since_ms));
        alarms += health_alarm(hm, HEALTH_ITEM_MQTT, (uint8_t)LOG_LEVEL_ERROR,
                               GW_EVT_MQTT_DOWN, msg);
    } else if (in->mqtt_connected != 0U) {
        health_recover(hm, HEALTH_ITEM_MQTT);
    }

    /* ---- ⑤ 心跳：本周期内所有子系统都该报过一次 ---- */
    if (hm->last_heartbeat != 0U && in->heartbeat != hm->last_heartbeat) {
        alarms += health_alarm(hm, HEALTH_ITEM_HEARTBEAT, (uint8_t)LOG_LEVEL_WARN,
                               GW_EVT_HEALTH, "有周期任务未按时心跳");
    } else {
        health_recover(hm, HEALTH_ITEM_HEARTBEAT);
    }
    hm->last_heartbeat = in->heartbeat;

    /* ---- ⑥ 事件环形缓冲丢包：丢了就是告警没上报，必须暴露 ---- */
    if (in->event_ring_dropped > 0U) {
        alarms += health_alarm(hm, HEALTH_ITEM_EVENT_RING, (uint8_t)LOG_LEVEL_WARN,
                               GW_EVT_HEALTH, "事件缓冲丢包，告警可能未上报");
    }

    /* ---- 汇总一行 INFO，方便现场看趋势 ---- */
    LOG_INFO(HEALTH_MOD, GW_OK,
             "体检 #%u: 在线 %u/%u 队列 %u/%u 存储丢弃 %u MQTT %s 主动上报丢失 %u",
             hm->total_checks, in->dev_online, in->dev_count,
             in->cmd_queue_depth, in->cmd_queue_cap, in->storage_dropped,
             (in->mqtt_connected != 0U) ? "UP" : "DOWN", in->event_ring_dropped);

    return alarms;
}


int health_monitor_report(health_monitor_t *hm, uint8_t item, uint8_t level,
                          uint8_t addr, uint16_t code, const char *msg)
{
    gw_event_t ev;

    if (hm == NULL) {
        return GW_ERR_PARAM;
    }
    memset(&ev, 0, sizeof(ev));
    ev.ts_ms       = gw_now_ms();
    ev.level       = level;
    ev.device_addr = addr;
    ev.code        = code;
    (void)snprintf(ev.msg, sizeof(ev.msg), "%s", (msg != NULL) ? msg : "");

    hm->total_alarms++;
    if (item < HEALTH_MAX_ITEMS) {
        hm->alarms_by_item[item]++;
    }
    if (hm->on_event != NULL) {
        hm->on_event(&ev, hm->on_event_ctx);
    }
    return GW_OK;
}


void health_monitor_get_stats(const health_monitor_t *hm, uint32_t *checks, uint32_t *alarms)
{
    if (hm == NULL) {
        return;
    }
    if (checks != NULL) {
        *checks = hm->total_checks;
    }
    if (alarms != NULL) {
        *alarms = hm->total_alarms;
    }
}
