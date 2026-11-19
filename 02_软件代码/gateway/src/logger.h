/*==============================================================================
 * logger.h
 *
 * 所属：gateway/ · GEC6818 Linux 网关
 * 作用：分级日志：ERROR/WARN/INFO/DEBUG + 错误码 + 统计计数
 *
 * 分层约束：logger 只依赖 libc，【不许】include 任何业务模块的头文件。
 *           业务模块反过来 include 它。
 *==============================================================================*/

#ifndef __LOGGER_H__
#define __LOGGER_H__

#include <stdarg.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LOG_LEVEL_ERROR = 0,
    LOG_LEVEL_WARN  = 1,
    LOG_LEVEL_INFO  = 2,
    LOG_LEVEL_DEBUG = 3
} log_level_t;

/* 各级别日志条数，用于健康监控 */
typedef struct {
    uint32_t counts[4];
    uint32_t dropped;   /* 被级别过滤掉的条数 */
} logger_stats_t;

/*==============================================================================
 * 初始化
 *
 *   level     —— 低于它的日志直接丢（同时累加 dropped）
 *   file_path —— 日志文件路径，NULL 或空串表示不写文件
 *   to_console—— 1 = 同时打到 stdout
 *
 * 返回：GW_OK / 负错误码。文件打不开不算致命（降级为只打控制台）。
 *==============================================================================*/
int logger_init(log_level_t level, const char *file_path, int to_console);

/* 关闭文件、flush。幂等。 */
void logger_close(void);

/* 运行期改级别（如收到云端命令） */
void logger_set_level(log_level_t level);
log_level_t logger_get_level(void);

/*==============================================================================
 * 写日志
 *
 * 参数：
 *   level  —— 本条级别
 *   module —— 模块名，用【静态字符串】，logger 不拷贝
 *   err    —— 错误码，GW_OK 时不打印；非 0 打印成 (err=-91)
 *   fmt    —— printf 风格
 *
 * 输出格式：2024-01-01 12:00:00.123 [WARN ] modbus_master: 响应超时 (err=-91)
 *
 * ⚠️ 单条上限 LOGGER_LINE_MAX，超出截断 —— 避免栈上开辟大缓冲。
 *==============================================================================*/
void logger_log(log_level_t level, const char *module, int err, const char *fmt, ...);
void logger_vlog(log_level_t level, const char *module, int err, const char *fmt, va_list ap);

#define LOG_ERROR(mod, err, ...) logger_log(LOG_LEVEL_ERROR, (mod), (err), __VA_ARGS__)
#define LOG_WARN(mod, err, ...)  logger_log(LOG_LEVEL_WARN,  (mod), (err), __VA_ARGS__)
#define LOG_INFO(mod, err, ...)  logger_log(LOG_LEVEL_INFO,  (mod), (err), __VA_ARGS__)
#define LOG_DEBUG(mod, err, ...) logger_log(LOG_LEVEL_DEBUG, (mod), (err), __VA_ARGS__)

/*==============================================================================
 * 时间戳
 *
 * 格式 "YYYY-mm-dd HH:MM:SS.mmm"，需要至少 24 字节。
 * 墙上时间，只用于日志文本；业务判断用 gw_now_ms() 的单调时间。
 *==============================================================================*/
void logger_timestamp_str(char *out, uint32_t out_cap);

/* 只取 "HH:MM:SS.mmm"，需要至少 13 字节 */
void logger_timeonly_str(char *out, uint32_t out_cap);

const char *logger_level_name(log_level_t level);

/* 统计快照（健康监控用） */
void logger_get_stats(logger_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* __LOGGER_H__ */
