/*==============================================================================
 * serial_port.c
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：M19 termios 串口：非阻塞读写 + 超时 + transport 适配
 *==============================================================================*/

#include "serial_port.h"
#include "logger.h"
#include "gateway_types.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#define SERIAL_MOD "serial"

/* 串口上下文：transport_t 的 ctx 就指向它 */
typedef struct {
    int  fd;
    char dev[48];
} serial_ctx_t;

static serial_ctx_t g_serial = { -1, { 0 } };


/*==============================================================================
 * 波特率白名单
 *
 * 用查表而不是 B9600 宏运算：Linux 上 Bxxx 是位掩码不是数值，
 * 数学换算（如 B9600*2）根本不成立，这是常见坑。
 *==============================================================================*/
typedef struct {
    int      baud;
    uint32_t flag;
} baud_entry_t;

static const baud_entry_t BAUD_TABLE[] = {
    { 1200,   B1200   },
    { 2400,   B2400   },
    { 4800,   B4800   },
    { 9600,   B9600   },   /* ★ 本项目默认 */
    { 19200,  B19200  },
    { 38400,  B38400  },
    { 57600,  B57600  },
    { 115200, B115200 },
    { 230400, B230400 }
};
#define BAUD_TABLE_COUNT (sizeof(BAUD_TABLE) / sizeof(BAUD_TABLE[0]))


uint32_t serial_port_baud_const(int baud)
{
    size_t i;

    for (i = 0U; i < BAUD_TABLE_COUNT; i++) {
        if (BAUD_TABLE[i].baud == baud) {
            return BAUD_TABLE[i].flag;
        }
    }
    return 0U;
}


/*==============================================================================
 * 打开
 *==============================================================================*/
int serial_port_open(const char *dev, int baud)
{
    struct termios tty;
    uint32_t       bflag;
    int            fd;

    if (dev == NULL || dev[0] == '\0') {
        return SERIAL_ERR_PARAM;
    }

    bflag = serial_port_baud_const(baud);
    if (bflag == 0U) {
        LOG_ERROR(SERIAL_MOD, SERIAL_ERR_BAUD, "不支持的波特率: %d", baud);
        return SERIAL_ERR_BAUD;
    }

    /* O_NOCTTY：不把串口当控制终端，否则 Ctrl-C 会从串口来
     * O_NONBLOCK：读写直接返回，靠 poll/epoll 控制节奏 */
    fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        LOG_ERROR(SERIAL_MOD, SERIAL_ERR_OPEN, "打开 %s 失败: %s", dev, strerror(errno));
        return SERIAL_ERR_OPEN;
    }

    if (tcgetattr(fd, &tty) != 0) {
        LOG_ERROR(SERIAL_MOD, SERIAL_ERR_IO, "tcgetattr 失败: %s", strerror(errno));
        (void)close(fd);
        return SERIAL_ERR_IO;
    }

    /* ★ 输入处理全清：ICRNL 会把 0x0D 改成 0x0A，CRC 必错 */
    tty.c_iflag &= (tcflag_t)~(ICRNL | INLCR | IGNCR | IXON | IXOFF | ISTRIP | BRKINT | INPCK);
    /* ★ 本地模式全清：ICANON 行缓冲会等换行，ECHO 会把收到的字节回发到总线上 */
    tty.c_lflag &= (tcflag_t)~(ICANON | ECHO | ECHOE | ECHONL | ISIG | IEXTEN);
    /* ★ 输出处理关掉：OPOST 会把 0x0A 变成 0x0D 0x0A */
    tty.c_oflag &= (tcflag_t)~(OPOST | ONLCR);
    /* 8N1 + 使能接收 + 忽略调制解调器控制线（USB 转串口没接 DCD） */
    tty.c_cflag &= (tcflag_t)~(CSIZE | PARENB | CSTOPB | CRTSCTS);
    tty.c_cflag |= (CS8 | CLOCAL | CREAD);
    /* 非阻塞 + VMIN/VTIME=0：read 立刻返回，不靠 termios 计时 */
    tty.c_cc[VMIN]  = 0;
    tty.c_cc[VTIME] = 0;

    if (cfsetispeed(&tty, bflag) != 0 || cfsetospeed(&tty, bflag) != 0) {
        LOG_ERROR(SERIAL_MOD, SERIAL_ERR_IO, "cfsetispeed/cfsetospeed 失败");
        (void)close(fd);
        return SERIAL_ERR_IO;
    }

    /* TCSANOW：立刻生效。串口上不能等输出排空再改参数（会丢掉已收数据） */
    if (tcsetattr(fd, TCSANOW, &tty) != 0) {
        LOG_ERROR(SERIAL_MOD, SERIAL_ERR_IO, "tcsetattr 失败: %s", strerror(errno));
        (void)close(fd);
        return SERIAL_ERR_IO;
    }

    (void)tcflush(fd, TCIOFLUSH);

    g_serial.fd = fd;
    (void)snprintf(g_serial.dev, sizeof(g_serial.dev), "%s", dev);

    LOG_INFO(SERIAL_MOD, GW_OK, "串口已打开: %s @ %d 8N1 raw", dev, baud);
    return fd;
}


void serial_port_close(int fd)
{
    if (fd < 0) {
        return;
    }
    (void)close(fd);
    if (g_serial.fd == fd) {
        g_serial.fd = -1;
    }
}


/*==============================================================================
 * 等可读
 *
 * 返回：1 = 可读；0 = 超时；-1 = 出错（errno 已设）
 *
 * ⚠️ POLLHUP/POLLERR 必须一起判：USB 转串口被拔掉时 epoll 会一直报
 *    POLLHUP，只判 POLLIN 会变成死循环空转。
 *==============================================================================*/
static int serial_wait_readable(int fd, int timeout_ms)
{
    struct pollfd pfd;
    int           rc;

    pfd.fd      = fd;
    pfd.events  = POLLIN;
    pfd.revents = 0;

    do {
        rc = poll(&pfd, 1U, timeout_ms);
    } while (rc < 0 && errno == EINTR);

    if (rc < 0) {
        return -1;
    }
    if (rc == 0) {
        return 0;
    }
    if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
        errno = EIO;
        return -1;
    }
    return ((pfd.revents & POLLIN) != 0) ? 1 : 0;
}


int serial_port_read(int fd, uint8_t *buf, size_t cap, int timeout_ms)
{
    int     ready;
    ssize_t n;

    if (fd < 0 || buf == NULL || cap == 0U) {
        return SERIAL_ERR_PARAM;
    }

    ready = serial_wait_readable(fd, timeout_ms);
    if (ready < 0) {
        return SERIAL_ERR_IO;
    }
    if (ready == 0) {
        return 0;               /* 超时，不是错误 */
    }

    n = read(fd, buf, cap);
    if (n > 0) {
        return (int)n;
    }
    if (n == 0) {
        return 0;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
        return SERIAL_ERR_AGAIN;   /* epoll 误报，正常 */
    }
    if (errno == EINTR) {
        return 0;
    }
    return SERIAL_ERR_IO;
}


int serial_port_write(int fd, const uint8_t *buf, size_t len)
{
    size_t  sent = 0U;
    int     waited = 0;

    if (fd < 0 || buf == NULL || len == 0U) {
        return SERIAL_ERR_PARAM;
    }

    while (sent < len) {
        ssize_t n = write(fd, buf + sent, len - sent);

        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd;
            int           rc;

            /* 发送缓冲满了：等一小段时间再续写 */
            if (waited >= (int)SERIAL_WRITE_TIMEOUT_MS) {
                return (sent > 0U) ? (int)sent : SERIAL_ERR_TIMEOUT;
            }
            pfd.fd      = fd;
            pfd.events  = POLLOUT;
            pfd.revents = 0;
            rc = poll(&pfd, 1U, 20);
            waited += 20;
            if (rc < 0 && errno != EINTR) {
                return (sent > 0U) ? (int)sent : SERIAL_ERR_IO;
            }
            continue;
        }
        return (sent > 0U) ? (int)sent : SERIAL_ERR_IO;
    }

    /* tcdrain 会阻塞到最后一个字节真正移出。
     * RS485 半双工下这很重要：不等排空就放掉总线，从站会收到残帧。 */
    (void)tcdrain(fd);
    return (int)sent;
}


int serial_port_flush(int fd)
{
    if (fd < 0) {
        return SERIAL_ERR_PARAM;
    }
    (void)tcflush(fd, TCIOFLUSH);
    return SERIAL_OK;
}


/*==============================================================================
 * transport 适配
 *==============================================================================*/

static int sp_t_open(transport_t *t, const char *uri, uint32_t baud)
{
    const char *dev;
    int         fd;

    if (t == NULL) {
        return TRANSPORT_ERR_PARAM;
    }
    dev = (uri != NULL && uri[0] != '\0') ? uri : g_serial.dev;
    if (dev == NULL || dev[0] == '\0') {
        return TRANSPORT_ERR_PARAM;
    }

    fd = serial_port_open(dev, (int)baud);
    if (fd < 0) {
        t->last_errno = errno;
        return TRANSPORT_ERR_OPEN;
    }
    t->ctx        = &g_serial;
    t->last_errno = 0;
    return TRANSPORT_OK;
}


static int sp_t_recv(transport_t *t, uint8_t *buf, size_t cap, int timeout_ms)
{
    if (t == NULL) {
        return TRANSPORT_ERR_PARAM;
    }
    if (t->ctx != NULL) {
        return serial_port_read(((serial_ctx_t *)t->ctx)->fd, buf, cap, timeout_ms);
    }
    /* ctx 为空时退回本模块的已打开句柄：
     * 调用方可能是先 serial_port_open() 拿到 fd，再由 transport 包装使用。 */
    return serial_port_read(g_serial.fd, buf, cap, timeout_ms);
}


static int sp_t_send(transport_t *t, const uint8_t *buf, size_t len)
{
    if (t == NULL) {
        return TRANSPORT_ERR_PARAM;
    }
    if (t->ctx != NULL) {
        return serial_port_write(((serial_ctx_t *)t->ctx)->fd, buf, len);
    }
    return serial_port_write(g_serial.fd, buf, len);
}


static void sp_t_close(transport_t *t)
{
    if (t == NULL) {
        return;
    }
    if (t->ctx != NULL) {
        serial_port_close(((serial_ctx_t *)t->ctx)->fd);
        t->ctx = NULL;
        return;
    }
    serial_port_close(g_serial.fd);
}


static const transport_ops_t SERIAL_OPS = {
    TRANSPORT_KIND_SERIAL,
    sp_t_open,
    sp_t_recv,
    sp_t_send,
    sp_t_close
};


const transport_ops_t *serial_port_transport_ops(void)
{
    return &SERIAL_OPS;
}


void serial_port_transport_init(transport_t *t, const char *dev)
{
    if (t == NULL) {
        return;
    }
    memset(t, 0, sizeof(*t));
    t->ops = &SERIAL_OPS;
    if (dev != NULL) {
        (void)snprintf(t->name, sizeof(t->name), "%s", dev);
        (void)snprintf(g_serial.dev, sizeof(g_serial.dev), "%s", dev);
    }
}
