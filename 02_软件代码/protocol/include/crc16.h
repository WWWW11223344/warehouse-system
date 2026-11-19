/*==============================================================================
 * crc16.h
 *
 * 所属：protocol/ · 协议层（唯一真源：固件 / 网关 / PC 模拟器共用）
 * 作用：CRC16-Modbus 校验
 *
 * Modbus 参数：多项式 0xA001、初值 0xFFFF、发送时低字节在前
 *==============================================================================*/

#ifndef __CRC16_H__
#define __CRC16_H__

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 一次性计算整块数据的 CRC（buf 不含 CRC 字节本身） */
uint16_t crc16_modbus(const uint8_t *buf, size_t len);

/* 增量计算：init -> 逐字节 update -> final。用于串口逐字节到达的场景 */
uint16_t crc16_init(void);
uint16_t crc16_update(uint16_t crc, uint8_t byte);
uint16_t crc16_final(uint16_t crc);

/* 取低/高字节。Modbus 报文里 CRC 是【低字节在前】：
 * 值 0xC8C5 → 报文写成 C5 C8 */
uint8_t crc16_get_lo(uint16_t crc);
uint8_t crc16_get_hi(uint16_t crc);

#ifdef __cplusplus
}
#endif

#endif /* __CRC16_H__ */
