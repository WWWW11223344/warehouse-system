/*==============================================================================
 * gateway_config.h
 *
 * 所属：gateway/ · GEC6818 Linux 网关
 * 作用：运行配置结构 + 默认值
 *
 * 配置从 gateway/config/gateway.conf 读（key=value 文本），
 * 由 tools/scripts/gen_config.py 从 config/params.csv 生成。
 *==============================================================================*/

#ifndef __GATEWAY_CONFIG_H__
#define __GATEWAY_CONFIG_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 字符串字段上限（超出直接截断并告警，不做动态分配） */
#define GW_CFG_PATH_LEN        96U
#define GW_CFG_HOST_LEN        64U
#define GW_CFG_TOPIC_LEN       96U
#define GW_CFG_CLIENT_ID_LEN   48U
#define GW_CFG_LINE_LEN        256U

/*==============================================================================
 * 运行配置
 *
 * 所有时间字段单位都是毫秒（后缀 _ms），周期字段不允许为 0。
 *==============================================================================*/
typedef struct {
    /* ---- 串口（USB 转 RS485）---- */
    char     serial_dev[GW_CFG_PATH_LEN];   /* 如 /dev/ttySAC1 */
    uint32_t serial_baud;                   /* 9600 / 19200 ... */

    /* ---- 存储 ---- */
    char     db_path[GW_CFG_PATH_LEN];
    uint32_t db_batch_rows;                 /* 遥测攒多少条提交一次事务 */
    uint32_t db_flush_ms;                   /* 或攒够这个时间也提交 */

    /* ---- MQTT ---- */
    char     mqtt_host[GW_CFG_HOST_LEN];
    uint16_t mqtt_port;
    char     mqtt_client_id[GW_CFG_CLIENT_ID_LEN];
    char     mqtt_user[GW_CFG_HOST_LEN];    /* 空串 = 匿名 */
    char     mqtt_pass[GW_CFG_HOST_LEN];
    char     mqtt_topic_telemetry[GW_CFG_TOPIC_LEN];
    char     mqtt_topic_event[GW_CFG_TOPIC_LEN];
    char     mqtt_topic_cmd[GW_CFG_TOPIC_LEN];
    char     mqtt_topic_status[GW_CFG_TOPIC_LEN];
    uint32_t mqtt_keepalive_s;
    uint32_t mqtt_backoff_min_ms;           /* 指数退避起点，1s */
    uint32_t mqtt_backoff_max_ms;           /* 指数退避封顶，15s */

    /* ---- 轮询 ---- */
    uint32_t poll_timeout_ms;               /* 单次响应超时，500ms */
    uint8_t  poll_retry;                     /* 每次请求最多重试几次 */
    uint8_t  poll_offline_threshold;        /* ★ 连续几次才判离线 */
    uint32_t poll_scan_ms;                  /* 轮询调度间隔（状态机推进节拍）*/

    /* ---- 规则 ---- */
    int16_t  temp_on_x10;                   /* 开风扇阈值，300 = 30.0°C */
    int16_t  temp_off_x10;                  /* 关风扇阈值，280 = 28.0°C */
    uint32_t temp_linger_ms;                /* 超阈值要持续这么久才动作 */
    uint16_t cmd_queue_depth;               /* 命令队列深度（有界）*/

    /* ---- 健康监控 ---- */
    uint32_t health_period_ms;              /* 自检周期 */
    uint16_t queue_warn_depth;              /* 队列深度告警线 */

    /* ---- 日志与运行 ---- */
    uint8_t  log_level;                     /* log_level_t */
    uint8_t  log_console;                   /* 1 = 同时输出到 stdout */
    char     log_path[GW_CFG_PATH_LEN];     /* 空串 = 不写文件 */
    uint32_t tick_ms;                       /* reactor 定时器粒度 */
} gateway_config_t;

/*==============================================================================
 * 填默认值
 *
 * 无论配置文件是否存在都要先调它 —— 这样缺哪一项都能跑，
 * 不会因为配置漏写一个键就带着 0（= 死循环 / 除零）启动。
 *==============================================================================*/
void gateway_config_defaults(gateway_config_t *cfg);

/*==============================================================================
 * 从文件加载
 *
 * 返回：GW_OK / 负错误码（GW_ERR_PARAM、GW_ERR_IO、GW_ERR_STATE）
 *
 * 行为：
 *   ① 先 defaults()，再逐行覆盖，所以文件只写关心的键即可
 *   ② '#' 到行尾是注释；'=' 两侧空白自动裁剪
 *   ③ 认不出的键只打 WARN，不报错（向前兼容）
 *   ④ 数值不合法（负数、周期为 0 等）打 WARN 并保留默认值
 *==============================================================================*/
int gateway_config_load(gateway_config_t *cfg, const char *path);

/*==============================================================================
 * 校验 + 修正常见的"配错会死"的值
 *
 * 返回：修正了几项（0 = 全部合法）
 *==============================================================================*/
int gateway_config_sanitize(gateway_config_t *cfg);

/*==============================================================================
 * 打印当前生效配置（INFO 级，逐行）
 *==============================================================================*/
void gateway_config_dump(const gateway_config_t *cfg);

#ifdef __cplusplus
}
#endif

#endif /* __GATEWAY_CONFIG_H__ */
