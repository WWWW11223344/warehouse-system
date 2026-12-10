/*==============================================================================
 * ota.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : B 区 → A 区 搬运实现
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/bootloader/
 * 作用：B 区 → A 区 搬运实现
 *
 * 【为什么按 256 字节一片搬】
 *   RAM 只有 128KB，不能把 256KB 镜像整块读进来；
 *   而且擦除/写入期间 CPU 取指被停顿，分片搬能让日志有机会输出（虽然也是停的）。
 *   分片的好处主要是 RAM 占用恒定 256 字节，不随镜像大小增长。
 *
 * 【为什么 Bootloader 不开看门狗】
 *   擦 A 区两个 128KB 扇区实测约 2.2 秒，超过 App 里的 2.0 秒 IWDG 超时。
 *   擦除期间 Flash 控制器阻塞总线 → CPU 停 → 喂不了狗 → 会被复位。
 *   本 Bootloader 生命周期只有几秒，卡死重新上电即可恢复，不需要狗。
 *==============================================================================*/

#include "ota.h"
#include "fw_image.h"
#include "crc32.h"
#include "mcu_tick.h"   /* Delay_ms，仅测试挂起用 */

#include <stdio.h>
#include <string.h>


#define OTA_CHUNK     256U


/*----------------------------------------------------------------------------
 * 函数名 : ota_str
 * 功能   : 把 OTA 状态码转成可读文字
 * 参数   : st OTA 状态码
 * 返回   : 指向静态字符串的指针
 *----------------------------------------------------------------------------*/
const char *ota_str(ota_status_t st)
{
    switch (st)
    {
        case OTA_OK:         return "OK";
        case OTA_ERR_VERIFY: return "VERIFY B区镜像无效(A区未动)";
        case OTA_ERR_ERASE:  return "ERASE 擦A区失败";
        case OTA_ERR_WRITE:  return "WRITE 搬运写入失败";
        case OTA_ERR_CRC:    return "CRC 搬完校验不一致";
        default:             return "?";
    }
}


/*----------------------------------------------------------------------------
 * 函数名 : ota_apply
 * 功能   : 把 B 区镜像搬运到 A 区
 * 参数   : p 参数区指针
 * 返回   : ota_status_t 状态
 * 说明   : 逐块搬运并累加 CRC；校验不通过时 A 区保持原样
 *----------------------------------------------------------------------------*/
ota_status_t ota_apply(param_t *p)
{
    fw_header_t hdr;
    fw_status_t fst;
    uint8_t     buf[OTA_CHUNK];
    uint32_t    off;
    uint32_t    crc;

    if (p == 0)
    {
        return OTA_ERR_VERIFY;
    }

    /*==========================================================================
     * ① 先校验 B 区 —— ★ 这一步失败绝对不动 A 区
     *========================================================================*/
    printf("[ota] 校验 B 区（0x%08lX）……\r\n", (unsigned long)ADDR_APP_B);

    fst = fw_verify(ADDR_APP_B, SIZE_APP_SLOT, ADDR_APP_A, &hdr);
    if (fst != FW_OK)
    {
        printf("[ota] ★ B 区校验失败: %s\r\n", fw_status_str(fst));
        printf("[ota] ★ A 区一个字节都没动，跳回旧 App\r\n");
        return OTA_ERR_VERIFY;
    }

    printf("[ota] B 区合法: version=0x%08X length=%lu crc32=0x%08X\r\n",
           (unsigned)hdr.version, (unsigned long)hdr.length,
           (unsigned)hdr.crc32);

    /*==========================================================================
     * ② 擦 A 区两个扇区（S5 + S6）
     *    ★ 逐扇区擦，不要用 erase_sectors 一次擦两个 —— 将来如果 Bootloader
     *      开了看门狗，单扇区 1.1 秒 < 2.0 秒超时是安全的，而连擦 2.2 秒不是。
     *      这里保持逐扇区，为将来留余地。
     *========================================================================*/
    printf("[ota] 擦 A 区 S5 ……（约 1.1 秒，期间会卡住）\r\n");
    if (bsp_flash_erase_sector(SECTOR_APP_A) != 0)
    {
        printf("[ota] ★ 擦 S5 失败\r\n");
        return OTA_ERR_ERASE;
    }

    printf("[ota] 擦 A 区 S6 ……（约 1.1 秒）\r\n");
    if (bsp_flash_erase_sector(SECTOR_APP_A + 1U) != 0)
    {
        printf("[ota] ★ 擦 S6 失败\r\n");
        return OTA_ERR_ERASE;
    }

    /*==========================================================================
     * 【★ 仅测试用】擦完 A 区、搬运之前挂起一段时间
     *
     * 为什么需要：
     *   擦两个扇区约 2.2 秒，随后的搬运只有约 0.1 秒 ——
     *   "搬运中断电"这个测试的真实窗口只有 2.3 秒，人手断电几乎掐不准。
     *   挂起之后窗口变成 5 秒多，串口还会直接喊"现在断电"。
     *
     * 打开方式：
     *   bootloader.uvprojx → Options → C/C++ → Define 里加
     *       OTA_TEST_HOLD_MS=3000
     *   然后重新编译下载 Bootloader。
     *
     * ★ 生产固件不要定义这个宏。默认不定义 = 不加任何延时。
     *   此时 A 区已全空、B 区完好的状态会一直保持，
     *   正是"断电最坏情况"要测的点。
     *========================================================================*/
#ifdef OTA_TEST_HOLD_MS
    printf("[ota] ★ 测试挂起 %u ms（A 区已空、B 区完好）→ 现在断电！\r\n",
           (unsigned)OTA_TEST_HOLD_MS);
    Delay_ms((uint32_t)OTA_TEST_HOLD_MS);
    printf("[ota] ★ 挂起结束，继续搬运\r\n");
#endif

    /*==========================================================================
     * ③ 搬：B 区的【数据部分】→ A 区起点
     *    ★ 跳过 B 区的 32 字节固件头 —— A 区必须是裸镜像，
     *      因为 App 的向量表就在 A 区第一个字，VTOR 也指向 A 区起点。
     *      固件头只存在于 B 区（"传输格式"和"运行格式"是两回事）。
     *========================================================================*/
    printf("[ota] 搬运 %lu 字节：0x%08lX+32 → 0x%08lX\r\n",
           (unsigned long)hdr.length,
           (unsigned long)ADDR_APP_B, (unsigned long)ADDR_APP_A);

    for (off = 0U; off < hdr.length; off += OTA_CHUNK)
    {
        uint32_t nbytes = hdr.length - off;

        if (nbytes > OTA_CHUNK)
        {
            nbytes = OTA_CHUNK;
        }

        bsp_flash_read(ADDR_APP_B + FW_HEADER_SIZE + off, buf, nbytes);
        if (bsp_flash_write(ADDR_APP_A + off, buf, nbytes) != 0)
        {
            printf("[ota] ★ 写入失败，偏移 %lu\r\n", (unsigned long)off);
            return OTA_ERR_WRITE;
        }
    }

    /*==========================================================================
     * ④ 搬完校验 A 区
     *    ★ 因为搬过去的数据就是 B 区数据部分，所以 A 区的 CRC32
     *      必须等于 B 区头里的 crc32。不相等说明搬运过程中出了错。
     *========================================================================*/
    printf("[ota] 校验 A 区 CRC ……\r\n");
    crc = fw_crc_region(ADDR_APP_A, hdr.length);
    if (crc != hdr.crc32)
    {
        printf("[ota] ★ CRC 不一致: A区=0x%08X 期望=0x%08X\r\n",
               (unsigned)crc, (unsigned)hdr.crc32);
        return OTA_ERR_CRC;
    }
    printf("[ota] A 区 CRC = 0x%08X  OK 一致\r\n", (unsigned)crc);

    /*==========================================================================
     * ⑤ 回填参数（由调用方保存）
     *========================================================================*/
    p->fw_version = hdr.version;
    p->fw_len     = hdr.length;
    p->fw_crc32   = hdr.crc32;
    p->retry_cnt  = 0U;

    return OTA_OK;
}
