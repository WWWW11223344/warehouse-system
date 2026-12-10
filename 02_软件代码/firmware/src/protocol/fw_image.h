/*==============================================================================
 * fw_image.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 校验一个 Flash 槽里的固件镜像是否完整可用
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/protocol/ · 固件侧协议（依赖 bsp_flash，所以不放纯协议层）
 * 作用：校验一个 Flash 槽里的固件镜像是否完整可用
 *
 * 【和 fw_header.h 的分工】
 *   fw_header.h  —— 只是"格式"（纯数据，三端共用，平台无关）
 *   fw_image.c   —— "校验逻辑"（要读 Flash，平台相关）
 *==============================================================================*/

#ifndef __FW_IMAGE_H__
#define __FW_IMAGE_H__

#include <stdint.h>
#include "fw_header.h"

#ifdef __cplusplus
extern "C" {
#endif

/*------------------------------------------------------------------------------
 * 校验 base_addr 处的固件镜像
 *
 * 入参：
 *   base_addr        镜像起始地址（B 区 = ADDR_APP_B）
 *   slot_size        该槽容量（A/B 区都是 256KB）
 *   expect_app_base  期望的运行地址（传 ADDR_APP_A）
 *   hdr_out          输出：把读到的头原样带出（即使校验失败，方便打印诊断）
 *
 * 返回：FW_OK 表示可以搬运；其它见 fw_status_t
 *
 * ★ 即使返回失败，hdr_out 里也是从 Flash 读到的原始内容 —— 专门给诊断用。
 *------------------------------------------------------------------------------*/
/* 流式计算 Flash 某一段的 CRC32（搬运后校验 A 区用）*/
uint32_t fw_crc_region(uint32_t addr, uint32_t len);

fw_status_t fw_verify(uint32_t base_addr,
                      uint32_t slot_size,
                      uint32_t expect_app_base,
                      fw_header_t *hdr_out);

#ifdef __cplusplus
}
#endif

#endif /* __FW_IMAGE_H__ */
