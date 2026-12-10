/*==============================================================================
 * test_fw_ota_host.c —— 在 PC 上验证 OTA 的"镜像验收逻辑"
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : test_fw_ota_host.c —— 在 PC 上验证 OTA 的"镜像验收逻辑"
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 【为什么要这个测试】
 *   fw_verify() 是整个 OTA 的守门人：
 *     · App 收完固件后用它决定"能不能置升级标志"
 *     · Bootloader 搬运前用它决定"能不能动 A 区"
 *   它一旦有洞，要么把坏固件搬进去（变砖），要么把好固件拒掉（永远升不了）。
 *   而它又跑在板子上，出问题只能靠串口日志猜。
 *   所以这里把它搬到 PC 上跑：用真固件 + 各种被篡改的固件喂进去，看它认不认。
 *
 * 【怎么让它在 PC 上跑】
 *   fw_image.c 只通过 bsp_flash_read(addr, buf, len) 访问 Flash。
 *   下面提供一个替身：把 [0x08000000, +len) 映射到一块内存缓冲区。
 *   这样被测代码一行都不用改 —— 测的是【真实的那份实现】。
 *
 * 用法：test_fw_ota_host.exe <app.bin>
 *==============================================================================*/

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#include "fw_header.h"
#include "fw_image.h"
#include "crc32.h"
#include "bsp_flash.h"


/*----------------------------------------------------------------------------
 * 模拟 Flash 的地址空间
 *
 *   缓冲区必须覆盖到 B 区末尾，否则"把镜像放到 B 区再校验"的用例会越界：
 *     0x08000000 (IMG_BASE)  ...  0x08060000 (B 区起点)  ... + 256KB
 *   所以容量 = (B 区起点 - 基址) + 槽容量 + 一个头 + 余量 ≈ 640KB
 *   PC 上开个 640KB 的静态数组毫无压力。
 *--------------------------------------------------------------------------*/
#define IMG_BASE      0x08000000UL
#define IMG_CAP       ((ADDR_APP_B - IMG_BASE) + SIZE_APP_SLOT + FW_HEADER_SIZE + 4096UL)

static uint8_t  g_img[IMG_CAP];
static uint32_t g_img_bytes;          /* 实际写入了多少字节（其余按空白 Flash 处理） */


/*----------------------------------------------------------------------------
 * 被测代码唯一的硬件依赖：读 Flash
 * 越界一律返回 0xFF —— 和真实空白 Flash 的行为一致，
 * 这样"长度字段被写坏"的用例才能测出真实效果。
 *--------------------------------------------------------------------------*/
void bsp_flash_read(uint32_t addr, void *buf, uint32_t len)
{
    uint32_t off;

    if (addr < IMG_BASE)
    {
        (void)memset(buf, 0xFF, len);
        return;
    }

    off = addr - IMG_BASE;

    if ((off >= g_img_bytes) || ((off + len) > g_img_bytes))
    {
        (void)memset(buf, 0xFF, len);
        return;
    }

    (void)memcpy(buf, g_img + off, len);
}


static int g_pass = 0;
static int g_fail = 0;

static void check(int cond, const char *what, const char *extra)
{
    if (cond)
    {
        g_pass++;
    }
    else
    {
        g_fail++;
        (void)printf("  [FAIL] %s%s%s\n", what,
                     (extra != NULL) ? "  " : "", (extra != NULL) ? extra : "");
    }
}


/*----------------------------------------------------------------------------
 * 把镜像造在指定的 Flash 偏移上（off 是相对 IMG_BASE 的字节偏移）
 * 用例 8 要把它造在 B 区，所以偏移不是 0。
 *--------------------------------------------------------------------------*/
static void build_image_at(uint32_t off, const uint8_t *payload, uint32_t len,
                           uint32_t magic, uint32_t crc_override,
                           uint32_t app_base)
{
    fw_header_t hdr;
    uint32_t    crc;

    (void)memset(g_img, 0xFF, sizeof(g_img));

    crc = crc32_begin();
    crc = crc32_update(crc, payload, len);
    crc = crc32_end(crc);

    hdr.magic      = magic;
    hdr.version    = 0x00010203UL;      /* v1.2.3 */
    hdr.length     = len;
    hdr.crc32      = (crc_override != 0UL) ? crc_override : crc;
    hdr.app_base   = app_base;
    hdr.build_time = 0UL;
    (void)memset(hdr.reserved, 0, sizeof(hdr.reserved));

    (void)memcpy(g_img + off, &hdr, FW_HEADER_SIZE);
    (void)memcpy(g_img + off + FW_HEADER_SIZE, payload, len);
    g_img_bytes = off + FW_HEADER_SIZE + len;

    (void)printf("  镜像@0x%08X: version=0x%08X length=%lu crc32=0x%08X app_base=0x%08X\n",
                 (unsigned)(IMG_BASE + off), (unsigned)hdr.version, (unsigned long)hdr.length,
                 (unsigned)hdr.crc32, (unsigned)hdr.app_base);
}


/*----------------------------------------------------------------------------
 * 往 g_img 里造一个镜像：32 字节头 + payload（放在基址上）
 *   crc_override 传 0 表示"用 payload 的真实 CRC"
 *--------------------------------------------------------------------------*/
static void build_image(const uint8_t *payload, uint32_t len,
                        uint32_t magic, uint32_t crc_override,
                        uint32_t app_base)
{
    build_image_at(0UL, payload, len, magic, crc_override, app_base);
}


int main(int argc, char **argv)
{
    fw_header_t  hdr;
    fw_status_t  st;
    uint8_t     *payload;
    uint32_t     len;
    uint32_t     real_crc;
    FILE        *fp;

    if (argc < 2)
    {
        (void)printf("用法: %s <app.bin>\n", argv[0]);
        return 2;
    }

    fp = fopen(argv[1], "rb");
    if (fp == NULL)
    {
        (void)printf("打不开 %s\n", argv[1]);
        return 2;
    }
    (void)fseek(fp, 0, SEEK_END);
    len = (uint32_t)ftell(fp);
    (void)fseek(fp, 0, SEEK_SET);

    if ((len == 0U) || (len > SIZE_APP_SLOT))
    {
        (void)printf("bin 大小 %lu 不合法\n", (unsigned long)len);
        (void)fclose(fp);
        return 2;
    }

    payload = (uint8_t *)malloc(len);
    if (payload == NULL)
    {
        (void)fclose(fp);
        return 2;
    }
    if (fread(payload, 1, len, fp) != len)
    {
        (void)printf("读 bin 失败\n");
        (void)free(payload);
        (void)fclose(fp);
        return 2;
    }
    (void)fclose(fp);

    (void)printf("=== OTA 镜像验收逻辑 端到端测试 ===\n");
    (void)printf("  输入固件: %s  %lu 字节\n", argv[1], (unsigned long)len);

    /* 独立算一遍 CRC32，供外部交叉核对 */
    real_crc = fw_crc_region(IMG_BASE, 0U);   /* 仅为了让链接器保留符号 */
    (void)real_crc;

    /*======================================================================
     * 用例 1：合法镜像必须通过
     *====================================================================*/
    (void)printf("\n用例1 合法固件\n");
    build_image(payload, len, FW_MAGIC, 0UL, IMG_BASE);
    st = fw_verify(IMG_BASE, SIZE_APP_SLOT, IMG_BASE, &hdr);
    check(st == FW_OK, "合法镜像应返回 FW_OK", fw_status_str(st));
    check(hdr.length == len, "读出的 length 应等于 bin 长度", NULL);
    check(hdr.app_base == IMG_BASE, "读出的 app_base 应等于期望值", NULL);

    /* 把实测 CRC32 打出来，外部用 zlib.crc32 交叉核对 */
    (void)printf("  实测 payload CRC32 = 0x%08X\n", (unsigned)hdr.crc32);

    /*======================================================================
     * 用例 2：magic 被写坏（空白 Flash / 野数据）
     *====================================================================*/
    (void)printf("用例2 magic 错\n");
    build_image(payload, len, 0xDEADBEEFUL, 0UL, IMG_BASE);
    st = fw_verify(IMG_BASE, SIZE_APP_SLOT, IMG_BASE, &hdr);
    check(st == FW_ERR_MAGIC, "magic 错应返回 FW_ERR_MAGIC", fw_status_str(st));

    /*======================================================================
     * 用例 3：CRC 不符（数据被写坏 / 没写完）
     *====================================================================*/
    (void)printf("用例3 CRC 不符\n");
    build_image(payload, len, FW_MAGIC, 0x12345678UL, IMG_BASE);
    st = fw_verify(IMG_BASE, SIZE_APP_SLOT, IMG_BASE, &hdr);
    check(st == FW_ERR_CRC, "CRC 不符应返回 FW_ERR_CRC", fw_status_str(st));

    /*======================================================================
     * 用例 4：内容被改了一个字节，但头里的 CRC 还是旧的
     *        —— 这是最真实的一种损坏（写入时 bit 翻转）
     *====================================================================*/
    (void)printf("用例4 payload 改 1 字节\n");
    build_image(payload, len, FW_MAGIC, 0UL, IMG_BASE);
    g_img[FW_HEADER_SIZE + (len / 2U)] ^= 0x01U;
    st = fw_verify(IMG_BASE, SIZE_APP_SLOT, IMG_BASE, &hdr);
    check(st == FW_ERR_CRC, "改一个 bit 也必须被 CRC 抓住", fw_status_str(st));

    /*======================================================================
     * 用例 5：length = 0
     *====================================================================*/
    (void)printf("用例5 length=0\n");
    build_image(payload, len, FW_MAGIC, 0UL, IMG_BASE);
    ((fw_header_t *)g_img)->length = 0UL;
    st = fw_verify(IMG_BASE, SIZE_APP_SLOT, IMG_BASE, &hdr);
    check(st == FW_ERR_LENGTH, "length=0 应返回 FW_ERR_LENGTH", fw_status_str(st));

    /*======================================================================
     * 用例 6：length 超过槽容量（越界读的入口）
     *====================================================================*/
    (void)printf("用例6 length 超容量\n");
    build_image(payload, len, FW_MAGIC, 0UL, IMG_BASE);
    ((fw_header_t *)g_img)->length = SIZE_APP_SLOT + 1UL;
    st = fw_verify(IMG_BASE, SIZE_APP_SLOT, IMG_BASE, &hdr);
    check(st == FW_ERR_LENGTH, "length 超容量应返回 FW_ERR_LENGTH", fw_status_str(st));

    /*======================================================================
     * 用例 7：app_base 不是期望的运行地址
     *        （把给别的地址编的固件刷进来，必须拒绝）
     *
     * 构造要点：镜像必须放在【被校验的那个槽】里（B 区），
     *          但头里的 app_base 写成 0x08000000，而校验期望的是 A 区。
     *          两者不一致 → 必须在算 CRC 之前就报 ADDRESS。
     *          CRC 这里用的是真值，所以"通过"只可能来自 ADDRESS 检查放行。
     *====================================================================*/
    (void)printf("用例7 app_base 错\n");
    build_image_at(ADDR_APP_B - IMG_BASE, payload, len, FW_MAGIC, 0UL, 0x08000000UL);
    st = fw_verify(ADDR_APP_B, SIZE_APP_SLOT, ADDR_APP_A, &hdr);
    check(st == FW_ERR_ADDRESS, "app_base 不匹配应返回 FW_ERR_ADDRESS", fw_status_str(st));

    /*======================================================================
     * 用例 8：真正部署时的地址组合
     *        B 区 0x08060000 收镜像，期望运行在 A 区 0x08020000
     *        这里把镜像真的造在 B 区的偏移上，确认地址换算是通的
     *        然后再模拟"搬完"，确认搬过去的 CRC32 对得上
     *====================================================================*/
    (void)printf("用例8 B区(0x08060000) -> A区(0x08020000)\n");
    {
        uint32_t move_off = ADDR_APP_B - IMG_BASE;   /* 0x00060000 */
        uint32_t crc_after;

        build_image_at(move_off, payload, len, FW_MAGIC, 0UL, ADDR_APP_A);

        st = fw_verify(ADDR_APP_B, SIZE_APP_SLOT, ADDR_APP_A, &hdr);
        check(st == FW_OK, "B 区镜像应校验通过", fw_status_str(st));
        check(hdr.app_base == ADDR_APP_A, "app_base 应为 A 区地址", NULL);

        /* 模拟 Bootloader 的搬运：把 B 区的【数据部分】拷到 A 区起点，
         * 跳过 32 字节头 —— A 区必须是裸镜像。 */
        (void)memmove(g_img, g_img + move_off + FW_HEADER_SIZE, len);
        g_img_bytes = len;

        crc_after = fw_crc_region(IMG_BASE, len);
        check(crc_after == hdr.crc32, "搬到 A 区后 CRC32 应与头里一致", NULL);

        /* 顺手验证 A 区裸镜像的前两个字是不是合法向量表
         * —— 这一步正是 jump_check() 在板子上做的事 */
        {
            uint32_t msp = *(volatile uint32_t *)(g_img);
            uint32_t pc  = *(volatile uint32_t *)(g_img + 4U);

            (void)printf("  A 区向量表: MSP=0x%08X PC=0x%08X\n",
                         (unsigned)msp, (unsigned)pc);
            check((msp >= 0x20000000UL) && (msp <= 0x20020000UL),
                  "裸镜像第 0 字应是 SRAM 内的初始 MSP", NULL);
            check((pc >= ADDR_APP_A) && (pc < (ADDR_APP_A + SIZE_APP_SLOT)),
                  "裸镜像第 1 字应落在 A 区（Reset_Handler）", NULL);
            check((pc & 1UL) != 0UL, "Reset_Handler 的 Thumb 位必须为 1", NULL);
        }
    }

    (void)printf("\n=== 通过 %d 项，失败 %d 项 ===\n", g_pass, g_fail);
    (void)free(payload);
    return (g_fail == 0) ? 0 : 1;
}
