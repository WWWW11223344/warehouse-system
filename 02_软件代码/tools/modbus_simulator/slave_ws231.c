/*==============================================================================
 * slave_ws231.c
 *
 * 所属：tools/modbus_simulator/ · PC 侧工具
 * 作用：WS231 从站模拟实现（默认地址 2）
 *
 * 【必须支持主动上报】
 *   WS231 会在主站没问它的时候自己往总线上发数据。网关如果只按
 *   "问一句答一句"来写，遇到主动上报就会把它当成上次请求的响应，
 *   从而错位、丢数据。这个模拟器就是用来专门测那条分支的。
 *
 * 【必须支持"改地址真生效"】
 *   写 0x0010 之后，从站的地址真的变了，但【响应帧仍然用旧地址回】。
 *   网关若在改址之后继续用旧地址问，就会读不到 —— 这个坑在这里能测出来。
 *==============================================================================*/

#include <stdio.h>
#include "slave_ws231.h"
#include "modbus.h"
#include "modbus_codec.h"


/*==============================================================================
 * 内部辅助：组异常响应（5 字节）
 *==============================================================================*/
static int build_exception(uint8_t addr, uint8_t fc, uint8_t exc,
                           uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (out_cap < 5U) {
        return -1;
    }
    out[0] = addr;
    out[1] = (uint8_t)(fc | MODBUS_EXCEPTION_FLAG);
    out[2] = exc;
    (void)sim_finish_frame(out, 3U);
    *out_len = 5U;
    return 0;
}


/*==============================================================================
 * 内部辅助：读一个寄存器（两段窗口）
 *
 * 返回 0 = 成功，-1 = 地址不存在
 *==============================================================================*/
static int ws231_read_reg(const slave_ws231_t *s, uint16_t reg, uint16_t *val)
{
    switch (reg) {
    case SIM_WS231_FAULT:      *val = s->fault_flag;               return 0;
    /* ★ 有符号转无符号写进寄存器，主站按 int16 解析才拿得到负温度 */
    case SIM_WS231_TEMP:       *val = (uint16_t)s->temp_x10;       return 0;
    case SIM_WS231_HUMIDITY:   *val = s->humidity;                 return 0;
    case SIM_WS231_WATER:      *val = s->water;                    return 0;
    case SIM_WS231_DOOR:       *val = s->door;                     return 0;
    case SIM_WS231_SMOKE:      *val = s->smoke;                    return 0;
    case SIM_WS231_DEV_ADDR:   *val = s->addr;                     return 0;
    case SIM_WS231_BAUDRATE:   *val = (uint16_t)s->baud_code;      return 0;
    case SIM_WS231_VERSION:    *val = s->version;                  return 0;
    default:                   return -1;
    }
}


/*==============================================================================
 * 内部辅助：写一个寄存器
 *
 * 返回 0 = 成功，-1 = 地址非法或值非法（→ 异常 0x02）
 *==============================================================================*/
static int ws231_write_reg(slave_ws231_t *s, uint16_t reg, uint16_t val)
{
    switch (reg) {
    case SIM_WS231_DEV_ADDR:
        /* ★ 真的改掉自己的地址 —— 这样网关"改完还用旧地址问"的 bug 才测得出。
         *   合法范围按 Modbus 规范：1~247（0 是广播，248~255 保留）。 */
        if (val == 0U || val > 247U) {
            return -1;
        }
        if ((uint8_t)val != s->addr) {
            s->addr = (uint8_t)val;
            s->addr_changed++;
        }
        return 0;

    case SIM_WS231_BAUDRATE:
        if (val > 4U) {
            return -1;
        }
        s->baud_code = val;
        return 0;

    default:
        /* 传感器数据寄存器和版本号都是只读的 */
        return -1;
    }
}


/*==============================================================================
 * 主动上报帧：地址 + 0x03 + 0x0C + 12 字节数据 + CRC = 17 字节
 *
 * 和 0x03 读 0x0000~0x0005 的响应【逐字节相同】——
 * 这正是接收端必须靠"有没有在途请求"来区分的根本原因。
 *==============================================================================*/
size_t slave_ws231_build_report(const slave_ws231_t *s, uint8_t *out, size_t out_cap)
{
    if (s == NULL || out == NULL || out_cap < 17U) {
        return 0U;
    }

    out[0] = s->addr;
    out[1] = MODBUS_FC_READ_HOLDING_REGS;
    out[2] = 0x0CU;                                 /* 6 个寄存器 = 12 字节 */

    for (uint16_t i = 0U; i < SIM_WS231_DATA_COUNT; i++) {
        uint16_t v = 0U;
        if (ws231_read_reg(s, (uint16_t)(SIM_WS231_FAULT + i), &v) != 0) {
            return 0U;
        }
        sim_put_u16_be(&out[3U + (size_t)i * 2U], v);
    }

    return sim_finish_frame(out, 15U);              /* 15 + 2 = 17 */
}


/*==============================================================================
 * 周期调用：漂移 + 主动上报
 *==============================================================================*/
size_t slave_ws231_tick(slave_ws231_t *s, uint32_t elapsed_ms, uint32_t report_ms,
                        int request_in_flight, int drift,
                        uint8_t *out, size_t out_cap)
{
    if (s == NULL) {
        return 0U;
    }

    /* ---- 数据漂移（幅度比 STM32 小，且只在正温区摆动）---- */
    if (drift != 0) {
        s->drift_ms += elapsed_ms;
        uint32_t step = s->drift_ms / 200U;          /* 每 200ms 一步，慢一点更真实 */
        uint32_t period_t = 300U;                    /* 温度：150~320 → 15.0~32.0°C */
        uint32_t pos_t = step % period_t;
        s->temp_x10   = (int16_t)(150 + ((pos_t <= 150U) ? pos_t : (period_t - pos_t)));
        uint32_t period_h = 80U;                     /* 湿度：40~70 */
        uint32_t pos_h = step % period_h;
        s->humidity   = (uint16_t)(40U + ((pos_h <= 40U) ? pos_h : (period_h - pos_h)));
        /* 门磁每 ~20 秒翻一次，用来验证"状态变化能上报出去" */
        s->door       = (uint16_t)((step / 50U) % 2U);
    }

    /* ---- 主动上报：到点 + 没有在途请求才发 ---- */
    if (report_ms == 0U) {
        return 0U;
    }
    s->tick_ms += elapsed_ms;
    if (s->tick_ms < report_ms) {
        return 0U;
    }
    s->tick_ms = 0U;

    if (request_in_flight != 0) {
        /* 有请求在途：这一次不发，避免和响应撞在一起（下一轮再发） */
        return 0U;
    }

    size_t len = slave_ws231_build_report(s, out, out_cap);
    if (len > 0U) {
        s->reports_sent++;
    }
    return len;
}


/*==============================================================================
 * 处理一帧请求
 *==============================================================================*/
sim_action_t slave_ws231_handle(slave_ws231_t *s, const uint8_t *rx, size_t rx_len,
                                uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (s == NULL || rx == NULL || out == NULL || out_len == NULL) {
        return SIM_SILENT;
    }
    *out_len = 0U;

    if (rx_len < 4U) {
        return SIM_SILENT;
    }
    if (modbus_check_crc(rx, rx_len) == 0) {
        s->dropped_crc++;
        return SIM_SILENT;
    }
    if (rx[0] != s->addr) {
        s->dropped_addr++;
        return SIM_SILENT;
    }
    s->frames_in++;

    uint8_t addr = rx[0];
    uint8_t fc   = rx[1];

    switch (fc) {

    /* ---- 读寄存器 ---- */
    case MODBUS_FC_READ_HOLDING_REGS:
    case MODBUS_FC_READ_INPUT_REGS: {
        if (rx_len != 8U) {
            (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_VALUE, out, out_cap, out_len);
            s->frames_answered++;
            return SIM_RESPOND;
        }
        uint16_t start = sim_get_u16_be(&rx[2]);
        uint16_t count = sim_get_u16_be(&rx[4]);

        if (count == 0U || count > MODBUS_MAX_READ_REGS) {
            (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_VALUE, out, out_cap, out_len);
            s->frames_answered++;
            return SIM_RESPOND;
        }
        size_t need = 5U + (size_t)count * 2U;
        if (out_cap < need) {
            (void)build_exception(addr, fc, MODBUS_EXC_SLAVE_FAILURE, out, out_cap, out_len);
            s->frames_answered++;
            return SIM_RESPOND;
        }

        out[0] = addr;
        out[1] = fc;
        out[2] = (uint8_t)(count * 2U);
        for (uint16_t i = 0U; i < count; i++) {
            uint16_t v = 0U;
            if (ws231_read_reg(s, (uint16_t)(start + i), &v) != 0) {
                /* 只要跨出两段窗口就整帧拒绝 */
                (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_ADDR, out, out_cap, out_len);
                s->frames_answered++;
                return SIM_RESPOND;
            }
            sim_put_u16_be(&out[3U + (size_t)i * 2U], v);
        }
        (void)sim_finish_frame(out, 3U + (size_t)count * 2U);
        *out_len = need;
        s->frames_answered++;
        return SIM_RESPOND;
    }

    /* ---- 写单个寄存器 ---- */
    case MODBUS_FC_WRITE_SINGLE_REG: {
        if (rx_len != 8U) {
            (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_VALUE, out, out_cap, out_len);
            s->frames_answered++;
            return SIM_RESPOND;
        }
        uint16_t reg = sim_get_u16_be(&rx[2]);
        uint16_t val = sim_get_u16_be(&rx[4]);
        if (out_cap < 8U) {
            (void)build_exception(addr, fc, MODBUS_EXC_SLAVE_FAILURE, out, out_cap, out_len);
            s->frames_answered++;
            return SIM_RESPOND;
        }
        if (ws231_write_reg(s, reg, val) != 0) {
            (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_ADDR, out, out_cap, out_len);
            s->frames_answered++;
            return SIM_RESPOND;
        }
        /* ★ 响应帧用的是【请求里的旧地址】—— 手册的改址帧
         *   01 06 00 10 00 02 09 CE 就是原样回显。
         *   地址已经改掉了，但这一帧的响应还挂在旧地址上。 */
        for (size_t i = 0U; i < 6U; i++) {
            out[i] = rx[i];
        }
        (void)sim_finish_frame(out, 6U);
        *out_len = 8U;
        s->frames_answered++;
        return SIM_RESPOND;
    }

    /* ---- 写多个寄存器（手册没写，但主站可能会用）---- */
    case MODBUS_FC_WRITE_MULTIPLE_REGS: {
        if (rx_len < 9U) {
            (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_VALUE, out, out_cap, out_len);
            s->frames_answered++;
            return SIM_RESPOND;
        }
        uint16_t start = sim_get_u16_be(&rx[2]);
        uint16_t count = sim_get_u16_be(&rx[4]);
        uint8_t  nbyte = rx[6];

        if (count == 0U || count > MODBUS_MAX_READ_REGS || nbyte != (uint8_t)(count * 2U) ||
            rx_len != (size_t)(9U + (size_t)count * 2U)) {
            (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_VALUE, out, out_cap, out_len);
            s->frames_answered++;
            return SIM_RESPOND;
        }
        if (out_cap < 8U) {
            (void)build_exception(addr, fc, MODBUS_EXC_SLAVE_FAILURE, out, out_cap, out_len);
            s->frames_answered++;
            return SIM_RESPOND;
        }
        for (uint16_t i = 0U; i < count; i++) {
            uint16_t v = sim_get_u16_be(&rx[7U + (size_t)i * 2U]);
            if (ws231_write_reg(s, (uint16_t)(start + i), v) != 0) {
                (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_ADDR, out, out_cap, out_len);
                s->frames_answered++;
                return SIM_RESPOND;
            }
        }
        out[0] = addr;
        out[1] = fc;
        sim_put_u16_be(&out[2], start);
        sim_put_u16_be(&out[4], count);
        (void)sim_finish_frame(out, 6U);
        *out_len = 8U;
        s->frames_answered++;
        return SIM_RESPOND;
    }

    default:
        if (build_exception(addr, fc, MODBUS_EXC_ILLEGAL_FUNCTION, out, out_cap, out_len) == 0) {
            s->frames_answered++;
            return SIM_RESPOND;
        }
        return SIM_SILENT;
    }
}


/*==============================================================================
 * 初始化
 *==============================================================================*/
void slave_ws231_init(slave_ws231_t *s, uint8_t addr, uint32_t baud_code)
{
    if (s == NULL) {
        return;
    }
    s->addr          = addr;
    s->fault_flag    = 0U;
    s->temp_x10      = 241;      /* 24.1°C */
    s->humidity      = 48U;
    s->water         = 0U;
    s->door          = 1U;       /* 手册示例里门磁是 1 */
    s->smoke         = 0U;
    s->version       = 0x0100U;  /* v1.0 */
    s->baud_code     = (baud_code <= 4U) ? baud_code : 0U;

    s->tick_ms       = 0U;
    s->drift_ms      = 0U;
    s->reports_sent  = 0U;
    s->addr_changed  = 0U;
    s->frames_in     = 0U;
    s->frames_answered = 0U;
    s->dropped_addr  = 0U;
    s->dropped_crc   = 0U;
}


/*==============================================================================
 * 打印当前值
 *==============================================================================*/
void slave_ws231_print_values(const slave_ws231_t *s)
{
    if (s == NULL) {
        return;
    }
    int16_t t = s->temp_x10;
    printf("  [节点%d] 温度 %d.%d°C  湿度 %u%%  门磁 %u  水浸 %u  烟雾 %u  故障 %u  上报 %u 次\n",
           (int)s->addr,
           (int)(t / 10), (int)(t % 10 < 0 ? -(t % 10) : (t % 10)),
           (unsigned)s->humidity,
           (unsigned)s->door,
           (unsigned)s->water,
           (unsigned)s->smoke,
           (unsigned)s->fault_flag,
           (unsigned)s->reports_sent);
}
