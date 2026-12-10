/*==============================================================================
 * ota_client.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : OTA 客户端实现
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/protocol/
 * 作用：OTA 客户端实现
 *
 * 【为什么每擦一个扇区就喂一次看门狗】
 *   实测擦 128KB 扇区约 1.245 秒，而 App 的看门狗超时是 2.000 秒。
 *     · 擦一个扇区后喂狗  → 1.245s < 2.0s，安全
 *     · 连擦两个不喂狗    → 2.439s > 2.0s，【会被复位，OTA 必然失败】
 *   而且擦除期间 Flash 控制器阻塞总线，CPU 取指停顿，根本无法"边擦边喂"，
 *   只能在两个扇区之间喂。
 *   这就是 bsp_flash.h 里提供 erase_sector（单扇区）而不是只用
 *   erase_sectors（连擦）的原因。
 *
 * 【为什么 END 之前要喂狗】
 *   END 里要 param_save（擦 S4，约 0.7 秒）+ 整包 CRC（几十毫秒），
 *   加起来接近 0.8 秒，喂一次更保险。
 *==============================================================================*/

#include "ota_client.h"
#include "bsp_flash.h"
#include "watchdog.h"
#include "crc32.h"
#include "fw_header.h"
#include "fw_image.h"

#include <string.h>


/* 会话状态（BSS 区，上电自动清零） */
static struct
{
    ota_state_t st;
    uint32_t    total;
    uint32_t    written;
    uint32_t    expect_crc;
    uint32_t    version;
    uint8_t     reset_req;      /* 1 = END 成功，等调用方发完响应后复位 */
} s_ota;


void ota_client_init(void)
{
    (void)memset(&s_ota, 0, sizeof(s_ota));
    s_ota.st        = OTA_ST_IDLE;
    s_ota.reset_req = 0U;
}


/*----------------------------------------------------------------------------
 * 函数名 : ota_client_get
 * 功能   : 取 OTA 会话状态与进度
 * 参数   : state 输出状态；total_len 输出总长；written 输出已写字节
 * 返回   : 无
 * 说明   : 三个指针都可以传 NULL，只取需要的那一个
 *----------------------------------------------------------------------------*/
void ota_client_get(uint8_t *state, uint32_t *total_len, uint32_t *written)
{
    if (state != 0)
    {
        *state = (uint8_t)s_ota.st;
    }
    if (total_len != 0)
    {
        *total_len = s_ota.total;
    }
    if (written != 0)
    {
        *written = s_ota.written;
    }
}


int ota_client_begin(uint32_t total_len, uint32_t expect_crc32,
    uint32_t version)
{
    fw_header_t hdr;

    /*--------------------------------------------------------------------------
     * 1. 参数检查
     *------------------------------------------------------------------------*/
    if ((total_len == 0U) || (total_len > (SIZE_APP_SLOT - FW_HEADER_SIZE)))
    {
        return OTA_CLI_ERR_LEN;
    }

    s_ota.st      = OTA_ST_IDLE;
    s_ota.total   = 0U;
    s_ota.written = 0U;

    /*--------------------------------------------------------------------------
     * 2. 擦 B 区两个扇区
     *    ★ 逐扇区擦 + 中间喂狗（见文件头说明）
     *------------------------------------------------------------------------*/
    (void)watchdog_feed_now();
    if (bsp_flash_erase_sector(SECTOR_APP_B) != 0)
    {
        return OTA_CLI_ERR_FLASH;
    }

    (void)watchdog_feed_now();
    if (bsp_flash_erase_sector(SECTOR_APP_B + 1U) != 0)
    {
        return OTA_CLI_ERR_FLASH;
    }

    (void)watchdog_feed_now();

    /*--------------------------------------------------------------------------
     * 3. 先把固件头写进去
     *    ★ 头的 length 和 crc32 是网关【预期】的值，不是实测值。
     *      真正的校验在 END 里用 fw_verify 做（它会重算 CRC 并比对）。
     *      提前写头的好处：万一传到一半掉电，B 区已经有 magic，
     *      Bootloader 的 fw_verify 会因长度/CRC 不符而拒绝搬运（不会误刷）。
     *------------------------------------------------------------------------*/
    (void)memset(&hdr, 0, sizeof(hdr));
    hdr.magic      = FW_MAGIC;
    hdr.version    = version;
    hdr.length     = total_len;
    hdr.crc32      = expect_crc32;
    hdr.app_base   = ADDR_APP_A;      /* 期望运行在 A 区 */
    hdr.build_time = 0U;

    if (bsp_flash_write(ADDR_APP_B, &hdr, FW_HEADER_SIZE) != 0)
    {
        return OTA_CLI_ERR_FLASH;
    }

    /*--------------------------------------------------------------------------
     * 4. 进入接收态
     *------------------------------------------------------------------------*/
    s_ota.total      = total_len;
    s_ota.written    = 0U;
    s_ota.expect_crc = expect_crc32;
    s_ota.version    = version;
    s_ota.st         = OTA_ST_RECEIVING;

    (void)watchdog_feed_now();
    return OTA_CLI_OK;
}


int ota_client_data(uint32_t offset, const uint8_t *data, uint8_t len,
                    uint32_t *next_offset)
{
    if (next_offset != 0)
    {
        *next_offset = s_ota.written;
    }

    /*--------------------------------------------------------------------------
     * 1. 状态与参数检查
     *------------------------------------------------------------------------*/
    if (s_ota.st != OTA_ST_RECEIVING)
    {
        return OTA_CLI_ERR_STATE;
    }
    if ((data == 0) || (len == 0U) || (len > OTA_CHUNK_MAX))
    {
        return OTA_CLI_ERR_LEN;
    }

    /* 2. 必须顺序发送：offset 必须等于已写字节数 */
    if (offset != s_ota.written)
    {
        return OTA_CLI_ERR_OFFSET;
    }

    /* 3. ★ Flash 写入地址必须 4 字节对齐。
     *    只要每片长度是 4 的倍数，累积偏移就始终对齐；
     *    如果网关用了奇怪的片长（比如 137），这里会明确报错，
     *    而不是让 bsp_flash_write 神秘失败。 */
    if ((offset & 0x3U) != 0U)
    {
        return OTA_CLI_ERR_OFFSET;
    }

    /* 4. 不能超出预期总长 */
    if ((offset + (uint32_t)len) > s_ota.total)
    {
        return OTA_CLI_ERR_LEN;
    }

    /*--------------------------------------------------------------------------
     * 5. 写 B 区（跳过 32 字节头）
     *------------------------------------------------------------------------*/
    if (bsp_flash_write(ADDR_APP_B + FW_HEADER_SIZE + offset, data,
                        (uint32_t)len) != 0)
    {
        s_ota.st = OTA_ST_IDLE;       /* 写坏了就退出会话，让网关从头重来 */
        return OTA_CLI_ERR_FLASH;
    }

    s_ota.written += (uint32_t)len;
    if (next_offset != 0)
    {
        *next_offset = s_ota.written;
    }
    return OTA_CLI_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : ota_client_end
 * 功能   : 结束 OTA 会话：整包校验，校验通过就置升级标志
 * 参数   : actual_crc32 输出实测 CRC32（失败时也有值，方便网关对照）
 * 返回   : OTA_CLI_OK 成功；OTA_CLI_ERR_STATE/LEN/CRC/FLASH 为错误码
 * 说明   : 校验直接调 Bootloader 用的同一个 fw_verify()，不会出现 App 说 OK 而 Bootloader 说不行
 *----------------------------------------------------------------------------*/
int ota_client_end(uint32_t *actual_crc32)
{
    fw_header_t hdr;
    fw_status_t fst;
    param_t     p;

    if (actual_crc32 != 0)
    {
        *actual_crc32 = 0U;
    }

    /*--------------------------------------------------------------------------
     * 1. 状态检查
     *------------------------------------------------------------------------*/
    if (s_ota.st != OTA_ST_RECEIVING)
    {
        return OTA_CLI_ERR_STATE;
    }
    if (s_ota.written != s_ota.total)
    {
        return OTA_CLI_ERR_LEN;       /* 还没收全，不许结束 */
    }

    /*--------------------------------------------------------------------------
     * 2. 整包校验：直接用 Bootloader 的同一套 fw_verify
     *    ★ 用同一份代码的意义：网关说"应该是什么"，Bootloader 和 App
     *      用【同一个函数】判断，不可能出现"App 说 OK 但 Bootloader 说不行"。
     *------------------------------------------------------------------------*/
    fst = fw_verify(ADDR_APP_B, SIZE_APP_SLOT, ADDR_APP_A, &hdr);

    /* 把实测 CRC 带出去（即使失败，网关也能看到差多少） */
    if (actual_crc32 != 0)
    {
        *actual_crc32 = fw_crc_region(ADDR_APP_B + FW_HEADER_SIZE, s_ota.total);
    }

    if (fst != FW_OK)
    {
        s_ota.st = OTA_ST_IDLE;       /* 失败 → 退出会话，允许网关重传 */
        return OTA_CLI_ERR_CRC;
    }

    /*--------------------------------------------------------------------------
     * 3. 置升级标志
     *    ★ 擦 S4 约 0.7 秒，先喂一次狗
     *------------------------------------------------------------------------*/
    (void)watchdog_feed_now();

    if (param_load(&p) != 0)
    {
        param_defaults(&p);
    }

    p.boot_flag  = BOOT_FLAG_UPDATE;
    p.fw_version = hdr.version;
    p.fw_len     = hdr.length;
    p.fw_crc32   = hdr.crc32;
    p.retry_cnt  = 0U;

    if (param_save(&p) != 0)
    {
        s_ota.st = OTA_ST_IDLE;
        return OTA_CLI_ERR_FLASH;
    }

    s_ota.st        = OTA_ST_READY;
    s_ota.reset_req = 1U;          /* ★ 交给调用方：发完响应再复位 */
    (void)watchdog_feed_now();
    return OTA_CLI_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : ota_client_take_reset
 * 功能   : 取「该复位了」标志，读走即清
 * 参数   : 无
 * 返回   : 1 需要复位；0 不需要
 * 说明   : 只返回一次，避免调用方在循环里反复触发复位
 *----------------------------------------------------------------------------*/
int ota_client_take_reset(void)
{
    /* ★ 只返回一次：读走就清，避免调用方在循环里反复触发复位 */
    if (s_ota.reset_req == 0U)
    {
        return 0;
    }

    s_ota.reset_req = 0U;
    return 1;
}
