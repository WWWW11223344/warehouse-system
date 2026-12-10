/*==============================================================================
 * diag_fw.c  —— 分步诊断 14：固件镜像校验（Bootloader Step 2）
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 验证 fw_verify() 能正确识别 5 种情况
 * Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/baremetal/ · 一阶段（裸机）
 * 作用：验证 fw_verify() 能正确识别 5 种情况
 *
 * 【本诊断自己造镜像，不依赖 PC 工具】
 *   所以整步可以在板子上闭环，这也是分步的好处 —— 一次只引入一个新东西。
 *
 * 【5 个测试】
 *   T1  擦空 B 区            -> 期望 FW_ERR_MAGIC   （空白 Flash 被拦住）
 *   T2  写合法镜像(2KB)      -> 期望 FW_OK          （正常识别）
 *   T3  改坏数据区 1 个字    -> 期望 FW_ERR_CRC     （CRC 抓到数据损坏）
 *   T4  重写合法镜像         -> 期望 FW_OK          （证明可恢复）
 *   T5  改坏 app_base        -> 期望 FW_ERR_ADDRESS （地址不符被拦住）
 *   T6  重写合法镜像         -> 期望 FW_OK
 *   T7  把 length 改成 0     -> 期望 FW_ERR_LENGTH  （长度非法被拦住）
 *
 * 【怎么用】
 *   main.c 里 #define DIAG_MODE 改成 14，Rebuild -> 烧录 -> 按复位
 *
 * 【注意】
 *   本诊断会擦掉 B 区（0x08060000~0x0809FFFF）。现在 B 区还是空的，随便擦；
 *   将来如果 B 区放了东西，测之前先确认。
 *   本诊断不碰 A 区、不碰参数区，所以不会影响你已通过测试的 Step 1 结果。
 *==============================================================================*/

#include "public.h"
#include "bsp_flash.h"
#include "crc32.h"
#include "fw_image.h"

#include <stdio.h>
#include <string.h>


#define TEST_DATA_LEN     2048U          /* 测试镜像的数据长度（4 的倍数） */
#define TEST_VERSION      0x00020100UL   /* v2.1.0 */

#define FW_CRC_CHUNK      256U


/* 测试数据图案：每个字节都能从下标算出来，便于人工核对 */
static uint8_t pattern_byte(uint32_t i)
{
    return (uint8_t)((i * 7U + 13U) & 0xFFU);
}


/*------------------------------------------------------------------------------
 * 往 B 区写一个"合法"测试镜像：头 + 2KB 图案数据
 * 返回 0 成功，-1 失败
 *------------------------------------------------------------------------------*/
static int write_test_image(void)
{
    fw_header_t hdr;
    uint8_t     buf[FW_CRC_CHUNK];
    uint32_t    crc;
    uint32_t    off;
    uint32_t    i;

    /* 1) 擦 B 区两个扇区（S7 + S8） */
    if (bsp_flash_erase_sectors(SECTOR_APP_B, 2U) != 0)
    {
        return -1;
    }

    /* 2) 边生成数据边算 CRC（和数据写入用的是同一套图案，保证一致） */
    crc = crc32_begin();
    for (off = 0U; off < TEST_DATA_LEN; off += FW_CRC_CHUNK)
    {
        uint32_t n = TEST_DATA_LEN - off;

        if (n > FW_CRC_CHUNK)
        {
            n = FW_CRC_CHUNK;
        }
        for (i = 0U; i < n; i++)
        {
            buf[i] = pattern_byte(off + i);
        }
        crc = crc32_update(crc, buf, n);
    }
    crc = crc32_end(crc);

    /* 3) 填头 */
    (void)memset(&hdr, 0, sizeof(hdr));
    hdr.magic      = FW_MAGIC;
    hdr.version    = TEST_VERSION;
    hdr.length     = TEST_DATA_LEN;
    hdr.crc32      = crc;
    hdr.app_base   = ADDR_APP_A;          /* ★ 期望运行在 A 区 */
    hdr.build_time = 0x5F000000UL;

    /* 4) 先写头，再写数据 */
    if (bsp_flash_write(ADDR_APP_B, &hdr, FW_HEADER_SIZE) != 0)
    {
        return -1;
    }

    for (off = 0U; off < TEST_DATA_LEN; off += FW_CRC_CHUNK)
    {
        uint32_t n = TEST_DATA_LEN - off;

        if (n > FW_CRC_CHUNK)
        {
            n = FW_CRC_CHUNK;
        }
        for (i = 0U; i < n; i++)
        {
            buf[i] = pattern_byte(off + i);
        }
        if (bsp_flash_write(ADDR_APP_B + FW_HEADER_SIZE + off, buf, n) != 0)
        {
            return -1;
        }
    }
    return 0;
}


/*------------------------------------------------------------------------------
 * 跑一次校验并打印结果；返回 1 表示"和期望相符"
 *------------------------------------------------------------------------------*/
static int check(const char *tag, fw_status_t expect)
{
    fw_header_t hdr;
    fw_status_t st;

    st = fw_verify(ADDR_APP_B, SIZE_APP_SLOT, ADDR_APP_A, &hdr);

    printf("  %-6s 期望=%-26s 实际=%-26s %s\r\n",
           tag, fw_status_str(expect), fw_status_str(st),
           (st == expect) ? "OK" : "★FAIL");

    /* 失败时把头内容打出来，方便看是哪个字段不对 */
    printf("         头: magic=0x%08X ver=0x%08X len=%lu crc=0x%08X base=0x%08X\r\n",
           (unsigned)hdr.magic, (unsigned)hdr.version,
           (unsigned long)hdr.length, (unsigned)hdr.crc32,
           (unsigned)hdr.app_base);

    return (st == expect) ? 1 : 0;
}


int diag_fw_main(void)
{
    fw_header_t hdr;
    uint32_t    bad_word;
    int         pass = 0;
    int         total = 0;

    (void)bsp_clock_init();
    (void)bsp_gpio_init();
    (void)Delay_Init();
    (void)bsp_uart_init();

    printf("\r\n\r\n");
    printf("======================================================\r\n");
    printf("  DIAG 14 - 固件镜像校验（Bootloader Step 2）\r\n");
    printf("  SYSCLK = %lu Hz\r\n", (unsigned long)SystemCoreClock);
    printf("======================================================\r\n");
    printf("[MAP] APP_B  = 0x%08lX  slot = %lu KB\r\n",
           (unsigned long)ADDR_APP_B, (unsigned long)(SIZE_APP_SLOT / 1024U));
    printf("[MAP] APP_A  = 0x%08lX（期望运行地址）\r\n", (unsigned long)ADDR_APP_A);
    printf("[MAP] sizeof(fw_header_t) = %lu 字节（必须是 32）\r\n",
           (unsigned long)sizeof(fw_header_t));
    printf("\r\n");

    /*==========================================================================
     * T1：把 B 区擦空，校验器应判 MAGIC 错
     *========================================================================*/
    printf("[T1] 擦空 B 区，验空白镜像\r\n");
    if (bsp_flash_erase_sectors(SECTOR_APP_B, 2U) != 0)
    {
        printf("  ★ 擦除失败，后面的测试都无意义，停止\r\n");
        for (;;)
        {
            Delay_ms(2000U);
        }
    }
    total++; pass += check("T1", FW_ERR_MAGIC);

    /*==========================================================================
     * T2：写一个合法镜像，应判 OK
     *========================================================================*/
    printf("\r\n[T2] 写合法镜像（%lu 字节数据），验正常识别\r\n",
           (unsigned long)TEST_DATA_LEN);

    if (write_test_image() != 0)
    {
        printf("  ★ 写镜像失败，停止\r\n");
        for (;;)
        {
            Delay_ms(2000U);
        }
    }
    total++; pass += check("T2", FW_OK);

    /* 顺便把读到的头完整打一遍，人工核对 */
    {
        fw_status_t st = fw_verify(ADDR_APP_B, SIZE_APP_SLOT, ADDR_APP_A, &hdr);

        printf("         (完整头) magic=0x%08X version=0x%08X length=%lu\r\n",
               (unsigned)hdr.magic, (unsigned)hdr.version, (unsigned long)hdr.length);
        printf("                  crc32=0x%08X app_base=0x%08X build=0x%08X\r\n",
               (unsigned)hdr.crc32, (unsigned)hdr.app_base, (unsigned)hdr.build_time);
        printf("                  verify=%s\r\n", fw_status_str(st));
    }

    /*==========================================================================
     * T3：把数据区第一个字写成 0，应判 CRC 错
     *   ★ 只能 1->0 地写（Flash 特性），所以写 0x00000000 一定成功
     *========================================================================*/
    printf("\r\n[T3] 改坏数据区第 1 个字（写成 0），验 CRC 拦截\r\n");
    bad_word = 0x00000000UL;
    (void)bsp_flash_write(ADDR_APP_B + FW_HEADER_SIZE, &bad_word, 4U);
    total++; pass += check("T3", FW_ERR_CRC);

    /*==========================================================================
     * T4：重写合法镜像，应恢复 OK（证明不是"一次性的运气"）
     *========================================================================*/
    printf("\r\n[T4] 重写合法镜像，验可恢复\r\n");
    if (write_test_image() != 0)
    {
        printf("  ★ 重写失败，停止\r\n");
        for (;;)
        {
            Delay_ms(2000U);
        }
    }
    total++; pass += check("T4", FW_OK);

    /*==========================================================================
     * T5：把 app_base 改成 0x08000000（清掉 bit17），应判 ADDRESS 错
     *   合法值 0x08020000 → 0x08000000 只清了一位，1->0 合法
     *========================================================================*/
    printf("\r\n[T5] 改坏 app_base（0x08020000 -> 0x08000000），验地址拦截\r\n");
    bad_word = 0x08000000UL;
    (void)bsp_flash_write(ADDR_APP_B + 16U, &bad_word, 4U);
    total++; pass += check("T5", FW_ERR_ADDRESS);

    /*==========================================================================
     * T6：重写合法镜像
     *========================================================================*/
    printf("\r\n[T6] 重写合法镜像，验可恢复\r\n");
    if (write_test_image() != 0)
    {
        printf("  ★ 重写失败，停止\r\n");
        for (;;)
        {
            Delay_ms(2000U);
        }
    }
    total++; pass += check("T6", FW_OK);

    /*==========================================================================
     * T7：把 length 改成 0，应判 LENGTH 错
     *========================================================================*/
    printf("\r\n[T7] 把 length 改成 0，验长度拦截\r\n");
    bad_word = 0x00000000UL;
    (void)bsp_flash_write(ADDR_APP_B + 8U, &bad_word, 4U);
    total++; pass += check("T7", FW_ERR_LENGTH);

    /*==========================================================================
     * 汇总
     *========================================================================*/
    printf("\r\n======================================================\r\n");
    printf("  结果：%d / %d 项通过   %s\r\n", pass, total,
           (pass == total) ? "★Step 2 通过" : "★有失败项，看上面的 FAIL 行");
    printf("======================================================\r\n");
    printf("[LOOP] B 区现在是【坏镜像】状态，可反复复位观察 T1/T7 行为\r\n\r\n");

    for (;;)
    {
        fw_status_t st = fw_verify(ADDR_APP_B, SIZE_APP_SLOT, ADDR_APP_A, &hdr);

        printf("[loop] verify = %-26s magic=0x%08X len=%lu\r\n",
               fw_status_str(st), (unsigned)hdr.magic, (unsigned long)hdr.length);
        Delay_ms(2000U);
    }
}
