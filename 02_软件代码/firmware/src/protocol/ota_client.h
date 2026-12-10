/*==============================================================================
 * ota_client.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : OTA 客户端 —— 通过 Modbus 私有功能码接收新固件到 B 区
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/protocol/（依赖 bsp_flash，所以不放纯协议层）
 * 作用：OTA 客户端 —— 通过 Modbus 私有功能码接收新固件到 B 区
 *
 * 【私有功能码】
 *   Modbus 规范把 0x41~0x48 保留给用户自定义，本项目用其中 4 个：
 *     0x41 OTA_BEGIN  开始会话：擦 B 区、写固件头
 *     0x42 OTA_DATA   写一片数据
 *     0x43 OTA_END    结束：校验整包 → 置升级标志
 *     0x44 OTA_QUERY  查询进度（网关断线重连后用来续传判断）
 *
 * 【会话状态放 RAM，掉电即丢】
 *   简化设计：掉电后网关必须从头再传一遍。
 *   真正的续传需要把 written 持久化到参数区，本项目不做（够用）。
 *
 * 【★ 擦除期间应答会超时】
 *   BEGIN 要擦 B 区两个扇区（约 2.4 秒），END 要保存参数区（约 0.7 秒）。
 *   这两帧的响应时间远超普通 Modbus 的 500ms 超时，
 *   所以【网关侧必须对 0x41 / 0x43 用长超时（建议 5 秒）】。
 *==============================================================================*/

#ifndef __OTA_CLIENT_H__
#define __OTA_CLIENT_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 私有功能码 ---- */
#define OTA_FC_BEGIN     0x41U
#define OTA_FC_DATA      0x42U
#define OTA_FC_END       0x43U
#define OTA_FC_QUERY     0x44U

/* 单帧最大数据长度。128 是 4 的倍数（保证 Flash 写入地址始终对齐） */
#define OTA_CHUNK_MAX    128U

/* ---- 状态码（同时作为 Modbus 响应里的 status 字节） ---- */
typedef enum
{
    OTA_CLI_OK         = 0,
    OTA_CLI_ERR_STATE  = 1,   /* 会话状态不对（没 BEGIN 就 DATA） */
    OTA_CLI_ERR_OFFSET = 2,   /* 偏移不连续 / 未 4 字节对齐 */
    OTA_CLI_ERR_LEN    = 3,   /* 长度非法 */
    OTA_CLI_ERR_FLASH  = 4,   /* 擦除或写入失败 */
    OTA_CLI_ERR_CRC    = 5    /* END 时整包 CRC 不匹配 */
} ota_cli_status_t;

/* ---- 会话状态 ---- */
typedef enum
{
    OTA_ST_IDLE      = 0,     /* 空闲 */
    OTA_ST_RECEIVING = 1,     /* 正在收分片 */
    OTA_ST_READY     = 2      /* 已置升级标志，等复位 */
} ota_state_t;

/* 清零会话（上电时自动为 0，一般不用手动调） */
void ota_client_init(void);

/* 0x41：开始。total_len 不含 32 字节固件头 */
int ota_client_begin(uint32_t total_len, uint32_t expect_crc32,
                     uint32_t version);

/* 0x42：写一片。next_offset 传出下一片应该用的偏移 */
int ota_client_data(uint32_t offset, const uint8_t *data, uint8_t len,
                    uint32_t *next_offset);

/* 0x43：结束。校验通过则置 boot_flag=UPDATE 并返回 OK */
int ota_client_end(uint32_t *actual_crc32);

/* 0x44：查询进度 */
void ota_client_get(uint8_t *state, uint32_t *total_len, uint32_t *written);

/*------------------------------------------------------------------------------
 * 复位请求（0x43 成功后置位）
 *
 * 【为什么复位不放在 ota_client_end 里】
 *   END 成功之后【必须先把响应帧发给主站】，主站才知道"升级已受理"。
 *   如果在 end() 里直接 NVIC_SystemReset()，响应还没发出去板子就重启了，
 *   主站只会看到超时然后无脑重传 —— 于是每次都显示"失败"，
 *   但实际每次都成功了。这种 bug 极难查。
 *
 *   所以职责拆开：
 *     ota_client_end()      —— 只置标志，不动电源
 *     调用方（task_modbus） —— 把响应发完，再调 take_reset() 并复位
 *
 * 【返回】1 = 需要复位（只返回一次，读走即清）；0 = 不需要
 *---------------------------------------------------------------------------*/
int ota_client_take_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* __OTA_CLIENT_H__ */
