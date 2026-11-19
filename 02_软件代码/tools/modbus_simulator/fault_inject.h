/*==============================================================================
 * fault_inject.h
 *
 * 所属：tools/modbus_simulator/ · PC 侧工具
 * 作用：故障注入：丢包 / 延迟 / 拆包 / 粘包 / CRC 错
 *
 * 【为什么要专门做这个】
 *   网关的容错分支（超时重试、判离线、重同步、坏 CRC 丢弃）在真实
 *   环境里很难复现：线缆接触不良、USB 转串口丢字节都是概率事件。
 *   在这里用一个开关就能稳定复现，而且能反复跑。
 *
 * 每个故障：一个开关（每 n 次触发一次）+ 一个统计计数器。
 *==============================================================================*/

#ifndef __FAULT_INJECT_H__
#define __FAULT_INJECT_H__

#include "sim_types.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FI_BUF_SIZE   1024U   /* 单段最大长度（够放"两帧粘包"） */
#define FI_MAX_SEG    2U      /* 最多拆成几段发（拆包 = 2 段） */

/*==============================================================================
 * 一段待发送的数据
 *==============================================================================*/
typedef struct {
    uint8_t  data[FI_BUF_SIZE];
    size_t   len;
    uint32_t delay_ms;        /* ★ 发这一段【之前】要等多久 */
} fi_segment_t;

/*==============================================================================
 * 一次响应该"怎么发"
 *
 * nseg == 0 且 drop == 0 → 本次被"攒起来"了（粘包用），什么都别发
 * nseg == 0 且 drop == 1 → 本次丢弃（丢包）
 * nseg >= 1               → 按 seg[0..nseg-1] 顺序发，每段先等它的 delay_ms
 *==============================================================================*/
typedef struct {
    fi_segment_t seg[FI_MAX_SEG];
    uint8_t      nseg;
    uint8_t      drop;
} fi_action_t;

/*==============================================================================
 * 故障注入状态
 *==============================================================================*/
typedef struct {
    /* ---- 开关：0 = 关闭，n = 每 n 次响应触发一次 ---- */
    uint32_t drop_n;      /* 丢包：每 n 次丢 1 次 */
    uint32_t delay_ms;    /* 延迟：每次响应都延迟这么多毫秒 */
    uint32_t split_n;     /* 拆包：每 n 次把响应拆成两次发 */
    uint32_t merge_n;     /* 粘包：每 n 次把两帧合并成一次发 */
    uint32_t badcrc_n;    /* CRC 错：每 n 次把 CRC 改坏 */

    /* ---- 统计 ---- */
    uint32_t seq;         /* 一共处理过几次响应 */
    uint32_t dropped;     /* 丢了几次 */
    uint32_t delayed;     /* 延迟了几次 */
    uint32_t split;       /* 拆了几次 */
    uint32_t merged;      /* 粘了几次 */
    uint32_t badcrc;      /* 改坏了几次 */

    /* ---- 内部：粘包时滞留的那一帧 ---- */
    uint8_t  hold[FI_BUF_SIZE];
    size_t   hold_len;
} fault_inject_t;

/* 按配置初始化（统计清零） */
void fault_inject_init(fault_inject_t *fi, const sim_config_t *cfg);

/*==============================================================================
 * 算一算这一帧响应该怎么发
 *
 * frame/len —— 原始响应帧
 * act       —— 输出：发送方案
 *==============================================================================*/
void fault_inject_apply(fault_inject_t *fi, const uint8_t *frame, size_t len,
                        fi_action_t *act);

/* 退出前把滞留的帧发出去（粘包开关开着时可能还剩一帧） */
void fault_inject_flush(fault_inject_t *fi, fi_action_t *act);

/* 打印开关状态和统计 */
void fault_inject_print(const fault_inject_t *fi);

#ifdef __cplusplus
}
#endif

#endif /* __FAULT_INJECT_H__ */
