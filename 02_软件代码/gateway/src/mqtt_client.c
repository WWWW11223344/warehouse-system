/*==============================================================================
 * mqtt_client.c
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：M26 MQTT 客户端实现（mosquitto 低层 loop 接口接进 epoll）
 *==============================================================================*/

#include "mqtt_client.h"
#include "logger.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <mosquitto.h>

#define MQTT_MOD           "mqtt"
#define MQTT_LWT_OFFLINE   "{\"online\":false,\"reason\":\"lwt\"}"
#define MQTT_LWT_ONLINE    "{\"online\":true}"

static struct {
    struct mosquitto *mosq;
    mqtt_config_t     cfg;
    int               inited;       /* mosquitto_lib 初始化过 */
    int               connected;
    int               want_write;   /* 有出站数据待写，需要 POLLOUT */
    int               sock;

    void             *reactor;
    mqtt_fd_add_fn    add_fd;
    mqtt_fd_mod_fn    mod_fd;
    mqtt_fd_del_fn    del_fd;
    int               registered;   /* socket 是否已注册进 reactor */

    uint64_t          next_retry_ms;/* 到点才重连 */
    uint32_t          backoff_ms;

    mqtt_cmd_fn       on_cmd;
    void             *on_cmd_ctx;
    mqtt_state_fn     on_state;
    void             *on_state_ctx;

    mqtt_stats_t      stats;
} g_mqtt;


/* 前向声明 */
static void mqtt_unregister_socket(void);
static void mqtt_update_pollout(void);
static int  mqtt_handle_link_error(void);
static int  mqtt_retry_connect(void);
static int  conn_result_ok(int rc);


/*==============================================================================
 * ★ 非阻塞连接的结果判定
 *
 * 要点：mosquitto_connect_async / mosquitto_reconnect_async 走非阻塞 socket，
 *   TCP 三次握手没完成时 mosquitto 返回 MOSQ_ERR_CONN_PENDING(-1)，
 *   但此时【socket 已经建好了】。
 *   把它当失败会直接丢掉一个可用连接，结果是永远连不上 broker。
 *   判据：MOSQ_ERR_SUCCESS 或 MOSQ_ERR_CONN_PENDING 都算"已发起"。
 *==============================================================================*/
static int conn_result_ok(int rc)
{
    return (rc == MOSQ_ERR_SUCCESS || rc == MOSQ_ERR_CONN_PENDING) ? 1 : 0;
}


/*==============================================================================
 * ★ 指数退避
 *
 *   1s → 2s → 4s → 8s → 15s(封顶)。翻倍而不是加固定值：
 *   断网初期要快速恢复；断了很久就没必要每秒去撞一次。
 *==============================================================================*/
uint32_t mqtt_client_backoff_next(uint32_t current_ms, const mqtt_config_t *cfg)
{
    uint32_t lo;
    uint32_t hi;
    uint32_t next;

    if (cfg == NULL) {
        return 1000U;
    }
    lo = (cfg->backoff_min_ms == 0U) ? 1000U : cfg->backoff_min_ms;
    hi = (cfg->backoff_max_ms == 0U) ? 15000U : cfg->backoff_max_ms;
    if (hi < lo) {
        hi = lo;
    }
    if (current_ms == 0U) {
        return lo;
    }
    next = current_ms * 2U;
    if (next < current_ms) {        /* 溢出保护 */
        return hi;
    }
    return (next > hi) ? hi : next;
}


/*==============================================================================
 * socket 注册
 *==============================================================================*/
static void mqtt_register_socket(void)
{
    int rc;

    if (g_mqtt.mosq == NULL || g_mqtt.add_fd == NULL) {
        return;
    }
    g_mqtt.sock = mosquitto_socket(g_mqtt.mosq);
    if (g_mqtt.sock < 0) {
        return;
    }

    rc = g_mqtt.add_fd(g_mqtt.reactor, g_mqtt.sock,
                       MQTT_EV_IN | (g_mqtt.want_write ? MQTT_EV_OUT : 0U),
                       &g_mqtt);
    if (rc < 0) {
        LOG_ERROR(MQTT_MOD, rc, "broker socket(%d) 注册进 reactor 失败", g_mqtt.sock);
        return;
    }
    g_mqtt.registered = 1;
    LOG_INFO(MQTT_MOD, GW_OK, "broker socket=%d 已接入事件循环", g_mqtt.sock);
}


static void mqtt_unregister_socket(void)
{
    if (g_mqtt.registered != 0 && g_mqtt.del_fd != NULL && g_mqtt.sock >= 0) {
        (void)g_mqtt.del_fd(g_mqtt.reactor, g_mqtt.sock);
    }
    g_mqtt.sock       = -1;
    g_mqtt.registered = 0;
}


/* 有出站数据时才追加可写关注：常开 POLLOUT 会让事件循环空转 */
static void mqtt_update_pollout(void)
{
    uint32_t events;

    if (g_mqtt.registered == 0 || g_mqtt.mod_fd == NULL || g_mqtt.sock < 0) {
        return;
    }
    events = MQTT_EV_IN | (g_mqtt.want_write ? MQTT_EV_OUT : 0U);
    (void)g_mqtt.mod_fd(g_mqtt.reactor, g_mqtt.sock, events);
}


/*------------------------------------------------------------------------------
 * 链路出错：统一走"退避 + 排期重连"
 *------------------------------------------------------------------------------*/
static int mqtt_handle_link_error(void)
{
    mqtt_unregister_socket();

    if (g_mqtt.connected != 0) {
        g_mqtt.connected = 0;
        g_mqtt.stats.disconnects++;
        if (g_mqtt.on_state != NULL) {
            g_mqtt.on_state(0, g_mqtt.on_state_ctx);   /* 通知 main 落库 */
        }
    }

    g_mqtt.backoff_ms       = mqtt_client_backoff_next(g_mqtt.backoff_ms, &g_mqtt.cfg);
    g_mqtt.stats.backoff_ms = g_mqtt.backoff_ms;
    g_mqtt.next_retry_ms    = gw_now_ms() + g_mqtt.backoff_ms;

    LOG_WARN(MQTT_MOD, GW_OK, "MQTT 链路断开，%.1fs 后重连（已试 %u 次）",
             (double)g_mqtt.backoff_ms / 1000.0, g_mqtt.stats.reconnects);
    return MQTT_ERR_CONN;
}


static int mqtt_retry_connect(void)
{
    mqtt_config_t *c  = &g_mqtt.cfg;
    int            rc;

    g_mqtt.stats.reconnects++;
    g_mqtt.next_retry_ms = 0U;

    rc = mosquitto_reconnect_async(g_mqtt.mosq);
    if (!conn_result_ok(rc)) {
        LOG_WARN(MQTT_MOD, GW_OK, "reconnect_async 失败: %s", mosquitto_strerror(rc));
        return mqtt_handle_link_error();
    }
    LOG_INFO(MQTT_MOD, GW_OK, "重连中: %s:%u", c->host, c->port);

    (void)mosquitto_loop_misc(g_mqtt.mosq);
    mqtt_register_socket();
    return MQTT_OK;
}


/*==============================================================================
 * mosquitto 回调（全部在事件循环线程里跑）
 *==============================================================================*/
static void on_connect_cb(struct mosquitto *mosq, void *obj, int rc)
{
    (void)mosq;
    (void)obj;

    if (rc != 0) {
        LOG_ERROR(MQTT_MOD, MQTT_ERR_CONN, "broker 拒绝连接: %s",
                  mosquitto_connack_string(rc));
        (void)mqtt_handle_link_error();
        return;
    }

    g_mqtt.connected  = 1;
    g_mqtt.stats.connects++;
    g_mqtt.backoff_ms = 0U;             /* 连上了就清退避 */
    g_mqtt.next_retry_ms = 0U;
    LOG_INFO(MQTT_MOD, GW_OK, "已连接 broker %s:%u", g_mqtt.cfg.host, g_mqtt.cfg.port);

    /* 先订阅再报在线：顺序反了会漏掉刚上线后到达的第一条命令 */
    rc = mosquitto_subscribe(g_mqtt.mosq, NULL, g_mqtt.cfg.topic_cmd, 1);
    if (rc != MOSQ_ERR_SUCCESS) {
        LOG_ERROR(MQTT_MOD, MQTT_ERR_CONN, "订阅 %s 失败: %s",
                  g_mqtt.cfg.topic_cmd, mosquitto_strerror(rc));
    } else {
        LOG_INFO(MQTT_MOD, GW_OK, "已订阅命令主题 %s", g_mqtt.cfg.topic_cmd);
    }

    (void)mqtt_client_publish(g_mqtt.cfg.topic_status, MQTT_LWT_ONLINE, MQTT_F_RETAIN);

    if (g_mqtt.on_state != NULL) {
        g_mqtt.on_state(1, g_mqtt.on_state_ctx);   /* 通知 main 补发离线期间的数据 */
    }
}


static void on_disconnect_cb(struct mosquitto *mosq, void *obj, int rc)
{
    (void)mosq;
    (void)obj;
    (void)rc;

    /* 真正的排期逻辑在 mqtt_handle_link_error 里，这里只兜底 */
    if (g_mqtt.connected != 0) {
        (void)mqtt_handle_link_error();
    }
}


/*------------------------------------------------------------------------------
 * 极简 JSON 取值：只认 "key": 数字，够解析命令主题了。
 *
 * 不引 cJSON：这里只解 4 个字段，为它多一个依赖不划算；
 * 手写也能明确处理"字段缺失 / 带空白 / 带引号"这几种情况。
 *------------------------------------------------------------------------------*/
static int json_scan_u32(const char *json, const char *key, uint32_t *out)
{
    char        pat[48];
    const char *p;

    (void)snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(json, pat);
    if (p == NULL) {
        return 0;
    }
    p = strchr(p + strlen(pat), ':');
    if (p == NULL) {
        return 0;
    }
    p++;
    while (*p == ' ' || *p == '\t' || *p == '"') {
        p++;
    }
    if (*p < '0' || *p > '9') {
        return 0;
    }
    *out = (uint32_t)strtoul(p, NULL, 10);
    return 1;
}


static void on_message_cb(struct mosquitto *mosq, void *obj,
                          const struct mosquitto_message *msg)
{
    mqtt_cmd_t cmd;
    char      *payload;
    uint32_t   v;

    (void)mosq;
    (void)obj;

    if (msg == NULL || msg->payload == NULL || msg->payloadlen <= 0) {
        return;
    }
    if (msg->topic == NULL || strcmp(msg->topic, g_mqtt.cfg.topic_cmd) != 0) {
        return;     /* 只认命令主题，别把自己的状态消息当命令 */
    }
    if ((size_t)msg->payloadlen >= MQTT_PAYLOAD_MAX) {
        LOG_WARN(MQTT_MOD, GW_ERR_PARAM, "命令 payload 过长(%d)，丢弃", msg->payloadlen);
        return;
    }

    payload = (char *)msg->payload;
    payload[msg->payloadlen] = '\0';    /* mosquitto 的缓冲可写，补结尾 */

    memset(&cmd, 0, sizeof(cmd));
    if (json_scan_u32(payload, "command_id", &cmd.command_id) == 0 ||
        json_scan_u32(payload, "device_addr", &v) == 0) {
        LOG_WARN(MQTT_MOD, GW_ERR_PARAM, "命令字段缺失，丢弃: %s", payload);
        return;
    }
    cmd.device_addr = (uint8_t)v;
    if (json_scan_u32(payload, "reg", &v) != 0) {
        cmd.reg = (uint16_t)v;
    }
    if (json_scan_u32(payload, "value", &v) != 0) {
        cmd.value = (uint16_t)v;
    }

    g_mqtt.stats.rx_commands++;
    LOG_INFO(MQTT_MOD, GW_OK, "收到云端命令 #%u addr=%u reg=0x%04X val=%u",
             cmd.command_id, cmd.device_addr, cmd.reg, cmd.value);

    if (g_mqtt.on_cmd != NULL) {
        g_mqtt.on_cmd(&cmd, g_mqtt.on_cmd_ctx);
    }
}


/*==============================================================================
 * 初始化
 *==============================================================================*/
int mqtt_client_init(const mqtt_config_t *cfg)
{
    int rc;

    if (cfg == NULL || cfg->host[0] == '\0') {
        return MQTT_ERR_PARAM;
    }
    memset(&g_mqtt, 0, sizeof(g_mqtt));
    g_mqtt.cfg  = *cfg;
    g_mqtt.sock = -1;
    if (g_mqtt.cfg.backoff_min_ms == 0U) {
        g_mqtt.cfg.backoff_min_ms = 1000U;
    }
    if (g_mqtt.cfg.backoff_max_ms == 0U) {
        g_mqtt.cfg.backoff_max_ms = 15000U;
    }
    if (g_mqtt.cfg.keepalive_s == 0U) {
        g_mqtt.cfg.keepalive_s = 30U;
    }

    mosquitto_lib_init();
    g_mqtt.inited = 1;

    g_mqtt.mosq = mosquitto_new(g_mqtt.cfg.client_id, 1 /* clean session */, &g_mqtt);
    if (g_mqtt.mosq == NULL) {
        LOG_ERROR(MQTT_MOD, MQTT_ERR_CONN, "mosquitto_new 失败");
        mosquitto_lib_cleanup();
        g_mqtt.inited = 0;
        return MQTT_ERR_CONN;
    }

    mosquitto_connect_callback_set(g_mqtt.mosq, on_connect_cb);
    mosquitto_disconnect_callback_set(g_mqtt.mosq, on_disconnect_cb);
    mosquitto_message_callback_set(g_mqtt.mosq, on_message_cb);

    if (g_mqtt.cfg.user[0] != '\0') {
        rc = mosquitto_username_pw_set(g_mqtt.mosq, g_mqtt.cfg.user, g_mqtt.cfg.pass);
        if (rc != MOSQ_ERR_SUCCESS) {
            LOG_WARN(MQTT_MOD, GW_OK, "设置用户名/密码失败: %s", mosquitto_strerror(rc));
        }
    }

    /* ★ LWT：进程被 kill -9 / 掉电时由 broker 代发离线消息，
     *   看板不用等 keepalive 超时就知道网关没了。 */
    rc = mosquitto_will_set(g_mqtt.mosq, g_mqtt.cfg.topic_status,
                            (int)strlen(MQTT_LWT_OFFLINE), MQTT_LWT_OFFLINE, 1, 1);
    if (rc != MOSQ_ERR_SUCCESS) {
        LOG_ERROR(MQTT_MOD, MQTT_ERR_CONN, "设置 LWT 失败: %s", mosquitto_strerror(rc));
    } else {
        LOG_INFO(MQTT_MOD, GW_OK, "LWT 已设置: %s", g_mqtt.cfg.topic_status);
    }

    LOG_INFO(MQTT_MOD, GW_OK, "MQTT 客户端就绪: %s:%u id=%s",
             g_mqtt.cfg.host, g_mqtt.cfg.port, g_mqtt.cfg.client_id);
    return MQTT_OK;
}


int mqtt_client_attach_reactor(void *reactor, mqtt_fd_add_fn add_fd,
                               mqtt_fd_mod_fn mod_fd, mqtt_fd_del_fn del_fd)
{
    mqtt_config_t *c = &g_mqtt.cfg;
    int            rc;

    if (g_mqtt.mosq == NULL || reactor == NULL || add_fd == NULL) {
        return MQTT_ERR_PARAM;
    }
    g_mqtt.reactor = reactor;
    g_mqtt.add_fd  = add_fd;
    g_mqtt.mod_fd  = mod_fd;
    g_mqtt.del_fd  = del_fd;

    /* connect_async：非阻塞发起。TCP 握手可能还没完成（返回 CONN_PENDING），
     * 但 socket 已经建好，注册进 reactor 后靠 loop_write 把握手推完。
     * 注意 mosquitto_loop_misc 本身【不会】发起连接（那是 loop() 的活），
     * 所以握手未完成时要靠 tick 走退避重连 —— 属于正常路径。 */
    rc = mosquitto_connect_async(g_mqtt.mosq, c->host, (int)c->port, (int)c->keepalive_s);
    if (!conn_result_ok(rc)) {
        LOG_ERROR(MQTT_MOD, MQTT_ERR_CONN, "connect_async 失败: %s", mosquitto_strerror(rc));
        g_mqtt.backoff_ms    = mqtt_client_backoff_next(0U, c);
        g_mqtt.next_retry_ms = gw_now_ms() + g_mqtt.backoff_ms;
        return MQTT_ERR_CONN;
    }
    if (rc == MOSQ_ERR_CONN_PENDING) {
        LOG_INFO(MQTT_MOD, GW_OK, "连接已发起，握手进行中");
    }

    (void)mosquitto_loop_misc(g_mqtt.mosq);
    mqtt_register_socket();

    /* ★ socket 建不出来时也要排期重连，
     *   否则会永远停在"既没 socket 也没重连"的死状态。 */
    if (g_mqtt.registered == 0 && g_mqtt.connected == 0 && g_mqtt.next_retry_ms == 0U) {
        g_mqtt.backoff_ms    = mqtt_client_backoff_next(0U, c);
        g_mqtt.next_retry_ms = gw_now_ms() + g_mqtt.backoff_ms;
        LOG_INFO(MQTT_MOD, GW_OK, "首次连接未建立，%.1fs 后重试",
                 (double)g_mqtt.backoff_ms / 1000.0);
    }
    return MQTT_OK;
}


/*==============================================================================
 * socket 就绪 / 周期心跳
 *==============================================================================*/
int mqtt_client_socket_event(uint32_t events)
{
    int rc;

    if (g_mqtt.mosq == NULL) {
        return MQTT_ERR_PARAM;
    }

    if ((events & MQTT_EV_IN) != 0U) {
        rc = mosquitto_loop_read(g_mqtt.mosq, 1);
        if (rc != MOSQ_ERR_SUCCESS) {
            LOG_WARN(MQTT_MOD, GW_OK, "loop_read: %s", mosquitto_strerror(rc));
            return mqtt_handle_link_error();
        }
    }

    if (mosquitto_want_write(g_mqtt.mosq)) {
        rc = mosquitto_loop_write(g_mqtt.mosq, 1);
        if (rc != MOSQ_ERR_SUCCESS) {
            LOG_WARN(MQTT_MOD, GW_OK, "loop_write: %s", mosquitto_strerror(rc));
            return mqtt_handle_link_error();
        }
    }
    g_mqtt.want_write = mosquitto_want_write(g_mqtt.mosq) ? 1 : 0;
    mqtt_update_pollout();

    if ((events & MQTT_EV_ERR) != 0U) {
        return mqtt_handle_link_error();
    }
    return MQTT_OK;
}


/*------------------------------------------------------------------------------
 * ★★ 重连退避到期了吗 ★★
 *
 *   next_retry_ms == 0 表示"没排期"（即已连接，或还没失败过）
 *   只有已经排期、且到了时间点，才允许发起重连
 *------------------------------------------------------------------------------*/
static int mqtt_retry_due(uint64_t now_ms)
{
    if (g_mqtt.next_retry_ms == 0U) {
        return 0;
    }
    return (now_ms >= g_mqtt.next_retry_ms) ? 1 : 0;
}


/*------------------------------------------------------------------------------
 * ★★ loop_misc 返回值是不是"真正的链路故障" ★★
 *
 *   ★★★ 这里是原来的致命 bug ★★★
 *
 *   mosquitto_loop_misc() 在"当前未连接"时会返回
 *   MOSQ_ERR_NO_CONN（它不等于 MOSQ_ERR_SUCCESS）。
 *   原来的写法是：
 *
 *       rc = mosquitto_loop_misc(...);
 *       if (!conn_result_ok(rc)) {
 *           LOG_WARN(...);
 *           return mqtt_handle_link_error();     // 立刻 return
 *       }
 *       if (未连接 && 到期) { return mqtt_retry_connect(); }   // 永远到不了
 *
 *   于是每 200ms 一次 tick 都走到第一个 return，
 *   mqtt_retry_connect() 永远不被调用 —— 网关卡在 MQTT DOWN 永不自愉。
 *   同时 mqtt_handle_link_error() 里的退避会一直翻倍到上限，
 *   所以日志里总是"15.0s 后重连（已试 0 次）"——
 *   退避排了但从来没真正等过。
 *
 *   现在的原则：
 *     · 已知的"可重试"错码 → 不当故障，交给退避重连处理
 *     · 不到重连时间点 → 安静返回（不打日志）
 *     · 其他错码（真正的协议错误）→ 才走链路故障处理
 *------------------------------------------------------------------------------*/
static int conn_err_is_retriable(int rc)
{
    switch (rc) {
    case MOSQ_ERR_SUCCESS:
    case MOSQ_ERR_NO_CONN:          /* 当前未连接：重连流程会处理 */
    case MOSQ_ERR_CONN_PENDING:     /* 握手进行中 */
    case MOSQ_ERR_CONN_LOST:        /* 链路丢了：排期重连 */
        return 1;
    default:
        return 0;
    }
}


int mqtt_client_tick(uint64_t now_ms)
{
    int rc;

    if (g_mqtt.mosq == NULL) {
        return MQTT_ERR_PARAM;
    }

    /* ★ 已断开且还没到重连时间点：
     *   这时候连 loop_misc 都不要调——
     *   它必定返回 NO_CONN，只会刷日志 + 误触退避。
     *   直接安静地等到时间点。 */
    if (g_mqtt.connected == 0 && g_mqtt.next_retry_ms != 0U &&
        now_ms < g_mqtt.next_retry_ms) {
        return MQTT_OK;
    }

    /* keepalive 与内部重传都靠它。漏调会表现为"用一会儿就掉线"。 */
    rc = mosquitto_loop_misc(g_mqtt.mosq);
    if (!conn_result_ok(rc) && !conn_err_is_retriable(rc)) {
        LOG_WARN(MQTT_MOD, GW_OK, "loop_misc: %s", mosquitto_strerror(rc));
        return mqtt_handle_link_error();
    }

    /* ★ 重连时间点到了：真正发起重连 */
    if (g_mqtt.connected == 0 && mqtt_retry_due(now_ms)) {
        return mqtt_retry_connect();
    }

    if (mosquitto_want_write(g_mqtt.mosq)) {
        g_mqtt.want_write = 1;
        mqtt_update_pollout();
    }
    return MQTT_OK;
}


/*==============================================================================
 * 发布
 *==============================================================================*/
int mqtt_client_publish(const char *topic, const char *payload, uint8_t flags)
{
    int rc;
    int qos    = ((flags & MQTT_F_QOS1) != 0U) ? 1 : 0;
    int retain = ((flags & MQTT_F_RETAIN) != 0U) ? 1 : 0;

    if (topic == NULL || payload == NULL) {
        return MQTT_ERR_PARAM;
    }
    if (strlen(payload) >= MQTT_PAYLOAD_MAX) {
        LOG_WARN(MQTT_MOD, MQTT_ERR_BUF, "payload 过长(%u)，丢弃",
                 (unsigned)strlen(payload));
        return MQTT_ERR_BUF;
    }

    /* ★ 未连接就明确失败：调用方据此把数据落 SQLite。
     *   绝不能在这里假装成功，否则断线期间的数据会静默消失。 */
    if (g_mqtt.mosq == NULL || g_mqtt.connected == 0) {
        return MQTT_ERR_CONN;
    }

    rc = mosquitto_publish(g_mqtt.mosq, NULL, topic,
                           (int)strlen(payload), payload, qos, retain);
    if (rc != MOSQ_ERR_SUCCESS) {
        LOG_WARN(MQTT_MOD, GW_ERR_MQTT_PUB, "publish %s 失败: %s",
                 topic, mosquitto_strerror(rc));
        return GW_ERR_MQTT_PUB;
    }
    g_mqtt.stats.published++;
    g_mqtt.want_write = mosquitto_want_write(g_mqtt.mosq) ? 1 : 0;
    mqtt_update_pollout();
    return MQTT_OK;
}


int mqtt_client_publish_telemetry(const char *topic, const char *line)
{
    int rc = mqtt_client_publish(topic, line, MQTT_F_QOS1);

    if (rc == MQTT_ERR_CONN) {
        g_mqtt.stats.publish_failed++;
    }
    return rc;
}


int mqtt_client_publish_event(const gw_event_t *ev)
{
    char payload[MQTT_PAYLOAD_MAX];
    int  rc;

    if (ev == NULL) {
        return MQTT_ERR_PARAM;
    }
    (void)snprintf(payload, sizeof(payload),
                   "{\"ts\":%llu,\"level\":%u,\"addr\":%u,\"code\":%u,\"msg\":\"%s\"}",
                   (unsigned long long)ev->ts_ms, (unsigned)ev->level,
                   (unsigned)ev->device_addr, (unsigned)ev->code, ev->msg);

    rc = mqtt_client_publish(g_mqtt.cfg.topic_event, payload, MQTT_F_QOS1);
    if (rc == MQTT_ERR_CONN) {
        g_mqtt.stats.publish_failed++;
    }
    return rc;
}


int mqtt_client_publish_status(const char *json)
{
    if (json == NULL) {
        return MQTT_ERR_PARAM;
    }
    return mqtt_client_publish(g_mqtt.cfg.topic_status, json, MQTT_F_RETAIN | MQTT_F_QOS1);
}


int mqtt_client_publish_cmd_ack(const gw_command_t *cmd, const char *state)
{
    char payload[192];

    if (cmd == NULL || state == NULL) {
        return MQTT_ERR_PARAM;
    }
    (void)snprintf(payload, sizeof(payload),
                   "{\"command_id\":%u,\"device_addr\":%u,\"reg\":%u,\"value\":%u,\"state\":\"%s\"}",
                   cmd->command_id, (unsigned)cmd->device_addr, cmd->reg, cmd->value, state);
    return mqtt_client_publish(g_mqtt.cfg.topic_status, payload, MQTT_F_QOS1);
}


/*==============================================================================
 * 查询 / 收尾
 *==============================================================================*/
int mqtt_client_is_connected(void)
{
    return g_mqtt.connected;
}


const mqtt_config_t *mqtt_client_config(void)
{
    return &g_mqtt.cfg;
}


void mqtt_client_get_stats(mqtt_stats_t *out)
{
    if (out == NULL) {
        return;
    }
    *out = g_mqtt.stats;
    out->backoff_ms = g_mqtt.backoff_ms;
}


void mqtt_client_reset_backoff(void)
{
    g_mqtt.backoff_ms    = 0U;
    g_mqtt.next_retry_ms = 0U;
}


void mqtt_client_set_cmd_handler(mqtt_cmd_fn fn, void *ctx)
{
    g_mqtt.on_cmd     = fn;
    g_mqtt.on_cmd_ctx = ctx;
}


void mqtt_client_set_state_handler(mqtt_state_fn fn, void *ctx)
{
    g_mqtt.on_state     = fn;
    g_mqtt.on_state_ctx = ctx;
}


void mqtt_client_deinit(void)
{
    if (g_mqtt.mosq != NULL) {
        /* 正常断开：先发离线状态并写出去，再 DISCONNECT。
         * 主动 DISCONNECT 时 broker 【不会】代发 LWT，所以这条要自己发。 */
        if (g_mqtt.connected != 0) {
            (void)mqtt_client_publish(g_mqtt.cfg.topic_status,
                                      "{\"online\":false,\"reason\":\"shutdown\"}",
                                      MQTT_F_RETAIN);
            (void)mosquitto_loop_write(g_mqtt.mosq, 1);
            (void)mosquitto_disconnect(g_mqtt.mosq);
        }
        mqtt_unregister_socket();
        mosquitto_destroy(g_mqtt.mosq);
        g_mqtt.mosq = NULL;
    }
    if (g_mqtt.inited != 0) {
        mosquitto_lib_cleanup();
        g_mqtt.inited = 0;
    }
}
