/*==============================================================================
 * main.c
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：入口：读配置 -> 初始化 -> 事件循环 -> 信号处理 -> 优雅退出
 *
 * 【一阶段拓扑】
 *   串口 fd ─┐
 *   MQTT fd ─┼─→ epoll（reactor）─→ modbus_master / mqtt_client / 各定时任务
 *   timerfd ─┤
 *   eventfd ─┘ ← 信号处理函数只往这里写 8 字节
 *
 * 全部逻辑跑在一个线程里，所以：
 *   · 没有锁，设备表/规则状态可以放心读写
 *   · 代价是任何回调都不许阻塞，否则整条链路停摆
 *==============================================================================*/

#include "main.h"
#include "reactor.h"
#include "serial_port.h"
#include "cmd_socket.h"      /* 本地命令注入（触摸屏 UI）*/
#include "modbus_master.h"
#include "device_manager.h"
#include "rule_engine.h"
#include "storage_sqlite.h"
#include "mqtt_client.h"
#include "health_monitor.h"
#include "logger.h"
#include "config.h"

#include "../include/gateway_types.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../protocol/include/modbus.h"

#define MAIN_MOD "main"

/*==============================================================================
 * 全局状态
 *
 * 单实例程序，用一个静态结构体而不是到处传句柄 —— 一阶段就一个网关进程。
 *==============================================================================*/
static struct {
    gateway_config_t cfg;
    reactor_t        reactor;
    transport_t      serial;
    modbus_master_t  master;
    rule_engine_t    rules;
    health_monitor_t health;
    mqtt_stats_t     mqtt_stats;

    uint64_t last_poll_ok_ms;
    uint64_t mqtt_down_since_ms;
    uint64_t last_uplink_ev_ms;     /* 上次"主动上报"事件的时刻，用于限流 */
    uint8_t  heartbeat;
    uint32_t cmd_seq;               /* 本地命令 id 段（避免与云端撞号）*/
    uint8_t  shutting_down;
    int      serial_fd;
    int      cmd_sock_fd;           /* ★ 本地命令接口（触摸屏 UI 用）*/
} gw;

/* 主动上报事件的最小间隔：WS231 若频繁上报，不能每次都落库+上报，
 * 否则 SQLite 会被写爆、MQTT 也会被刷屏。 */
#define GW_UPLINK_EVENT_MIN_MS   5000U

/* 信号处理函数只能碰它：volatile + sig_atomic_t 是唯一安全的选择。
 * write() 是 async-signal-safe 的，其余都在事件循环里做。 */
static volatile sig_atomic_t g_signal_wake_fd = -1;


/*==============================================================================
 * 信号处理
 *
 * ★ 这里【绝不能】做复杂操作（不能 printf、不能加锁、不能 free）。
 *   只往 eventfd 写 8 字节，剩下的交给事件循环。
 *==============================================================================*/
static void on_signal(int sig)
{
    int      fd  = (int)g_signal_wake_fd;
    uint64_t one = 1U;
    ssize_t  n;

    if (fd < 0) {
        return;
    }
    /* eventfd 的计数由 reactor 一次性读走，这里只负责"戳一下" */
    n = write(fd, &one, sizeof(one));
    (void)n;
    (void)sig;
}


static int install_signal_handlers(int wake_fd)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;      /* 别让 accept/read 被信号打断成 EINTR */

    /* 先存 fd，再装处理函数 —— 反过来会在存之前就可能收到信号 */
    g_signal_wake_fd = wake_fd;

    if (sigaction(SIGINT, &sa, NULL) != 0 ||
        sigaction(SIGTERM, &sa, NULL) != 0) {
        LOG_ERROR(MAIN_MOD, GW_ERR_IO, "安装信号处理失败: %s", strerror(errno));
        return GW_ERR_IO;
    }
    /* 往已断开的串口写会拿到 SIGPIPE 直接杀进程，必须忽略 */
    (void)signal(SIGPIPE, SIG_IGN);
    return GW_OK;
}


/*==============================================================================
 * 辅助：按字段名从快照里取值（描述表驱动的取法，不写 if 设备==A）
 *==============================================================================*/
static int32_t snapshot_value(const gw_device_snapshot_t *snap,
                              const device_desc_t *desc, const char *name)
{
    int idx = device_manager_field_index(desc, name);

    if (idx < 0 || idx >= (int)snap->field_count) {
        return 0;
    }
    return snap->value_milli[idx];
}


/*==============================================================================
 * ★ 遥测上报：按"设备一次读回"打包成一条 JSON
 *
 * 打包而不是每字段一条：一条 MQTT 消息能装下整台设备，
 * 带宽和 broker 压力都小一个数量级。
 *==============================================================================*/
static void publish_telemetry(const gw_device_snapshot_t *snap, const device_desc_t *desc)
{
    char line[MQTT_PAYLOAD_MAX];
    int  n = 0;
    uint8_t i;

    n = snprintf(line, sizeof(line), "{\"ts\":%llu,\"addr\":%u,\"data\":{",
                 (unsigned long long)snap->ts_ms, (unsigned)snap->addr);
    if (n < 0 || (size_t)n >= sizeof(line)) {
        return;
    }

    for (i = 0U; i < snap->field_count && i < desc->field_count; i++) {
        int w = snprintf(line + n, sizeof(line) - (size_t)n, "%s\"%s\":%ld",
                         (i == 0U) ? "" : ",",
                         (desc->fields[i].name != NULL) ? desc->fields[i].name : "f",
                         (long)snap->value_milli[i]);
        if (w < 0 || (size_t)(n + w) >= sizeof(line)) {
            break;
        }
        n += w;
    }
    (void)snprintf(line + n, sizeof(line) - (size_t)n, "}}");

    /* 发布失败不慌：SQLite 已经先把这些值存下来了 */
    if (mqtt_client_publish_telemetry(gw.cfg.mqtt_topic_telemetry, line) != MQTT_OK) {
        LOG_DEBUG(MAIN_MOD, GW_OK, "遥测未发出（MQTT 未连接），已落库");
    }
}


/*==============================================================================
 * 存储落库
 *
 * ★ 必须覆盖【两个从站的全部字段】，否则会出现"读到了却不落库"：
 *     STM32 : status / light / presence / temp / humidity / smoke / fan / fault
 *     WS231 : fault / temp / humidity / water / door / smoke
 *
 *   曾经只写了 6 个（temp/humidity/light/smoke/fan/status），漏了
 *   presence / fault / water / door，现象是：
 *     · UI 上 PRESENCE 永远 NO、DOOR 永远 CLOSED
 *       （UI 读 SQLite，查不到该字段就把状态留在 -1，显示成 NO / CLOSED）
 *     · 而 MQTT 上报是遍历 desc->fields[]，云端反而【能】看到 presence
 *     即"云端有、本地无"，极易被误判成传感器坏了。
 *
 *   device_manager_field_index() 对本设备不存在的字段返回 -1，
 *   下面的 if (idx >= 0) 会跳过，所以把两个设备的字段写在一起是安全的。
 *==============================================================================*/
static void store_telemetry(const gw_device_snapshot_t *snap, const device_desc_t *desc)
{
    static const char *const KEYS[] = {
        "status", "light", "presence", "smoke", "fan", "fault",   /* ── STM32 ── */
        "temp", "humidity", "water", "door"                       /* ── WS231 ── */
    };
    size_t k;

    for (k = 0U; k < (sizeof(KEYS) / sizeof(KEYS[0])); k++) {
        int idx = device_manager_field_index(desc, KEYS[k]);
        if (idx >= 0 && idx < (int)snap->field_count) {
            int rc = storage_put_telemetry(snap->ts_ms, snap->addr,
                                           KEYS[k], snap->value_milli[idx]);
            if (rc == STORAGE_ERR_DISK_FULL) {
                /* 磁盘满：停止继续堆积，交给健康监控告警 */
                return;
            }
        }
    }
}


/*==============================================================================
 * ★ 事件出口：先落库，再上报
 *
 * 顺序不能反：断线时上报会失败，但库里已经有了，
 * 重连后由 storage 的未上报队列补发（at-least-once）。
 *==============================================================================*/
static void emit_event(const gw_event_t *ev, void *ctx)
{
    (void)ctx;

    /* ★ 顺序不能反：先落库再上报。
     *   断线时上报失败，但库里已经有了，重连后由未上报队列补发。 */
    if (storage_put_event(ev) != STORAGE_OK) {
        /* 写失败必须留痕，不能假装成功 */
        LOG_ERROR(MAIN_MOD, GW_ERR_DB, "事件落库失败(%s): %s",
                  storage_last_error(), ev->msg);
    }
    if (mqtt_client_publish_event(ev) != MQTT_OK) {
        LOG_WARN(MAIN_MOD, GW_OK, "事件未上报（MQTT 未连接），已落库待补发");
    }
}


/*==============================================================================
 * 规则引擎的输出
 *==============================================================================*/
static void on_rule_cmd(const gw_command_t *cmd, void *ctx)
{
    (void)ctx;
    (void)storage_put_command(cmd);     /* 命令必须立即落库 */
}


static void on_rule_event(const gw_event_t *ev, void *ctx)
{
    emit_event(ev, ctx);
}


static void on_health_event(const gw_event_t *ev, void *ctx)
{
    emit_event(ev, ctx);
}


/*==============================================================================
 * ★ 轮询响应 / 主动上报
 *
 * 两条路径在这里汇合：都要翻译、都要喂规则引擎、都要落库/上报。
 * 差别只在"是否刷新轮询成功时刻"和"是否计入无在途请求"。
 *==============================================================================*/
static void handle_device_data(const mb_response_t *resp, int unsolicited)
{
    const device_desc_t *desc;
    gw_device_snapshot_t snap;
    rule_device_view_t   view;

    desc = device_manager_find_by_addr(resp->addr);
    if (desc == NULL) {
        return;
    }

    memset(&snap, 0, sizeof(snap));
    snap.addr  = resp->addr;
    snap.ts_ms = gw_now_ms();

    if (resp->reg_count > 0U &&
        device_manager_translate(desc, resp->regs, resp->reg_count, &snap) != GW_OK) {
        LOG_WARN(MAIN_MOD, GW_OK, "addr=%u 翻译失败", resp->addr);
        return;
    }

    /* 把 device_manager 记的在线状态并进来（translate 只填数据部分）*/
    {
        gw_device_snapshot_t st;

        if (device_manager_get_snapshot(resp->addr, &st) == GW_OK) {
            snap.last_seen_ms = st.last_seen_ms;
            snap.online       = st.online;
            snap.fail_count   = st.fail_count;
            snap.ok_count     = st.ok_count;
        }
        snap.ts_ms = gw_now_ms();
    }

    if (unsolicited != 0) {
        /* 主动上报：没有在途请求也收到了合法帧 —— 这本身值得留痕，
         * 但 WS231 可能频繁上报，所以做 5s 限流：
         * 每次都落库会把 SQLite 写爆，也会把 MQTT 刷屏。 */
        if (snap.ts_ms >= gw.last_uplink_ev_ms + GW_UPLINK_EVENT_MIN_MS) {
            gw_event_t ev;

            gw.last_uplink_ev_ms = snap.ts_ms;
            memset(&ev, 0, sizeof(ev));
            ev.ts_ms       = snap.ts_ms;
            ev.level       = (uint8_t)LOG_LEVEL_INFO;
            ev.device_addr = resp->addr;
            ev.code        = GW_EVT_RAW_UPLINK;
            (void)snprintf(ev.msg, sizeof(ev.msg), "%s 主动上报", desc->name);
            emit_event(&ev, NULL);
        }
    }

    /* 规则引擎：温度/烟雾都从快照里按字段名取，不写 if (设备==A) */
    memset(&view, 0, sizeof(view));
    view.addr   = resp->addr;
    view.online = 1U;
    view.temp_x10 = (int16_t)(snapshot_value(&snap, desc, "temp") / 100);
    view.smoke  = (uint8_t)(snapshot_value(&snap, desc, "smoke") != 0 ? 1 : 0);
    (void)rule_engine_on_device(&gw.rules, &view, snap.ts_ms);

    /* 只有"本次数据可信"才入库/上报，避免把故障器的旧值当新值 */
    if (snap.valid != 0U) {
        store_telemetry(&snap, desc);
        publish_telemetry(&snap, desc);
    }

    if (unsolicited == 0) {
        gw.last_poll_ok_ms = snap.ts_ms;
    }
}


static void on_mb_read(const mb_response_t *resp, void *ctx)
{
    (void)ctx;
    handle_device_data(resp, 0);
}


static void on_mb_event(const mb_response_t *resp, void *ctx)
{
    (void)ctx;
    handle_device_data(resp, 1);
}


static void on_mb_offline(uint8_t addr, void *ctx)
{
    const device_desc_t *desc;
    gw_event_t           ev;

    (void)ctx;
    desc = device_manager_find_by_addr(addr);

    memset(&ev, 0, sizeof(ev));
    ev.ts_ms       = gw_now_ms();
    ev.level       = (uint8_t)LOG_LEVEL_ERROR;
    ev.device_addr = addr;
    ev.code        = GW_EVT_DEV_OFFLINE;
    (void)snprintf(ev.msg, sizeof(ev.msg), "%s(addr=%u) 判离线",
                   (desc != NULL) ? desc->name : "?", addr);
    emit_event(&ev, NULL);

    /* 离线也要记进 device_status，重启后才能知道上次谁在线 */
    {
        gw_device_snapshot_t snap;
        if (device_manager_get_snapshot(addr, &snap) == GW_OK) {
            (void)storage_upsert_device_status(addr, snap.last_seen_ms, 0U, snap.fail_count);
        }
    }
}


/*==============================================================================
 * ★ 命令下发：从规则队列取优先级最高的一条写进 Modbus
 *==============================================================================*/
static void drain_command_queue(uint64_t now_ms)
{
    gw_command_t cmd;
    int          rc;

    if (modbus_master_busy(&gw.master) != 0) {
        return;         /* 半双工：总线忙就等下一个节拍，绝不并发 */
    }
    if (rule_engine_pop_highest(&gw.rules, &cmd) != GW_OK) {
        return;
    }

    rc = modbus_master_write_reg(&gw.master, cmd.device_addr, cmd.reg, cmd.value, now_ms);
    if (rc == MB_OK) {
        cmd.state = GW_CMD_STATE_SENT;
        (void)storage_update_command_state(cmd.command_id, GW_CMD_STATE_SENT);
        (void)mqtt_client_publish_cmd_ack(&cmd, "sent");
        LOG_INFO(MAIN_MOD, GW_OK, "命令 #%u 已下发 addr=%u reg=0x%04X val=%u",
                 cmd.command_id, cmd.device_addr, cmd.reg, cmd.value);
    } else if (rc == MB_ERR_BUSY) {
        /* 放回队列尾——不能丢 */
        (void)rule_engine_push_with_id(&gw.rules, cmd.command_id, cmd.source,
                                       cmd.device_addr, cmd.reg, cmd.value,
                                       cmd.reason, cmd.ts_ms);
    } else {
        cmd.state = GW_CMD_STATE_FAILED;
        (void)storage_update_command_state(cmd.command_id, GW_CMD_STATE_FAILED);
        (void)mqtt_client_publish_cmd_ack(&cmd, "failed");
        LOG_ERROR(MAIN_MOD, rc, "命令 #%u 下发失败", cmd.command_id);
    }
}


/*==============================================================================
 * ★ 云端命令入口：强制经过幂等闸门
 *==============================================================================*/
static void on_cloud_cmd(const mqtt_cmd_t *cmd, void *ctx)
{
    uint64_t now_ms = gw_now_ms();
    int      rc;

    (void)ctx;

    /* 云端命令的 id 直接来自消息，重复到达时这里挡掉 */
    rc = rule_engine_submit_cloud_cmd(&gw.rules, cmd->command_id,
                                      cmd->device_addr, cmd->reg, cmd->value, now_ms);
    if (rc == GW_ERR_DUPLICATE) {
        /* 幂等命中：重复的 QoS1 重发不会被执行第二遍 */
        LOG_WARN(MAIN_MOD, GW_ERR_DUPLICATE, "云端命令 #%u 重复，未重复执行", cmd->command_id);
    } else if (rc != GW_OK) {
        LOG_ERROR(MAIN_MOD, rc, "云端命令 #%u 入队失败", cmd->command_id);
    }
}


/*==============================================================================
 * MQTT 连接状态变化：断线落库，重连补发
 *==============================================================================*/
static void on_mqtt_state(int connected, void *ctx)
{
    (void)ctx;

    if (connected != 0) {
        storage_event_row_t rows[STORAGE_RESEND_BATCH];
        uint32_t            ids[STORAGE_RESEND_BATCH];
        int                 n;
        int                 i;

        gw.mqtt_down_since_ms = 0U;
        LOG_INFO(MAIN_MOD, GW_OK, "MQTT 恢复，开始补发离线期间的事件");

        /* ★ 断线期间的告警都在 SQLite 里，逐批补发并标记 sent */
        for (;;) {
            n = storage_fetch_unsent_events(rows, STORAGE_RESEND_BATCH);
            if (n <= 0) {
                break;
            }
            for (i = 0; i < n; i++) {
                if (mqtt_client_publish_event(&rows[i].ev) != MQTT_OK) {
                    return;         /* 又断了：这一批下轮再来 */
                }
                ids[i] = rows[i].id;
            }
            (void)storage_mark_events_sent(ids, (uint8_t)n);
            if (n < (int)STORAGE_RESEND_BATCH) {
                break;
            }
        }
    } else {
        gw.mqtt_down_since_ms = gw_now_ms();
        LOG_WARN(MAIN_MOD, GW_OK, "MQTT 断开，此后的事件先落 SQLite");
    }
}


/*==============================================================================
 * 定时任务
 *==============================================================================*/
static void task_poll(uint64_t now_ms, void *ctx)
{
    (void)ctx;
    (void)modbus_master_poll(&gw.master, now_ms);
    drain_command_queue(now_ms);
    health_monitor_beat(&gw.health, GW_BEAT_POLL);
}


static void task_mqtt(uint64_t now_ms, void *ctx)
{
    (void)ctx;
    (void)mqtt_client_tick(now_ms);
    mqtt_client_get_stats(&gw.mqtt_stats);
    health_monitor_beat(&gw.health, GW_BEAT_MQTT);
}


static void task_storage(uint64_t now_ms, void *ctx)
{
    int rc;

    /*--------------------------------------------------------------------------
     * ★★ 2026-10-11 修复：落库失败要【限流】，不能每拍都报 ★★
     *
     *   原来的写法：只要 storage_flush() 失败就 report 一个事件。
     *   而 storage 的行为是"每拍都试一次 COMMIT"，于是失败时：
     *       每 500ms 产生一条 "遥测提交失败" 事件
     *     → 这个事件本身也要落库 → 又失败
     *     → 日志每秒刷两条、MQTT 也被灌满
     *   实测刷了几百条，把真正的信息全淹了。
     *
     *   改成【只在状态翻转时报告一次】：
     *       正常 → 失败：报一次 ERROR
     *       失败 → 恢复：报一次 INFO
     *       持续失败   ：只记计数，不重复报
     *------------------------------------------------------------------------*/
    static uint8_t s_storage_down = 0U;   /* 0 = 正常，1 = 已判定落库失败 */

    (void)ctx;
    rc = storage_flush(now_ms);

    if (rc != STORAGE_OK) {
        if (s_storage_down == 0U) {
            s_storage_down = 1U;
            (void)health_monitor_report(&gw.health, HEALTH_ITEM_STORAGE,
                                        (uint8_t)LOG_LEVEL_ERROR, GW_ADDR_GATEWAY,
                                        (rc == STORAGE_ERR_DISK_FULL)
                                            ? GW_EVT_DISK_FULL : GW_EVT_DB_ERROR,
                                        (rc == STORAGE_ERR_DISK_FULL)
                                            ? "遥测提交失败：磁盘满（后续同类失败不再重复上报）"
                                            : "遥测提交失败（后续同类失败不再重复上报）");
        }
        /* 持续失败：只留 DEBUG 痕迹，不再产生事件（避免刷屏与自激循环） */
        LOG_DEBUG(MAIN_MOD, rc, "storage: 落库仍失败（已限流，不再重复上报）");
    } else if (s_storage_down != 0U) {
        s_storage_down = 0U;
        (void)health_monitor_report(&gw.health, HEALTH_ITEM_STORAGE,
                                    (uint8_t)LOG_LEVEL_INFO, GW_ADDR_GATEWAY,
                                    GW_EVT_DB_OK, "遥测提交已恢复");
    }

    health_monitor_beat(&gw.health, GW_BEAT_STORAGE);
}


static void task_health(uint64_t now_ms, void *ctx)
{
    health_input_t  in;
    storage_stats_t ss;
    uint32_t        req = 0U, resp = 0U, to = 0U, unsol = 0U;
    uint8_t         i;

    (void)ctx;

    memset(&in, 0, sizeof(in));
    memset(&ss, 0, sizeof(ss));
    storage_get_stats(&ss);
    modbus_master_get_stats(&gw.master, &req, &resp, &to, &unsol);

    in.now_ms           = now_ms;
    in.dev_count        = device_manager_count();
    in.dev_online       = modbus_master_online_count(&gw.master);
    in.last_poll_ok_ms  = gw.last_poll_ok_ms;
    in.cmd_queue_depth  = rule_engine_queue_depth(&gw.rules);
    in.cmd_queue_cap    = (uint16_t)RULE_CMD_QUEUE_DEPTH;
    in.storage_dropped  = ss.dropped;
    in.storage_disk_full = ss.disk_full_count;
    in.mqtt_connected   = (uint8_t)mqtt_client_is_connected();
    in.mqtt_down_since_ms = gw.mqtt_down_since_ms;
    in.event_ring_dropped = 0U;
    in.heartbeat        = gw.heartbeat;

    (void)health_monitor_tick(&gw.health, &in);

    /* 每个设备的状态落库，重启后能恢复"上次谁在线" */
    for (i = 0U; i < in.dev_count; i++) {
        const device_desc_t *d = device_manager_get(i);
        gw_device_snapshot_t snap;

        if (d == NULL || device_manager_get_snapshot(d->addr, &snap) != GW_OK) {
            continue;
        }
        (void)storage_upsert_device_status(d->addr, snap.last_seen_ms,
                                           snap.online, snap.fail_count);
    }

    gw.heartbeat = 0U;      /* 清心跳，下一周期重新累加 */
    LOG_DEBUG(MAIN_MOD, GW_OK, "轮询统计: 请求 %u 响应 %u 超时 %u 主动上报 %u",
              req, resp, to, unsol);
}


/*------------------------------------------------------------------------------
 * 每秒一次：上报网关状态（retained，看板打开就能看到）
 *------------------------------------------------------------------------------*/
static void task_status(uint64_t now_ms, void *ctx)
{
    char json[256];

    (void)now_ms;
    (void)ctx;

    (void)snprintf(json, sizeof(json),
                   "{\"online\":%s,\"devices\":%u,\"online_devices\":%u,"
                   "\"fan\":%u,\"queue\":%u,\"mqtt\":%s,\"ver\":\"%s\"}",
                   (gw.shutting_down != 0U) ? "false" : "true",
                   (unsigned)device_manager_count(),
                   (unsigned)modbus_master_online_count(&gw.master),
                   (unsigned)rule_engine_fan_state(&gw.rules),
                   (unsigned)rule_engine_queue_depth(&gw.rules),
                   (mqtt_client_is_connected() != 0) ? "up" : "down",
                   GATEWAY_VERSION);
    (void)mqtt_client_publish_status(json);
}


/*==============================================================================
 * 串口可读
 *==============================================================================*/
static void on_serial_event(int fd, uint32_t events, void *ctx)
{
    uint8_t buf[256];
    int     n;

    (void)ctx;

    if ((events & REACTOR_ERR) != 0U) {
        /* USB 转串口被拔了：报错但不退出，插回来还能继续用 */
        LOG_ERROR(MAIN_MOD, GW_ERR_IO, "串口异常/挂断 (events=0x%X)", events);
        return;
    }
    if ((events & REACTOR_IN) == 0U) {
        return;
    }

    /* epoll 说可读就读一次。半包/粘包全交给 frame_parser，
     * 这里绝不自己拼帧（那是 protocol 层的唯一职责）。 */
    n = serial_port_read(fd, buf, sizeof(buf), 0);
    if (n > 0) {
        (void)modbus_master_on_recv(&gw.master, buf, (size_t)n);
    } else if (n < 0 && n != SERIAL_ERR_AGAIN) {
        LOG_WARN(MAIN_MOD, n, "串口读失败");
    }
}


/*==============================================================================
 * ★ 本地命令接口（触摸屏 UI 连进来）
 *
 * 为什么放在这里：
 *   和串口回调并列 —— 都是"外部事件源可读"这一类，
 *   放在一起看得清楚（一个是总线，一个是本机 UI）。
 *
 * ★ 命令不在这里直接写 Modbus，而是鍔到 rule_engine：
 *   这样 UI 命令和云端 MQTT 命令走同一条路（幂等 + 优先级队列）。
 *==============================================================================*/
static void on_cmd_sock_event(int fd, uint32_t events, void *ctx)
{
    (void)ctx;

    if ((events & REACTOR_ERR) != 0U) {
        LOG_ERROR(MAIN_MOD, GW_ERR_IO, "本地命令 socket 异常 (events=0x%X)", events);
        return;
    }
    if ((events & REACTOR_IN) == 0U) {
        return;
    }

    /* 短连接：里面会 accept + 收一行 + 回一行 + 关掉 */
    cmd_socket_on_accept(fd, &gw.rules);
}


/*==============================================================================
 * 优雅退出
 *
 * 顺序：停止收新活 -> 保存内存状态 -> 关链路 -> 关日志。
 * 每步都可能失败，但都不能中断后面的步骤（否则会漏刷数据）。
 *==============================================================================*/
static void graceful_shutdown(void)
{
    uint8_t  i;
    uint8_t  count;
    uint32_t req = 0U, resp = 0U, to = 0U, unsol = 0U;
    storage_stats_t ss;

    if (gw.shutting_down != 0U) {
        return;
    }
    gw.shutting_down = 1U;
    LOG_INFO(MAIN_MOD, GW_OK, "开始优雅退出");

    /* ① 停止接收新请求：从事件循环摘掉串口，不再收字节 */
    if (gw.serial_fd >= 0) {
        (void)reactor_del_fd(&gw.reactor, gw.serial_fd);
    }

    /* ② 保存状态：内存里的遥测先落盘，再刷设备状态。
     *    命令队列不清空 —— 里面可能还有没下发的消防命令，
     *    留在库里（storage_put_command 已落）比丢掉好。 */
    (void)storage_flush(gw_now_ms());

    count = device_manager_count();
    for (i = 0U; i < count; i++) {
        const device_desc_t *d = device_manager_get(i);
        gw_device_snapshot_t snap;

        if (d == NULL || device_manager_get_snapshot(d->addr, &snap) != GW_OK) {
            continue;
        }
        (void)storage_upsert_device_status(d->addr, snap.last_seen_ms,
                                           snap.online, snap.fail_count);
    }

    /* ③ 汇总最后一份运行报告，现场排查就靠它 */
    modbus_master_get_stats(&gw.master, &req, &resp, &to, &unsol);
    storage_get_stats(&ss);
    LOG_INFO(MAIN_MOD, GW_OK,
             "运行汇总: 请求 %u 响应 %u 超时 %u 主动上报 %u | 遥测 %u 事件 %u 命令 %u 提交 %u",
             req, resp, to, unsol, ss.telemetry_rows, ss.events_rows,
             ss.commands_rows, ss.commits);

    /* ④ 关闭资源
     *
     * ★★ 2026-10-12 修复★★
     *   原来这里先把 gw.cmd_sock_fd / gw.serial_fd 置成 -1，
     *   然后才用 "if (gw.cmd_sock_fd >= 0)" 去关它——判断永远不成立，
     *   结果是：
     *     · socket 文件没删掉（下次启动靠 open() 里的 unlink 兑底）
     *     · reactor_del_fd 没调（不致命，马上就 reactor_deinit 了）
     *   现在改成【先关资源、后置标志】，顺序正确。 */
    mqtt_client_deinit();               /* 会发 retained 离线状态 + LWT 收尾 */

    /* ★ 先关本地命令接口（并删掉 socket 文件）*/
    if (gw.cmd_sock_fd >= 0) {
        (void)reactor_del_fd(&gw.reactor, gw.cmd_sock_fd);
        cmd_socket_close(gw.cmd_sock_fd);   /* 内部会 unlink socket 文件 */
        gw.cmd_sock_fd = -1;
    }

    /* ★ 再关串口 */
    transport_close(&gw.serial);
    gw.serial_fd = -1;

    reactor_deinit(&gw.reactor);
    storage_close();
    logger_close();
}


/*==============================================================================
 * 初始化
 *==============================================================================*/
void gateway_print_usage(const char *prog)
{
    (void)fprintf(stderr,
                  "用法: %s [-c 配置文件] [-d 串口] [-b 波特率] [-l 日志级别] [-h]\n"
                  "  -c  配置文件路径（默认依次找 ./gateway.conf, ./config/gateway.conf,\n"
                  "      /etc/warehouse-gateway.conf）\n"
                  "  -d  串口设备，如 /dev/ttySAC1\n"
                  "  -b  波特率，默认 9600\n"
                  "  -l  日志级别 0=ERROR 1=WARN 2=INFO 3=DEBUG\n"
                  "  -h  显示帮助\n",
                  (prog != NULL) ? prog : "gateway");
}


static int init_all(const char *cfg_path)
{
    mb_config_t          mb_cfg;
    mqtt_config_t        mq_cfg;
    health_config_t      h_cfg;
    rule_config_t        r_cfg;
    const device_desc_t *table;
    uint8_t              dev_count = 0U;

    /* ---- 配置 ---- */
    (void)config_load_auto(&gw.cfg, cfg_path);
    (void)logger_init((log_level_t)gw.cfg.log_level, gw.cfg.log_path,
                      (int)gw.cfg.log_console);
    gateway_config_dump(&gw.cfg);

    LOG_INFO(MAIN_MOD, GW_OK, "仓库网关启动 v%s (一阶段：单线程事件循环)",
             GATEWAY_VERSION);

    /* ---- 设备表 ---- */
    table = device_manager_default_table(&dev_count);
    if (device_manager_init(table, dev_count) != GW_OK) {
        LOG_ERROR(MAIN_MOD, GW_ERR_PARAM, "设备表初始化失败");
        return GW_EXIT_FATAL;
    }

    /* ---- 存储 ---- */
    if (storage_open(gw.cfg.db_path, gw.cfg.db_batch_rows, gw.cfg.db_flush_ms) != STORAGE_OK) {
        /* 存储起不来还能跑，但必须让运维看见 */
        LOG_ERROR(MAIN_MOD, GW_ERR_DB, "数据库打开失败，本次运行不落库");
    }

    /* ---- 规则引擎 ---- */
    rule_config_defaults(&r_cfg);
    r_cfg.temp_on_x10    = gw.cfg.temp_on_x10;
    r_cfg.temp_off_x10   = gw.cfg.temp_off_x10;
    r_cfg.temp_linger_ms = gw.cfg.temp_linger_ms;
    r_cfg.temp_addr      = DEV_WS231_ADDR;      /* 温度取 WS231 */
    /* ★ 烟雾必须取 WS231，不能取 STM32：
     *   STM32 板子上【没有烟雾传感器】，它的 REG_SMOKE 只是占位，恒为 0。
     *   写成 DEV_STM32_ADDR 的后果：UI 上 WS231 检测到烟会显示 "SMOKE ALARM"，
     *   但规则引擎读的是 STM32 的 0 → 蜂鸣器不响、告警事件也不产生
     *   （安全功能静默失效，最危险的一类 bug）。 */
    r_cfg.smoke_addr     = DEV_WS231_ADDR;      /* 烟雾取 WS231 的 REG_SMOKE */
    r_cfg.actuator_addr  = DEV_STM32_ADDR;      /* 风扇命令写 STM32 */
    r_cfg.fan_cmd_reg    = DEV_STM32_FAN_CMD_REG;
    if (rule_engine_init(&gw.rules, &r_cfg) != GW_OK) {
        LOG_ERROR(MAIN_MOD, GW_ERR_PARAM, "规则引擎初始化失败");
        return GW_EXIT_FATAL;
    }
    rule_engine_set_cmd_hook(&gw.rules, on_rule_cmd, NULL);
    rule_engine_set_event_hook(&gw.rules, on_rule_event, NULL);

    /* ---- 串口 ---- */
    serial_port_transport_init(&gw.serial, gw.cfg.serial_dev);
    gw.serial_fd = serial_port_open(gw.cfg.serial_dev, (int)gw.cfg.serial_baud);
    if (gw.serial_fd < 0) {
        /* 串口起不来是致命的：主站没有总线可轮询，跑着也没意义 */
        LOG_ERROR(MAIN_MOD, GW_EXIT_FATAL, "串口打开失败: %s @ %u",
                  gw.cfg.serial_dev, gw.cfg.serial_baud);
        return GW_EXIT_FATAL;
    }

    /* ---- Modbus 主站 ---- */
    memset(&mb_cfg, 0, sizeof(mb_cfg));
    mb_cfg.timeout_ms        = gw.cfg.poll_timeout_ms;
    mb_cfg.retry             = gw.cfg.poll_retry;
    mb_cfg.offline_threshold = gw.cfg.poll_offline_threshold;
    mb_cfg.scan_ms           = (uint16_t)gw.cfg.poll_scan_ms;
    mb_cfg.gap_ms            = 200U;

    /* 主站通过 transport 抽象收发；ctx 为空时 serial_port 会退回自己的
     * 已打开句柄，所以这里不需要再传 fd。 */
    if (modbus_master_init(&gw.master, &gw.serial, &mb_cfg) != MB_OK) {
        LOG_ERROR(MAIN_MOD, GW_ERR_PARAM, "主站初始化失败");
        return GW_EXIT_FATAL;
    }
    modbus_master_set_callbacks(&gw.master, on_mb_read, NULL,
                                on_mb_event, NULL, on_mb_offline, NULL);

    /* ---- 健康监控 ---- */
    memset(&h_cfg, 0, sizeof(h_cfg));
    h_cfg.period_ms         = gw.cfg.health_period_ms;
    h_cfg.queue_warn_depth  = gw.cfg.queue_warn_depth;
    h_cfg.poll_stall_ms     = gw.cfg.poll_timeout_ms * 10U;
    h_cfg.mqtt_down_warn_ms = 30000U;
    (void)health_monitor_init(&gw.health, &h_cfg);
    health_monitor_set_event_hook(&gw.health, on_health_event, NULL);

    /* ---- MQTT ---- */
    memset(&mq_cfg, 0, sizeof(mq_cfg));
    (void)snprintf(mq_cfg.host, sizeof(mq_cfg.host), "%s", gw.cfg.mqtt_host);
    mq_cfg.port = gw.cfg.mqtt_port;
    (void)snprintf(mq_cfg.client_id, sizeof(mq_cfg.client_id), "%s", gw.cfg.mqtt_client_id);
    (void)snprintf(mq_cfg.user, sizeof(mq_cfg.user), "%s", gw.cfg.mqtt_user);
    (void)snprintf(mq_cfg.pass, sizeof(mq_cfg.pass), "%s", gw.cfg.mqtt_pass);
    (void)snprintf(mq_cfg.topic_telemetry, sizeof(mq_cfg.topic_telemetry), "%s",
                   gw.cfg.mqtt_topic_telemetry);
    (void)snprintf(mq_cfg.topic_event, sizeof(mq_cfg.topic_event), "%s",
                   gw.cfg.mqtt_topic_event);
    (void)snprintf(mq_cfg.topic_cmd, sizeof(mq_cfg.topic_cmd), "%s", gw.cfg.mqtt_topic_cmd);
    (void)snprintf(mq_cfg.topic_status, sizeof(mq_cfg.topic_status), "%s",
                   gw.cfg.mqtt_topic_status);
    mq_cfg.keepalive_s    = gw.cfg.mqtt_keepalive_s;
    mq_cfg.backoff_min_ms = gw.cfg.mqtt_backoff_min_ms;
    mq_cfg.backoff_max_ms = gw.cfg.mqtt_backoff_max_ms;

    if (mqtt_client_init(&mq_cfg) != MQTT_OK) {
        /* MQTT 起不来不致命：本地规则 + 落库仍然工作，重连由 tick 负责 */
        LOG_ERROR(MAIN_MOD, MQTT_ERR_CONN, "MQTT 初始化失败，先离线运行");
    } else {
        mqtt_client_set_cmd_handler(on_cloud_cmd, NULL);
        mqtt_client_set_state_handler(on_mqtt_state, NULL);
    }

    return GW_EXIT_OK;
}


/*==============================================================================
 * 定时器注册
 *==============================================================================*/
static struct {
    reactor_timer_t poll;
    reactor_timer_t mqtt;
    reactor_timer_t storage;
    reactor_timer_t health;
    reactor_timer_t status;
} g_timers;


/* MQTT 的 fd 回调适配：把 mqtt_client 的掩码翻成 reactor 的掩码 */
static void on_mqtt_fd(int fd, uint32_t events, void *ctx)
{
    uint32_t mqtt_ev = 0U;

    (void)fd;
    (void)ctx;

    if ((events & REACTOR_IN) != 0U) {
        mqtt_ev |= MQTT_EV_IN;
    }
    if ((events & REACTOR_OUT) != 0U) {
        mqtt_ev |= MQTT_EV_OUT;
    }
    if ((events & REACTOR_ERR) != 0U) {
        mqtt_ev |= MQTT_EV_ERR;
    }
    (void)mqtt_client_socket_event(mqtt_ev);
}


static int mqtt_fd_add_adapter(void *r, int fd, uint32_t events, void *ctx)
{
    uint32_t re = 0U;

    if ((events & MQTT_EV_IN) != 0U) {
        re |= REACTOR_IN;
    }
    if ((events & MQTT_EV_OUT) != 0U) {
        re |= REACTOR_OUT;
    }
    return reactor_add_fd((reactor_t *)r, fd, re, on_mqtt_fd, ctx, "mqtt");
}


static int mqtt_fd_mod_adapter(void *r, int fd, uint32_t events)
{
    uint32_t re = 0U;

    if ((events & MQTT_EV_IN) != 0U) {
        re |= REACTOR_IN;
    }
    if ((events & MQTT_EV_OUT) != 0U) {
        re |= REACTOR_OUT;
    }
    return reactor_mod_fd((reactor_t *)r, fd, re);
}


static int mqtt_fd_del_adapter(void *r, int fd)
{
    return reactor_del_fd((reactor_t *)r, fd);
}


static void register_timers(void)
{
    reactor_timer_init(&g_timers.poll, task_poll, NULL,
                       gw.cfg.poll_scan_ms, REACTOR_TIMER_REPEAT, "poll");
    reactor_timer_init(&g_timers.mqtt, task_mqtt, NULL,
                       200U, REACTOR_TIMER_REPEAT, "mqtt");
    reactor_timer_init(&g_timers.storage, task_storage, NULL,
                       500U, REACTOR_TIMER_REPEAT, "storage");
    reactor_timer_init(&g_timers.health, task_health, NULL,
                       1000U, REACTOR_TIMER_REPEAT, "health");
    reactor_timer_init(&g_timers.status, task_status, NULL,
                       1000U, REACTOR_TIMER_REPEAT, "status");

    (void)reactor_add_timer(&gw.reactor, &g_timers.poll);
    (void)reactor_add_timer(&gw.reactor, &g_timers.mqtt);
    (void)reactor_add_timer(&gw.reactor, &g_timers.storage);
    (void)reactor_add_timer(&gw.reactor, &g_timers.health);
    (void)reactor_add_timer(&gw.reactor, &g_timers.status);
}


/*==============================================================================
 * main
 *==============================================================================*/
int main(int argc, char **argv)
{
    const char *cfg_path = NULL;
    int         opt;
    int         rc;

    memset(&gw, 0, sizeof(gw));
    gw.serial_fd = -1;

    while ((opt = getopt(argc, argv, "hc:d:b:l:")) != -1) {
        switch (opt) {
        case 'c':
            cfg_path = optarg;
            break;
        case 'd':
            (void)snprintf(gw.cfg.serial_dev, sizeof(gw.cfg.serial_dev), "%s", optarg);
            break;
        case 'b':
            gw.cfg.serial_baud = (uint32_t)strtoul(optarg, NULL, 10);
            break;
        case 'l':
            gw.cfg.log_level = (uint8_t)strtoul(optarg, NULL, 10);
            break;
        case 'h':
        default:
            gateway_print_usage(argv[0]);
            return (opt == 'h') ? GW_EXIT_OK : GW_EXIT_USAGE;
        }
    }

    rc = init_all(cfg_path);
    if (rc != GW_EXIT_OK) {
        logger_close();
        return rc;
    }

    /* ---- reactor：先建 epoll/eventfd，再装信号 ---- */
    if (reactor_init(&gw.reactor) != REACTOR_OK) {
        LOG_ERROR(MAIN_MOD, GW_ERR_IO, "事件循环初始化失败");
        logger_close();
        return GW_EXIT_FATAL;
    }
    if (install_signal_handlers(reactor_wake_fd(&gw.reactor)) != GW_OK) {
        reactor_deinit(&gw.reactor);
        logger_close();
        return GW_EXIT_FATAL;
    }

    /* 信号到达时 reactor 会跑这个钩子 —— 但它只是"开始退出"，
     * 真正的收尾在 reactor_run 返回后做，那样顺序更直观可控。 */
    reactor_set_shutdown_hook(&gw.reactor, NULL, NULL);

    /* ---- 把串口接进事件循环 ---- */
    if (reactor_add_fd(&gw.reactor, gw.serial_fd, REACTOR_IN,
                       on_serial_event, NULL, "serial") < 0) {
        LOG_ERROR(MAIN_MOD, GW_ERR_IO, "串口注册进 reactor 失败");
        reactor_deinit(&gw.reactor);
        logger_close();
        return GW_EXIT_FATAL;
    }

    /*--------------------------------------------------------------------------
     * ★ 本地命令接口（Unix 域 socket）
     *
     * 为什么要有它：
     *   触摸屏 UI 是独立进程，需要一条“本机下命令”的通道。
     *   用 Unix 域 socket 而不是 TCP：
     *     · 不占端口，不会被外部访问（安全，只能本机连）
     *     · 无需走网络栈，延迟更低
     *     · 用文件系统权限控制访问
     *
     * 失败不致命：没有 UI 时网关照常跑（云端控制不受影响）。
     *------------------------------------------------------------------------*/
    gw.cmd_sock_fd = cmd_socket_open(GW_CMD_SOCK_PATH);
    if (gw.cmd_sock_fd < 0) {
        LOG_WARN(MAIN_MOD, GW_ERR_IO,
                 "本地命令接口初始化失败（触摸屏 UI 将不可用，云端控制照常）");
    } else if (reactor_add_fd(&gw.reactor, gw.cmd_sock_fd, REACTOR_IN,
                              on_cmd_sock_event, NULL, "cmd_sock") < 0) {
        LOG_ERROR(MAIN_MOD, GW_ERR_IO, "本地命令接口注册到 reactor 失败");
        cmd_socket_close(gw.cmd_sock_fd);   /* 内部会 unlink socket 文件 */
        gw.cmd_sock_fd = -1;
    }

    /* ---- 把 MQTT 接进事件循环（失败也不退出：先跑离线，靠 tick 重连）---- */
    (void)mqtt_client_attach_reactor(&gw.reactor, mqtt_fd_add_adapter,
                                     mqtt_fd_mod_adapter, mqtt_fd_del_adapter);

    register_timers();

    LOG_INFO(MAIN_MOD, GW_OK, "进入事件循环（Ctrl-C 退出）");
    rc = reactor_run(&gw.reactor);

    graceful_shutdown();
    return (rc == REACTOR_OK) ? GW_EXIT_OK : GW_EXIT_FATAL;
}
