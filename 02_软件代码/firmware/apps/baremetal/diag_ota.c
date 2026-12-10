/*==============================================================================
 * diag_ota.c  —— 分步诊断 15：把自己打包进 B 区并请求升级（Bootloader Step 5）
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 不依赖 PC 工具，在板子上闭环验证整条 OTA 链路
 * Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/baremetal/ · 一阶段（裸机）
 * 作用：不依赖 PC 工具，在板子上闭环验证整条 OTA 链路
 *
 * 【原理：让 App「自己搬自己」】
 *   ① 从 A 区（0x08020000，就是正在运行的自己）读 N 字节
 *   ② 算 CRC，构造 32 字节固件头（version=0x00030000）
 *   ③ 擦 B 区，写"头 + 数据"
 *   ④ fw_verify 自检 B 区
 *   ⑤ 置 boot_flag = UPDATE → 保存参数
 *   ⑥ 提示按复位
 *
 *   复位后 Bootloader 会自动：校验 B 区 → 擦 A 区 → 搬运 → 校验 → 跳转
 *   因为搬过去的内容和原来完全一样，所以：
 *     · 搬对了 → App 正常跑起来（看到 DIAG 15 又打印一次，说明是新启动的）
 *     · 搬错了 → App 立刻崩 / 向量表非法
 *   对错一眼可辨。
 *
 * 【N 取多少】
 *   OTA_TEST_LEN = 0x9000（36KB），当前 App 约 33KB，留了 3KB 余量。
 *   ★ 如果以后 App 超过 36KB，必须把这个值改大，否则会把自己截断。
 *
 * 【怎么用】
 *   main.c 里 #define DIAG_MODE 改成 15，Rebuild -> 烧录 -> 按复位
 *   看到"准备就绪"后按一次复位键，观察 Bootloader 的搬运日志
 *==============================================================================*/

#include "public.h"
#include "bsp_flash.h"
#include "crc32.h"
#include "fw_header.h"
#include "fw_image.h"

#include <stdio.h>
#include <string.h>


/* 从 A 区读取的字节数（要 ≥ 当前 App 的实际大小） */
#define OTA_TEST_LEN      0x9000UL

/* 打包进镜像头里的版本号（装完 App 打印的会是这个） */
#define OTA_TEST_VERSION  0x00030000UL

#define OTA_CHUNK         256U


int diag_ota_main(void)
{
    fw_header_t hdr;
    fw_status_t fst;
    param_t     p;
    uint8_t     buf[OTA_CHUNK];
    uint32_t    crc;
    uint32_t    off;
    uint32_t    i;
    uint32_t    sp;
    uint32_t    pc;

    (void)bsp_clock_init();
    (void)bsp_gpio_init();
    (void)Delay_Init();
    (void)bsp_uart_init();

    printf("\r\n\r\n");
    printf("======================================================\r\n");
    printf("  DIAG 15 - 把自己打包进 B 区（Bootloader Step 5）\r\n");
    printf("  SYSCLK = %lu Hz\r\n", (unsigned long)SystemCoreClock);
    printf("======================================================\r\n");

    /*--------------------------------------------------------------------------
     * 0. 先检查是不是「上次已经升级成功了」
     *
     *    ★ 为什么必须查：本 DIAG 会把自己打包进 B 区并置 UPDATE。
     *      搬运成功后 App 又从头跑一遍 DIAG 15，如果无条件再打包，
     *      就会变成「每次复位都升级一次」的死循环，看不出哪次是成功的那次。
     *      所以用参数区里的 version 当「已升级」的标记。
     *------------------------------------------------------------------------*/
    if ((param_load(&p) == 0) &&
        (p.fw_version == OTA_TEST_VERSION) &&
        (p.boot_flag == BOOT_FLAG_NORMAL))
    {
        printf("\r\n[skip] 参数区 version = 0x%08X（已是目标版本）\r\n",
               (unsigned)p.fw_version);
        printf("[skip] ★ 说明上一次升级【已经成功完成】，本 DIAG 不再重复打包\r\n");
        printf("[skip] 这一行就是 Step 5 的验收点：看到它 = 搬运链路跑通了\r\n\r\n");
        printf("[skip] 想重新测一遍，先用 CubeProgrammer 擦掉 S4（0x08010000）\r\n\r\n");

        for (;;)
        {
            Delay_ms(3000U);
            printf("[skip] version=0x%08X flag=0x%08X（已升级，等待人工处理）\r\n",
                   (unsigned)p.fw_version, (unsigned)p.boot_flag);
            if (param_load(&p) != 0)
            {
                printf("[skip] 参数区被擦掉了，请复位重新开始\r\n");
            }
        }
    }

    /*--------------------------------------------------------------------------
     * 0b. 确认自己确实在 A 区运行（间接验证 Step 3/4）
     *------------------------------------------------------------------------*/
    sp = *(volatile uint32_t *)(ADDR_APP_A);
    pc = *(volatile uint32_t *)(ADDR_APP_A + 4U);
    printf("[self] 本 App 向量表: MSP=0x%08lX PC=0x%08lX\r\n",
           (unsigned long)sp, (unsigned long)pc);
    printf("[self] A 区 0x%08lX  B 区 0x%08lX\r\n",
           (unsigned long)ADDR_APP_A, (unsigned long)ADDR_APP_B);

    /*--------------------------------------------------------------------------
     * 1. 算 A 区这 N 字节的 CRC32（流式）
     *------------------------------------------------------------------------*/
    printf("\r\n[1/5] 计算 A 区前 %lu 字节的 CRC32 ……\r\n",
           (unsigned long)OTA_TEST_LEN);

    crc = crc32_begin();
    for (off = 0U; off < OTA_TEST_LEN; off += OTA_CHUNK)
    {
        uint32_t n = OTA_TEST_LEN - off;

        if (n > OTA_CHUNK)
        {
            n = OTA_CHUNK;
        }
        bsp_flash_read(ADDR_APP_A + off, buf, n);
        crc = crc32_update(crc, buf, n);
    }
    crc = crc32_end(crc);
    printf("      CRC32 = 0x%08X\r\n", (unsigned)crc);

    /*--------------------------------------------------------------------------
     * 2. 构造固件头
     *------------------------------------------------------------------------*/
    (void)memset(&hdr, 0, sizeof(hdr));
    hdr.magic      = FW_MAGIC;
    hdr.version    = OTA_TEST_VERSION;
    hdr.length     = OTA_TEST_LEN;
    hdr.crc32      = crc;
    hdr.app_base   = ADDR_APP_A;
    hdr.build_time = 0x5F000000UL;

    printf("[2/5] 固件头: magic=0x%08X ver=0x%08X len=%lu crc=0x%08X\r\n",
           (unsigned)hdr.magic, (unsigned)hdr.version,
           (unsigned long)hdr.length, (unsigned)hdr.crc32);

    /*--------------------------------------------------------------------------
     * 3. 擦 B 区，写头 + 写数据
     *------------------------------------------------------------------------*/
    printf("[3/5] 擦 B 区（S7+S8，约 2.2 秒）……\r\n");
    if (bsp_flash_erase_sector(SECTOR_APP_B) != 0)
    {
        printf("      ★ 擦 S7 失败，停止\r\n");
        for (;;)
        {
            Delay_ms(2000U);
        }
    }
    if (bsp_flash_erase_sector(SECTOR_APP_B + 1U) != 0)
    {
        printf("      ★ 擦 S8 失败，停止\r\n");
        for (;;)
        {
            Delay_ms(2000U);
        }
    }

    printf("      写固件头 ……\r\n");
    if (bsp_flash_write(ADDR_APP_B, &hdr, FW_HEADER_SIZE) != 0)
    {
        printf("      ★ 写头失败，停止\r\n");
        for (;;)
        {
            Delay_ms(2000U);
        }
    }

    printf("      写数据 %lu 字节 ……\r\n", (unsigned long)OTA_TEST_LEN);
    for (off = 0U; off < OTA_TEST_LEN; off += OTA_CHUNK)
    {
        uint32_t n = OTA_TEST_LEN - off;

        if (n > OTA_CHUNK)
        {
            n = OTA_CHUNK;
        }
        bsp_flash_read(ADDR_APP_A + off, buf, n);
        if (bsp_flash_write(ADDR_APP_B + FW_HEADER_SIZE + off, buf, n) != 0)
        {
            printf("      ★ 写数据失败，偏移 %lu\r\n", (unsigned long)off);
            for (;;)
            {
                Delay_ms(2000U);
            }
        }
    }

    /*--------------------------------------------------------------------------
     * 4. 用 Bootloader 的同一套逻辑自检 B 区
     *    如果能通过，说明 Bootloader 那边也会通过
     *------------------------------------------------------------------------*/
    printf("\r\n[4/5] fw_verify 自检 B 区 ……\r\n");
    fst = fw_verify(ADDR_APP_B, SIZE_APP_SLOT, ADDR_APP_A, &hdr);

    printf("      verify = %s\r\n", fw_status_str(fst));

    if (fst != FW_OK)
    {
        printf("      ★ 自检失败，不置升级标志（否则 Bootloader 会拒绝搬运）\r\n");
        for (;;)
        {
            Delay_ms(2000U);
        }
    }

    /*--------------------------------------------------------------------------
     * 5. 置升级标志
     *------------------------------------------------------------------------*/
    printf("[5/5] 置 boot_flag = 0x%08X ……\r\n", (unsigned)BOOT_FLAG_UPDATE);

    if (param_load(&p) != 0)
    {
        param_defaults(&p);
    }
    p.boot_flag = BOOT_FLAG_UPDATE;
    if (param_save(&p) != 0)
    {
        printf("      ★ param_save 失败，停止\r\n");
        for (;;)
        {
            Delay_ms(2000U);
        }
    }

    /* 回读确认 */
    if (param_load(&p) == 0)
    {
        printf("      参数区已就绪: flag=0x%08X\r\n", (unsigned)p.boot_flag);
    }

    printf("\r\n======================================================\r\n");
    printf("  ★ 准备就绪！现在按一次【复位键】\r\n");
    printf("======================================================\r\n");
    printf("  预期看到 Bootloader 输出：\r\n");
    printf("    [upgrade] 检测到 boot_flag = UPDATE\r\n");
    printf("    [ota] 校验 B 区 … → OK\r\n");
    printf("    [ota] 擦 A 区 S5 … S6 …\r\n");
    printf("    [ota] 搬运 %lu 字节 …\r\n", (unsigned long)OTA_TEST_LEN);
    printf("    [ota] A 区 CRC = 0x%08X  OK 一致\r\n", (unsigned)crc);
    printf("    [upgrade] ★ 搬运成功 … → 跳转\r\n");
    printf("  然后本 DIAG 15 会再打印一次（说明新固件跑起来了）\r\n\r\n");

    for (;;)
    {
        Delay_ms(2000U);
        printf("[wait] flag=0x%08X  请按复位键触发搬运\r\n",
               (unsigned)((param_load(&p) == 0) ? p.boot_flag : 0xFFFFFFFFUL));
    }
}
