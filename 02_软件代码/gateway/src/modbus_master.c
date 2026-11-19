/*==============================================================================
 * modbus_master.c
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：M22 主站轮询状态机实现（单在途请求 + 超时重试 + 双路径接收）
 *==============================================================================*/

#include "modbus_master.h"
#include "device_manager.h"
#include "logger.h"

#include <string.h>

#include "../../protocol/include/modbus.h"
#include "../../protocol/include/modbus_codec.h"

#define MB_MOD "modbus_m"


/*==============================================================================
 * 内部：把"设备地址"映射到槽下标
 *==============================================================================*/
static int slot_of(const modbus_master_t *mm, uint8_t addr)
{
    uint8_t i;

    for (i = 0U; i < mm->dev_count; i++) {
        if (mm->dev[i].active != 0U && mm->dev[i].addr == addr) {
            return (int)i;
        }
    }
    return -1;
}


/*==============================================================================
 * 初始化：从 device_manager 的默认描述表登记轮询项
 *==============================================================================*/
int modbus_master_init(modbus_master_t *mm, transport_t *t, const mb_config_t *cfg)
{
    const device_desc_t *table;
    uint8_t              count = 0U;
    uint8_t              i;

    if (mm == NULL || t == NULL || cfg == NULL) {
        return MB_ERR_PARAM;
    }
    memset(mm, 0, sizeof(*mm));
    mm->transport = t;
    mm->cfg       = *cfg;
    if (mm->cfg.timeout_ms == 0U) {
        mm->cfg.timeout_ms = 500U;
    }
    if (mm->cfg.offline_threshold == 0U) {
        mm->cfg.offline_threshold = 3U;
    }
    if (mm->cfg.scan_ms == 0U) {
        mm->cfg.scan_ms = 50U;
    }
    if (mm->cfg.gap_ms == 0U) {
        mm->cfg.gap_ms = 200U;
    }
    mm->state = MB_STATE_IDLE;

    (void)frame_parser_init(&mm->fp);

    /* 描述表是唯一真源：轮询周期、起始寄存器、数量都从表里来。
     * 加第三个从站只要改 device_manager.c，这里一行都不用动。 */
    table = device_manager_default_table(&count);
    if (table == NULL || count == 0U) {
        return MB_ERR_PARAM;
    }
    if (count > MB_MAX_DEVICES) {
        count = MB_MAX_DEVICES;
    }

    for (i = 0U; i < count; i++) {
        mm->dev[i].active      = 1U;
        mm->dev[i].addr        = table[i].addr;
        mm->dev[i].start_reg   = table[i].start_reg;
        mm->dev[i].reg_count   = table[i].reg_count;
        mm->dev[i].period_ms   = table[i].poll_period_ms;
        mm->dev[i].fail_count  = 0U;
        mm->dev[i].next_due_ms = 0U;    /* 0 = 立刻轮询一次 */
    }
    mm->dev_count = count;

    LOG_INFO(MB_MOD, MB_OK, "主站就绪：%u 个从站，超时 %ums 重试 %u 次 离线阈值 %u 次",
             (unsigned)count, cfg->timeout_ms, cfg->retry, cfg->offline_threshold);
    return MB_OK;
}


void modbus_master_set_callbacks(modbus_master_t *mm, mb_read_fn r, void *rc,
                                 mb_event_fn e, void *ec,
                                 mb_offline_fn o, void *oc)
{
    if (mm == NULL) {
        return;
    }
    mm->on_read        = r;
    mm->on_read_ctx    = rc;
    mm->on_event       = e;
    mm->on_event_ctx   = ec;
    mm->on_offline     = o;
    mm->on_offline_ctx = oc;
}


mb_state_t modbus_master_state(const modbus_master_t *mm)
{
    return (mm != NULL) ? mm->state : MB_STATE_IDLE;
}


int modbus_master_busy(const modbus_master_t *mm)
{
    return (mm != NULL && mm->state != MB_STATE_IDLE) ? 1 : 0;
}


uint8_t modbus_master_online_count(const modbus_master_t *mm)
{
    uint8_t i;
    uint8_t n = 0U;

    if (mm == NULL) {
        return 0U;
    }
    /* 在线状态以 device_manager 为唯一真源：
     * 两处各存一份一定会不同步（比如主动上报刷了 store 没刷这里），
     * 然后就会出现"设备活着却被判离线"。 */
    for (i = 0U; i < mm->dev_count; i++) {
        gw_device_snapshot_t snap;

        if (device_manager_get_snapshot(mm->dev[i].addr, &snap) == GW_OK &&
            snap.online != 0U) {
            n++;
        }
    }
    return n;
}


void modbus_master_get_stats(const modbus_master_t *mm, uint32_t *req,
                             uint32_t *resp, uint32_t *timeout, uint32_t *unsolicited)
{
    if (mm == NULL) {
        return;
    }
    if (req != NULL) {
        *req = mm->total_req;
    }
    if (resp != NULL) {
        *resp = mm->total_resp;
    }
    if (timeout != NULL) {
        *timeout = mm->total_timeout;
    }
    if (unsolicited != NULL) {
        *unsolicited = mm->total_unsolicited;
    }
}


/*==============================================================================
 * 发包
 *==============================================================================*/
static int mb_send(modbus_master_t *mm, const uint8_t *frame, size_t len)
{
    int n;

    if (mm->transport == NULL) {
        return MB_ERR_PARAM;
    }
    n = transport_send(mm->transport, frame, len);
    if (n != (int)len) {
        LOG_WARN(MB_MOD, GW_ERR_IO, "串口写只发出 %d/%u 字节", n, (unsigned)len);
        return GW_ERR_IO;
    }
    return MB_OK;
}


/* 发一条读保持寄存器请求，进入 WAIT_RESPONSE */
static int mb_issue_read(modbus_master_t *mm, uint8_t slot, uint64_t now_ms)
{
    size_t len = 0U;
    int    rc;

    rc = modbus_build_read_request(mm->dev[slot].addr,
                                   mm->dev[slot].start_reg,
                                   mm->dev[slot].reg_count,
                                   mm->req_frame, sizeof(mm->req_frame), &len);
    if (rc != MODBUS_OK) {
        LOG_ERROR(MB_MOD, rc, "组读请求失败 slot=%u", slot);
        return rc;
    }

    mm->state            = MB_STATE_SENDING;
    mm->cur_slot         = slot;
    mm->cur_addr         = mm->dev[slot].addr;
    mm->cur_retry        = 0U;
    mm->req_len          = len;
    mm->req_reg          = mm->dev[slot].start_reg;
    mm->expect_reg_count = mm->dev[slot].reg_count;

    rc = mb_send(mm, mm->req_frame, len);
    if (rc != MB_OK) {
        /* 写都写不出去（串口被拔了）：直接回 IDLE，别卡在 SENDING */
        mm->state = MB_STATE_IDLE;
        return rc;
    }

    mm->total_req++;
    mm->state       = MB_STATE_WAIT_RESPONSE;
    mm->deadline_ms = now_ms + mm->cfg.timeout_ms;

    LOG_DEBUG(MB_MOD, MB_OK, "-> addr=%u 读 %u 个寄存器 @0x%04X (try %u)",
              mm->cur_addr, mm->expect_reg_count, mm->req_reg, mm->cur_retry);
    return MB_OK;
}


/*==============================================================================
 * 超时处理：重试到上限就记账，够阈值就判离线
 *==============================================================================*/
static void mb_on_timeout(modbus_master_t *mm, uint64_t now_ms)
{
    uint8_t slot = mm->cur_slot;

    mm->total_timeout++;

    if (mm->cur_retry < mm->cfg.retry) {
        mm->cur_retry++;
        /* 重发同一条请求：帧还在 req_frame 里，不用重新组帧 */
        if (mb_send(mm, mm->req_frame, mm->req_len) == MB_OK) {
            mm->total_req++;
            mm->deadline_ms = now_ms + mm->cfg.timeout_ms;
            LOG_WARN(MB_MOD, MB_ERR_TIMEOUT, "addr=%u 超时，第 %u 次重试",
                     mm->cur_addr, mm->cur_retry);
            return;
        }
    }

    /* 重试用尽：这一轮算失败 */
    LOG_WARN(MB_MOD, MB_ERR_TIMEOUT, "addr=%u 本轮无响应（重试 %u 次已用完）",
             mm->cur_addr, mm->cur_retry);

    if (slot < MB_MAX_DEVICES) {
        mm->dev[slot].fail_count++;
        mm->dev[slot].next_due_ms = (uint32_t)(now_ms + mm->dev[slot].period_ms);

        /* ★ 连续失败到阈值才判离线 —— 单次超时可能只是总线干扰。
         *   上升沿由 device_manager 判（它才是 online 的唯一真源）：
         *   返回 1 表示"刚转离线"，这时才报警，不会每轮刷屏。 */
        if (device_manager_mark_fail(mm->cur_addr, mm->cfg.offline_threshold) != 0) {
            mm->total_offline++;
            LOG_ERROR(MB_MOD, GW_OK, "★ 设备 addr=%u 判离线（连续 %u 次失败）",
                      mm->cur_addr, mm->dev[slot].fail_count);
            if (mm->on_offline != NULL) {
                mm->on_offline(mm->cur_addr, mm->on_offline_ctx);
            }
        }
    }

    mm->state = MB_STATE_IDLE;
}


/*==============================================================================
 * 处理一帧（已通过 frame_parser，长度和 CRC 都是对的）
 *
 * ★ 双路径分岔就在这里。
 *==============================================================================*/
static void mb_handle_frame(modbus_master_t *mm, const uint8_t *frame,
                            size_t len, uint64_t now_ms)
{
    uint8_t       addr = frame[0];
    mb_response_t resp;
    int           slot;
    int           matched;

    /* 任何合法帧都刷 last_seen：
     * 不刷的话，WS231 主动上报期间会被判成"离线"（它其实活得好好的） */
    (void)device_manager_touch(addr, now_ms);

    slot = slot_of(mm, addr);
    if (slot < 0) {
        /* 不在设备表里的地址：可能是别的工程接在同一总线上，忽略 */
        LOG_DEBUG(MB_MOD, GW_OK, "收到未登记地址 %u 的帧(%u 字节)，忽略",
                  addr, (unsigned)len);
        return;
    }

    memset(&resp, 0, sizeof(resp));
    resp.addr = addr;

    /* ---- 判断：这帧是不是当前在途请求的响应？ ---- */
    matched = (mm->state == MB_STATE_WAIT_RESPONSE && mm->cur_addr == addr) ? 1 : 0;

    if (matched != 0) {
        modbus_parsed_t parsed;
        int             rc;

        mm->state = MB_STATE_IDLE;
        mm->total_resp++;

        /*--------------------------------------------------------------------------
         * ★★ 2026-10-11 修复：按【请求的功能码】选择校验方式 ★★
         *
         *   问题：这里原来无条件调用 modbus_parse_read_response()。
         *     读请求(0x03/0x04) 的响应格式是「地址|功能码|字节数|数据|CRC」，
         *     但写单个寄存器(0x06) 的响应是【原样回显请求】，格式是
         *     「地址|0x06|寄存器Hi|Lo|值Hi|Lo|CRC」，根本没有"字节数"字段。
         *     于是 parse_read_response 看到第 2 字节是 0x06（不是字节数）
         *     就返回 MODBUS_ERR_FUNC(-34)，日志里出现一堆：
         *         [WARN] modbus_m: addr=1 响应解析失败 rc=-34
         *
         *   危害：
         *     · 命令【其实已经执行成功】（设备确实收到并回了正确回显），
         *       但因为这里判失败，产生了【假告警】；
         *     · 而且失败分支不会调 device_manager_mark_ok()，
         *       设备刚被写过命令反而会被记为"这一轮没成功"。
         *
         *   修法：取在途请求的功能码 mm->req_frame[1]：
         *     0x06 → 逐字节比对回显（长度、地址、功能码、寄存器、值全要一致）
         *     其他 → 走原来的读响应解析
         *------------------------------------------------------------------------*/
        if (mm->req_frame[1] == MODBUS_FC_WRITE_SINGLE_REG) {
            int echo_ok = 0;

            if (len == MODBUS_WRITE_SINGLE_REQ_LEN &&
                len == mm->req_len &&
                memcmp(frame, mm->req_frame, MODBUS_WRITE_SINGLE_REQ_LEN) == 0) {
                echo_ok = 1;
            } else if (len >= 2U && frame[1] ==
                       (uint8_t)(MODBUS_FC_WRITE_SINGLE_REG | MODBUS_EXCEPTION_FLAG)) {
                /* 从站回了异常：功能码 0x86 + 异常码 + CRC */
                mm->total_exception++;
                LOG_ERROR(MB_MOD, MB_ERR_EXCEPTION,
                          "addr=%u 写命令异常响应，异常码 0x%02X",
                          addr, (len >= 3U) ? frame[2] : 0U);
                rc = MODBUS_OK;
            } else {
                rc = MODBUS_ERR_FUNC;
            }

            if (echo_ok != 0) {
                rc = MODBUS_OK;
                LOG_DEBUG(MB_MOD, GW_OK, "addr=%u 写命令回显校验通过", addr);
            }

            if (rc == MODBUS_OK) {
                mm->dev[slot].fail_count = 0U;
                (void)device_manager_mark_ok(addr);
            } else if (rc != MODBUS_ERR_EXCEPTION) {
                mm->total_crc_err++;
                LOG_WARN(MB_MOD, MB_ERR_BAD_FRAME,
                         "addr=%u 写命令回显不匹配（收到 %u 字节，期望 %u）",
                         addr, (unsigned)len, (unsigned)mm->req_len);
            }
        } else {
        rc = modbus_parse_read_response(frame, len, mm->cur_addr,
                                        mm->expect_reg_count, &parsed);
        if (rc == MODBUS_ERR_EXCEPTION) {
            /* 异常响应：功能码最高位置 1。★ 必须先判它，
             * 否则会把异常帧当数据解出一堆垃圾值。 */
            mm->total_exception++;
            LOG_ERROR(MB_MOD, MB_ERR_EXCEPTION, "addr=%u 异常响应，异常码 0x%02X",
                      addr, parsed.exception_code);
        } else if (rc != MODBUS_OK) {
            mm->total_crc_err++;
            LOG_WARN(MB_MOD, MB_ERR_BAD_FRAME, "addr=%u 响应解析失败 rc=%d", addr, rc);
        } else {
            uint8_t i;
            uint8_t n = (parsed.data_count < MB_MAX_REGS) ? parsed.data_count : MB_MAX_REGS;

            for (i = 0U; i < n; i++) {
                resp.regs[i] = parsed.data[i];
            }
            resp.reg_count = n;
            resp.valid     = 1U;

            mm->dev[slot].fail_count = 0U;
            (void)device_manager_mark_ok(addr);
        }
        }   /* end else: 读响应解析 */
        mm->dev[slot].next_due_ms = (uint32_t)(now_ms + mm->dev[slot].period_ms);

        if (resp.valid != 0U && mm->on_read != NULL) {
            mm->on_read(&resp, mm->on_read_ctx);
        }
        return;
    }

    /* ---- ★ 没有在途请求（或地址不匹配）→ 这是主动上报 ----
     * 立即走事件通道，不等下一个轮询周期。
     * 烟雾这种告警必须"上报即联动"，等 2 秒的轮询周期是不能接受的。 */
    if (mm->state == MB_STATE_WAIT_RESPONSE && mm->cur_addr != addr) {
        /* 别人的帧插进来了：当前请求继续等，不打断它的超时计时 */
        LOG_WARN(MB_MOD, GW_OK, "addr=%u 主动上报抢在 addr=%u 响应之前",
                 addr, mm->cur_addr);
    }

    /* 只有"读保持/输入寄存器"的响应才能按读响应解；
     * 0x06 的响应是原样回显，拿它当读响应解会解出垃圾。 */
    {
        uint8_t fc = (uint8_t)(frame[1] & (uint8_t)~MODBUS_EXCEPTION_FLAG);

        if (fc == (uint8_t)MODBUS_FC_READ_HOLDING_REGS ||
            fc == (uint8_t)MODBUS_FC_READ_INPUT_REGS) {
            modbus_parsed_t parsed;

            if (modbus_parse_read_response(frame, len, addr, 0U, &parsed) == MODBUS_OK) {
                uint8_t i;
                uint8_t n = (parsed.data_count < MB_MAX_REGS) ? parsed.data_count : MB_MAX_REGS;

                for (i = 0U; i < n; i++) {
                    resp.regs[i] = parsed.data[i];
                }
                resp.reg_count = n;
            }
        }
    }
    /* valid 保持 0：这不是轮询基准数据，只是"顺带收到"，
     * 由上层决定怎么用（main 用它触发规则，不当成遥测基准）。 */

    mm->total_unsolicited++;
    LOG_INFO(MB_MOD, GW_OK, "★ 主动上报 addr=%u (%u 字节)，立即联动",
             addr, (unsigned)len);

    mm->dev[slot].fail_count = 0U;

    if (mm->on_event != NULL) {
        mm->on_event(&resp, mm->on_event_ctx);
    }
}


/*==============================================================================
 * 收字节：喂分帧器 -> 循环切帧 -> 分发
 *
 * epoll 只告诉我们"串口可读了"，粘包/半包/垃圾全在这里解决，
 * 手段是 protocol/frame_parser.c，主站不自己写分帧逻辑。
 *==============================================================================*/
int modbus_master_on_recv(modbus_master_t *mm, const uint8_t *data, size_t len)
{
    uint64_t now_ms;
    int      frames = 0;

    if (mm == NULL || data == NULL || len == 0U) {
        return MB_ERR_PARAM;
    }
    now_ms = gw_now_ms();

    if (frame_parser_feed(&mm->fp, data, len) != FP_OK) {
        return MB_ERR_PARAM;
    }

    for (;;) {
        uint8_t frame[MODBUS_MAX_ADU_LENGTH];
        size_t  flen = 0U;
        int     rc   = frame_parser_next(&mm->fp, frame, sizeof(frame), &flen);

        if (rc == FP_ERR_NO_FRAME) {
            break;              /* 正常：还没凑够一帧 */
        }
        if (rc != FP_OK) {
            /* 缓冲太小 / 半帧：记下来继续尝试下一帧，不能在这里死循环 */
            mm->total_crc_err++;
            continue;
        }
        mb_handle_frame(mm, frame, flen, now_ms);
        frames++;
    }
    return frames;
}


/*==============================================================================
 * 写寄存器（0x06）
 *==============================================================================*/
int modbus_master_write_reg(modbus_master_t *mm, uint8_t addr,
                            uint16_t reg, uint16_t value, uint64_t now_ms)
{
    uint8_t buf[MODBUS_WRITE_SINGLE_REQ_LEN];
    size_t  len = 0U;
    int     slot;
    int     rc;

    if (mm == NULL) {
        return MB_ERR_PARAM;
    }
    /* ★ 半双工：有在途请求时绝不并发下发，让调用方下一个节拍再来 */
    if (mm->state != MB_STATE_IDLE) {
        LOG_DEBUG(MB_MOD, MB_ERR_BUSY, "总线忙(addr=%u 在途)，写 addr=%u 延后",
                  mm->cur_addr, addr);
        return MB_ERR_BUSY;
    }
    slot = slot_of(mm, addr);
    if (slot < 0) {
        return MB_ERR_PARAM;
    }

    rc = modbus_build_write_single_request(addr, reg, value, buf, sizeof(buf), &len);
    if (rc != MODBUS_OK) {
        return rc;
    }

    mm->state    = MB_STATE_SENDING;
    mm->cur_slot = (uint8_t)slot;
    mm->cur_addr = addr;
    mm->cur_retry = 0U;
    mm->req_len  = len;
    (void)memcpy(mm->req_frame, buf, len);
    mm->expect_reg_count = 0U;      /* 0x06 响应是原样回显，不校验寄存器个数 */

    rc = mb_send(mm, buf, len);
    if (rc != MB_OK) {
        mm->state = MB_STATE_IDLE;
        return rc;
    }

    mm->total_req++;
    mm->state       = MB_STATE_WAIT_RESPONSE;
    mm->deadline_ms = now_ms + mm->cfg.timeout_ms;

    LOG_INFO(MB_MOD, MB_OK, "-> addr=%u 写 0x%04X = %u", addr, reg, value);
    return MB_OK;
}


/*==============================================================================
 * ★ 周期推进
 *==============================================================================*/
int modbus_master_poll(modbus_master_t *mm, uint64_t now_ms)
{
    uint8_t  i;
    uint8_t  pick = 0xFFU;
    uint32_t pick_due = 0U;

    if (mm == NULL) {
        return 0;
    }

    /* ---- ① 超时检查 ---- */
    if (mm->state == MB_STATE_WAIT_RESPONSE && now_ms >= mm->deadline_ms) {
        mb_on_timeout(mm, now_ms);
    }

    /* ---- ③ 帧间空隙：清掉构不成完整帧的残留字节 ----
     * 不做这一步，线上干扰攒到 512 字节会把分帧缓冲塞满，
     * 之后真正的响应也进不来了。 */
    if (now_ms >= mm->last_gap_ms + mm->cfg.gap_ms) {
        uint32_t dropped = frame_parser_timeout(&mm->fp);

        mm->last_gap_ms = now_ms;
        if (dropped > 0U) {
            LOG_WARN(MB_MOD, GW_OK, "帧间空隙丢弃 %u 个垃圾字节", dropped);
        }
    }

    /* ---- ② 空闲时挑一个到期设备发请求 ---- */
    if (mm->state != MB_STATE_IDLE) {
        return 0;               /* 同一时刻只允许 1 条在途 */
    }

    for (i = 0U; i < mm->dev_count; i++) {
        uint32_t due;

        if (mm->dev[i].active == 0U) {
            continue;
        }
        due = mm->dev[i].next_due_ms;
        if (now_ms < (uint64_t)due) {
            continue;
        }
        /* 多个设备同时到期时取最早该轮的（due 最小），避免慢周期设备被饿死 */
        if (pick == 0xFFU || due < pick_due) {
            pick     = i;
            pick_due = due;
        }
    }

    if (pick == 0xFFU) {
        return 0;
    }

    if (mb_issue_read(mm, pick, now_ms) != MB_OK) {
        /* 发不出去：把这个设备推到下一轮，别在死循环里重试 */
        mm->dev[pick].next_due_ms = (uint32_t)(now_ms + mm->dev[pick].period_ms);
        mm->state = MB_STATE_IDLE;
        return 0;
    }
    return 1;
}
