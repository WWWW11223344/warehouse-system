/*==============================================================================
 * serial_port.c
 *
 * 所属：tools/modbus_simulator/ · PC 侧工具
 * 作用：串口封装实现（Linux termios / Windows Win32）
 *
 * 【★ 最容易踩的坑：Linux 下必须把"行式加工"全关掉】
 *   termios 默认带 ICRNL/OPOST 等加工：
 *     ICRNL —— 收到的 0x0D 被改写成 0x0A
 *     OPOST —— 发出的 0x0A 被改写成 0x0D 0x0A
 *   Modbus RTU 是二进制协议，0x0D/0x0A 在 CRC 里随时会出现。
 *   只要漏关一项，CRC 就会"偶尔错"，而且错得毫无规律 —— 极难查。
 *   所以下面把这些标志逐一清掉，并且【不用 cfmakeraw 的默认值】图省事。
 *==============================================================================*/

#include <stdio.h>
#include <string.h>
#include "serial_port.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <termios.h>
#endif


/*==============================================================================
 * 支持的波特率列表
 *==============================================================================*/
static const uint32_t s_baud_list[5] = { 9600U, 19200U, 38400U, 57600U, 115200U };

int serial_baud_supported(uint32_t baud)
{
    for (int i = 0; i < 5; i++) {
        if (s_baud_list[i] == baud) {
            return 1;
        }
    }
    return 0;
}

#ifndef _WIN32
/*==============================================================================
 * Linux：波特率 → termios 的 speed_t
 *
 * 为什么要查表而不是用 B9600 直接算：
 *   speed_t 的取值是平台相关的宏，不是数字，只能逐个映射。
 *==============================================================================*/
static int baud_to_speed(uint32_t baud, speed_t *out)
{
    switch (baud) {
    case 9600U:   *out = B9600;   return 0;
    case 19200U:  *out = B19200;  return 0;
    case 38400U:  *out = B38400;  return 0;
    case 57600U:  *out = B57600;  return 0;
    case 115200U: *out = B115200; return 0;
    default:      return -1;
    }
}
#endif


/*==============================================================================
 * 打开串口
 *==============================================================================*/
int serial_open(serial_port_t *sp, const char *dev, uint32_t baud)
{
    if (sp == NULL || dev == NULL) {
        return -1;
    }
    memset(sp, 0, sizeof(*sp));
    sp->baud = baud;
    snprintf(sp->name, sizeof(sp->name), "%s", dev);

    if (!serial_baud_supported(baud)) {
        fprintf(stderr, "错误：不支持的波特率 %u（支持 9600/19200/38400/57600/115200）\n",
                (unsigned)baud);
        return -2;
    }

#ifdef _WIN32
    /* ---- Windows ----
     * ★ 大于 COM9 的端口必须写成 "\\\\.\\COM10" 这种形式，
     *   直接写 "COM10" 会被当成文件名，CreateFile 一定失败。 */
    char path[80];
    if (strncmp(dev, "\\\\.\\", 4) == 0) {
        snprintf(path, sizeof(path), "%s", dev);
    } else {
        snprintf(path, sizeof(path), "\\\\.\\%s", dev);
    }

    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                           0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "错误：打不开串口 %s（GetLastError=%lu）\n",
                path, (unsigned long)GetLastError());
        fprintf(stderr, "      检查：端口是否存在、是否被别的程序（串口助手等）占用\n");
        return -3;
    }
    sp->handle = (void *)h;

    DCB dcb;
    memset(&dcb, 0, sizeof(dcb));
    dcb.DCBlength = sizeof(dcb);
    if (GetCommState(h, &dcb) == 0) {
        fprintf(stderr, "错误：GetCommState 失败\n");
        serial_close(sp);
        return -4;
    }
    dcb.BaudRate      = baud;
    dcb.ByteSize      = 8;
    dcb.Parity        = NOPARITY;
    dcb.StopBits      = ONESTOPBIT;
    dcb.fBinary       = TRUE;
    dcb.fParity       = FALSE;
    dcb.fOutxCtsFlow  = FALSE;      /* ★ 不用流控：RS485 上流控会挡住数据 */
    dcb.fOutxDsrFlow  = FALSE;
    dcb.fDtrControl   = DTR_CONTROL_ENABLE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fOutX         = FALSE;
    dcb.fInX          = FALSE;
    dcb.fRtsControl   = RTS_CONTROL_ENABLE;
    dcb.fAbortOnError = FALSE;
    if (SetCommState(h, &dcb) == 0) {
        fprintf(stderr, "错误：SetCommState 失败（GetLastError=%lu）\n",
                (unsigned long)GetLastError());
        serial_close(sp);
        return -5;
    }

    /* ★ 非阻塞读的关键：把读超时全设成 0，ReadFile 会立刻返回已到的字节 */
    COMMTIMEOUTS to;
    memset(&to, 0, sizeof(to));
    to.ReadIntervalTimeout         = MAXDWORD;
    to.ReadTotalTimeoutMultiplier  = 0;
    to.ReadTotalTimeoutConstant    = 0;
    to.WriteTotalTimeoutMultiplier = 0;
    to.WriteTotalTimeoutConstant   = 1000;
    (void)SetCommTimeouts(h, &to);

    (void)PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
    sp->opened = 1;
    return 0;

#else
    /* ---- Linux ---- */
    int fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        fprintf(stderr, "错误：打不开串口 %s（%s）\n", dev, strerror(errno));
        fprintf(stderr, "      检查：设备存在吗？在 dialout 组里吗？(sudo usermod -aG dialout $USER)\n");
        return -3;
    }
    sp->fd = fd;

    struct termios tty;
    if (tcgetattr(fd, &tty) != 0) {
        fprintf(stderr, "错误：tcgetattr 失败（%s）\n", strerror(errno));
        serial_close(sp);
        return -4;
    }

    /* ★★ 输入加工全部关掉：否则 0x0D 会被改写成 0x0A，CRC 全错 */
    tty.c_iflag &= (tcflag_t)~(ICRNL | INLCR | IGNCR | IXON | IXOFF |
                               ISTRIP | INPCK | BRKINT | PARMRK);
    /* ★ 输出加工也要关：否则发出的 0x0A 会变成 0x0D 0x0A */
    tty.c_oflag &= (tcflag_t)~OPOST;
    /* ★ 关掉规范模式/回显/信号：串口是二进制流，不是终端 */
    tty.c_lflag &= (tcflag_t)~(ICANON | ECHO | ECHOE | ECHOK | ECHONL | ISIG | IEXTEN);

    /* 8N1 + 不使用流控 */
    tty.c_cflag &= (tcflag_t)~(CSIZE | PARENB | CSTOPB);
#ifdef CRTSCTS
    tty.c_cflag &= (tcflag_t)~CRTSCTS;
#endif
    tty.c_cflag |= (CS8 | CREAD | CLOCAL);

    /* ★ VMIN=0 + VTIME=0 → read() 立刻返回，不阻塞主循环 */
    tty.c_cc[VMIN]  = 0;
    tty.c_cc[VTIME] = 0;

    speed_t spd = B9600;
    if (baud_to_speed(baud, &spd) != 0) {
        serial_close(sp);
        return -2;
    }
    (void)cfsetispeed(&tty, spd);
    (void)cfsetospeed(&tty, spd);

    if (tcsetattr(fd, TCSANOW, &tty) != 0) {
        fprintf(stderr, "错误：tcsetattr 失败（%s）\n", strerror(errno));
        serial_close(sp);
        return -5;
    }
    (void)tcflush(fd, TCIOFLUSH);
    sp->opened = 1;
    return 0;
#endif
}


/*==============================================================================
 * 关闭
 *==============================================================================*/
void serial_close(serial_port_t *sp)
{
    if (sp == NULL || sp->opened == 0) {
        return;
    }
#ifdef _WIN32
    if (sp->handle != NULL) {
        (void)CloseHandle((HANDLE)sp->handle);
        sp->handle = NULL;
    }
#else
    if (sp->fd >= 0) {
        (void)close(sp->fd);
        sp->fd = -1;
    }
#endif
    sp->opened = 0;
}


/*==============================================================================
 * 写全部字节
 *
 * ★ 半双工 RS485 的时序由驱动/硬件负责；
 *   这里只保证"写完了才返回"，返回后调用方才会去接收。
 *==============================================================================*/
int serial_write_all(serial_port_t *sp, const uint8_t *data, size_t len)
{
    if (sp == NULL || data == NULL || sp->opened == 0) {
        return -1;
    }
#ifdef _WIN32
    size_t sent = 0U;
    while (sent < len) {
        DWORD n = 0U;
        if (WriteFile((HANDLE)sp->handle, data + sent, (DWORD)(len - sent), &n, NULL) == 0) {
            return -2;
        }
        if (n == 0U) {
            break;                  /* 写不进去，避免死循环 */
        }
        sent += (size_t)n;
    }
    return (sent == len) ? 0 : -2;
#else
    size_t sent = 0U;
    while (sent < len) {
        ssize_t n = write(sp->fd, data + sent, len - sent);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                continue;
            }
            return -2;
        }
        sent += (size_t)n;
    }
    return 0;
#endif
}


/*==============================================================================
 * 非阻塞读
 *==============================================================================*/
int serial_read(serial_port_t *sp, uint8_t *buf, size_t cap)
{
    if (sp == NULL || buf == NULL || sp->opened == 0 || cap == 0U) {
        return -1;
    }
#ifdef _WIN32
    /* 先问一句"输入队列里有多少字节"，避免对空口做 ReadFile */
    COMSTAT st;
    DWORD   errs = 0U;
    if (ClearCommError((HANDLE)sp->handle, &errs, &st) == 0) {
        return -2;
    }
    if (st.cbInQue == 0U) {
        return 0;
    }
    DWORD want = (DWORD)cap;
    if ((DWORD)st.cbInQue < want) {
        want = st.cbInQue;
    }
    DWORD got = 0U;
    if (ReadFile((HANDLE)sp->handle, buf, want, &got, NULL) == 0) {
        return -2;
    }
    return (int)got;
#else
    ssize_t n = read(sp->fd, buf, cap);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;               /* 没有数据，不是错误 */
        }
        return -2;
    }
    return (int)n;
#endif
}


/*==============================================================================
 * 冲掉收发缓冲
 *==============================================================================*/
void serial_flush(serial_port_t *sp)
{
    if (sp == NULL || sp->opened == 0) {
        return;
    }
#ifdef _WIN32
    (void)PurgeComm((HANDLE)sp->handle, PURGE_RXCLEAR | PURGE_TXCLEAR);
#else
    (void)tcflush(sp->fd, TCIOFLUSH);
#endif
}
