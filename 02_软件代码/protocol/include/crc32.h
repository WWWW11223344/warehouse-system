/*==============================================================================
 * crc32.h
 *
 * 所属：protocol/ · 协议层（唯一真源：Bootloader / App / PC 工具共用）
 * 作用：CRC32 校验，用于固件完整性与参数块完整性
 *
 * CRC 参数（与 zlib / Python 的 zlib.crc32() 完全一致，便于交叉验证）：
 *   多项式     0x04C11DB7（反射形式 0xEDB88320）
 *   初值       0xFFFFFFFF
 *   输入/输出  反射（LSB first）
 *   结果异或   0xFFFFFFFF
 *
 * 【为什么固件校验用 CRC32 而不是 CRC16】
 *   CRC16 的碰撞概率是 1/65536。固件几十 KB 时，"恰好撞上"并不罕见；
 *   CRC32 是 1/4294967296，工程上足够。
 *   注意：CRC32 只能防"传输/写入出错"，防不了"有人故意刷假固件"——
 *   后者需要签名（RSA/ECDSA），本项目暂不做。
 *==============================================================================*/

#ifndef __CRC32_H__
#define __CRC32_H__

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 一次性算完一块数据。len = 0 时返回 0 */
uint32_t crc32_calc(const void *data, size_t len);

/*------------------------------------------------------------------------------
 * 分段计算（OTA 分片场景：一片一片地喂，最后拿总 CRC）
 *
 *   uint32_t c = crc32_begin();
 *   while (还有分片) { c = crc32_update(c, buf, len); }
 *   total = crc32_end(c);
 *
 * crc32_calc(data, len) == crc32_end(crc32_update(crc32_begin(), data, len))
 *------------------------------------------------------------------------------*/
uint32_t crc32_begin(void);
uint32_t crc32_update(uint32_t crc, const void *data, size_t len);
uint32_t crc32_end(uint32_t crc);

#ifdef __cplusplus
}
#endif

#endif /* __CRC32_H__ */
