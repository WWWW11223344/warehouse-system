/*==============================================================================
 * serial_port.h
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：M19 串口收发：termios 原始模式 + 非阻塞 + 超时等待
 *==============================================================================*/

#ifndef __SERIAL_PORT_H__
#define __SERIAL_PORT_H__

#include <stdint.h>
#include <stddef.h>

#include "../include/transport.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 串口层错误码，沿用 transport 的约定 */
#define SERIAL_OK              TRANSPORT_OK
#define SERIAL_ERR_PARAM       TRANSPORT_ERR_PARAM
#define SERIAL_ERR_OPEN        TRANSPORT_ERR_OPEN
#define SERIAL_ERR_IO          TRANSPORT_ERR_IO
#define SERIAL_ERR_TIMEOUT     TRANSPORT_ERR_TIMEOUT
#define SERIAL_ERR_AGAIN       TRANSPORT_ERR_AGAIN
#define SERIAL_ERR_BAUD        (-67)   /* 波特率不在白名单里 */

/* 单次写等待上限（RS485 半双工，写不能无限等） */
#define SERIAL_WRITE_TIMEOUT_MS  500U

/*==============================================================================
 * 打开串口
 *
 * 参数：
 *   dev  —— 设备节点，如 /dev/ttySAC1
 *   baud —— 波特率（9600/19200/38400/57600/115200 ...）
 *
 * 返回：fd（>=0）/ 负错误码
 *
 * 【关键：为什么必须清这些标志】
 *   不清 ICRNL，串口收到的 0x0D 会被内核改写成 0x0A，
 *   CRC 立刻全错，而现象是"线上波形正常但校验失败"，极难查。
 *   不清 OPOST，发出去的 0x0A 会被补成 0x0D 0x0A。
 *   IXON/IXOFF 是软件流控，会把 0x11/0x13 当流控字符吃掉。
 *==============================================================================*/
int serial_port_open(const char *dev, int baud);

/* 关闭。fd 非法时直接返回，不报错。 */
void serial_port_close(int fd);

/*==============================================================================
 * 读
 *
 * 返回：>0 读到的字节数；0 超时无数据；<0 负错误码
 *
 * 内部先 poll 等可读，再 read 一次：非阻塞 fd 上 read 只返回内核缓冲里
 * 已有的字节，剩下的交给 reactor 下一轮 epoll，不在这里空转。
 *==============================================================================*/
int serial_port_read(int fd, uint8_t *buf, size_t cap, int timeout_ms);

/*==============================================================================
 * 写
 *
 * 返回：>0 实际写出的字节数（可能小于 len，调用方要续写）；<0 负错误码
 *
 * ⚠️ 若是"手动收发切换"的 RS485（用 RTS/GPIO 翻方向），
 *    方向切换必须在【最后一个字节移出】之后 —— 判据是 TC 而不是 TXE。
 *    本板用 USB 转 RS485，自动方向，故只需保证字节进了内核缓冲。
 *==============================================================================*/
int serial_port_write(int fd, const uint8_t *buf, size_t len);

/* 清空内核收发缓冲（重新同步用） */
int serial_port_flush(int fd);

/* 波特率整数值 -> termios 常量；不支持返回 0 */
uint32_t serial_port_baud_const(int baud);

/*==============================================================================
 * 传输层适配：把串口接进 transport_t，供 modbus_master 统一调用
 *
 * 用法：
 *   transport_t t;
 *   serial_port_transport_init(&t, "/dev/ttySAC1");
 *   (void)transport_open(&t, NULL, 9600);
 *==============================================================================*/
void serial_port_transport_init(transport_t *t, const char *dev);

/* 串口传输操作表（kind = TRANSPORT_KIND_SERIAL） */
const transport_ops_t *serial_port_transport_ops(void);

#ifdef __cplusplus
}
#endif

#endif /* __SERIAL_PORT_H__ */
