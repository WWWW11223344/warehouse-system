/*==============================================================================
 * storage_sqlite.h
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：M25 SQLite 存储：遥测攒批 + 告警/命令立即提交
 *
 * 【四张表】
 *   telemetry(id, ts, device_addr, field, value)
 *   events(id, ts, level, device_addr, code, msg)
 *   commands(id, ts, command_id, device_addr, reg, value, state)
 *   device_status(device_addr, last_seen, online, fail_count)
 *
 * 【提交策略（刻意分开）】
 *   遥测：攒够 batch_rows 条或超过 flush_ms 才 COMMIT。每秒几十条 INSERT
 *         若条条 fsync，emmc 很快被写坏，而且会拖慢事件循环。
 *   告警/命令：立即 COMMIT。这两类丢了就是事故，性能让位给可靠性。
 *==============================================================================*/

#ifndef __STORAGE_SQLITE_H__
#define __STORAGE_SQLITE_H__

#include <stdint.h>

#include "../include/gateway_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 存储层错误码 */
#define STORAGE_OK              GW_OK
#define STORAGE_ERR_PARAM       GW_ERR_PARAM
#define STORAGE_ERR_DB          GW_ERR_DB
#define STORAGE_ERR_DISK_FULL   GW_ERR_DISK_FULL

/* 一次最多补发多少条未上报事件（避免重连瞬间把内存打满）*/
#define STORAGE_RESEND_BATCH    16U

typedef struct {
    uint32_t telemetry_rows;    /* 累计写入 */
    uint32_t events_rows;
    uint32_t commands_rows;
    uint32_t commits;           /* COMMIT 次数（诊断攒批效果）*/
    uint32_t dropped;           /* 写失败被丢掉的条数 */
    uint32_t disk_full_count;   /* 磁盘满发生次数 */
} storage_stats_t;

/* 未上报事件：事件内容 + 它在 events 表里的行号（补发后要标记）*/
typedef struct {
    uint32_t  id;
    gw_event_t ev;
} storage_event_row_t;

/*==============================================================================
 * 打开并建表
 *
 * 参数：
 *   path       —— 数据库文件路径
 *   batch_rows —— 遥测攒多少条提交
 *   flush_ms   —— 或攒够这个时间也提交
 *
 * ⚠️ 打开成功不代表磁盘可写。真写不进去会在第一次 flush 时暴露，
 *    所以上层必须检查每次写入的返回值，不能假定成功。
 *==============================================================================*/
int  storage_open(const char *path, uint32_t batch_rows, uint32_t flush_ms);
void storage_close(void);

/*==============================================================================
 * 遥测（攒批）
 *
 * value 是 device_manager 翻译后的【整数毫值】。
 * 返回 STORAGE_OK / 负错误码；返回 DISK_FULL 时上层应停止攒批并告警。
 *==============================================================================*/
int storage_put_telemetry(uint64_t ts_ms, uint8_t addr, const char *field, int32_t value);

/* 周期调用（reactor 定时器）：到时间或攒够了就提交 */
int storage_flush(uint64_t now_ms);

/*==============================================================================
 * 事件 / 告警：立即提交
 *
 * 写失败必须由调用方记日志 —— 不许假装成功。
 *==============================================================================*/
int storage_put_event(const gw_event_t *ev);

/* 取未上报事件（MQTT 断线期间落库的，重连后补发）。
 * 返回：取到的条数（>=0）；负数为错误码。 */
int storage_fetch_unsent_events(storage_event_row_t *out, uint8_t cap);

/* 标记这批已上报 */
int storage_mark_events_sent(const uint32_t *ids, uint8_t count);

uint32_t storage_unsent_event_count(void);

/*==============================================================================
 * 命令：立即提交
 *==============================================================================*/
int storage_put_command(const gw_command_t *cmd);
int storage_update_command_state(uint32_t command_id, gw_cmd_state_t state);

/*==============================================================================
 * 设备状态：立即提交（upsert）
 *
 * 这张表是"重启后还能知道上次谁在线"的依据，优雅退出前也要刷一遍。
 *==============================================================================*/
int storage_upsert_device_status(uint8_t addr, uint64_t last_seen_ms,
                                 uint8_t online, uint32_t fail_count);

/* 事件表保留策略：只留最近 keep 条，防 emmc 被写满 */
int storage_trim_events(uint32_t keep);

/* 最近一次失败的原因（日志用）*/
const char *storage_last_error(void);

void storage_get_stats(storage_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* __STORAGE_SQLITE_H__ */
