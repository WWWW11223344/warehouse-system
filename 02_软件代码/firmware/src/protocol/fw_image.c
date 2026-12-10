/*==============================================================================
 * fw_image.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 固件镜像校验（读头 -> 查 magic/长度/地址 -> 流式算 CRC32）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/protocol/
 * 作用：固件镜像校验（读头 -> 查 magic/长度/地址 -> 流式算 CRC32）
 *
 * 【为什么 CRC 要"流式"算，不一次性算】
 *   镜像最大 256KB，而 RAM 只有 128KB，不可能整块读进内存。
 *   所以分 256 字节一片，用 crc32_begin/update/end 接力算完 ——
 *   这正是那套分段接口存在的意义。
 *
 *   ★ 顺带的好处：不论镜像多大，RAM 占用恒定为 256 字节。
 *==============================================================================*/

#include "fw_image.h"
#include "bsp_flash.h"
#include "crc32.h"

#include <string.h>


/* CRC 计算的缓冲区大小。256 字节 = 64 个字，栈上临时够用 */
#define FW_CRC_CHUNK     256U


/* 结构体大小必须正好 32 字节 */
typedef char fw_header_size_assert[
    (sizeof(fw_header_t) == FW_HEADER_SIZE) ? 1 : -1];


const char *fw_status_str(fw_status_t st)
{
    switch (st)
    {
        case FW_OK:          return "OK";
        case FW_ERR_PARAM:   return "PARAM 入参非法";
        case FW_ERR_MAGIC:   return "MAGIC 魔数不对(空白或野数据)";
        case FW_ERR_LENGTH:  return "LENGTH 长度非法";
        case FW_ERR_ADDRESS: return "ADDRESS 运行地址不符";
        case FW_ERR_CRC:     return "CRC 校验失败";
        default:             return "?";
    }
}


fw_status_t fw_verify(uint32_t base_addr,
                      uint32_t slot_size,
                      uint32_t expect_app_base,
                      fw_header_t *hdr_out)
{
    fw_header_t hdr;
    uint8_t     buf[FW_CRC_CHUNK];
    uint32_t    crc;
    uint32_t    off;

    /*--------------------------------------------------------------------------
     * 0. 入参检查
     *------------------------------------------------------------------------*/
    if ((hdr_out == 0) || (slot_size <= FW_HEADER_SIZE))
    {
        return FW_ERR_PARAM;
    }

    /*--------------------------------------------------------------------------
     * 1. 先读 32 字节头（不管后面结果如何，都要带出去给上层打印）
     *------------------------------------------------------------------------*/
    bsp_flash_read(base_addr, &hdr, FW_HEADER_SIZE);
    *hdr_out = hdr;

    /*--------------------------------------------------------------------------
     * 2. 检查 magic —— 这一步就能排除"空白 Flash"（全 0xFF）
     *------------------------------------------------------------------------*/
    if (hdr.magic != FW_MAGIC)
    {
        return FW_ERR_MAGIC;
    }

    /*--------------------------------------------------------------------------
     * 3. 检查长度 —— 必须是 1 .. (槽容量 - 头长)
     *    ★ 上界必须查，否则恶意/损坏的 length 会让下一步越界读整个地址空间
     *------------------------------------------------------------------------*/
    if ((hdr.length == 0U) || (hdr.length > (slot_size - FW_HEADER_SIZE)))
    {
        return FW_ERR_LENGTH;
    }

    /*--------------------------------------------------------------------------
     * 4. 检查目标地址 —— 防止"给 A 区编的固件被搬到别处运行"
     *------------------------------------------------------------------------*/
    if (hdr.app_base != expect_app_base)
    {
        return FW_ERR_ADDRESS;
    }

    /*--------------------------------------------------------------------------
     * 5. 流式算数据区 CRC32（不含头）
     *------------------------------------------------------------------------*/
    crc = crc32_begin();
    for (off = 0U; off < hdr.length; off += FW_CRC_CHUNK)
    {
        uint32_t nbytes = hdr.length - off;

        if (nbytes > FW_CRC_CHUNK)
        {
            nbytes = FW_CRC_CHUNK;
        }

        bsp_flash_read(base_addr + FW_HEADER_SIZE + off, buf, nbytes);
        crc = crc32_update(crc, buf, nbytes);
    }
    crc = crc32_end(crc);

    if (crc != hdr.crc32)
    {
        return FW_ERR_CRC;
    }

    return FW_OK;
}

/*----------------------------------------------------------------------------*/
/* 流式计算 Flash 某一段的 CRC32                                               */
/*   搬运后用它校验 A 区：A 区数据的 CRC32 必须等于 B 区头里的 crc32           */
/*----------------------------------------------------------------------------*/
uint32_t fw_crc_region(uint32_t addr, uint32_t len)
{
    uint8_t  buf[FW_CRC_CHUNK];
    uint32_t crc = crc32_begin();
    uint32_t off;

    for (off = 0U; off < len; off += FW_CRC_CHUNK)
    {
        uint32_t nbytes = len - off;

        if (nbytes > FW_CRC_CHUNK)
        {
            nbytes = FW_CRC_CHUNK;
        }
        bsp_flash_read(addr + off, buf, nbytes);
        crc = crc32_update(crc, buf, nbytes);
    }
    return crc32_end(crc);
}
