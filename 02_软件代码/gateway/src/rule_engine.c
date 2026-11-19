/*==============================================================================
 * rule_engine.c
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：M24 规则引擎实现：滞回 + 优先级 + 幂等
 *==============================================================================*/

#include "rule_engine.h"
#include "logger.h"

#include <stdio.h>
#include <string.h>

#define RULE_MOD "rule"

/* 温度 sanity 上限（0.1°C）：±100.0°C 之外当噪声丢掉。
 * 否则一个坏帧（比如按无符号解析出的 6548.6°C）会直接触发告警。 */
#define RULE_TEMP_LIMIT_X10   1000


void rule_config_defaults(rule_config_t *cfg)
{
    if (cfg == NULL) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->temp_on_x10   = 300;    /* 30.0°C 开 */
    cfg->temp_off_x10  = 280;    /* 28.0°C 关 */
    cfg->temp_linger_ms = 5000U; /* 要持续 5s 才动作 */
    cfg->temp_addr     = 2U;     /* 温度来源：WS231 */
    cfg->smoke_addr    = 1U;     /* 烟雾来源：STM32 的 REG_SMOKE */
    cfg->actuator_addr = 1U;     /* 执行器：STM32 */
    cfg->fan_cmd_reg   = 0x0008U;/* REG_FAN_CMD */
    cfg->fan_on_val    = 1U;
    cfg->fan_off_val   = 0U;
}


/*==============================================================================
 * 生命周期
 *==============================================================================*/
void rule_engine_reset(rule_engine_t *re)
{
    rule_config_t saved_cfg;
    rule_cmd_hook_fn   cmd_hook;
    void              *cmd_ctx;
    rule_event_hook_fn ev_hook;
    void              *ev_ctx;

    if (re == NULL) {
        return;
    }
    /* 钩子和配置跨 reset 保留：重启状态不代表要丢掉输出通道 */
    saved_cfg = re->cfg;
    cmd_hook  = re->on_cmd;
    cmd_ctx   = re->on_cmd_ctx;
    ev_hook   = re->on_event;
    ev_ctx    = re->on_event_ctx;

    memset(re, 0, sizeof(*re));

    re->cfg          = saved_cfg;
    re->on_cmd       = cmd_hook;
    re->on_cmd_ctx   = cmd_ctx;
    re->on_event     = ev_hook;
    re->on_event_ctx = ev_ctx;
    re->next_command_id = 1U;   /* 0 留给"未分配" */
}


int rule_engine_init(rule_engine_t *re, const rule_config_t *cfg)
{
    if (re == NULL) {
        return GW_ERR_PARAM;
    }
    memset(re, 0, sizeof(*re));
    if (cfg != NULL) {
        re->cfg = *cfg;
    } else {
        rule_config_defaults(&re->cfg);
    }
    re->next_command_id = 1U;

    if (re->cfg.temp_off_x10 >= re->cfg.temp_on_x10) {
        /* 迟滞反了会抖振，这里强制拉开 2.0°C 并留痕 */
        re->cfg.temp_off_x10 = (int16_t)(re->cfg.temp_on_x10 - 20);
        LOG_WARN(RULE_MOD, GW_OK, "滞回阈值反了，已修正为 on=%d off=%d",
                 re->cfg.temp_on_x10, re->cfg.temp_off_x10);
    }
    return GW_OK;
}


void rule_engine_set_cmd_hook(rule_engine_t *re, rule_cmd_hook_fn fn, void *ctx)
{
    if (re == NULL) {
        return;
    }
    re->on_cmd     = fn;
    re->on_cmd_ctx = ctx;
}


void rule_engine_set_event_hook(rule_engine_t *re, rule_event_hook_fn fn, void *ctx)
{
    if (re == NULL) {
        return;
    }
    re->on_event     = fn;
    re->on_event_ctx = ctx;
}


/*==============================================================================
 * 幂等历史
 *==============================================================================*/
static int id_seen(const rule_engine_t *re, uint32_t id)
{
    uint8_t i;

    for (i = 0U; i < re->id_count; i++) {
        if (re->id_history[i] == id) {
            return 1;
        }
    }
    return 0;
}


static void id_remember(rule_engine_t *re, uint32_t id)
{
    re->id_history[re->id_head] = id;
    re->id_head = (uint8_t)((re->id_head + 1U) % RULE_ID_HISTORY);
    if (re->id_count < RULE_ID_HISTORY) {
        re->id_count++;
    }
}


int rule_engine_is_duplicate(const rule_engine_t *re, uint32_t command_id)
{
    if (re == NULL) {
        return 0;
    }
    return id_seen(re, command_id);
}


/*==============================================================================
 * 命令队列
 *==============================================================================*/
static uint8_t q_index(const rule_engine_t *re, uint8_t offset)
{
    return (uint8_t)((re->q_head + offset) % RULE_CMD_QUEUE_DEPTH);
}


/* 公共入队路径：id 与优先级都由调用方给，幂等闸门也在这里 */
static int rule_queue_put(rule_engine_t *re, uint32_t command_id, uint8_t prio,
                          uint8_t addr, uint16_t reg, uint16_t value,
                          const char *reason, uint64_t now_ms)
{
    gw_command_t *slot;

    if (re == NULL || command_id == 0U || prio > (uint8_t)GW_PRIO_FIRE) {
        return GW_ERR_PARAM;
    }
    /* ★ 幂等闸门：同一个 command_id 只执行一次。
     *   规则自己生成的 id 不会重复，这道闸门主要挡 MQTT QoS1 的重发。 */
    if (id_seen(re, command_id)) {
        re->total_dup++;
        LOG_WARN(RULE_MOD, GW_ERR_DUPLICATE, "重复命令 #%u 已忽略（幂等）", command_id);
        return GW_ERR_DUPLICATE;
    }
    if (re->q_count >= RULE_CMD_QUEUE_DEPTH) {
        /* ★ 队列有界：满了必须记日志，不能静默丢 */
        re->total_dropped++;
        LOG_ERROR(RULE_MOD, GW_ERR_QUEUE_FULL,
                  "命令队列满(%u)，丢弃: id=%u addr=%u reg=0x%04X val=%u reason=%s",
                  RULE_CMD_QUEUE_DEPTH, command_id, addr, reg, value,
                  (reason != NULL) ? reason : "-");
        return GW_ERR_QUEUE_FULL;
    }

    slot = &re->queue[q_index(re, re->q_count)];
    memset(slot, 0, sizeof(*slot));
    slot->command_id  = command_id;
    slot->source      = prio;
    slot->device_addr = addr;
    slot->reg         = reg;
    slot->value       = value;
    slot->state       = GW_CMD_STATE_PENDING;
    slot->retry       = 0U;
    slot->ts_ms       = now_ms;
    slot->reason      = reason;

    re->q_count++;
    re->total_enqueued++;
    id_remember(re, command_id);

    LOG_INFO(RULE_MOD, GW_OK, "命令入队 #%u prio=%u addr=%u reg=0x%04X val=%u (%s)",
             command_id, prio, addr, reg, value, (reason != NULL) ? reason : "-");

    if (re->on_cmd != NULL) {
        re->on_cmd(slot, re->on_cmd_ctx);
    }
    return GW_OK;
}


int rule_engine_push_with_id(rule_engine_t *re, uint32_t command_id, uint8_t prio,
                             uint8_t addr, uint16_t reg, uint16_t value,
                             const char *reason, uint64_t now_ms)
{
    return rule_queue_put(re, command_id, prio, addr, reg, value, reason, now_ms);
}


int rule_engine_push(rule_engine_t *re, uint8_t prio, uint8_t addr,
                     uint16_t reg, uint16_t value, const char *reason, uint64_t now_ms)
{
    uint32_t id;
    int      rc;

    if (re == NULL) {
        return GW_ERR_PARAM;
    }
    id = re->next_command_id;      /* 先取号；入队失败就不消耗这个号 */
    rc = rule_queue_put(re, id, prio, addr, reg, value, reason, now_ms);
    if (rc == GW_OK) {
        re->next_command_id++;
    }
    return rc;
}


int rule_engine_submit_cloud_cmd(rule_engine_t *re, uint32_t command_id,
                                 uint8_t addr, uint16_t reg, uint16_t value,
                                 uint64_t now_ms)
{
    return rule_queue_put(re, command_id, (uint8_t)GW_PRIO_CLOUD,
                          addr, reg, value, "cloud", now_ms);
}


int rule_engine_pop_highest(rule_engine_t *re, gw_command_t *out)
{
    uint8_t prio;

    if (re == NULL || out == NULL) {
        return GW_ERR_PARAM;
    }
    if (re->q_count == 0U) {
        return GW_ERR_NOT_FOUND;
    }

    /* 从最高优先级往下扫，命中即取 —— 同级天然 FIFO（按入队顺序存放）*/
    for (prio = (uint8_t)GW_PRIO_FIRE; ; prio--) {
        uint8_t i;

        for (i = 0U; i < re->q_count; i++) {
            uint8_t idx = q_index(re, i);

            if (re->queue[idx].source == prio) {
                *out = re->queue[idx];

                /* 中间的元素前移，保持 FIFO 紧凑（队列最长 16，代价可忽略）*/
                for (; i + 1U < re->q_count; i++) {
                    re->queue[q_index(re, i)] = re->queue[q_index(re, (uint8_t)(i + 1U))];
                }
                re->q_count--;
                return GW_OK;
            }
        }
        if (prio == 0U) {
            break;
        }
    }
    return GW_ERR_NOT_FOUND;
}


int rule_engine_finish(rule_engine_t *re, const gw_command_t *cmd, gw_cmd_state_t st)
{
    if (re == NULL || cmd == NULL) {
        return GW_ERR_PARAM;
    }
    if (st == GW_CMD_STATE_FAILED) {
        LOG_WARN(RULE_MOD, GW_OK, "命令 #%u 下发失败（已重试 %u 次）",
                 cmd->command_id, cmd->retry);
    }
    return GW_OK;
}


uint8_t rule_engine_queue_depth(const rule_engine_t *re)
{
    return (re != NULL) ? re->q_count : 0U;
}


uint32_t rule_engine_total_dropped(const rule_engine_t *re)
{
    return (re != NULL) ? re->total_dropped : 0U;
}


uint32_t rule_engine_total_dup(const rule_engine_t *re)
{
    return (re != NULL) ? re->total_dup : 0U;
}


uint32_t rule_engine_total_events(const rule_engine_t *re)
{
    return (re != NULL) ? re->total_events : 0U;
}


uint8_t rule_engine_fan_state(const rule_engine_t *re)
{
    return (re != NULL) ? re->fan_on : 0U;
}


/*==============================================================================
 * 每设备去重槽
 *==============================================================================*/
static uint8_t slot_for(rule_engine_t *re, uint8_t addr)
{
    uint8_t i;
    uint8_t free_slot = RULE_SLOT_MAX;

    for (i = 0U; i < RULE_SLOT_MAX; i++) {
        if (re->slot_used[i] != 0U && re->slot_addr[i] == addr) {
            return i;
        }
        if (re->slot_used[i] == 0U && free_slot == RULE_SLOT_MAX) {
            free_slot = i;
        }
    }
    if (free_slot >= RULE_SLOT_MAX) {
        return 0U;      /* 槽用完：退化成"共享第 0 槽"，宁可少报警不可漏 */
    }
    re->slot_used[free_slot] = 1U;
    re->slot_addr[free_slot] = addr;
    return free_slot;
}


/*==============================================================================
 * 事件
 *==============================================================================*/
static void rule_emit_event(rule_engine_t *re, uint8_t level, uint8_t addr,
                            uint16_t code, const char *msg, uint64_t now_ms)
{
    gw_event_t ev;

    memset(&ev, 0, sizeof(ev));
    ev.ts_ms       = now_ms;
    ev.level       = level;
    ev.device_addr = addr;
    ev.code        = code;
    (void)snprintf(ev.msg, sizeof(ev.msg), "%s", (msg != NULL) ? msg : "");

    re->total_events++;
    LOG_WARN(RULE_MOD, GW_OK, "事件 0x%04X addr=%u: %s", code, addr, ev.msg);

    if (re->on_event != NULL) {
        re->on_event(&ev, re->on_event_ctx);
    }
}


/*==============================================================================
 * 烟雾：1 立即告警，0 解除。只报【变化沿】，避免每轮刷屏。
 *==============================================================================*/
static void rule_check_smoke(rule_engine_t *re, const rule_device_view_t *view, uint64_t now_ms)
{
    uint8_t slot;

    if (view->addr != re->cfg.smoke_addr || view->online == 0U) {
        return;
    }
    slot = slot_for(re, view->addr);

    if (view->smoke != 0U && re->smoke_last[slot] == 0U) {
        rule_emit_event(re, (uint8_t)LOG_LEVEL_ERROR, view->addr,
                        GW_EVT_SMOKE_ALARM, "检测到烟雾，立即告警", now_ms);
        re->smoke_last[slot] = 1U;
    } else if (view->smoke == 0U && re->smoke_last[slot] != 0U) {
        rule_emit_event(re, (uint8_t)LOG_LEVEL_WARN, view->addr,
                        GW_EVT_SMOKE_CLEAR, "烟雾解除", now_ms);
        re->smoke_last[slot] = 0U;
    }
}


/*==============================================================================
 * ★ 温度滞回 + 持续时间
 *
 *   目标状态由阈值决定，但必须【持续 linger_ms】才真正下发命令。
 *   中途条件不成立就把计时清零 —— 这是"防抖"，不是"累计"。
 *==============================================================================*/
static int rule_check_temp(rule_engine_t *re, const rule_device_view_t *view, uint64_t now_ms)
{
    int16_t  t = view->temp_x10;
    uint8_t  want;
    uint8_t  need_action = 0;
    uint32_t held_ms;
    int      emitted = 0;

    if (view->addr != re->cfg.temp_addr || view->online == 0U) {
        return 0;
    }

    /* 坏帧保护：超范围的值不当真，直接返回 */
    if (t > RULE_TEMP_LIMIT_X10 || t < -RULE_TEMP_LIMIT_X10) {
        LOG_WARN(RULE_MOD, GW_OK, "温度 %d(0.1C) 超范围，本轮忽略", t);
        return 0;
    }

    /* ---- 迟滞两侧：只有越过阈值才改变目标状态 ---- */
    if (t >= re->cfg.temp_on_x10) {
        want = 1U;
    } else if (t <= re->cfg.temp_off_x10) {
        want = 0U;
    } else {
        /* ★ 死区：什么都不做。这里绝不能"保持上次判断"，
         *   否则 29.5°C 会被反复解读成开/关。 */
        want = re->fan_on;
    }

    if (want == re->fan_on) {
        /* 已经在目标状态，或回到死区 —— 取消未完成的计时 */
        re->fan_cand_active = 0U;
    } else {
        if (re->fan_cand_active == 0U || re->fan_cand_on != want) {
            re->fan_cand_active = 1U;
            re->fan_cand_on     = want;
            re->fan_cand_since  = now_ms;
        }
        held_ms = (now_ms >= re->fan_cand_since)
                  ? (uint32_t)(now_ms - re->fan_cand_since) : 0U;
        if (held_ms >= re->cfg.temp_linger_ms) {
            need_action = 1U;
        }
    }

    if (need_action != 0U) {
        re->fan_on          = want;
        re->fan_cand_active = 0U;
        re->fan_cand_since  = 0U;

        (void)rule_engine_push(re, (uint8_t)GW_PRIO_THERMAL, re->cfg.actuator_addr,
                               re->cfg.fan_cmd_reg,
                               (want != 0U) ? re->cfg.fan_on_val : re->cfg.fan_off_val,
                               (want != 0U) ? "temp_high" : "temp_recover",
                               now_ms);
        emitted++;

        rule_emit_event(re, (uint8_t)LOG_LEVEL_WARN, view->addr,
                        (want != 0U) ? GW_EVT_TEMP_HIGH : GW_EVT_TEMP_RECOVER,
                        (want != 0U) ? "温度超上限，开风扇" : "温度回落，关风扇", now_ms);
    }

    return emitted;
}


/*==============================================================================
 * 主入口
 *==============================================================================*/
int rule_engine_on_device(rule_engine_t *re, const rule_device_view_t *view, uint64_t now_ms)
{
    uint8_t slot;
    int     emitted;

    if (re == NULL || view == NULL) {
        return GW_ERR_PARAM;
    }
    slot    = slot_for(re, view->addr);
    emitted = 0;

    /* 1) 烟雾优先：消防永远先判（优先级也最高），只报变化沿 */
    if (view->online != 0U && view->addr == re->cfg.smoke_addr) {
        rule_check_smoke(re, view, now_ms);
    }

    /* 2) 温度滞回 + 持续时间 */
    emitted += rule_check_temp(re, view, now_ms);

    /* 3) 记下本次观测值，供上层判断"值没变就不用上报" */
    re->temp_last_x10[slot] = view->temp_x10;
    re->temp_valid[slot]    = view->online;

    return emitted;
}
