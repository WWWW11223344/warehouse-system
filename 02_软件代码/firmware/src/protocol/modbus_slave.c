/*==============================================================================
 * modbus_slave.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : Modbus RTU 从站实现（地址 1）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/protocol/
 * 作用：Modbus RTU 从站实现（地址 1）
 *
 * 【处理流程】
 *   ① 长度检查
 *   ② CRC 校验（不过就静默丢）
 *   ③ 地址检查（不是给我的就静默丢）
 *   ④ 功能码分派
 *   ⑤ 访问 reg_map
 *   ⑥ 组响应帧
 *==============================================================================*/

#include "modbus_slave.h"
#include "reg_map.h"
#include "modbus_codec.h"
#include "modbus.h"
#include "ota_client.h"


/*==============================================================================
 * 统计
 *==============================================================================*/
static modbus_slave_stats_t s_stats;


/*==============================================================================
 * 内部辅助：构造异常响应
 *
 * 格式：地址(1) + (功能码|0x80)(1) + 异常码(1) + CRC(2) = 5 字节
 *==============================================================================*/
static void build_exception(uint8_t addr, uint8_t fc, uint8_t exc_code,
                            uint8_t *out, size_t *out_len)
{
    out[0] = addr;
    out[1] = (uint8_t)(fc | MODBUS_EXCEPTION_FLAG);   /* ★ 功能码最高位置 1 */
    out[2] = exc_code;
    (void)modbus_append_crc(out, 3U);                 /* 追加 CRC → 变成 5 字节 */
    *out_len = 5U;
    s_stats.exceptions_sent++;
}


/*==============================================================================
 * 功能码 0x03 / 0x04：读保持寄存器 / 读输入寄存器
 *==============================================================================*/
static slave_action_t handle_read_regs(const uint8_t *rx, uint8_t *out,
    size_t out_cap, size_t *out_len)
{
    uint8_t  addr  = rx[0];
    uint8_t  fc    = rx[1];
    uint16_t start = (uint16_t)(((uint16_t)rx[2] << 8) | rx[3]);   /* 大端 */
    uint16_t count = (uint16_t)(((uint16_t)rx[4] << 8) | rx[5]);

    /* ---- 数量合法性 ---- */
    if (count == 0U || count > MODBUS_MAX_READ_REGS)
    {
        build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_VALUE, out, out_len);
        return RESPOND;
    }

    /* ---- 输出缓冲够不够 ----
     * 响应长度 = 地址1 + 功能码1 + 字节数1 + 数据(2*count) + CRC2 = 5 + 2*count
     * ★ 必须提前判断：宁可返回异常，也不能溢出调用方的缓冲 */
    size_t need = 5U + (size_t)count * 2U;
    if (out_cap < need)
    {
        build_exception(addr, fc, MODBUS_EXC_SLAVE_FAILURE, out, out_len);
        return RESPOND;
    }

    /* ---- 起始地址 + 数量 是否都在合法范围内 ----
     * ★ 只要有一个寄存器不存在，就整帧拒绝（异常码 0x02），
     *   不做"部分成功"—— Modbus 规范不允许部分响应。 */
    if (start >= REG_MAP_COUNT ||
        (uint32_t)start + (uint32_t)count > REG_MAP_COUNT)
        {
        build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_ADDR,
            out, out_len);
        return RESPOND;
    }

    /* ---- 组响应帧头 ---- */
    out[0] = addr;
    out[1] = fc;
    out[2] = (uint8_t)(count * 2U);       /* 字节数 */

    /* ---- 逐寄存器取值（大端写入）---- */
    for (uint16_t i = 0U; i < count; i++)
    {
        uint16_t val = 0U;
        if (reg_map_read((uint16_t)(start + i), &val) != 0)
        {
            /* 理论上不会走到（上面已检查过范围），兜底 */
            build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_ADDR,
                out, out_len);
            return RESPOND;
        }
        uint16_t idx = (uint16_t)(3U + i * 2U);
        out[idx]      = (uint8_t)(val >> 8);      /* 高字节在前 */
        out[idx + 1U] = (uint8_t)(val & 0xFFU);
    }

    /* ---- 追加 CRC ---- */
    (void)modbus_append_crc(out, 3U + (size_t)count * 2U);
    *out_len = need;
    return RESPOND;
}


/*==============================================================================
 * 功能码 0x06：写单个保持寄存器
 *
 * 【重要】响应帧 = 原样回显请求帧（除了 CRC 要重算，但因为内容相同，
 *        重算出来的 CRC 也相同）。主站靠这个确认写入成功。
 *==============================================================================*/
static slave_action_t handle_write_single(const uint8_t *rx, uint8_t *out,
    size_t out_cap, size_t *out_len)
{
    uint8_t  addr = rx[0];
    uint8_t  fc   = rx[1];
    uint16_t reg  = (uint16_t)(((uint16_t)rx[2] << 8) | rx[3]);
    uint16_t val  = (uint16_t)(((uint16_t)rx[4] << 8) | rx[5]);

    /* ---- 缓冲检查（0x06 响应固定 8 字节）---- */
    if (out_cap < MODBUS_WRITE_SINGLE_REQ_LEN)
    {
        build_exception(addr, fc, MODBUS_EXC_SLAVE_FAILURE, out, out_len);
        return RESPOND;
    }

    /* ---- 写寄存器 ---- */
    int ret = reg_map_write(reg, val);
    if (ret == -1)
    {
        /* 地址越界 或 值非法 → 异常码 0x02 / 0x03
         * 这里统一按"地址非法"处理（reg_map 内部对值也做了校验） */
        build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_ADDR,
            out, out_len);
        return RESPOND;
    }
    if (ret == -2)
    {
        /* 只读寄存器 */
        build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_ADDR,
            out, out_len);
        return RESPOND;
    }

    /* ---- 原样回显 ---- */
    for (size_t i = 0U; i < 6U; i++)
    {
        out[i] = rx[i];
    }
    (void)modbus_append_crc(out, 6U);
    *out_len = MODBUS_WRITE_SINGLE_REQ_LEN;    /* 8 */
    return RESPOND;
}


/*==============================================================================
 * 功能码 0x10：写多个保持寄存器
 *
 * 请求格式：
 *   地址(1) + 0x10(1) + 起始(2) + 数量(2) + 字节数(1) + 数据(2N) + CRC(2)
 * 响应格式（只回显起始和数量）：
 *   地址(1) + 0x10(1) + 起始(2) + 数量(2) + CRC(2) = 8 字节
 *==============================================================================*/
static slave_action_t handle_write_multiple(const uint8_t *rx,
    size_t rx_len, uint8_t *out, size_t out_cap, size_t *out_len)
{
    uint8_t  addr  = rx[0];
    uint8_t  fc    = rx[1];
    uint16_t start = (uint16_t)(((uint16_t)rx[2] << 8) | rx[3]);
    uint16_t count = (uint16_t)(((uint16_t)rx[4] << 8) | rx[5]);
    uint8_t  nbyte = rx[6];                       /* 字节数 */

    /* ---- 数量与字节数的一致性 ---- */
    if (count == 0U || count > MODBUS_MAX_READ_REGS)
    {
        build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_VALUE, out, out_len);
        return RESPOND;
    }
    if (nbyte != (uint8_t)(count * 2U))
    {
        build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_VALUE, out, out_len);
        return RESPOND;
    }
    /* ---- 帧长度校验：7 + 2N + 2(CRC) ---- */
    if (rx_len != (size_t)(9U + (size_t)count * 2U))
    {
        build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_VALUE, out, out_len);
        return RESPOND;
    }
    /* ---- 范围校验 ---- */
    if (start >= REG_MAP_COUNT ||
        (uint32_t)start + (uint32_t)count > REG_MAP_COUNT)
    {
        build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_ADDR,
            out, out_len);
        return RESPOND;
    }
    /* ---- 响应缓冲（固定 8 字节）---- */
    if (out_cap < MODBUS_WRITE_SINGLE_REQ_LEN)
    {
        build_exception(addr, fc, MODBUS_EXC_SLAVE_FAILURE, out, out_len);
        return RESPOND;
    }

    /* ---- 逐个写入 ----
     * ★ 任一失败就整帧拒绝。但这时候前面几个可能已经写进去了 ——
     *   这是 Modbus 的固有局限（没有事务回滚）。
     *   实践中的做法：把同类寄存器连续放，且写入前先全量校验一次。 */
    for (uint16_t i = 0U; i < count; i++)
    {
        uint16_t idx = (uint16_t)(7U + i * 2U);
        uint16_t val   = (uint16_t)(((uint16_t)rx[idx] << 8) | rx[idx + 1U]);
        if (reg_map_write((uint16_t)(start + i), val) != 0)
        {
            build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_ADDR,
                out, out_len);
            return RESPOND;
        }
    }

    /* ---- 响应：回显起始地址和数量 ---- */
    out[0] = addr;
    out[1] = fc;
    out[2] = (uint8_t)(start >> 8);
    out[3] = (uint8_t)(start & 0xFFU);
    out[4] = (uint8_t)(count >> 8);
    out[5] = (uint8_t)(count & 0xFFU);
    (void)modbus_append_crc(out, 6U);
    *out_len = 8U;
    return RESPOND;
}


/*==============================================================================
 * 主入口：处理一帧请求
 *==============================================================================*/
/*==============================================================================
 * 私有功能码 0x41~0x44：OTA（固件在线升级）
 *
 * 帧格式（多字节字段一律【大端】，Modbus 惯例）
 *
 *   0x41 BEGIN  请求: addr 41 total(4) crc32(4) ver(4) crc16      = 16 字节
 *               响应: addr 41 status(1) written(4) crc16           =  9 字节
 *
 *   0x42 DATA   请求: addr 42 offset(4) len(1) data(len) crc16     = 9+len
 *               响应: addr 42 status(1) next_offset(4) crc16       =  9 字节
 *
 *   0x43 END    请求: addr 43 crc16                                =  4 字节
 *               响应: addr 43 status(1) actual_crc32(4) crc16      =  9 字节
 *
 *   0x44 QUERY  请求: addr 44 crc16                                =  4 字节
 *               响应: addr 44 state(1) total(4) written(4) crc16    = 13 字节
 *
 * ★ 0x41 和 0x43 的响应很慢（擦 Flash / 存参数），
 *   网关必须对这两帧用长超时（建议 5 秒），不能用普通 Modbus 的 500ms。
 *==============================================================================*/

#define OTA_BEGIN_REQ_LEN    16U
#define OTA_DATA_HEAD_LEN     7U   /* addr1 + fc1 + offset4 + len1 */
#define OTA_END_REQ_LEN       4U
#define OTA_QUERY_REQ_LEN     4U
#define OTA_SIMPLE_RESP_LEN   9U
#define OTA_QUERY_RESP_LEN   13U


/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名）
 *============================================================================*/
#define OTA_BE32_SHIFT_B3            24U       /* 32 位数最高字节的右移位数 */
#define OTA_BE32_SHIFT_B2            16U       /* 32 位数第 2 字节的右移位数 */
#define OTA_BE32_SHIFT_B1            8U        /* 32 位数第 3 字节的右移位数 */
#define OTA_REQ_OFF_VERSION          10U       /* OTA 开始帧里 version 字段的偏移 */
#define OTA_QUERY_BODY_LEN           11U       /* OTA 查询响应里除 CRC 外的字节数 */

/* 大端读/写 32 位 */
static uint32_t ota_be32_get(const uint8_t *p)
{
    return ((uint32_t)p[0] << OTA_BE32_SHIFT_B3)
            | ((uint32_t)p[1] << OTA_BE32_SHIFT_B2)
            | ((uint32_t)p[2] << OTA_BE32_SHIFT_B1)
            | ((uint32_t)p[3]);
}

/*----------------------------------------------------------------------------
 * 函数名 : ota_be32_put
 * 功能   : 把 32 位整数按大端写入目标缓冲
 * 参数   : p 目标缓冲首地址；v 待写入的值
 * 返回   : 无
 * 说明   : Modbus 与 OTA 帧都是大端；这里不判 p 是否为空，由调用方保证
 *----------------------------------------------------------------------------*/
static void ota_be32_put(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> OTA_BE32_SHIFT_B3);
    p[1] = (uint8_t)(v >> OTA_BE32_SHIFT_B2);
    p[2] = (uint8_t)(v >> OTA_BE32_SHIFT_B1);
    p[3] = (uint8_t)(v);
}


static slave_action_t handle_ota(const uint8_t *rx, size_t rx_len,
                                 uint8_t *out, size_t out_cap, size_t *out_len)
{
    uint32_t v1;
    uint32_t v2;
    uint32_t next = 0U;
    uint8_t  len;
    int      rc;

    if ((out_cap < OTA_QUERY_RESP_LEN) || (rx_len < 4U))
    {
        build_exception(rx[0], rx[1], MODBUS_EXC_SLAVE_FAILURE, out, out_len);
        return RESPOND;
    }

    out[0] = rx[0];
    out[1] = rx[1];

    switch (rx[1])
    {
    /*------------------------------------------------------------- 0x41 开始 */
    case OTA_FC_BEGIN:
        if (rx_len != OTA_BEGIN_REQ_LEN)
        {
            build_exception(rx[0], rx[1], MODBUS_EXC_ILLEGAL_DATA_VALUE,
                out, out_len);
            return RESPOND;
        }
        v1 = ota_be32_get(rx + 2);      /* total_len */
        v2 = ota_be32_get(rx + 6);      /* expect_crc32 */
        rc = ota_client_begin(v1, v2, ota_be32_get(rx + OTA_REQ_OFF_VERSION));

        out[2] = (uint8_t)rc;
        ota_be32_put(out + 3, 0U);      /* written = 0 */
        (void)modbus_append_crc(out, 7U);
        *out_len = OTA_SIMPLE_RESP_LEN;
        return RESPOND;

    /*------------------------------------------------------------- 0x42 数据 */
    case OTA_FC_DATA:
        {
            if (rx_len < OTA_DATA_HEAD_LEN + 3U)   /* 头 + 至少1字节数据 + CRC */
            {
                build_exception(rx[0], rx[1], MODBUS_EXC_ILLEGAL_DATA_VALUE,
                                out, out_len);
                return RESPOND;
            }
            v1  = ota_be32_get(rx + 2);  /* offset */
            len = rx[6];                 /* 本片长度 */

            /* 帧长必须严格等于 7 + len + 2，否则说明字节数字段被破坏 */
            if (rx_len != (size_t)(OTA_DATA_HEAD_LEN + (size_t)len + 2U))
            {
                build_exception(rx[0], rx[1], MODBUS_EXC_ILLEGAL_DATA_VALUE,
                                out, out_len);
                return RESPOND;
            }

            rc = ota_client_data(v1, rx + 7, len, &next);

            out[2] = (uint8_t)rc;
            ota_be32_put(out + 3, next);
            (void)modbus_append_crc(out, 7U);
            *out_len = OTA_SIMPLE_RESP_LEN;
            return RESPOND;
        }

    /*------------------------------------------------------------- 0x43 结束 */
    case OTA_FC_END:
        if (rx_len != OTA_END_REQ_LEN)
        {
            build_exception(rx[0], rx[1], MODBUS_EXC_ILLEGAL_DATA_VALUE,
                out, out_len);
            return RESPOND;
        }
        v1 = 0U;
        rc = ota_client_end(&v1);

        out[2] = (uint8_t)rc;
        ota_be32_put(out + 3, v1);      /* 实测 CRC32 */
        (void)modbus_append_crc(out, 7U);
        *out_len = OTA_SIMPLE_RESP_LEN;
        return RESPOND;

    /*------------------------------------------------------------- 0x44 查询 */
    case OTA_FC_QUERY:
        if (rx_len != OTA_QUERY_REQ_LEN)
        {
            build_exception(rx[0], rx[1], MODBUS_EXC_ILLEGAL_DATA_VALUE,
                out, out_len);
            return RESPOND;
        }
        {
            uint8_t  st = 0U;
            uint32_t total = 0U;
            uint32_t written = 0U;

            ota_client_get(&st, &total, &written);

            out[2] = st;
            ota_be32_put(out + 3, total);
            ota_be32_put(out + 7, written);
            (void)modbus_append_crc(out, OTA_QUERY_BODY_LEN);
            *out_len = OTA_QUERY_RESP_LEN;
            return RESPOND;
        }

    default:
        break;
    }

    build_exception(rx[0], rx[1], MODBUS_EXC_ILLEGAL_FUNCTION,
        out, out_len);
    return RESPOND;
}


slave_action_t modbus_slave_handle(const uint8_t *rx, size_t rx_len,
                                   uint8_t *out, size_t out_cap,
                                   size_t *out_len)
{
    /* ---- 入参检查 ---- */
    if (rx == NULL || out == NULL || out_len == NULL)
    {
        return SILENT;
    }
    *out_len = 0U;

    /* ---- ① 最短帧检查（地址1 + 功能码1 + CRC2 = 4）---- */
    if (rx_len < 4U)
    {
        return SILENT;
    }

    /* ---- ② CRC 校验 ----
     * ★ 不过就【静默丢弃】。
     *   为什么不回异常：CRC 错说明帧可能被干扰破坏，
     *   这时候帧里的地址和功能码都不可信 —— 回什么都可能是错的。
     *   规范也要求这种情况保持静默。 */
    if (!modbus_check_crc(rx, rx_len))
    {
        s_stats.dropped_crc++;
        return SILENT;
    }

    /* ---- ③ 地址检查 ----
     * ★ 不是给我的就静默丢弃。
     *   总线上还有 WS231（地址 2），主站问它时我必须闭嘴，
     *   否则会和 WS231 的响应撞车。 */
    if (rx[0] != MODBUS_SLAVE_ADDR)
    {
        s_stats.dropped_addr++;
        return SILENT;
    }

    /* 到这里说明帧是合法的（CRC 对 + 地址对） */
    s_stats.frames_in++;

    /* ---- ④ 功能码分派 ---- */
    switch (rx[1])
    {

    case MODBUS_FC_READ_HOLDING_REGS:      /* 0x03 */
    case MODBUS_FC_READ_INPUT_REGS:        /* 0x04 */
        /* 请求帧固定 8 字节 */
        if (rx_len != MODBUS_READ_REQ_LEN)
        {
            build_exception(rx[0], rx[1], MODBUS_EXC_ILLEGAL_DATA_VALUE,
                out, out_len);
            s_stats.frames_answered++;
            return RESPOND;
        }
        s_stats.frames_answered++;
        return handle_read_regs(rx, out, out_cap, out_len);

    case MODBUS_FC_WRITE_SINGLE_REG:       /* 0x06 */
        if (rx_len != MODBUS_WRITE_SINGLE_REQ_LEN)
        {
            build_exception(rx[0], rx[1], MODBUS_EXC_ILLEGAL_DATA_VALUE,
                out, out_len);
            s_stats.frames_answered++;
            return RESPOND;
        }
        s_stats.frames_answered++;
        return handle_write_single(rx, out, out_cap, out_len);

    case MODBUS_FC_WRITE_MULTIPLE_REGS:    /* 0x10 */
        s_stats.frames_answered++;
        return handle_write_multiple(rx, rx_len, out, out_cap, out_len);

    /* ---- 私有功能码：OTA 固件在线升级（0x41~0x44） ----
     * ★ 这 4 个功能码的响应可能很慢（0x41 擦 Flash 约 2.4s，0x43 存参数约 0.7s），
     *   网关必须对它们用长超时。 */
    case OTA_FC_BEGIN:                     /* 0x41 开始 */
    case OTA_FC_DATA:                      /* 0x42 数据 */
    case OTA_FC_END:                       /* 0x43 结束 */
    case OTA_FC_QUERY:                     /* 0x44 查询 */
        s_stats.frames_answered++;
        return handle_ota(rx, rx_len, out, out_cap, out_len);

    default:
        /* ---- 不支持的功能码 ----
         * 这个要【回异常】（异常码 0x01），因为帧本身是完整的，
         * 只是功能不支持 —— 主站需要知道原因。 */
        build_exception(rx[0], rx[1], MODBUS_EXC_ILLEGAL_FUNCTION,
            out, out_len);
        s_stats.frames_answered++;
        return RESPOND;
    }
}


/*==============================================================================
 * 统计接口
 *==============================================================================*/
void modbus_slave_get_stats(modbus_slave_stats_t *st)
{
    if (st == NULL)
    {
        return;
    }
    *st = s_stats;
}

void modbus_slave_reset_stats(void)
{
    s_stats.frames_in        = 0U;
    s_stats.frames_answered  = 0U;
    s_stats.dropped_addr     = 0U;
    s_stats.dropped_crc      = 0U;
    s_stats.exceptions_sent  = 0U;
}
