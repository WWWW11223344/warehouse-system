/*==============================================================================
 * sim_common.c
 *
 * 所属：tools/modbus_simulator/ · PC 侧工具
 * 作用：共用辅助：组帧收尾（追加 CRC）、大端读写、跨平台计时与休眠、波特率映射
 *==============================================================================*/

#include "sim_types.h"
#include "modbus_codec.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#include <unistd.h>
#endif


/*==============================================================================
 * 组帧收尾：追加 CRC
 *
 * 走的是顶层 protocol/ 的真实实现，不是复制一份 ——
 * 否则"模拟器能通、真设备不通"。
 *==============================================================================*/
size_t sim_finish_frame(uint8_t *frame, size_t len)
{
    if (modbus_append_crc(frame, len) != MODBUS_OK) {
        return 0U;
    }
    return len + 2U;
}


/*==============================================================================
 * 大端寄存器读写
 *
 * ★ Modbus 的寄存器字段是【高字节在前】，和 CRC 相反（CRC 低字节在前）。
 *   这两个搞混是新手最常见的错，所以这里单独包一层，避免到处手写移位。
 *==============================================================================*/
uint16_t sim_get_u16_be(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

void sim_put_u16_be(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFU);
}


/*==============================================================================
 * 可移植计时 / 休眠
 *
 * 为什么不用 sleep() 拿整秒：主循环是 10ms/100ms 级的，
 * 秒级精度根本不够用来做"数据漂移"和"主动上报周期"。
 *==============================================================================*/
uint32_t sim_now_ms(void)
{
#ifdef _WIN32
    return (uint32_t)GetTickCount();
#else
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000U + (uint64_t)(ts.tv_nsec / 1000000));
#endif
}

void sim_sleep_ms(uint32_t ms)
{
    if (ms == 0U) {
        return;
    }
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    (void)usleep((useconds_t)ms * 1000U);
#endif
}


/*==============================================================================
 * 波特率 ↔ WS231 波特率寄存器编码
 *
 * 编码来自《WS231 产品数据手册》的配置寄存器说明：0=9600 … 4=115200。
 *==============================================================================*/
static const uint32_t s_baud_table[5] = { 9600U, 19200U, 38400U, 57600U, 115200U };

int sim_baud_to_code(uint32_t baud)
{
    for (int i = 0; i < 5; i++) {
        if (s_baud_table[i] == baud) {
            return i;
        }
    }
    return -1;
}

uint32_t sim_baud_from_code(int code)
{
    if (code < 0 || code > 4) {
        return 0U;
    }
    return s_baud_table[code];
}
