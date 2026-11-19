/*==============================================================================
 * health_monitor.h
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：健康监控：队列深度、设备超时、心跳、存储/链路的"多久没动静"
 *
 * 【为什么要有它】
 *   网关最怕的不是单个设备坏，而是"自己悄悄不转了"：
 *   轮询卡住、事件循环被某个回调阻塞、队列堆积到爆、磁盘写不进去。
 *   这些在功能测试里都不报错，但现场跑三天就出事。
 *   所以这里主动体检，异常时直接产生告警事件（走与烟雾告警同一条链路）。
 *==============================================================================*/

#ifndef __HEALTH_MONITOR_H__
#define __HEALTH_MONITOR_H__

#include <stdint.h>

#include "../include/gateway_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 健康项编号（数组下标用 1..7，0 留空以便和"无异常"区分）*/
#define HEALTH_ITEM_POLL       0x01U   /* 轮询停了 */
#define HEALTH_ITEM_QUEUE      0x02U   /* 命令队列堆积 */
#define HEALTH_ITEM_STORAGE    0x03U   /* 存储写失败 / 磁盘满 */
#define HEALTH_ITEM_MQTT       0x04U   /* MQTT 长期未连上 */
#define HEALTH_ITEM_HEARTBEAT  0x05U   /* 心跳丢失 */
#define HEALTH_ITEM_EVENT_RING 0x06U   /* 事件环形缓冲丢包 */

#define HEALTH_MAX_ITEMS       8U

typedef struct {
    uint32_t period_ms;             /* 体检周期，5000ms */
    uint16_t queue_warn_depth;      /* 命令队列超过它就告警 */
    uint32_t poll_stall_ms;         /* 多久没轮询成功就告警，15000ms */
    uint32_t mqtt_down_warn_ms;     /* MQTT 断开多久告警，30000ms */
} health_config_t;

/*==============================================================================
 * 输入快照：由 main 每次 tick 填好
 *
 * 刻意不依赖各模块句柄 —— 单测可以直接摆数（比如"队列深度=99"），
 * 不用真的把一个队列撑满。
 *==============================================================================*/
typedef struct {
    uint64_t now_ms;

    uint8_t  dev_count;
    uint8_t  dev_online;
    uint64_t last_poll_ok_ms;       /* 最近一次成功轮询，0 = 从没成功过 */

    uint16_t cmd_queue_depth;
    uint16_t cmd_queue_cap;

    uint32_t storage_dropped;       /* 存储累计写失败 */
    uint32_t storage_disk_full;     /* 磁盘满次数 */

    uint8_t  mqtt_connected;
    uint64_t mqtt_down_since_ms;    /* 0 = 一直没断过 */

    uint32_t event_ring_dropped;    /* 事件环形缓冲丢了几个 */

    uint8_t  heartbeat;             /* 各子系统心跳的累加值，见 health_monitor_beat */
} health_input_t;

/* 告警回调（main 接到后落库 + 上报）*/
typedef void (*health_event_fn)(const gw_event_t *ev, void *ctx);

typedef struct {
    health_config_t cfg;
    uint64_t        last_check_ms;
    uint64_t        last_heartbeat_ms;
    uint8_t         last_heartbeat;
    uint32_t        total_checks;
    uint32_t        total_alarms;

    /* 每个健康项"当前是否已在告警中"：只报上升沿，避免每 5 秒刷一条 */
    uint8_t         active[HEALTH_MAX_ITEMS];
    uint32_t        alarms_by_item[HEALTH_MAX_ITEMS];

    health_event_fn on_event;
    void           *on_event_ctx;
} health_monitor_t;

/*==============================================================================
 * 接口
 *==============================================================================*/
int  health_monitor_init(health_monitor_t *hm, const health_config_t *cfg);
void health_monitor_set_event_hook(health_monitor_t *hm, health_event_fn fn, void *ctx);

/* 子系统心跳：各模块在自己的周期任务里调一次。
 * 值不匹配就说明某个周期任务没在跑 —— 注意这是【单线程】事件循环，
 * 所以心跳的真正含义是"这个周期任务有没有被排上"，而不是线程活性。 */
void health_monitor_beat(health_monitor_t *hm, uint8_t bit);

/* ★ 周期体检。到 period_ms 才真正干活，所以可以每秒调一次。
 * 返回本次产生的告警条数。 */
int health_monitor_tick(health_monitor_t *hm, const health_input_t *in);

/* 主动上报一个健康异常（存储写失败等）*/
int health_monitor_report(health_monitor_t *hm, uint8_t item, uint8_t level,
                          uint8_t addr, uint16_t code, const char *msg);

void health_monitor_get_stats(const health_monitor_t *hm, uint32_t *checks, uint32_t *alarms);

#ifdef __cplusplus
}
#endif

#endif /* __HEALTH_MONITOR_H__ */
