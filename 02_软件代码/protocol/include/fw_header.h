/*==============================================================================
 * fw_header.h
 *
 * 所属：protocol/ · 协议层（唯一真源：PC 打包工具 / 网关 / STM32 三方共用）
 * 作用：固件镜像头格式（32 字节）+ 校验状态码
 *
 * 【为什么固件头必须放协议层】
 *   同一个 32 字节结构有三方要完全一致：
 *     ① PC 打包工具 —— 给 bin 加头、算 CRC、生成 .fw 镜像
 *     ② 网关        —— 收到固件先自检，避免把坏镜像转发给 STM32
 *     ③ STM32       —— Bootloader 搬运前最后一道校验
 *   三处各写一份必然不一致（这是最难查的 bug），所以只留一份，谁都 include 它。
 *
 * 【为什么头放在数据之前，而不是之后】
 *   Bootloader 上电只做一件事：尽快判断"B 区里有没有好固件"。
 *   头在最前面 → 读 32 字节就能排除"空白 Flash / 野数据"，连 CRC 都不用算。
 *   头在末尾 → 必须先读完整个镜像才知道长度，白等几秒。
 *
 * 【镜像布局】
 *   地址                内容
 *   base + 0             fw_header_t（32 字节）
 *   base + 32            固件数据（.bin 的原始内容，长度 = hdr.length）
 *   base + 32 + length   后面可能是 0xFF（未用），Bootloader 不看
 *==============================================================================*/

#ifndef __FW_HEADER_H__
#define __FW_HEADER_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 魔数：ASCII "FWH1"。用可读单词便于在串口/调试器里一眼认出 */
#define FW_MAGIC            0x46574831UL   /* "FWH1" */

/* 头长度（固定 32 字节，必须是 4 的倍数，Flash 按字写） */
#define FW_HEADER_SIZE      32U

/* 校验结果 */
typedef enum
{
    FW_OK           =  0,   /* 镜像合法，可以搬运 */
    FW_ERR_PARAM    = -1,   /* 入参非法（空指针 / 槽太小） */
    FW_ERR_MAGIC    = -2,   /* magic 不对：空白 Flash 或野数据 */
    FW_ERR_LENGTH   = -3,   /* length 为 0 或超过槽容量 */
    FW_ERR_ADDRESS  = -4,   /* app_base 不是期望的运行地址（防止搬错位置） */
    FW_ERR_CRC      = -5    /* CRC 不匹配：数据被写坏或没写完 */
} fw_status_t;

/* 固件头，共 32 字节 */
typedef struct
{
    uint32_t magic;        /* +0  必须是 FW_MAGIC */
    uint32_t version;      /* +4  主<<16 | 次<<8 | 修订，如 0x00010203 = v1.2.3 */
    uint32_t length;       /* +8  固件数据长度（★ 不含 32 字节头） */
    uint32_t crc32;        /* +12 固件数据的 CRC32（★ 不含头） */
    uint32_t app_base;     /* +16 该固件期望运行的地址，必须是 APP 区起始 */
    uint32_t build_time;   /* +20 打包时间（Unix 秒，可为 0） */
    uint8_t  reserved[8];  /* +24..+31 保留，填 0 */
} fw_header_t;             /* == 32 字节 */

/* 状态码转可读字符串（日志/串口打印用） */
const char *fw_status_str(fw_status_t st);

#ifdef __cplusplus
}
#endif

#endif /* __FW_HEADER_H__ */
