/*==============================================================================
 * rule_engine.h
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：M24 规则引擎：滞回 + 优先级 + 幂等 + 有界命令队列
 *
 * 【三条硬规则】
 *   ① 温度滞回：≥ on_x10 且持续 linger_ms → 开风扇
 *                ≤ off_x10 且持续 linger_ms → 关风扇
 *      中间那段（off_x10 < T < on_x10）【什么都不做】—— 这就是滞回。
 *      没有它，风扇会在阈值附近一秒开关几十次。
 *   ② 烟雾 = 1 → 立即告警（消防优先级最高，不看持续时间）
 *   ③ 优先级：消防 > 温控 > 云端命令。出队永远先给高优先级。
 *
 * 【幂等】
 *   每条命令带自增 command_id；重复的 id 直接拒掉（GW_ERR_DUPLICATE），
 *   这样 MQTT 的 QoS1 重发不会把"开风扇"执行两遍。
 *==============================================================================*/

#ifndef __RULE_ENGINE_H__
#define __RULE_ENGINE_H__

#include <stdint.h>

#include "../include/gateway_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RULE_CMD_QUEUE_DEPTH   16U
#define RULE_ID_HISTORY        32U     /* 记住最近多少条 command_id */
#define RULE_SLOT_MAX          8U      /* 最多跟踪几台设备的重复上报 */

/*==============================================================================
 * 规则参数（由 gateway_config 填）
 *
 * 温度单位 0.1°C：300 = 30.0°C，280 = 28.0°C。
 *==============================================================================*/
typedef struct {
    int16_t  temp_on_x10;
    int16_t  temp_off_x10;
    uint32_t temp_linger_ms;
    uint8_t  temp_addr;         /* 温度来源从站（WS231 地址 2；STM32 也是 1）*/
    uint8_t  smoke_addr;        /* 烟雾来源从站（STM32 地址 1）*/
    uint8_t  actuator_addr;     /* 风扇命令写到哪个从站（STM32 = 1）*/
    uint16_t fan_cmd_reg;       /* REG_FAN_CMD = 0x0008 */
    uint16_t fan_on_val;
    uint16_t fan_off_val;
} rule_config_t;

void rule_config_defaults(rule_config_t *cfg);

/*==============================================================================
 * 输入：设备视图
 *
 * 规则引擎只认"每台设备一个 int16 温度 + 一个烟雾位"，
 * 不 include device_manager.h —— 单测可以直接摆数，不用起串口。
 *==============================================================================*/
typedef struct {
    uint8_t addr;
    uint8_t online;     /* 0 = 离线：所有规则冻结（数据不可信，别拿旧值去联动）*/
    int16_t temp_x10;   /* ★ 有符号，单位 0.1°C */
    uint8_t smoke;      /* 0/1 */
} rule_device_view_t;

/* 命令入队钩子（main 注册，负责落库 + 下发）*/
typedef void (*rule_cmd_hook_fn)(const gw_command_t *cmd, void *ctx);
/* 产生事件的钩子（告警上报）*/
typedef void (*rule_event_hook_fn)(const gw_event_t *ev, void *ctx);

/*==============================================================================
 * 上下文
 *
 * ★ 全部静态存储，不用 malloc（规范硬要求）。
 *   队列和幂等历史都在结构体里，大小是编译期常量。
 *==============================================================================*/
typedef struct {
    /* ---- 风扇滞回状态 ---- */
    uint8_t  fan_on;            /* 风扇当前逻辑状态 */
    uint8_t  fan_cand_active;   /* 1 = 正在计时等条件持续 */
    uint8_t  fan_cand_on;       /* 等待的目标状态 */
    uint64_t fan_cand_since;    /* 计时起点（单调毫秒）*/

    /* ---- 去重状态（每台设备一格）---- */
    uint8_t  slot_addr[RULE_SLOT_MAX];
    uint8_t  slot_used[RULE_SLOT_MAX];
    uint8_t  smoke_last[RULE_SLOT_MAX];
    uint8_t  temp_valid[RULE_SLOT_MAX];
    int16_t  temp_last_x10[RULE_SLOT_MAX];

    /* ---- 命令队列（有界，满了记日志不静默丢）---- */
    gw_command_t queue[RULE_CMD_QUEUE_DEPTH];
    uint8_t      q_head;
    uint8_t      q_count;

    /* ---- 幂等：最近 N 个 command_id ---- */
    uint32_t id_history[RULE_ID_HISTORY];
    uint8_t  id_head;
    uint8_t  id_count;

    /* ---- 计数（健康监控 / 测试断言用）---- */
    uint32_t next_command_id;
    uint32_t total_enqueued;
    uint32_t total_dup;
    uint32_t total_dropped;     /* 队列满被丢掉的 */
    uint32_t total_events;

    rule_config_t      cfg;
    rule_cmd_hook_fn   on_cmd;
    void              *on_cmd_ctx;
    rule_event_hook_fn on_event;
    void              *on_event_ctx;
} rule_engine_t;


/*==============================================================================
 * 生命周期。cfg 传 NULL 用默认参数。
 *==============================================================================*/
int  rule_engine_init(rule_engine_t *re, const rule_config_t *cfg);
void rule_engine_reset(rule_engine_t *re);

/* 钩子注册。on_cmd 在命令入队时同步调用一次；on_event 在告警时同步调用。 */
void rule_engine_set_cmd_hook(rule_engine_t *re, rule_cmd_hook_fn fn, void *ctx);
void rule_engine_set_event_hook(rule_engine_t *re, rule_event_hook_fn fn, void *ctx);

/*==============================================================================
 * ★ 主入口：喂一个设备视图，跑一遍所有规则
 *
 * 返回：本次新产生的命令条数（>=0）
 *
 * 可重复调用（幂等）：同样的温度同一时刻喂两次，第二次不再出命令。
 *==============================================================================*/
int rule_engine_on_device(rule_engine_t *re, const rule_device_view_t *view, uint64_t now_ms);

/*==============================================================================
 * 队列操作
 *==============================================================================*/

/* 入队。返回 GW_OK / GW_ERR_QUEUE_FULL / GW_ERR_PARAM
 * command_id 由调用方给（云端命令带自己的 id，才能对重发幂等）。 */
int rule_engine_push_with_id(rule_engine_t *re, uint32_t command_id, uint8_t prio,
                             uint8_t addr, uint16_t reg, uint16_t value,
                             const char *reason, uint64_t now_ms);

/* 规则自己产生命令用这个：command_id 从内部计数器取 */
int rule_engine_push(rule_engine_t *re, uint8_t prio, uint8_t addr,
                     uint16_t reg, uint16_t value, const char *reason, uint64_t now_ms);

/* 云端命令入口：带 command_id，幂等拒重。
 * 返回 GW_OK / GW_ERR_DUPLICATE / GW_ERR_QUEUE_FULL / GW_ERR_PARAM */
int rule_engine_submit_cloud_cmd(rule_engine_t *re, uint32_t command_id,
                                 uint8_t addr, uint16_t reg, uint16_t value,
                                 uint64_t now_ms);

/* ★ 按优先级取出队首（消防 > 温控 > 云端；同级 FIFO）。
 * 返回 GW_OK 并填 out；空队列返回 GW_ERR_NOT_FOUND。 */
int rule_engine_pop_highest(rule_engine_t *re, gw_command_t *out);

/* 记录命令最终状态（队列里存的是副本，这里只更新幂等历史与计数）*/
int rule_engine_finish(rule_engine_t *re, const gw_command_t *cmd, gw_cmd_state_t st);

uint8_t  rule_engine_queue_depth(const rule_engine_t *re);
uint32_t rule_engine_total_dropped(const rule_engine_t *re);
uint32_t rule_engine_total_dup(const rule_engine_t *re);
uint32_t rule_engine_total_events(const rule_engine_t *re);

/* 云端命令的幂等检查：已执行过返回 1 */
int rule_engine_is_duplicate(const rule_engine_t *re, uint32_t command_id);

uint8_t rule_engine_fan_state(const rule_engine_t *re);

#ifdef __cplusplus
}
#endif

#endif /* __RULE_ENGINE_H__ */
