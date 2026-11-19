/*==============================================================================
 * mqtt_client.h
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：M26 MQTT 客户端：发布遥测/事件 + 订阅命令 + LWT + 指数退避重连
 *
 * 【接进 epoll，而不是用 mosquitto 自己的线程】
 *   mosquitto_loop_start() 会另起线程，那就变多线程了，与"一阶段单线程
 *   事件循环"的架构冲突，而且回调会并发访问设备表。
 *   所以这里用 mosquitto_loop_read/write/misc 低层接口，把 broker 的 socket
 *   注册进 reactor，业务回调全在事件循环线程里跑，天然没有锁的问题。
 *
 * 【LWT】
 *   连接时带上 will：网关一旦掉线（拔电/断网/进程崩），broker 主动往状态
 *   主题发一条 offline，看板立刻显示离线，不用等半小时的 keepalive 超时。
 *==============================================================================*/

#ifndef __MQTT_CLIENT_H__
#define __MQTT_CLIENT_H__

#include <stdint.h>

#include "../include/gateway_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* MQTT 层错误码 */
#define MQTT_OK                 GW_OK
#define MQTT_ERR_PARAM          GW_ERR_PARAM
#define MQTT_ERR_CONN           GW_ERR_MQTT_CONN
#define MQTT_ERR_BUF            (-122)   /* payload 超过 MQTT_PAYLOAD_MAX */

#define MQTT_TOPIC_MAX          96U
#define MQTT_HOST_MAX           64U
#define MQTT_CLIENTID_MAX       48U
#define MQTT_PAYLOAD_MAX        512U

/* publish 的 flags */
#define MQTT_F_RETAIN           0x01U
#define MQTT_F_QOS1             0x02U

typedef struct {
    char     host[MQTT_HOST_MAX];
    uint16_t port;
    char     client_id[MQTT_CLIENTID_MAX];
    char     user[MQTT_HOST_MAX];
    char     pass[MQTT_HOST_MAX];
    char     topic_telemetry[MQTT_TOPIC_MAX];
    char     topic_event[MQTT_TOPIC_MAX];
    char     topic_cmd[MQTT_TOPIC_MAX];
    char     topic_status[MQTT_TOPIC_MAX];
    uint32_t keepalive_s;
    uint32_t backoff_min_ms;
    uint32_t backoff_max_ms;
} mqtt_config_t;

/*==============================================================================
 * 收到的云端命令
 *
 * 已从 JSON 解出，交给 main 走 rule_engine_submit_cloud_cmd。
 *==============================================================================*/
typedef struct {
    uint32_t command_id;
    uint8_t  device_addr;
    uint16_t reg;
    uint16_t value;
} mqtt_cmd_t;

typedef void (*mqtt_cmd_fn)(const mqtt_cmd_t *cmd, void *ctx);

/* 连接状态变化通知：main 用它做"断线落库、重连补发" */
typedef void (*mqtt_state_fn)(int connected, void *ctx);

typedef struct {
    uint32_t connects;          /* 成功连上几次 */
    uint32_t disconnects;
    uint32_t reconnects;        /* 退避重连尝试次数 */
    uint32_t published;
    uint32_t publish_failed;    /* 未连接而拒发的次数 */
    uint32_t rx_commands;
    uint32_t backoff_ms;        /* 当前退避值 */
} mqtt_stats_t;

/*==============================================================================
 * 初始化
 *
 * 只创建 client、配好回调与 LWT，【不连接】。
 * 真正的连接在 attach_reactor / tick 里发起。
 *==============================================================================*/
int  mqtt_client_init(const mqtt_config_t *cfg);

void mqtt_client_set_cmd_handler(mqtt_cmd_fn fn, void *ctx);
void mqtt_client_set_state_handler(mqtt_state_fn fn, void *ctx);

/*==============================================================================
 * ★ 接入 reactor
 *
 * 内部先 mosquitto_connect_async 发起连接，再把 broker 的 socket 注册进
 * reactor。用函数指针回调而不是 include reactor.h，是为了让 mqtt_client
 * 不反向依赖事件循环（也方便单测替身）。
 *
 * add_fd(r, fd, events, ctx) 里的 events 用 MQTT_EV_* 掩码。
 *==============================================================================*/
typedef int (*mqtt_fd_add_fn)(void *r, int fd, uint32_t events, void *ctx);
typedef int (*mqtt_fd_mod_fn)(void *r, int fd, uint32_t events);
typedef int (*mqtt_fd_del_fn)(void *r, int fd);

int mqtt_client_attach_reactor(void *reactor, mqtt_fd_add_fn add_fd,
                               mqtt_fd_mod_fn mod_fd, mqtt_fd_del_fn del_fd);

/* socket 就绪掩码 */
#define MQTT_EV_IN      0x01U
#define MQTT_EV_OUT     0x02U
#define MQTT_EV_ERR     0x04U

/* reactor 的 fd 回调实现（socket 就绪）*/
int mqtt_client_socket_event(uint32_t events);

/* 周期心跳：keepalive、收尾、退避重连。
 * 必须在 reactor 定时器里周期调用（建议 200ms~1s）。 */
int mqtt_client_tick(uint64_t now_ms);

/* ★ 指数退避：current → next，封顶 backoff_max。
 * 暴露出来是为了让测试能直接验证 1s→2s→4s→8s→15s。 */
uint32_t mqtt_client_backoff_next(uint32_t current_ms, const mqtt_config_t *cfg);

/*==============================================================================
 * 发布
 *
 * 返回 MQTT_OK / MQTT_ERR_CONN（未连接）/ 负错误码
 *
 * ★ 未连接时【不假装成功】：返回 MQTT_ERR_CONN，调用方据此把数据落 SQLite。
 *==============================================================================*/
int mqtt_client_publish(const char *topic, const char *payload, uint8_t flags);

/* 遥测：topic 由调用方给（通常 cfg.topic_telemetry）*/
int mqtt_client_publish_telemetry(const char *topic, const char *line);

/* 事件/告警：发到 topic_event */
int mqtt_client_publish_event(const gw_event_t *ev);

/* 网关自身状态（retained，看板一连上就能看到当前状态）*/
int mqtt_client_publish_status(const char *json);

/* 命令执行结果回执 */
int mqtt_client_publish_cmd_ack(const gw_command_t *cmd, const char *state);

int  mqtt_client_is_connected(void);
const mqtt_config_t *mqtt_client_config(void);
void mqtt_client_get_stats(mqtt_stats_t *out);

/* 清空重连退避（网络恢复信号到来时用）*/
void mqtt_client_reset_backoff(void);

void mqtt_client_deinit(void);

#ifdef __cplusplus
}
#endif

#endif /* __MQTT_CLIENT_H__ */
