/*==============================================================================
 * stub_ota_client.c —— OTA 接口的测试替身（只给单元测试链接用）
 *
 * 【为什么需要这个文件】
 *   modbus_slave.c 里有一组私有功能码 0x41~0x44 会调用 ota_client_*，
 *   而 ota_client.c 依赖 bsp_flash.c → stm32f4xx_flash.h，在 PC 上编不过。
 *   于是 test_modbus_slave_logic 一链接就报 undefined reference。
 *
 * 【为什么可以放心地用替身】
 *   那个单测只验证寄存器读写与异常码，【完全不碰 OTA 帧】。
 *   所以这里只需要提供同名符号，让链接器能找到，行为固定返回"状态不对"即可。
 *
 * ★ 这个文件只进测试，不要加进任何 Keil 工程。
 *==============================================================================*/

#include "ota_client.h"

#include <string.h>


/* 0x41 开始：测试里永远不会被调到，返回状态错 */
int ota_client_begin(uint32_t total_len, uint32_t expect_crc32, uint32_t version)
{
    (void)total_len;
    (void)expect_crc32;
    (void)version;
    return OTA_CLI_ERR_STATE;
}


/* 0x42 数据：同上；next_offset 必须写出去，否则调用方会读到未初始化值 */
int ota_client_data(uint32_t offset, const uint8_t *data, uint8_t len,
                    uint32_t *next_offset)
{
    (void)offset;
    (void)data;
    (void)len;

    if (next_offset != NULL)
    {
        *next_offset = 0U;
    }
    return OTA_CLI_ERR_STATE;
}


/* 0x43 结束：同上；actual_crc32 也要写 */
int ota_client_end(uint32_t *actual_crc32)
{
    if (actual_crc32 != NULL)
    {
        *actual_crc32 = 0U;
    }
    return OTA_CLI_ERR_CRC;
}


/* 0x44 查询：三个出参全部清零，保证调用方拿到确定值 */
void ota_client_get(uint8_t *state, uint32_t *total_len, uint32_t *written)
{
    if (state != NULL)
    {
        *state = (uint8_t)OTA_ST_IDLE;
    }
    if (total_len != NULL)
    {
        *total_len = 0U;
    }
    if (written != NULL)
    {
        *written = 0U;
    }
}


/* 复位请求：测试环境绝不能真去复位 */
int ota_client_take_reset(void)
{
    return 0;
}
