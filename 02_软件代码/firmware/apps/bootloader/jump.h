/*==============================================================================
 * jump.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 从 Bootloader 跳到 App
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/bootloader/ · Bootloader 专用
 * 作用：从 Bootloader 跳到 App
 *
 * 【为什么跳转是"6 个步骤"而不是一句函数调用】
 *   App 的假设是"我刚从复位启动"，但你现在是**从别的程序跳过来**，
 *   硬件状态完全不是复位状态：
 *     ① 中断可能开着（Bootloader 起始化过串口，NVIC 有使能位）
 *     ② SysTick 可能开着（Bootloader 用过延时）
 *     ③ VTOR 指向 Bootloader 的向量表
 *     ④ MSP 是 Bootloader 的栈
 *   任何一条没恢复，App 一开中断就跑到错误地址 —— 典型表现是"能启动但一开中断就崩"。
 *==============================================================================*/

#ifndef __JUMP_H__
#define __JUMP_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 跳转结果 */
typedef enum
{
    JUMP_OK          =  0,   /* 成功跳转（正常永不返回） */
    JUMP_ERR_SP      = -1,   /* 初始 MSP 不在 SRAM 范围内 */
    JUMP_ERR_PC      = -2,   /* Reset_Handler 不在 App 区范围内 */
    JUMP_ERR_THUMB   = -3    /* Reset_Handler 最低位不是 1（非 Thumb） */
} jump_status_t;

/* 检查 app_addr 处是否有"看起来合法"的向量表（不跳转，只判断） */
jump_status_t jump_check(uint32_t app_addr);

/* 检查 + 跳转。成功则永不返回 */
jump_status_t jump_to_app(uint32_t app_addr);

#ifdef __cplusplus
}
#endif

#endif /* __JUMP_H__ */
