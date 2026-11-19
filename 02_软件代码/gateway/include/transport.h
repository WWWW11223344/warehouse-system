/*==============================================================================
 * transport.h
 *
 * 所属：gateway/ · GEC6818 Linux 网关
 * 作用：★ 传输层抽象：串口 / TCP / CAN 统一接口
 *
 * 一阶段只实现串口（serial_port.c 填 ops）；TCP / CAN 留给二、三阶段。
 *==============================================================================*/

#ifndef __TRANSPORT_H__
#define __TRANSPORT_H__

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 传输层错误码（gateway -60 ~ -79 段） */
#define TRANSPORT_OK           0
#define TRANSPORT_ERR_PARAM    (-60)   /* 空指针 / 非法参数 */
#define TRANSPORT_ERR_OPEN     (-61)   /* 打开失败（errno 看 last_errno） */
#define TRANSPORT_ERR_IO       (-62)   /* 读写失败 */
#define TRANSPORT_ERR_TIMEOUT  (-63)   /* 超时，没数据 */
#define TRANSPORT_ERR_AGAIN    (-64)   /* 非阻塞，暂时无数据（≠ 出错） */
#define TRANSPORT_ERR_CLOSED   (-65)   /* 对端已关闭 */
#define TRANSPORT_ERR_BUF_SMALL (-66)  /* 调用方缓冲太小 */

/* 传输类型，用于日志与诊断 */
typedef enum {
    TRANSPORT_KIND_NONE = 0,
    TRANSPORT_KIND_SERIAL,   /* 一阶段：USB 转 RS485 */
    TRANSPORT_KIND_TCP,      /* ⬜ 二阶段 */
    TRANSPORT_KIND_CAN       /* 🔷 三阶段 */
} transport_kind_t;

/* 前向声明 */
typedef struct transport transport_t;

/*==============================================================================
 * 传输层操作表
 *
 * 约定（所有实现必须遵守）：
 *   open  —— 成功返回 TRANSPORT_OK 并填好本结构的 ctx
 *   recv  —— 返回 >0 实际字节数；0 表示暂时无数据；<0 见上面错误码
 *            ⚠️ 语义和 POSIX read 不同：0 不是"对端关闭"，关闭用 TRANSPORT_ERR_CLOSED
 *   send  —— 返回 >0 实际写出的字节数（可能小于 len，调用方负责续写）
 *   close —— 幂等，重复调用不报错
 *==============================================================================*/
typedef struct {
    transport_kind_t kind;

    int  (*open)(transport_t *t, const char *uri, uint32_t baud);
    int  (*recv)(transport_t *t, uint8_t *buf, size_t cap, int timeout_ms);
    int  (*send)(transport_t *t, const uint8_t *buf, size_t len);
    void (*close)(transport_t *t);
} transport_ops_t;

/*==============================================================================
 * 传输实例
 *
 * ctx 由具体实现解释（串口放 fd，TCP 放 socket），本层不关心。
 *==============================================================================*/
struct transport {
    const transport_ops_t *ops;
    void                  *ctx;        /* 实现私有数据 */
    char                   name[32];   /* 日志用，如 "/dev/ttySAC1" */
    int                    last_errno; /* 最近一次失败的 errno 快照 */
};

/* 便捷包装：空指针保护统一在这里做 */
int  transport_open(transport_t *t, const char *uri, uint32_t baud);
int  transport_recv(transport_t *t, uint8_t *buf, size_t cap, int timeout_ms);
int  transport_send(transport_t *t, const uint8_t *buf, size_t len);
void transport_close(transport_t *t);

#ifdef __cplusplus
}
#endif

#endif /* __TRANSPORT_H__ */
