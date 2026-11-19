/*==============================================================================
 * slave_stm32.c
 *
 * 所属：tools/modbus_simulator/ · PC 侧工具
 * 作用：STM32 从站模拟实现（地址 1）
 *
 * 【为什么数据要"缓慢漂移"】
 *   如果温湿度是一个固定值，网关只读到一次之后就再也不更新，看板照样"正常"，
 *   这种 bug 只有让数值一直在变才暴露得出来。
 *   所以默认开启漂移：温度在 200~350（20.0~35.0°C）之间来回摆。
 *==============================================================================*/

#include <stdio.h>
#include "slave_stm32.h"
#include "modbus.h"
#include "modbus_codec.h"


/*==============================================================================
 * 内部辅助：组异常响应（5 字节）
 *
 * 返回 0 = 已写入，-1 = 调用方缓冲装不下（那就干脆静默，绝不越界写）
 *==============================================================================*/
static int build_exception(uint8_t addr, uint8_t fc, uint8_t exc,
                           uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (out_cap < 5U) {
        return -1;
    }
    out[0] = addr;
    out[1] = (uint8_t)(fc | MODBUS_EXCEPTION_FLAG);   /* ★ 功能码最高位置 1 */
    out[2] = exc;
    (void)sim_finish_frame(out, 3U);
    *out_len = 5U;
    return 0;
}


/*==============================================================================
 * 内部辅助：写一个寄存器
 *
 * 返回：0 = 成功，-1 = 地址非法（→ 异常 0x02），-2 = 只读（→ 异常 0x02）
 *
 * ★ 和真固件 reg_map_write() 的语义保持一致：
 *   命令寄存器【只置标志】，不直接改外设状态（FAN_STATE 由 tick 之外的地方同步）。
 *==============================================================================*/
static int stm32_write_reg(slave_stm32_t *s, uint16_t reg, uint16_t val)
{
    if (reg >= SIM_STM32_REG_COUNT) {
        return -1;
    }
    if (reg < SIM_STM32_READONLY_END) {
        return -2;                      /* 状态 / 采集值只读 */
    }

    switch (reg) {
    case SIM_STM32_FAN_CMD:
        /* 真固件里非法值返回 -1，被 modbus_slave 翻译成异常码 0x02。
         * 模拟器必须照抄这个行为，否则网关针对 0x02 的重试逻辑测不到。 */
        if (val > 1U) {
            return -1;
        }
        s->fan_cmd_value    = (uint8_t)val;
        s->fan_cmd_latched  = 1U;
        s->regs[reg]        = val;
        /* 模拟真设备"app 层立刻执行"的结果：命令与状态同步。
         * 真设备是下一个控制周期才同步，这里简化成立即同步。 */
        s->regs[SIM_STM32_FAN_STATE] = val;
        if (val != 0U) {
            s->regs[SIM_STM32_STATUS] |= SIM_STATUS_FAN_ON;
        } else {
            s->regs[SIM_STM32_STATUS] &= (uint16_t)(~SIM_STATUS_FAN_ON);
        }
        break;

    case SIM_STM32_BUZZER_CMD:
        if (val > 1U) {
            return -1;
        }
        s->buzzer_cmd_value   = (uint8_t)val;
        s->buzzer_cmd_latched = 1U;
        s->regs[reg]          = val;
        break;

    case SIM_STM32_ALARM_RESET:
        if (val != 0U) {
            s->alarm_reset_latched = 1U;
        }
        s->regs[reg] = 0U;              /* 自复位语义：读回来永远是 0 */
        break;

    case SIM_STM32_SEQ:
        s->regs[reg] = val;
        break;

    default:
        s->regs[reg] = val;
        break;
    }
    return 0;
}


/*==============================================================================
 * 内部辅助：读多个寄存器 → 组成响应帧
 *==============================================================================*/
static sim_action_t handle_read(slave_stm32_t *s, const uint8_t *rx, size_t rx_len,
                                uint8_t *out, size_t out_cap, size_t *out_len)
{
    uint8_t  addr  = rx[0];
    uint8_t  fc    = rx[1];
    uint16_t start = sim_get_u16_be(&rx[2]);
    uint16_t count = sim_get_u16_be(&rx[4]);

    if (rx_len != 8U) {
        (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_VALUE, out, out_cap, out_len);
        return SIM_RESPOND;
    }
    if (count == 0U || count > MODBUS_MAX_READ_REGS) {
        (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_VALUE, out, out_cap, out_len);
        return SIM_RESPOND;
    }

    /* 响应长度 = 地址1 + 功能码1 + 字节数1 + 数据2N + CRC2 */
    size_t need = 5U + (size_t)count * 2U;
    if (out_cap < need) {
        (void)build_exception(addr, fc, MODBUS_EXC_SLAVE_FAILURE, out, out_cap, out_len);
        return SIM_RESPOND;
    }
    /* 越界整帧拒绝，不做"部分成功"（Modbus 不允许部分响应） */
    if (start >= SIM_STM32_REG_COUNT ||
        (uint32_t)start + (uint32_t)count > SIM_STM32_REG_COUNT) {
        (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_ADDR, out, out_cap, out_len);
        return SIM_RESPOND;
    }

    out[0] = addr;
    out[1] = fc;
    out[2] = (uint8_t)(count * 2U);
    for (uint16_t i = 0U; i < count; i++) {
        sim_put_u16_be(&out[3U + (size_t)i * 2U], s->regs[start + i]);
    }
    (void)sim_finish_frame(out, 3U + (size_t)count * 2U);
    *out_len = need;
    s->frames_answered++;
    return SIM_RESPOND;
}


/*==============================================================================
 * 内部辅助：写单个寄存器（0x06，响应 = 原样回显）
 *==============================================================================*/
static sim_action_t handle_write_single(slave_stm32_t *s, const uint8_t *rx, size_t rx_len,
                                       uint8_t *out, size_t out_cap, size_t *out_len)
{
    uint8_t  addr = rx[0];
    uint8_t  fc   = rx[1];
    uint16_t reg  = sim_get_u16_be(&rx[2]);
    uint16_t val  = sim_get_u16_be(&rx[4]);

    if (rx_len != 8U) {
        (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_VALUE, out, out_cap, out_len);
        return SIM_RESPOND;
    }
    if (out_cap < 8U) {
        (void)build_exception(addr, fc, MODBUS_EXC_SLAVE_FAILURE, out, out_cap, out_len);
        return SIM_RESPOND;
    }
    if (stm32_write_reg(s, reg, val) != 0) {
        (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_ADDR, out, out_cap, out_len);
        return SIM_RESPOND;
    }

    /* 0x06 的响应与请求完全相同（只重算 CRC，内容一样所以 CRC 也一样） */
    for (size_t i = 0U; i < 6U; i++) {
        out[i] = rx[i];
    }
    (void)sim_finish_frame(out, 6U);
    *out_len = 8U;
    s->frames_answered++;
    return SIM_RESPOND;
}


/*==============================================================================
 * 内部辅助：写多个寄存器（0x10，响应只回显起始地址和数量）
 *==============================================================================*/
static sim_action_t handle_write_many(slave_stm32_t *s, const uint8_t *rx, size_t rx_len,
                                     uint8_t *out, size_t out_cap, size_t *out_len)
{
    uint8_t  addr  = rx[0];
    uint8_t  fc    = rx[1];
    uint16_t start = sim_get_u16_be(&rx[2]);
    uint16_t count = sim_get_u16_be(&rx[4]);
    uint8_t  nbyte = rx[6];

    if (count == 0U || count > MODBUS_MAX_READ_REGS || nbyte != (uint8_t)(count * 2U)) {
        (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_VALUE, out, out_cap, out_len);
        return SIM_RESPOND;
    }
    if (rx_len != (size_t)(9U + (size_t)count * 2U)) {
        (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_VALUE, out, out_cap, out_len);
        return SIM_RESPOND;
    }
    if (start >= SIM_STM32_REG_COUNT ||
        (uint32_t)start + (uint32_t)count > SIM_STM32_REG_COUNT) {
        (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_ADDR, out, out_cap, out_len);
        return SIM_RESPOND;
    }
    if (out_cap < 8U) {
        (void)build_exception(addr, fc, MODBUS_EXC_SLAVE_FAILURE, out, out_cap, out_len);
        return SIM_RESPOND;
    }

    /* 逐个写。和真固件一样：中途失败就整帧报错，
     * 但前面已经写进去的不会回滚（Modbus 没有事务）。 */
    for (uint16_t i = 0U; i < count; i++) {
        uint16_t val = sim_get_u16_be(&rx[7U + (size_t)i * 2U]);
        if (stm32_write_reg(s, (uint16_t)(start + i), val) != 0) {
            (void)build_exception(addr, fc, MODBUS_EXC_ILLEGAL_DATA_ADDR, out, out_cap, out_len);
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


/*==============================================================================
 * 初始化
 *==============================================================================*/
void slave_stm32_init(slave_stm32_t *s, uint8_t addr)
{
    if (s == NULL) {
        return;
    }
    for (uint16_t i = 0U; i < SIM_STM32_REG_COUNT; i++) {
        s->regs[i] = 0U;
    }
    s->addr               = addr;
    s->fan_cmd_latched    = 0U;
    s->fan_cmd_value      = 0U;
    s->buzzer_cmd_latched = 0U;
    s->buzzer_cmd_value   = 0U;
    s->alarm_reset_latched = 0U;
    s->drift_ms           = 0U;
    s->drift_phase        = 0;
    s->frames_in          = 0U;
    s->frames_answered    = 0U;
    s->dropped_addr       = 0U;
    s->dropped_crc        = 0U;

    /* 一组"看起来像真的"初值 */
    s->regs[SIM_STM32_STATUS]   = SIM_STATUS_SENSOR_OK;
    s->regs[SIM_STM32_LIGHT]    = 720U;      /* 720 lx */
    s->regs[SIM_STM32_PRESENCE] = 0U;
    s->regs[SIM_STM32_TEMP]     = 264U;      /* 26.4 °C（已 ×10） */
    s->regs[SIM_STM32_HUMIDITY] = 55U;
    s->regs[SIM_STM32_SMOKE]    = 0U;
    s->regs[SIM_STM32_FAN_STATE]= 0U;
    s->regs[SIM_STM32_FAULT_CODE] = 0U;
}


/*==============================================================================
 * 三角形波：在 0..span 之间匀速来回摆
 *
 * 用三角波而不是随机数：随机数每次跳动看不出来"数据在更新"，
 * 而单调斜坡能一眼看出看板是不是卡住了。
 *==============================================================================*/
static uint32_t tri_wave(uint32_t step, uint32_t span)
{
    uint32_t period = span * 2U;
    uint32_t pos    = step % period;
    return (pos <= span) ? pos : (period - pos);
}


/*==============================================================================
 * 周期推进：数据漂移
 *==============================================================================*/
void slave_stm32_tick(slave_stm32_t *s, uint32_t elapsed_ms, int drift)
{
    if (s == NULL || drift == 0) {
        return;
    }
    s->drift_ms += elapsed_ms;

    /* 每 100ms 走一步，这样"温度从 20 摆到 35"大约 30 秒，肉眼能看清趋势 */
    uint32_t step = s->drift_ms / 100U;
    s->drift_phase = (int32_t)step;

    /* 温度 200~350（20.0~35.0°C）—— ★ 仍然按有符号存，只是当前摆到正值 */
    s->regs[SIM_STM32_TEMP]     = (uint16_t)(200U + tri_wave(step, 150U));
    /* 湿度 30~70 */
    s->regs[SIM_STM32_HUMIDITY] = (uint16_t)(30U + tri_wave(step, 40U));
    /* 光照 100~1900 lx —— 幅度大，最容易被看板一眼看出卡住 */
    s->regs[SIM_STM32_LIGHT]    = (uint16_t)(100U + tri_wave(step, 1800U));
    /* 人体存在：每 2.5 秒翻一次 */
    s->regs[SIM_STM32_PRESENCE] = (uint16_t)((step / 25U) % 2U);

    /* 状态位里的"采集有效"要一直保持（它表示数据可信，不是数据变化） */
    s->regs[SIM_STM32_STATUS] |= SIM_STATUS_SENSOR_OK;
}


/*==============================================================================
 * 处理一帧请求
 *==============================================================================*/
sim_action_t slave_stm32_handle(slave_stm32_t *s, const uint8_t *rx, size_t rx_len,
                               uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (s == NULL || rx == NULL || out == NULL || out_len == NULL) {
        return SIM_SILENT;
    }
    *out_len = 0U;

    if (rx_len < 4U) {
        return SIM_SILENT;
    }
    /* ★ CRC 不过就静默：帧里的地址都不可信，回什么都有可能是错的 */
    if (modbus_check_crc(rx, rx_len) == 0) {
        s->dropped_crc++;
        return SIM_SILENT;
    }
    /* ★ 不是给我的就静默：总线上还有地址 2 的 WS231，不能抢答 */
    if (rx[0] != s->addr) {
        s->dropped_addr++;
        return SIM_SILENT;
    }
    s->frames_in++;

    switch (rx[1]) {
    case MODBUS_FC_READ_HOLDING_REGS:
    case MODBUS_FC_READ_INPUT_REGS:
        return handle_read(s, rx, rx_len, out, out_cap, out_len);

    case MODBUS_FC_WRITE_SINGLE_REG:
        return handle_write_single(s, rx, rx_len, out, out_cap, out_len);

    case MODBUS_FC_WRITE_MULTIPLE_REGS:
        return handle_write_many(s, rx, rx_len, out, out_cap, out_len);

    default:
        /* 帧是完整可信的，只是功能不支持 → 必须回异常 0x01 告诉主站原因 */
        if (build_exception(rx[0], rx[1], MODBUS_EXC_ILLEGAL_FUNCTION,
                            out, out_cap, out_len) == 0) {
            s->frames_answered++;
            return SIM_RESPOND;
        }
        return SIM_SILENT;
    }
}


/*==============================================================================
 * 打印当前值（--verbose 或统计摘要用）
 *==============================================================================*/
void slave_stm32_print_values(const slave_stm32_t *s)
{
    if (s == NULL) {
        return;
    }
    int16_t t = (int16_t)s->regs[SIM_STM32_TEMP];
    printf("  [节点%d] 温度 %d.%d°C  湿度 %u%%  光照 %u lx  人体 %u  风扇 %u  烟雾 %u  故障 %u\n",
           (int)s->addr,
           (int)(t / 10), (int)(t % 10 < 0 ? -(t % 10) : (t % 10)),
           (unsigned)s->regs[SIM_STM32_HUMIDITY],
           (unsigned)s->regs[SIM_STM32_LIGHT],
           (unsigned)s->regs[SIM_STM32_PRESENCE],
           (unsigned)s->regs[SIM_STM32_FAN_STATE],
           (unsigned)s->regs[SIM_STM32_SMOKE],
           (unsigned)s->regs[SIM_STM32_FAULT_CODE]);
}
