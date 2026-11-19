/*==============================================================================
 * serial_port.h
 *
 * 所属：tools/modbus_simulator/ · PC 侧工具
 * 作用：串口封装（Linux 用 termios，Windows 用 Win32 API），带波特率映射
 *==============================================================================*/

#ifndef __SERIAL_PORT_H__
#define __SERIAL_PORT_H__

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 串口句柄
 *
 * handle 用 void* 是为了不让 windows.h 泄漏到头文件里（HANDLE 本身就是 void*）。
 *==============================================================================*/
typedef struct {
    void    *handle;        /* Windows: HANDLE；Linux: 不用这个字段 */
    int      fd;            /* Linux: 文件描述符；Windows: 不用 */
    uint32_t baud;
    char     name[64];
    int      opened;
} serial_port_t;

/*==============================================================================
 * 打开串口
 *
 * dev —— "COM10" / "\\\\.\\COM10" / "/dev/ttyUSB0" / "/dev/pts/3"
 * baud —— 必须是支持的波特率之一（9600/19200/38400/57600/115200）
 *
 * 返回：0 成功，负数失败（失败时已打印具体原因）
 *==============================================================================*/
int  serial_open(serial_port_t *sp, const char *dev, uint32_t baud);

void serial_close(serial_port_t *sp);

/* 写全部字节。返回 0 成功，负数失败 */
int  serial_write_all(serial_port_t *sp, const uint8_t *data, size_t len);

/*==============================================================================
 * 读一批字节（【不阻塞】）
 *
 * 返回：>0 实际读到的字节数；0 暂时没有数据（正常）；<0 出错
 *
 * ★ 必须非阻塞：主循环还要同时跑两个从站的数据漂移和主动上报，
 *   卡在 read() 上会让主动上报永远发不出去。
 *==============================================================================*/
int  serial_read(serial_port_t *sp, uint8_t *buf, size_t cap);

/* 丢掉收发缓冲里的残留（打开后、或重新同步时用） */
void serial_flush(serial_port_t *sp);

/* 波特率是否在支持列表里：支持返回 1，不支持返回 0 */
int  serial_baud_supported(uint32_t baud);

#ifdef __cplusplus
}
#endif

#endif /* __SERIAL_PORT_H__ */
