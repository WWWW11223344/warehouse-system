/*==============================================================================
 * cmd_socket.h
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：本地命令注入接口（Unix 域 socket）
 *
 * 【解决什么问题】
 *   触摸屏 UI 和网关是两个进程：
 *     · warehouse-gateway  轮询 RS485、落库、MQTT 上报
 *     · warehouse-ui       画界面、读触摸、按钮下发命令
 *
 *   两者需要一个通道。用 Unix 域 socket（/tmp/warehouse-cmd.sock）：
 *     UI 按下"开风扇" → 往 socket 写一行 JSON
 *     → 网关收到 → submit 到 rule_engine
 *     → ★ 走和【云端 MQTT 命令】完全相同的路径（同一套幂等闸门与优先级队列）
 *
 * 【为什么和云端命令走同一条路】
 *   如果 UI 命令绕开 rule_engine 直接写 Modbus，会出现：
 *     · 云端和本地同时下命令时，执行顺序无法保证
 *     · command_id 幂等失效（同一动作可能执行两次）
 *     · 排队深度/优先级统计不准
 *   → 所以统一入口，只是"来源"不同（reason="ui"）。
 *
 * 【协议】
 *   请求：一行 JSON，以 '\n' 结尾
 *       {"command_id":1,"addr":1,"reg":8,"value":1}
 *     · command_id 可省略（省略时网关自己编号，段位 GW_CMD_ID_UI_BASE 起）
 *     · addr/reg/value 必填，十进制
 *   响应：一行 JSON，以 '\n' 结尾
 *       {"ok":1,"msg":"queued"}                入队成功
 *       {"ok":0,"msg":"duplicate"}             幂等命中，未重复执行
 *       {"ok":0,"msg":"queue_full"}            队列满
 *       {"ok":0,"msg":"param"}                 参数非法
 *==============================================================================*/

#ifndef __GW_CMD_SOCKET_H__
#define __GW_CMD_SOCKET_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 默认 socket 路径（UI 和网关必须一致）*/
#define GW_CMD_SOCK_PATH          "/tmp/warehouse-cmd.sock"
#define GW_CMD_SOCK_MAX_CLIENTS   4U

/*==============================================================================
 * 初始化：创建并监听 Unix 域 socket，返回 fd（>=0 成功）
 *
 * ★ 只创建，不注册到 reactor —— 注册交给调用方，
 *   因为 main.c 已经持有 reactor 句柄，这样职责更清楚。
 *==============================================================================*/
int cmd_socket_open(const char *path);

/*==============================================================================
 * 关闭并删除 socket 文件
 *
 * ★ 内部会 unlink 掉 socket 文件 —— 否则进程异常退出后文件残留，
 *   下次启动 bind 会报 EADDRINUSE。
 *==============================================================================*/
void cmd_socket_close(int fd);

/*==============================================================================
 * ★ 有客户端连进来时调用（注册为 reactor 的 fd 回调）
 *
 * 处理流程：accept → 收一行 → 解析 → 注入命令 → 回一行结果 → 关闭该连接
 * （短连接：UI 每次下命令连一次，简单可靠，不维护多客户端状态机）
 *
 * ctx：由注册者传入（main.c 里传 &gw.rules）
 *      用 void* 而不是 rule_engine_t*，是为了让本模块的【头文件】
 *      不依赖 rule_engine.h —— 实现文件里做一次转换即可。
 *==============================================================================*/
void cmd_socket_on_accept(int fd, void *ctx);

#ifdef __cplusplus
}
#endif

#endif /* __GW_CMD_SOCKET_H__ */
