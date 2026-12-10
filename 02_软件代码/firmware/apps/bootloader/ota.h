/*==============================================================================
 * ota.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 把 B 区暂存的镜像搬到 A 区并校验
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/bootloader/
 * 作用：把 B 区暂存的镜像搬到 A 区并校验
 *
 * 【三段式保护（核心设计）】
 *   ① 先校验 B 区 —— 失败就【一个字节都不动 A 区】，直接跳旧 App
 *   ② 校验通过才擦 A 区（S5 + S6，约 2.2 秒）
 *   ③ 搬完再校验 A 区 CRC —— 和 B 区头里的 crc32 比对
 *
 *   为什么 ① 必须在 ② 前面：
 *     擦除是不可逆的。如果先擦再看，B 区坏了就把旧 App 也毁了 → 变砖。
 *     顺序反过来，最坏情况只是"多花 2 秒又退回去"，A 区完好。
 *==============================================================================*/

#ifndef __OTA_H__
#define __OTA_H__

#include <stdint.h>
#include "bsp_flash.h"
#include "fw_header.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    OTA_OK            =  0,   /* 搬运成功，可以跳新 App */
    OTA_ERR_VERIFY    = -1,   /* B 区镜像无效（magic/长度/地址/CRC）→ A 区未动 */
    OTA_ERR_ERASE     = -2,   /* 擦 A 区失败 → A 区已不可用 */
    OTA_ERR_WRITE     = -3,   /* 搬运写入失败 → A 区已不可用 */
    OTA_ERR_CRC       = -4    /* 搬完校验不一致 → A 区已不可用 */
} ota_status_t;

/* 状态码转可读字符串 */
const char *ota_str(ota_status_t st);

/*------------------------------------------------------------------------------
 * 执行搬运
 *
 * 入参 p：当前参数区内容（读 fw_len 等用于日志）
 * 出参 p：成功时把固件头里的 version/len/crc32 回填进去（由调用方保存）
 *
 * 返回 OTA_OK 表示 A 区已经是新固件
 *------------------------------------------------------------------------------*/
ota_status_t ota_apply(param_t *p);

#ifdef __cplusplus
}
#endif

#endif /* __OTA_H__ */
