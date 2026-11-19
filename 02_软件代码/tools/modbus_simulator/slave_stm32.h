/*==============================================================================
 * slave_stm32.h
 *
 * 所属：tools/modbus_simulator/ · PC 侧工具
 * 作用：模拟地址 1 的 STM32 从站（寄存器表与 firmware/src/protocol/reg_map.h 一致）
 *==============================================================================*/

#ifndef __SLAVE_STM32_H__
#define __SLAVE_STM32_H__

#include "sim_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 从站状态
 *==============================================================================*/
typedef struct {
    uint8_t  addr;                            /* 从站地址，默认 1 */
    uint16_t regs[SIM_STM32_REG_COUNT];       /* 寄存器镜像 */

    /* 命令标志：写命令寄存器时【只置标志】，模拟真设备"协议层不干活"的行为 */
    uint8_t  fan_cmd_latched;
    uint8_t  fan_cmd_value;
    uint8_t  buzzer_cmd_latched;
    uint8_t  buzzer_cmd_value;
    uint8_t  alarm_reset_latched;

    /* 数据漂移：用三角形波来回摆，避免"只读到一次就不再更新"的 bug 看不出来 */
    uint32_t drift_ms;
    int32_t  drift_phase;

    /* 统计 */
    uint32_t frames_in;
    uint32_t frames_answered;
    uint32_t dropped_addr;
    uint32_t dropped_crc;
} slave_stm32_t;

/* 初始化：全部寄存器清零，采集值给一组默认值 */
void slave_stm32_init(slave_stm32_t *s, uint8_t addr);

/* 周期调用：推进数据漂移。elapsed_ms 是距上次调用过去的毫秒数，drift=0 时不动 */
void slave_stm32_tick(slave_stm32_t *s, uint32_t elapsed_ms, int drift);

/* 处理一帧请求。SIM_SILENT = 不是给我的 / CRC 错，什么都不发 */
sim_action_t slave_stm32_handle(slave_stm32_t *s, const uint8_t *rx, size_t rx_len,
                               uint8_t *out, size_t out_cap, size_t *out_len);

/* 供 main.c 打印摘要用 */
void slave_stm32_print_values(const slave_stm32_t *s);

#ifdef __cplusplus
}
#endif

#endif /* __SLAVE_STM32_H__ */
