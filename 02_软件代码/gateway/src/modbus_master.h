/*==============================================================================
 * modbus_master.h
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：M22 Modbus RTU 主站轮询状态机
 *
 * 【三条硬约束】
 *   ① ★ 同一时刻只允许 1 条在途请求。
 *      RS485 是半双工总线，两条请求同时在线上会撞车，
 *      而且收到响应也分不清属于哪一条。所以状态机天然串行。
 *
 *   ② 状态机：IDLE → SENDING → WAIT_RESPONSE →（收到/超时）→ IDLE
 *      超时重试 retry 次；★ 连续失败 offline_threshold 次才判离线。
 *      单次失败可能只是干扰，立刻判离线会让告警疯狂抖动。
 *
 *   ③ ★ 双路径接收：WS231 这类第三方从站会【主动上报】。
 *      所以收到任何 CRC 正确的帧都要判断：
 *        有在途请求且地址匹配 → 当轮询响应处理
 *        没有在途请求          → 当主动上报，走独立事件通道立即联动
 *      无论哪条路径，都要刷新该设备的 last_seen。
 *==============================================================================*/

#ifndef __MODBUS_MASTER_H__
#define __MODBUS_MASTER_H__

#include <stdint.h>
#include <stddef.h>

#include "../include/gateway_types.h"
#include "../include/transport.h"
#include "../../protocol/include/modbus.h"
#include "../../protocol/include/frame_parser.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 主站错误码 */
#define MB_OK                  GW_OK
#define MB_ERR_PARAM           GW_ERR_PARAM
#define MB_ERR_BUSY            GW_ERR_BUSY
#define MB_ERR_TIMEOUT         GW_ERR_TIMEOUT
#define MB_ERR_BAD_FRAME       GW_ERR_BAD_FRAME
#define MB_ERR_EXCEPTION       GW_ERR_EXCEPTION

#define MB_MAX_DEVICES         8U
#define MB_MAX_REGS            125U
#define MB_STATS_MAX           8U

/* 状态机 */
typedef enum {
    MB_STATE_IDLE = 0,
    MB_STATE_SENDING,
    MB_STATE_WAIT_RESPONSE
} mb_state_t;

/*==============================================================================
 * 轮询参数
 *==============================================================================*/
typedef struct {
    uint32_t timeout_ms;            /* 单次响应超时，500ms */
    uint8_t  retry;                 /* 每个请求最多重试几次，2 */
    uint8_t  offline_threshold;     /* ★ 连续几次失败才判离线，3 */
    uint16_t scan_ms;               /* 调度节拍 */
    uint32_t gap_ms;                /* 帧间空隙清理周期 */
} mb_config_t;

/*==============================================================================
 * 一次读到的原始数据
 *==============================================================================*/
typedef struct {
    uint8_t  addr;
    uint16_t regs[MB_MAX_REGS];
    uint8_t  reg_count;
    uint8_t  valid;
} mb_response_t;

/*==============================================================================
 * 回调：收到数据后往上抛
 *
 * on_read    —— 轮询响应解析成功（regs 是原始寄存器，由 device_manager 翻译）
 * on_event   —— ★ 主动上报（没有在途请求时收到的合法帧）
 * on_offline —— 设备刚被判离线（上升沿，只报一次）
 *==============================================================================*/
typedef void (*mb_read_fn)(const mb_response_t *resp, void *ctx);
typedef void (*mb_event_fn)(const mb_response_t *resp, void *ctx);
typedef void (*mb_offline_fn)(uint8_t addr, void *ctx);

/*==============================================================================
 * 上下文（静态存储，不用 malloc）
 *==============================================================================*/
typedef struct {
    mb_config_t  cfg;
    transport_t *transport;         /* 由 main 注入（串口） */

    mb_state_t   state;
    uint8_t      cur_slot;          /* 当前轮询的设备槽 */
    uint8_t      cur_addr;
    uint8_t      cur_retry;
    uint64_t     deadline_ms;       /* WAIT_RESPONSE 的截止时刻 */
    uint64_t     last_gap_ms;       /* 上次清垃圾字节的时刻 */

    uint8_t      req_frame[MODBUS_MAX_ADU_LENGTH];
    size_t       req_len;
    uint16_t     expect_reg_count;
    uint16_t     req_reg;

    frame_parser_t fp;              /* ★ 分帧交给 protocol 层，主站不碰粘包 */

    /* 每设备轮询记账
     *
     * 注意：这里【没有】online 字段 —— 在线状态只在 device_manager 里存一份。
     *   两份状态一定会不同步（比如主动上报刷新了 store 却没刷这里），
     *   然后就会出现"设备活着但被判离线"。
     *   离线的上升沿由 device_manager_mark_fail() 的返回值给出。 */
    struct {
        uint8_t  active;
        uint8_t  addr;
        uint8_t  fail_count;
        uint32_t next_due_ms;
        uint16_t start_reg;
        uint16_t reg_count;
        uint32_t period_ms;
    } dev[MB_MAX_DEVICES];
    uint8_t      dev_count;

    /* 统计 */
    uint32_t     total_req;
    uint32_t     total_resp;
    uint32_t     total_timeout;
    uint32_t     total_crc_err;
    uint32_t     total_unsolicited;   /* ★ 主动上报条数 */
    uint32_t     total_exception;
    uint32_t     total_offline;

    mb_read_fn    on_read;
    void         *on_read_ctx;
    mb_event_fn   on_event;
    void         *on_event_ctx;
    mb_offline_fn on_offline;
    void         *on_offline_ctx;
} modbus_master_t;


/*==============================================================================
 * 生命周期
 *
 * init 会把 device_manager 的描述表登记进来按各自周期轮询。
 *==============================================================================*/
int  modbus_master_init(modbus_master_t *mm, transport_t *t, const mb_config_t *cfg);
void modbus_master_set_callbacks(modbus_master_t *mm, mb_read_fn r, void *rc,
                                 mb_event_fn e, void *ec,
                                 mb_offline_fn o, void *oc);

/*==============================================================================
 * ★ 周期推进（reactor 定时器里调，节拍建议 20~50ms）
 *
 * 做三件事：
 *   ① 超时检查：到点了就重试或记账
 *   ② 空闲调度：挑一个到期的设备发请求（同一时刻只发一条）
 *   ③ 帧间空隙：定期清掉线上垃圾，防缓冲被塞满
 *
 * 返回：本次是否发出了请求（1/0）
 *==============================================================================*/
int modbus_master_poll(modbus_master_t *mm, uint64_t now_ms);

/*==============================================================================
 * ★ 收到字节（串口可读时调）
 *
 * 把字节喂给 frame_parser，循环切出所有完整帧并逐帧分发。
 * 返回：本次处理了几帧（>=0）
 *==============================================================================*/
int modbus_master_on_recv(modbus_master_t *mm, const uint8_t *data, size_t len);

/*==============================================================================
 * 下发一条写命令（0x06 写单个保持寄存器）
 *
 * 返回：MB_OK（已发出）/ MB_ERR_BUSY（有在途请求，调用方稍后重试）
 *==============================================================================*/
int modbus_master_write_reg(modbus_master_t *mm, uint8_t addr,
                            uint16_t reg, uint16_t value, uint64_t now_ms);

mb_state_t modbus_master_state(const modbus_master_t *mm);
int        modbus_master_busy(const modbus_master_t *mm);
void       modbus_master_get_stats(const modbus_master_t *mm, uint32_t *req,
                                   uint32_t *resp, uint32_t *timeout,
                                   uint32_t *unsolicited);
uint8_t    modbus_master_online_count(const modbus_master_t *mm);

#ifdef __cplusplus
}
#endif

#endif /* __MODBUS_MASTER_H__ */
