/*==============================================================================
 * main.h
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：入口：读配置 -> 初始化 -> 事件循环 -> 信号处理 -> 优雅退出
 *==============================================================================*/

#ifndef __MAIN_H__
#define __MAIN_H__

#include "../include/gateway_config.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GATEWAY_VERSION   "1.0.0-phase1"

/* 心跳位：每个周期任务一位，health_monitor 用它判断谁没跑 */
#define GW_BEAT_POLL      0x01U
#define GW_BEAT_MQTT      0x02U
#define GW_BEAT_STORAGE   0x04U
#define GW_BEAT_HEALTH    0x08U
#define GW_BEAT_ALL       (GW_BEAT_POLL | GW_BEAT_MQTT | GW_BEAT_STORAGE | GW_BEAT_HEALTH)

/*==============================================================================
 * 退出码
 *==============================================================================*/
#define GW_EXIT_OK        0
#define GW_EXIT_USAGE     1     /* 命令行参数不对 */
#define GW_EXIT_FATAL     2     /* 关键资源起不来（串口/数据库）*/

/* 命令行选项（供 main 的帮助文本使用）*/
void gateway_print_usage(const char *prog);

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H__ */
