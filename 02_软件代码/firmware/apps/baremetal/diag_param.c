/*==============================================================================
 * diag_param.c  —— 分步诊断 13：Flash 分区与参数区自测（Bootloader Step 1）
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 验证 bsp_flash 的擦除/写入/CRC 正确，且参数区断电后能保持
 * Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/baremetal/ · 一阶段（裸机）
 * 作用：验证 bsp_flash 的擦除/写入/CRC 正确，且参数区断电后能保持
 *
 * 【本诊断验证两件事】
 *   ① CRC32 实现对不对
 *      标准校验值：CRC32("123456789") == 0xCBF43926
 *      和在线工具 / Python 的 zlib.crc32() 一致，说明查表与多参数都对
 *   ② 参数区能不能"写进去 → 断电 → 读回来"
 *      这是 Bootloader 的前提 —— 它就是靠参数区的 boot_flag
 *      来区分"正常上电"和"刚下载完新固件"。
 *
 * 【怎么用】
 *   main.c 里 #define DIAG_MODE 改成 13，Rebuild -> 烧录 -> 按复位
 *
 * 【预期结果】
 *   第一次上电  TEST2 打印 LOAD ret=-1（空白 Flash，magic 错）
 *               → 写入测试值 → 回读应完全一致
 *   断电再上电  TEST2 打印 LOAD ret=0，且 flag=0xA5A5A5A5 / len=0x00001234
 *               ★ 值还在 = 本步通过
 *   之后每 2 秒循环打印一次，方便你边断电边观察
 *==============================================================================*/

#include "public.h"
#include "bsp_flash.h"
#include "crc32.h"

#include <stdio.h>


/* 测试用的可识别值 —— 一眼能认出"这是程序写的"，不是残留或随机数 */
#define TEST_BOOT_FLAG    0xA5A5A5A5UL
#define TEST_FW_LEN       0x00001234UL
#define TEST_FW_CRC       0xDEADBEEFUL
#define TEST_FW_VERSION   0x00010203UL

#define CRC32_CHECK_STR   "123456789"
#define CRC32_CHECK_VAL   0xCBF43926UL


static void print_param(const char *tag, const param_t *p)
{
    printf("%s magic=0x%08X flag=0x%08X len=0x%08X fwcrc=0x%08X ver=0x%08X crc=0x%08X\r\n",
           tag,
           (unsigned)p->magic,
           (unsigned)p->boot_flag,
           (unsigned)p->fw_len,
           (unsigned)p->fw_crc32,
           (unsigned)p->fw_version,
           (unsigned)p->crc);
}


/* 把当前参数区和测试值比较，返回 1 表示完全一致 */
static int param_is_test_value(const param_t *p)
{
    return ((p->boot_flag  == TEST_BOOT_FLAG)  &&
            (p->fw_len     == TEST_FW_LEN)     &&
            (p->fw_crc32   == TEST_FW_CRC)     &&
            (p->fw_version == TEST_FW_VERSION)) ? 1 : 0;
}


int diag_param_main(void)
{
    param_t  p;
    int      ret;
    uint32_t round = 0U;

    /*--------------------------------------------------------------------------
     * 0. 用真实 BSP 初始化，保证 printf 可用
     *------------------------------------------------------------------------*/
    (void)bsp_clock_init();
    (void)bsp_gpio_init();
    (void)Delay_Init();
    (void)bsp_uart_init();

    printf("\r\n\r\n");
    printf("======================================================\r\n");
    printf("  DIAG 13 - Flash 分区与参数区自测（Bootloader Step 1）\r\n");
    printf("  SYSCLK = %lu Hz\r\n", (unsigned long)SystemCoreClock);
    printf("======================================================\r\n");

    /*--------------------------------------------------------------------------
     * 1. 打印分区表（对照 bsp_flash.h 检查有没有写错）
     *------------------------------------------------------------------------*/
    printf("[MAP] BOOT   = 0x%08lX  size = %lu KB\r\n",
           (unsigned long)ADDR_BOOT,  (unsigned long)(SIZE_BOOT / 1024U));
    printf("[MAP] PARAM  = 0x%08lX  size = %lu KB\r\n",
           (unsigned long)ADDR_PARAM, (unsigned long)(SIZE_PARAM / 1024U));
    printf("[MAP] APP_A  = 0x%08lX  size = %lu KB\r\n",
           (unsigned long)ADDR_APP_A, (unsigned long)(SIZE_APP_SLOT / 1024U));
    printf("[MAP] APP_B  = 0x%08lX  size = %lu KB\r\n",
           (unsigned long)ADDR_APP_B, (unsigned long)(SIZE_APP_SLOT / 1024U));
    printf("[MAP] sizeof(param_t) = %lu 字节（必须是 64）\r\n",
           (unsigned long)sizeof(param_t));

    /*--------------------------------------------------------------------------
     * 2. TEST1：CRC32 标准校验值
     *------------------------------------------------------------------------*/
    printf("[TEST1] CRC32 标准校验值\r\n");
    {
        uint32_t c = crc32_calc(CRC32_CHECK_STR, 9U);

        printf("        CRC32(\"%s\") = 0x%08X\r\n", CRC32_CHECK_STR, (unsigned)c);
        printf("        期望          = 0x%08X  ->  %s\r\n",
               (unsigned)CRC32_CHECK_VAL,
               (c == CRC32_CHECK_VAL) ? "OK" : "★FAIL 查表/初值/异或错");
    }

    /*--------------------------------------------------------------------------
     * 3. TEST2：参数区读写 + 断电保持
     *------------------------------------------------------------------------*/
    printf("[TEST2] 参数区\r\n");

    ret = param_load(&p);
    if (ret == 0)
    {
        printf("        LOAD ret=0（有效，断电后保住了）\r\n");
        print_param("        ", &p);
        printf("        %s\r\n",
               (param_is_test_value(&p) != 0)
                   ? "★与上次写入的测试值一致 -> 本步通过"
                   : "值不是测试值（正常：你之前写过别的）");
    }
    else
    {
        printf("        LOAD ret=-1（无效：空白 Flash 或 CRC 错）\r\n");
        print_param("        原始=", &p);
        printf("        现在写入测试值…（擦 S4，约 0.7 秒，期间会卡住）\r\n");

        param_defaults(&p);
        p.boot_flag  = TEST_BOOT_FLAG;
        p.fw_len     = TEST_FW_LEN;
        p.fw_crc32   = TEST_FW_CRC;
        p.fw_version = TEST_FW_VERSION;

        if (param_save(&p) != 0)
        {
            printf("        ★ param_save 失败（擦除或写入返回错误）\r\n");
        }
        else
        {
            printf("        param_save 成功，立刻回读：\r\n");
            if (param_load(&p) == 0)
            {
                print_param("        ", &p);
                printf("        %s\r\n",
                       (param_is_test_value(&p) != 0) ? "★回读一致 -> 本步通过"
                                                      : "★回读不一致 -> 查 bsp_flash_write");
            }
            else
            {
                printf("        ★回读失败（刚写的都读不回来，查 param_save / CRC）\r\n");
            }
        }
    }

    /*--------------------------------------------------------------------------
     * 4. 循环观察：每次断电重上电都会走到这里，看 ret 是不是一直 0
     *------------------------------------------------------------------------*/
    printf("[LOOP] 每 2 秒读一次参数区，现在可以拔电再上电试试\r\n\r\n");

    for (;;)
    {
        printf("[%lu] ", (unsigned long)round++);

        if (param_load(&p) == 0)
        {
            print_param("LOAD=0 ", &p);
        }
        else
        {
            printf("LOAD=-1（空白或 CRC 错）\r\n");
        }
        Delay_ms(2000U);
    }
}
