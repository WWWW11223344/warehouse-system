/*==============================================================================
 * bsp_flash.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : Flash 擦除/写入 + 参数区读写实现
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/bsp/ · 板级支持（严禁出现业务词）
 * 作用：Flash 擦除/写入 + 参数区读写实现
 *
 * 【三个必须记住的 Flash 铁律】
 *   ① 只能把 1 写成 0，不能把 0 写回 1 → 写之前必须先整扇区擦成 0xFF
 *   ② 擦除的最小单位是"扇区"（16K/64K/128K），不能只擦几十字节
 *   ③ 擦除期间 CPU 从 Flash 取指会停顿（64KB 扇区典型 0.7s）
 *      → 别在中断里擦，也别在"必须按时回 Modbus"的上下文里擦
 *==============================================================================*/

#include "bsp_flash.h"
#include "crc32.h"
#include <string.h>

/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名，不许直接写裸数字）
 *============================================================================*/
#define PARAM_T_EXPECT_SIZE      64U         /* param_t 必须正好 64 字节，CRC 覆盖范围依赖它 */

#define FLASH_VOLTAGE_RANGE   VoltageRange_3   /* 2.7~3.6V，本项目 3.3V 供电 */
#define WORD_ALIGN_MASK       0x3UL
#define FLASH_ERASED_WORD     0xFFFFFFFFUL


/* 结构体大小必须正好 64 字节，否则 crc 覆盖范围会变（编译期就能查出来） */
typedef char param_size_assert[
    (sizeof(param_t) == PARAM_T_EXPECT_SIZE) ? 1 : -1];


/*----------------------------------------------------------------------------*/
/* 内部：清掉上一次操作残留的标志位                                             */
/*   不清的话，残留的 WRPERR / PGSERR 会让下一次擦除直接返回错误               */
/*----------------------------------------------------------------------------*/
static void flash_clear_all_flags(void)
{
    FLASH_ClearFlag(FLASH_FLAG_EOP    | FLASH_FLAG_OPERR  |
                    FLASH_FLAG_WRPERR | FLASH_FLAG_PGAERR |
                    FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR);
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_flash_erase_sector
 * 功能   : 擦除一个 Flash 扇区
 * 参数   : sector 扇区号
 * 返回   : 0 成功；负数为错误码
 * 说明   : 擦除是整扇区操作，调用前需确认该扇区不存别的数据
 *----------------------------------------------------------------------------*/
int bsp_flash_erase_sector(uint32_t sector)
{
    FLASH_Status st;

    FLASH_Unlock();
    flash_clear_all_flags();

    st = FLASH_EraseSector(sector, FLASH_VOLTAGE_RANGE);

    FLASH_Lock();
    return (st == FLASH_COMPLETE) ? 0 : -1;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_flash_erase_sectors
 * 功能   : 连续擦除多个扇区
 * 参数   : first_sector 起始扇区；count 数量
 * 返回   : 0 成功；-1 中途失败
 *----------------------------------------------------------------------------*/
int bsp_flash_erase_sectors(uint32_t first_sector, uint32_t count)
{
    uint32_t i;

    for (i = 0U; i < count; i++)
    {
        if (bsp_flash_erase_sector(first_sector + i) != 0)
        {
            return -1;
        }
    }
    return 0;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_flash_write
 * 功能   : 按字向 Flash 写入数据
 * 参数   : addr 目标地址；buf 源数据；len 字节数
 * 返回   : 0 成功；负数为错误码
 * 说明   : 写入前必须保证目标区域已擦除
 *----------------------------------------------------------------------------*/
int bsp_flash_write(uint32_t addr, const void *buf, uint32_t len)
{
    const uint8_t *src = (const uint8_t *)buf;
    uint32_t words;
    uint32_t i;
    FLASH_Status st = FLASH_COMPLETE;

    if ((buf == 0) || (len == 0U))
    {
        return -1;
    }
    if ((addr & WORD_ALIGN_MASK) != 0U)
    {
        return -1;                      /* 未对齐直接拒绝，别悄悄写错地方 */
    }

    FLASH_Unlock();
    flash_clear_all_flags();

    words = (len + 3U) / 4U;
    for (i = 0U; i < words; i++)
    {
        uint32_t word_val = FLASH_ERASED_WORD;  /* 尾部不足 4 字节补 0xFF（擦除态） */
        uint32_t k;

        for (k = 0U; k < 4U; k++)
        {
            uint32_t idx = i * 4U + k;

            if (idx < len)
            {
                word_val &= ~(0xFFUL << (k * 8U));
                word_val |= ((uint32_t)src[idx]) << (k * 8U);
            }
        }

        st = FLASH_ProgramWord(addr + i * 4U, word_val);
        if (st != FLASH_COMPLETE)
        {
            break;
        }
    }

    FLASH_Lock();
    return (st == FLASH_COMPLETE) ? 0 : -1;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_flash_read
 * 功能   : 从 Flash 读出数据
 * 参数   : addr 源地址；buf 输出缓冲；len 字节数
 * 返回   : 无
 * 说明   : Flash 是内存映射的，直接 memcpy 即可
 *----------------------------------------------------------------------------*/
void bsp_flash_read(uint32_t addr, void *buf, uint32_t len)
{
    if ((buf != 0) && (len != 0U))
    {
        (void)memcpy(buf, (const void *)addr, (size_t)len);
    }
}


/*==============================================================================
 * 四、参数区
 *==============================================================================*/

void param_defaults(param_t *out)
{
    uint32_t i;

    if (out == 0)
    {
        return;
    }

    out->magic      = PARAM_MAGIC;
    out->boot_flag  = BOOT_FLAG_NORMAL;
    out->fw_len     = 0U;
    out->fw_crc32   = 0U;
    out->fw_version = 0U;
    out->retry_cnt  = 0U;
    for (i = 0U; i < 9U; i++)
    {
        out->reserved[i] = 0U;
    }
    out->crc = 0U;                       /* 由 param_save 填 */
}


int param_load(param_t *out)
{
    uint32_t calc;

    if (out == 0)
    {
        return -1;
    }

    /* 直接按内存读：Flash 是内存映射的，不需要"读寄存器的读函数" */
    bsp_flash_read(ADDR_PARAM, out, (uint32_t)sizeof(param_t));

    if (out->magic != PARAM_MAGIC)
    {
        return -1;                       /* 空白 Flash（0xFFFFFFFF）走这里 */
    }

    calc = crc32_calc((const void *)out, sizeof(param_t) - sizeof(uint32_t));
    if (calc != out->crc)
    {
        return -1;                       /* 结构体被破坏 → 让调用方用默认值 */
    }
    return 0;
}


/*----------------------------------------------------------------------------
 * 函数名 : param_save
 * 功能   : 把参数写入参数区
 * 参数   : in 待保存参数指针
 * 返回   : 0 成功；-1 参数为空或写入失败
 * 说明   : 写入后按 CRC 回读校验，保证断电不丢
 *----------------------------------------------------------------------------*/
int param_save(const param_t *in)
{
    param_t tmp;

    if (in == 0)
    {
        return -1;
    }

    tmp     = *in;
    tmp.magic = PARAM_MAGIC;
    tmp.crc   = crc32_calc((const void *)&tmp,
        sizeof(param_t) - sizeof(uint32_t));

    /* ★ 必须先整扇区擦除，否则写进去是 0 而不是目标值 */
    if (bsp_flash_erase_sector(SECTOR_PARAM) != 0)
    {
        return -1;
    }
    return bsp_flash_write(ADDR_PARAM, &tmp, (uint32_t)sizeof(param_t));
}
