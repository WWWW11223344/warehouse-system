/*==============================================================================
 * slave_ws231.h
 *
 * 所属：tools/modbus_simulator/ · PC 侧工具
 * 作用：模拟 WS231 节点（默认地址 2）+ 定时主动上报
 *
 * 【两段寄存器窗口】
 *   0x0000~0x0005  传感器数据（故障/温度/湿度/水浸/门磁/烟雾）
 *   0x0010~0x0012  配置（从机地址/波特率/版本）
 *   ★ 温度是 int16 有符号，单位 0.1°C
 *==============================================================================*/

#ifndef __SLAVE_WS231_H__
#define __SLAVE_WS231_H__

#include "sim_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 从站状态
 *==============================================================================*/
typedef struct {
    uint8_t  addr;          /* ★ 可被 0x06 写 0x0010 改掉（改了真生效） */
    uint16_t fault_flag;    /* 0 正常，1 温湿度传感器异常 */
    int16_t  temp_x10;      /* ★ 有符号，单位 0.1°C */
    uint16_t humidity;
    uint16_t water;         /* 水浸（预留） */
    uint16_t door;          /* 门磁（预留） */
    uint16_t smoke;
    uint16_t version;       /* 0x0012，读配置用 */
    uint32_t baud_code;     /* 0x0011，波特率编码 0=9600 … 4=115200 */

    uint32_t tick_ms;       /* 距离上次主动上报过去了多久 */
    uint32_t drift_ms;      /* 数据漂移用的累计时间 */
    uint32_t reports_sent;  /* 主动上报过多少帧（统计） */
    uint32_t addr_changed;  /* 地址被改过几次（统计） */

    /* 统计 */
    uint32_t frames_in;
    uint32_t frames_answered;
    uint32_t dropped_addr;
    uint32_t dropped_crc;
} slave_ws231_t;

/* 初始化。addr 默认 2，baud_code 由 --baud 换算而来 */
void slave_ws231_init(slave_ws231_t *s, uint8_t addr, uint32_t baud_code);

/*==============================================================================
 * 周期调用：推进数据漂移 + 到点产生一帧主动上报
 *
 * 参数：
 *   elapsed_ms        —— 距上次调用过去多少毫秒
 *   report_ms         —— 上报周期；0 = 关闭主动上报
 *   request_in_flight —— 1 = 主站刚问过我、还在等响应
 *   drift             —— 1 = 数据缓慢漂移
 *
 * 返回：写进 out 的上报帧长度（0 = 本次不上报）
 *
 * 【★ 为什么要有 request_in_flight】
 *   主动上报帧和 0x03 的响应帧【格式完全一样】，接收端只能靠
 *   "我到底有没有在途请求"来区分：
 *     有在途请求 → 这是响应；没有 → 这是主动上报。
 *   所以上报必须避开"响应还在路上"的窗口，否则会把主站的请求-响应
 *   配对彻底搞乱（主站会把上报当成本次请求的响应收下）。
 *==============================================================================*/
size_t slave_ws231_tick(slave_ws231_t *s, uint32_t elapsed_ms, uint32_t report_ms,
                        int request_in_flight, int drift,
                        uint8_t *out, size_t out_cap);

/*==============================================================================
 * 组一帧主动上报（寄存器 0x0000~0x0005，格式与 0x03 读响应相同）
 *
 * 返回帧长度（17），缓冲不够返回 0
 *==============================================================================*/
size_t slave_ws231_build_report(const slave_ws231_t *s, uint8_t *out, size_t out_cap);

/* 处理一帧请求。SIM_SILENT = 不是给我的 / CRC 错 */
sim_action_t slave_ws231_handle(slave_ws231_t *s, const uint8_t *rx, size_t rx_len,
                                uint8_t *out, size_t out_cap, size_t *out_len);

void slave_ws231_print_values(const slave_ws231_t *s);

#ifdef __cplusplus
}
#endif

#endif /* __SLAVE_WS231_H__ */
