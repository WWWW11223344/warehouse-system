/*==============================================================================
 * config.c
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：gateway.conf 解析（key=value）+ 默认值 + 合法性修正
 *==============================================================================*/

#include "config.h"
#include "logger.h"
#include "gateway_types.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#define CFG_MOD          "config"

/* 一个键的取值类型 */
typedef enum {
    CFG_T_STR = 0,
    CFG_T_U32,
    CFG_T_I16,
    CFG_T_U16,
    CFG_T_U8
} cfg_type_t;

/*==============================================================================
 * 键表
 *
 * offset 用 offsetof 算，字段一改这里跟着自动对；
 * 认不出的键只 WARN，保证老配置在新固件上还能跑。
 *==============================================================================*/
typedef struct {
    const char *key;
    cfg_type_t  type;
    size_t      offset;
    uint16_t    max;      /* 字符串字段的缓冲大小，数值字段填 0 */
} cfg_key_t;

#define KEY_OFF(field) offsetof(gateway_config_t, field)
#define KEY_STR(key, field) { (key), CFG_T_STR, KEY_OFF(field), (uint16_t)sizeof(((gateway_config_t *)0)->field) }
#define KEY_NUM(key, type, field) { (key), (type), KEY_OFF(field), 0U }

static const cfg_key_t CFG_KEYS[] = {
    /* 串口 */
    KEY_STR("serial.device",                serial_dev),
    KEY_NUM("serial.baudrate",  CFG_T_U32,  serial_baud),
    /* 存储 */
    KEY_STR("storage.db_path",              db_path),
    KEY_NUM("storage.batch_rows", CFG_T_U32, db_batch_rows),
    KEY_NUM("storage.flush_ms",   CFG_T_U32, db_flush_ms),
    /* MQTT */
    KEY_STR("mqtt.broker",                  mqtt_host),
    KEY_NUM("mqtt.port",          CFG_T_U16, mqtt_port),
    KEY_STR("mqtt.client_id",               mqtt_client_id),
    KEY_STR("mqtt.username",                mqtt_user),
    KEY_STR("mqtt.password",                mqtt_pass),
    KEY_STR("mqtt.topic.telemetry",         mqtt_topic_telemetry),
    KEY_STR("mqtt.topic.event",             mqtt_topic_event),
    KEY_STR("mqtt.topic.cmd",               mqtt_topic_cmd),
    KEY_STR("mqtt.topic.status",            mqtt_topic_status),
    KEY_NUM("mqtt.keepalive_s",   CFG_T_U32, mqtt_keepalive_s),
    KEY_NUM("mqtt.backoff_min_ms", CFG_T_U32, mqtt_backoff_min_ms),
    KEY_NUM("mqtt.backoff_max_ms", CFG_T_U32, mqtt_backoff_max_ms),
    /* 轮询 */
    KEY_NUM("poll.timeout",            CFG_T_U32, poll_timeout_ms),
    KEY_NUM("poll.retry",              CFG_T_U8,  poll_retry),
    KEY_NUM("poll.offline_threshold",  CFG_T_U8,  poll_offline_threshold),
    KEY_NUM("poll.scan_ms",            CFG_T_U32, poll_scan_ms),
    /* 规则 */
    KEY_NUM("rule.temp_on_x10",        CFG_T_I16, temp_on_x10),
    KEY_NUM("rule.temp_off_x10",       CFG_T_I16, temp_off_x10),
    KEY_NUM("rule.temp_linger_ms",     CFG_T_U32, temp_linger_ms),
    KEY_NUM("rule.cmd_queue_depth",    CFG_T_U16, cmd_queue_depth),
    /* 健康监控 */
    KEY_NUM("health.period_ms",        CFG_T_U32, health_period_ms),
    KEY_NUM("health.queue_warn_depth", CFG_T_U16, queue_warn_depth),
    /* 日志与运行 */
    KEY_NUM("log.level",               CFG_T_U8,  log_level),
    KEY_NUM("log.console",             CFG_T_U8,  log_console),
    KEY_STR("log.path",                        log_path),
    KEY_NUM("misc.tick_ms",            CFG_T_U32, tick_ms),
};
#define CFG_KEY_COUNT (sizeof(CFG_KEYS) / sizeof(CFG_KEYS[0]))

static char g_loaded_path[GW_CFG_PATH_LEN];


/*==============================================================================
 * 默认值
 *==============================================================================*/
void gateway_config_defaults(gateway_config_t *cfg)
{
    if (cfg == NULL) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));

    (void)snprintf(cfg->serial_dev, sizeof(cfg->serial_dev), "%s", "/dev/ttySAC1");
    cfg->serial_baud  = 9600U;          /* WS231 出厂波特率 */

    (void)snprintf(cfg->db_path, sizeof(cfg->db_path), "%s", "/data/warehouse.db");
    cfg->db_batch_rows = 20U;           /* 攒 20 条提交一次事务 */
    cfg->db_flush_ms   = 1000U;         /* 或 1 秒兜底提交 */

    (void)snprintf(cfg->mqtt_host, sizeof(cfg->mqtt_host), "%s", "192.168.137.1");
    cfg->mqtt_port = 1883U;
    (void)snprintf(cfg->mqtt_client_id, sizeof(cfg->mqtt_client_id), "%s", "gec6818-gw-01");
    cfg->mqtt_user[0] = '\0';
    cfg->mqtt_pass[0] = '\0';
    (void)snprintf(cfg->mqtt_topic_telemetry, sizeof(cfg->mqtt_topic_telemetry),
                   "%s", "warehouse/telemetry");
    (void)snprintf(cfg->mqtt_topic_event, sizeof(cfg->mqtt_topic_event),
                   "%s", "warehouse/event");
    (void)snprintf(cfg->mqtt_topic_cmd, sizeof(cfg->mqtt_topic_cmd),
                   "%s", "warehouse/cmd");
    (void)snprintf(cfg->mqtt_topic_status, sizeof(cfg->mqtt_topic_status),
                   "%s", "warehouse/gateway/status");
    cfg->mqtt_keepalive_s   = 30U;
    cfg->mqtt_backoff_min_ms = 1000U;    /* 1s 起步 */
    cfg->mqtt_backoff_max_ms = 15000U;   /* 15s 封顶 */

    cfg->poll_timeout_ms         = 500U;
    cfg->poll_retry              = 2U;
    cfg->poll_offline_threshold  = 3U;   /* ★ 连续 3 次失败才判离线 */
    cfg->poll_scan_ms            = 50U;  /* 状态机推进节拍，比超时小一个量级 */

    cfg->temp_on_x10    = 300;           /* 30.0°C 开风扇 */
    cfg->temp_off_x10   = 280;           /* 28.0°C 关风扇 */
    cfg->temp_linger_ms = 5000U;         /* 超阈值持续 5s 才动作 */
    cfg->cmd_queue_depth = 16U;

    cfg->health_period_ms  = 5000U;
    cfg->queue_warn_depth  = 12U;

    cfg->log_level   = (uint8_t)LOG_LEVEL_INFO;
    cfg->log_console = 1U;
    (void)snprintf(cfg->log_path, sizeof(cfg->log_path), "%s", "/var/log/warehouse-gw.log");
    cfg->tick_ms = 50U;
}


/*------------------------------------------------------------------------------
 * 字符串裁剪：去掉首尾空白，返回新的起点（就地写 '\0' 收尾）
 *------------------------------------------------------------------------------*/
static char *cfg_trim(char *s)
{
    char *end;

    if (s == NULL) {
        return NULL;
    }
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') {
        s++;
    }
    end = s + strlen(s);
    while (end > s) {
        char c = *(end - 1);
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            break;
        }
        end--;
    }
    *end = '\0';
    return s;
}


/*------------------------------------------------------------------------------
 * 按类型写进结构体字段
 *
 * 返回：GW_OK / GW_ERR_PARAM（值非法）
 *------------------------------------------------------------------------------*/
static int cfg_apply(gateway_config_t *cfg, const cfg_key_t *k, const char *val)
{
    char *base = (char *)cfg;
    char *dst  = base + k->offset;

    switch (k->type) {
    case CFG_T_STR: {
        size_t cap = (k->max > 0U) ? (size_t)k->max : GW_CFG_PATH_LEN;
        /* 写成 key= 表示"清空这一项"，是合法意图 */
        (void)snprintf(dst, cap, "%s", val);
        return GW_OK;
    }
    case CFG_T_U32:
    case CFG_T_U16:
    case CFG_T_U8:
    case CFG_T_I16: {
        char      *endp = NULL;
        long       v;
        unsigned long uv;

        if (val[0] == '\0') {
            return GW_ERR_PARAM;
        }
        if (k->type == CFG_T_I16) {
            v = strtol(val, &endp, 10);
            if (endp == val || *endp != '\0') {
                return GW_ERR_PARAM;
            }
            if (v > 32767L || v < -32768L) {
                return GW_ERR_PARAM;
            }
            *(int16_t *)dst = (int16_t)v;
            return GW_OK;
        }

        uv = strtoul(val, &endp, 10);
        if (endp == val || *endp != '\0') {
            return GW_ERR_PARAM;
        }
        if (k->type == CFG_T_U32) {
            if (uv > 0xFFFFFFFFUL) {
                return GW_ERR_PARAM;
            }
            *(uint32_t *)dst = (uint32_t)uv;
        } else if (k->type == CFG_T_U16) {
            if (uv > 0xFFFFUL) {
                return GW_ERR_PARAM;
            }
            *(uint16_t *)dst = (uint16_t)uv;
        } else {
            if (uv > 0xFFUL) {
                return GW_ERR_PARAM;
            }
            *(uint8_t *)dst = (uint8_t)uv;
        }
        return GW_OK;
    }
    default:
        return GW_ERR_PARAM;
    }
}


/*------------------------------------------------------------------------------
 * 解析一行
 *
 * 返回：1 = 已处理一个键；0 = 空行/注释；负 = 键值非法
 *------------------------------------------------------------------------------*/
static int cfg_parse_line(gateway_config_t *cfg, char *line)
{
    char *eq;
    char *key;
    char *val;
    size_t i;

    key = cfg_trim(line);
    if (key[0] == '\0' || key[0] == '#' || key[0] == ';') {
        return 0;
    }

    eq = strchr(key, '=');
    if (eq == NULL) {
        LOG_WARN(CFG_MOD, GW_OK, "配置行缺 '='，已跳过: %s", key);
        return 0;
    }
    *eq  = '\0';
    val  = cfg_trim(eq + 1);
    key  = cfg_trim(key);

    for (i = 0U; i < CFG_KEY_COUNT; i++) {
        if (strcmp(key, CFG_KEYS[i].key) == 0) {
            if (cfg_apply(cfg, &CFG_KEYS[i], val) != GW_OK) {
                LOG_WARN(CFG_MOD, GW_OK, "%s 的值非法(%s)，保留默认", key, val);
                return -1;
            }
            return 1;
        }
    }
    /* 认不出的键不致命：可能是新版本配置 */
    LOG_WARN(CFG_MOD, GW_OK, "未知配置项: %s", key);
    return 0;
}


/*==============================================================================
 * 加载
 *==============================================================================*/
int gateway_config_load(gateway_config_t *cfg, const char *path)
{
    FILE *fp;
    char  line[GW_CFG_LINE_LEN];
    uint32_t applied = 0U;
    int   rc = GW_OK;

    if (cfg == NULL || path == NULL) {
        return GW_ERR_PARAM;
    }

    gateway_config_defaults(cfg);   /* ★ 先默认值，漏配的键才有兜底 */

    fp = fopen(path, "r");
    if (fp == NULL) {
        LOG_WARN(CFG_MOD, GW_ERR_IO, "配置文件打不开: %s，使用默认配置", path);
        (void)gateway_config_sanitize(cfg);
        return GW_ERR_IO;
    }
    (void)snprintf(g_loaded_path, sizeof(g_loaded_path), "%s", path);

    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        if (cfg_parse_line(cfg, line) > 0) {
            applied++;
        }
    }
    (void)fclose(fp);

    LOG_INFO(CFG_MOD, GW_OK, "配置已加载: %s (%u 项生效)", path, (unsigned)applied);
    (void)gateway_config_sanitize(cfg);
    return rc;
}


const char *config_loaded_path(void)
{
    return g_loaded_path;
}


int config_load_auto(gateway_config_t *cfg, const char *forced)
{
    static const char *const CANDIDATES[] = {
        GW_CONFIG_PATH_LOCAL,
        GW_CONFIG_PATH_CONF,
        GW_CONFIG_PATH_ETC
    };
    size_t i;

    if (cfg == NULL) {
        return GW_ERR_PARAM;
    }
    if (forced != NULL && forced[0] != '\0') {
        return gateway_config_load(cfg, forced);
    }
    for (i = 0U; i < (sizeof(CANDIDATES) / sizeof(CANDIDATES[0])); i++) {
        FILE *probe = fopen(CANDIDATES[i], "r");
        if (probe != NULL) {
            (void)fclose(probe);
            return gateway_config_load(cfg, CANDIDATES[i]);
        }
    }
    /* 一个都没有也能跑：全用默认值 */
    LOG_WARN(CFG_MOD, GW_ERR_IO, "未找到 gateway.conf，使用默认配置");
    gateway_config_defaults(cfg);
    (void)gateway_config_sanitize(cfg);
    g_loaded_path[0] = '\0';
    return GW_ERR_IO;
}


/*==============================================================================
 * 合法性修正
 *
 * 这里修的都是"配错了会直接跑死"的：周期 0 会变忙等，阈值反了会抖振。
 *==============================================================================*/
int gateway_config_sanitize(gateway_config_t *cfg)
{
    int fixed = 0;

    if (cfg == NULL) {
        return GW_ERR_PARAM;
    }

#define FIX_U32(field, lo, hi)                                  \
    do {                                                        \
        if (cfg->field < (lo) || cfg->field > (hi)) {           \
            cfg->field = (lo);                                  \
            fixed++;                                            \
        }                                                       \
    } while (0)

    if (cfg->serial_dev[0] == '\0') {
        (void)snprintf(cfg->serial_dev, sizeof(cfg->serial_dev), "%s", "/dev/ttySAC1");
        fixed++;
    }
    FIX_U32(serial_baud, 1200U, 4000000U);

    if (cfg->db_path[0] == '\0') {
        (void)snprintf(cfg->db_path, sizeof(cfg->db_path), "%s", "/data/warehouse.db");
        fixed++;
    }
    FIX_U32(db_batch_rows, 1U, 1000U);
    FIX_U32(db_flush_ms, 50U, 60000U);

    if (cfg->mqtt_host[0] == '\0') {
        (void)snprintf(cfg->mqtt_host, sizeof(cfg->mqtt_host), "%s", "127.0.0.1");
        fixed++;
    }
    if (cfg->mqtt_port == 0U) {
        cfg->mqtt_port = 1883U;
        fixed++;
    }
    if (cfg->mqtt_client_id[0] == '\0') {
        (void)snprintf(cfg->mqtt_client_id, sizeof(cfg->mqtt_client_id), "%s", "gec6818-gw-01");
        fixed++;
    }
    FIX_U32(mqtt_keepalive_s, 5U, 3600U);
    FIX_U32(mqtt_backoff_min_ms, 100U, 60000U);
    if (cfg->mqtt_backoff_max_ms < cfg->mqtt_backoff_min_ms) {
        cfg->mqtt_backoff_max_ms = cfg->mqtt_backoff_min_ms;
        fixed++;
    }

    FIX_U32(poll_timeout_ms, 50U, 10000U);
    if (cfg->poll_retry > 10U) {
        cfg->poll_retry = 2U;               /* 重试太多会堵死轮询周期 */
        fixed++;
    }
    if (cfg->poll_offline_threshold < 1U) {
        cfg->poll_offline_threshold = 3U;
        fixed++;
    }
    FIX_U32(poll_scan_ms, 5U, 1000U);

    /* ★ 迟滞必须 下 < 上，否则风扇会在同一点反复开关 */
    if (cfg->temp_off_x10 >= cfg->temp_on_x10) {
        cfg->temp_off_x10 = (int16_t)(cfg->temp_on_x10 - 20);
        fixed++;
    }
    FIX_U32(cmd_queue_depth, 2U, 256U);
    FIX_U32(health_period_ms, 200U, 600000U);
    if (cfg->queue_warn_depth == 0U || cfg->queue_warn_depth > cfg->cmd_queue_depth) {
        cfg->queue_warn_depth = (uint16_t)(cfg->cmd_queue_depth / 2U + 1U);
        fixed++;
    }
    if (cfg->log_level > (uint8_t)LOG_LEVEL_DEBUG) {
        cfg->log_level = (uint8_t)LOG_LEVEL_INFO;
        fixed++;
    }
    FIX_U32(tick_ms, 5U, 1000U);

#undef FIX_U32

    if (fixed > 0) {
        LOG_WARN(CFG_MOD, GW_OK, "配置修正了 %d 处非法值", fixed);
    }
    return fixed;
}


/*==============================================================================
 * 打印
 *==============================================================================*/
void gateway_config_dump(const gateway_config_t *cfg)
{
    if (cfg == NULL) {
        return;
    }
    LOG_INFO(CFG_MOD, GW_OK, "serial.device     = %s @ %u", cfg->serial_dev, cfg->serial_baud);
    LOG_INFO(CFG_MOD, GW_OK, "storage.db_path   = %s (batch=%u, flush=%ums)",
             cfg->db_path, cfg->db_batch_rows, cfg->db_flush_ms);
    LOG_INFO(CFG_MOD, GW_OK, "mqtt.broker       = %s:%u id=%s",
             cfg->mqtt_host, cfg->mqtt_port, cfg->mqtt_client_id);
    LOG_INFO(CFG_MOD, GW_OK, "mqtt.topics       = %s | %s | %s",
             cfg->mqtt_topic_telemetry, cfg->mqtt_topic_event, cfg->mqtt_topic_cmd);
    LOG_INFO(CFG_MOD, GW_OK, "mqtt.backoff      = %ums -> %ums",
             cfg->mqtt_backoff_min_ms, cfg->mqtt_backoff_max_ms);
    LOG_INFO(CFG_MOD, GW_OK, "poll              = timeout=%ums retry=%u offline=%u",
             cfg->poll_timeout_ms, cfg->poll_retry, cfg->poll_offline_threshold);
    LOG_INFO(CFG_MOD, GW_OK, "rule.temp         = on=%d(0.1C) off=%d(0.1C) linger=%ums",
             cfg->temp_on_x10, cfg->temp_off_x10, cfg->temp_linger_ms);
    LOG_INFO(CFG_MOD, GW_OK, "log               = level=%u console=%u path=%s",
             cfg->log_level, cfg->log_console, cfg->log_path);
}
