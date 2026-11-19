/*==============================================================================
 * logger.c
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：分级日志实现：级别过滤 + 时间戳 + 模块名 + 文件/控制台双写
 *==============================================================================*/

#include "logger.h"
#include "gateway_types.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>

#define LOGGER_LINE_MAX 256U

static struct {
    log_level_t    level;
    int            to_console;
    FILE          *fp;
    logger_stats_t stats;
} g_log = { LOG_LEVEL_INFO, 1, NULL, { { 0U, 0U, 0U, 0U }, 0U } };

static const char *const LEVEL_TAG[4] = { "ERROR", "WARN ", "INFO ", "DEBUG" };


int logger_init(log_level_t level, const char *file_path, int to_console)
{
    logger_close();

    if (level < LOG_LEVEL_ERROR || level > LOG_LEVEL_DEBUG) {
        level = LOG_LEVEL_INFO;
    }
    g_log.level      = level;
    g_log.to_console = (to_console != 0) ? 1 : 0;

    if (file_path != NULL && file_path[0] != '\0') {
        g_log.fp = fopen(file_path, "a");
        if (g_log.fp == NULL) {
            /* 打不开不算致命：降级成只打控制台，但必须留痕 */
            g_log.to_console = 1;
            (void)fprintf(stderr, "[logger] 日志文件打不开，降级到控制台\n");
        } else {
            setvbuf(g_log.fp, NULL, _IOLBF, 0);   /* 行缓冲：崩溃也能看到尾部 */
        }
    }

    /*--------------------------------------------------------------------------
     * ★★ 2026-10-11 修复：控制台输出也要实时刷 ★★
     *
     *   问题：配置里 log.path 为空时，日志走 stdout。
     *     而 stdout 重定向到【文件】时，C 库默认用【全缓冲】
     *     （攒够 4KB 才真正写磁盘）。
     *     于是：./warehouse-gateway > /root/gw.log &
     *     跑了半分钟，gw.log 里只有几十字节 —— 极容易误以为"网关没启动"。
     *
     *   为什么用 _IONBF（无缓冲）而不是 _IOLBF（行缓冲）：
     *     嵌入式网关最担心的是"程序崩了，最后几行日志没了"。
     *     日志量很小（每秒几行），无缓冲的性能代价可以忽略。
     *
     *   ★ 注意：setvbuf 必须在任何读写之前调用，
     *     所以放在 logger_init() 里最合适。
     *------------------------------------------------------------------------*/
    (void)setvbuf(stdout, NULL, _IONBF, 0);
    (void)setvbuf(stderr, NULL, _IONBF, 0);

    return GW_OK;
}


void logger_close(void)
{
    if (g_log.fp != NULL) {
        (void)fflush(g_log.fp);
        (void)fclose(g_log.fp);
        g_log.fp = NULL;
    }
}


void logger_set_level(log_level_t level)
{
    if (level >= LOG_LEVEL_ERROR && level <= LOG_LEVEL_DEBUG) {
        g_log.level = level;
    }
}


log_level_t logger_get_level(void)
{
    return g_log.level;
}


const char *logger_level_name(log_level_t level)
{
    if (level < LOG_LEVEL_ERROR || level > LOG_LEVEL_DEBUG) {
        return "?";
    }
    return LEVEL_TAG[level];
}


void logger_timestamp_str(char *out, uint32_t out_cap)
{
    struct timeval tv;
    struct tm      tm_buf;
    time_t         sec;

    if (out == NULL || out_cap < 24U) {
        return;
    }
    if (gettimeofday(&tv, NULL) != 0) {
        out[0] = '\0';
        return;
    }
    sec = (time_t)tv.tv_sec;
    if (localtime_r(&sec, &tm_buf) == NULL) {
        out[0] = '\0';
        return;
    }
    /* 手动格式化，不受 locale 影响 */
    (void)snprintf(out, out_cap, "%04d-%02d-%02d %02d:%02d:%02d.%03d",
                   tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                   tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec,
                   (int)(tv.tv_usec / 1000));
}


void logger_timeonly_str(char *out, uint32_t out_cap)
{
    struct timeval tv;
    struct tm      tm_buf;
    time_t         sec;

    if (out == NULL || out_cap < 13U) {
        return;
    }
    if (gettimeofday(&tv, NULL) != 0) {
        out[0] = '\0';
        return;
    }
    sec = (time_t)tv.tv_sec;
    if (localtime_r(&sec, &tm_buf) == NULL) {
        out[0] = '\0';
        return;
    }
    (void)snprintf(out, out_cap, "%02d:%02d:%02d.%03d",
                   tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec,
                   (int)(tv.tv_usec / 1000));
}


void logger_vlog(log_level_t level, const char *module, int err, const char *fmt, va_list ap)
{
    char ts[24];
    char body[LOGGER_LINE_MAX];
    char line[LOGGER_LINE_MAX + 48U];
    FILE *out;
    int   n;

    if (level < LOG_LEVEL_ERROR || level > LOG_LEVEL_DEBUG || fmt == NULL) {
        return;
    }
    if (level > g_log.level) {
        g_log.stats.dropped++;
        return;
    }
    g_log.stats.counts[level]++;

    logger_timestamp_str(ts, sizeof(ts));

    n = vsnprintf(body, sizeof(body), fmt, ap);
    if (n < 0) {
        body[0] = '\0';
    }

    if (err != GW_OK) {
        (void)snprintf(line, sizeof(line), "%s [%s] %s: %s (err=%d)\n",
                       ts, LEVEL_TAG[level], (module != NULL) ? module : "-", body, err);
    } else {
        (void)snprintf(line, sizeof(line), "%s [%s] %s: %s\n",
                       ts, LEVEL_TAG[level], (module != NULL) ? module : "-", body);
    }

    if (g_log.fp != NULL) {
        (void)fputs(line, g_log.fp);
    }
    if (g_log.to_console != 0) {
        /* ERROR/WARN 走 stderr，方便脚本单独抓告警 */
        out = (level <= LOG_LEVEL_WARN) ? stderr : stdout;
        (void)fputs(line, out);
    }
}


void logger_log(log_level_t level, const char *module, int err, const char *fmt, ...)
{
    va_list ap;

    if (fmt == NULL) {
        return;
    }
    va_start(ap, fmt);
    logger_vlog(level, module, err, fmt, ap);
    va_end(ap);
}


void logger_get_stats(logger_stats_t *out)
{
    if (out == NULL) {
        return;
    }
    *out = g_log.stats;
}
