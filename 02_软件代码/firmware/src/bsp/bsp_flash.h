/*==============================================================================
 * bsp_flash.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : Flash 分区定义 + 扇区擦除/写入 + 参数区读写
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/bsp/ · 板级支持（严禁出现业务词）
 * 作用：Flash 分区定义 + 扇区擦除/写入 + 参数区读写
 *
 * 【为什么需要参数区】
 *   参数区是 Bootloader 与 App 之间唯一的通信渠道：
 *     App 想升级 → 写参数区 boot_flag=待升级 → 软复位
 *     Bootloader → 读参数区 → 知道要搬运 → 搬完清标志
 *   没有它，Bootloader 没法区分"正常上电"和"刚下载完新固件"。
 *
 * 【★ 本文件的宏 Bootloader 与 App 必须完全一致】
 *   两个工程各自 include 同一份头文件，保证分区只有一处定义。
 *   这跟 protocol/ 里 CRC 与编解码"唯一真源"是同一个思路。
 *==============================================================================*/

#ifndef __BSP_FLASH_H__
#define __BSP_FLASH_H__

#include <stdint.h>
#include "stm32f4xx_flash.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 一、Flash 分区表（STM32F407ZGT6，1MB = 1024KB）
 *
 * F407 的扇区是 16K / 64K / 128K 混合，不能随便切，必须落在扇区边界上：
 *   S0..S3  16KB x4  = 64KB   0x08000000 ~ 0x0800FFFF
 *   S4      64KB            0x08010000 ~ 0x0801FFFF
 *   S5,S6   128KB x2 = 256KB  0x08020000 ~ 0x0805FFFF
 *   S7,S8   128KB x2 = 256KB  0x08060000 ~ 0x0809FFFF
 *   S9..S11 128KB x3 = 384KB  0x080A0000 ~ 0x080FFFFF
 *==============================================================================*/

#define ADDR_BOOT          0x08000000UL   /* S0-S3 · Bootloader 常驻 */
#define ADDR_PARAM         0x08010000UL   /* S4    · 参数区（整扇区独占） */
#define ADDR_APP_A         0x08020000UL   /* S5-S6 · App 运行区 */
#define ADDR_APP_B         0x08060000UL   /* S7-S8 · App 暂存区（升级时收分片） */

#define SIZE_BOOT          0x00010000UL   /* 64KB  */
#define SIZE_PARAM         0x00010000UL   /* 64KB  */
#define SIZE_APP_SLOT      0x00040000UL   /* 256KB */

/* 扇区号（新固件永远只往 A 区搬，所以 App 的链接地址是固定的 ADDR_APP_A） */
#define SECTOR_PARAM       FLASH_Sector_4
#define SECTOR_APP_A       FLASH_Sector_5   /* A 占 S5+S6，起始 S5 */
#define SECTOR_APP_B       FLASH_Sector_7   /* B 占 S7+S8，起始 S7 */

/*==============================================================================
 * 二、参数块（64 字节，正好一个字对齐）
 *==============================================================================*/

#define PARAM_MAGIC        0x57415245UL   /* "WARE" */
#define BOOT_FLAG_NORMAL   0x00000000UL   /* 正常启动 */
#define BOOT_FLAG_UPDATE   0xA5A5A5A5UL   /* ★ 待升级：Bootloader 看到它就开始搬运 */

typedef struct
{
    uint32_t magic;         /* 必须等于 PARAM_MAGIC，否则整块视为无效 */
    uint32_t boot_flag;     /* BOOT_FLAG_NORMAL / BOOT_FLAG_UPDATE */
    uint32_t fw_len;        /* B 区固件总长（含 32 字节固件头） */
    uint32_t fw_crc32;      /* B 区整段 CRC32（App 算好写进来，Bootloader 复核） */
    uint32_t fw_version;    /* 主<<16 | 次<<8 | 修订 */
    uint32_t retry_cnt;     /* 搬运/启动失败重试计数，防无限重启 */
    uint32_t reserved[9];   /* 填满 64 字节，给将来留位置（不要删，会改变 crc 覆盖范围） */
    uint32_t crc;           /* 本结构体（不含本字段）的 CRC32 */
} param_t;                  /* == 64 字节 */

/*==============================================================================
 * 三、接口
 *==============================================================================*/

/* 擦除 1 个扇区。返回 0 成功，-1 失败 */
int bsp_flash_erase_sector(uint32_t sector);

/* 擦除连续的 count 个扇区（Bootloader 搬 A 区时用） */
int bsp_flash_erase_sectors(uint32_t first_sector, uint32_t count);

/* 按字写入。addr 必须 4 字节对齐；尾部不足 4 字节补 0xFF */
int bsp_flash_write(uint32_t addr, const void *buf, uint32_t len);

/* 读（Flash 是内存映射的，本质是 memcpy，封装只为语义清晰） */
void bsp_flash_read(uint32_t addr, void *buf, uint32_t len);

/* 参数区：读成功返回 0；magic 错或 crc 错返回 -1（此时 out 里是原始内容，别直接用） */
int  param_load(param_t *out);

/* 参数区：先擦 S4 再写。★ 会花约 0.7 秒（擦 64KB 扇区），别在中断里调 */
int  param_save(const param_t *in);

/* 填默认值（不写 Flash，只填内存） */
void param_defaults(param_t *out);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_FLASH_H__ */
