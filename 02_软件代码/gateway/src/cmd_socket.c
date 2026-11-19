/*==============================================================================
 * cmd_socket.c
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：本地命令注入实现（Unix 域 socket，短连接 + 行式 JSON）
 *
 * 【设计要点】
 *   ① 短连接：UI 每次下命令 connect → write → read → close。
 *      理由：实现简单、不会因为 UI 崩溃而留下半开连接、
 *            也不需要维护多客户端状态机。
 *
 *   ② 行式协议：一条 JSON 一行，'\n' 结束。
 *      理由：UI 侧拼字符串最简单；网关侧按行切分也最简单。
 *            命令极少（人工点按钮），性能完全不是问题。
 *
 *   ③ 极简 JSON：只扫 "key":数字 四个字段，不引 cJSON。
 *      和 mqtt_client.c 里的做法保持一致（同一个项目，同一套风格）。
 *
 *   ④ ★ 命令统一走 rule_engine_submit_cloud_cmd()：
 *      和云端 MQTT 命令完全同一条路（幂等 + 优先级队列）。
 *      来源只体现在日志的 reason 上，便于排查"这条命令谁下的"。
 *==============================================================================*/

#include "cmd_socket.h"
#include "logger.h"
#include "gateway_types.h"
#include "rule_engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/time.h>       /* struct timeval / SO_RCVTIMEO */

#define CMD_SOCK_MOD   "cmd_sock"

/* 单条请求最大长度（够了：一条命令 JSON 不到 100 字节）*/
#define CMD_SOCK_BUF          512U

/*==============================================================================
 * ★ UI 命令 id 段位
 *
 *   为什么要分段：
 *     命令 id 是【幂等键】。云端命令带的 id 是它自己编的（从 1 开始），
 *     本地规则产生的 id 从 cmd_seq 取。如果 UI 也用同一个计数器，
 *     三方撞号的概率会变大 —— 一旦撞号，后到的命令会被当成"重复"丢弃。
 *   → UI 用一个高位段位（0x40000000 起），和另外两方天然隔离。
 *==============================================================================*/
#define GW_CMD_ID_UI_BASE     0x40000000U
#define GW_CMD_ID_UI_MASK     0x00FFFFFFU   /* 段内计数器，够 1600 万条 */

/*==============================================================================
 * UI 命令自己的编号计数器
 *
 * ★ 放在本模块内部而不是 main.c：
 *   因为"UI 命令怎么编号"是这套协议的一部分，收在这里内聚性更好。
 *   计数器只增不减；如果涨到段位边界就回绕（实际跑不到）。
 *==============================================================================*/
static uint32_t s_ui_cmd_seq = 0U;

static uint32_t ui_next_cmd_id(void)
{
    s_ui_cmd_seq = (s_ui_cmd_seq + 1U) & GW_CMD_ID_UI_MASK;
    if (s_ui_cmd_seq == 0U) {
        s_ui_cmd_seq = 1U;      /* 0 保留给"没给 id"的语义 */
    }
    return GW_CMD_ID_UI_BASE | s_ui_cmd_seq;
}

/*==============================================================================
 * 极简 JSON 数字取值：找 "key" 后面的数字
 *
 * 支持 "key":123 和 "key": 123（冒号后允许空格）
 * 找到返回 0，没找到返回 -1
 *==============================================================================*/
static int json_scan_u32(const char *json, const char *key, uint32_t *out)
{
    char  pat[64];
    const char *p;

    if (json == NULL || key == NULL || out == NULL) {
        return -1;
    }

    (void)snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(json, pat);
    if (p == NULL) {
        return -1;
    }
    p += strlen(pat);

    while (*p == ' ' || *p == '\t') { p++; }
    if (*p != ':') {
        return -1;
    }
    p++;
    while (*p == ' ' || *p == '\t') { p++; }

    if (*p < '0' || *p > '9') {
        return -1;
    }

    *out = (uint32_t)strtoul(p, NULL, 10);
    return 0;
}

/*==============================================================================
 * 回一行结果给客户端
 *==============================================================================*/
static void reply(int fd, int ok, const char *msg)
{
    char buf[128];
    int  n;

    n = snprintf(buf, sizeof(buf), "{\"ok\":%d,\"msg\":\"%s\"}\n", ok, msg);
    if (n > 0) {
        (void)write(fd, buf, (size_t)n);
    }
}

/*==============================================================================
 * 创建 + 监听
 *==============================================================================*/
int cmd_socket_open(const char *path)
{
    int                fd;
    struct sockaddr_un addr;

    if (path == NULL || path[0] == '\0') {
        return -1;
    }

    /* Unix 域 socket 的路径长度有硬限制（sun_path 只有 108 字节）*/
    if (strlen(path) >= sizeof(addr.sun_path)) {
        LOG_ERROR(CMD_SOCK_MOD, GW_ERR_PARAM, "socket 路径太长: %s", path);
        return -1;
    }

    /* ★ 先删掉旧的 socket 文件：
     *   进程异常退出时文件会残留，不删的话 bind 会报 EADDRINUSE。
     *   （只能删“socket 类型的文件”，用 stat 确认过再删，避免误删普通文件）*/
    {
        struct stat st;
        if (stat(path, &st) == 0) {
            if (S_ISSOCK(st.st_mode)) {
                (void)unlink(path);
            } else {
                LOG_ERROR(CMD_SOCK_MOD, GW_ERR_IO,
                          "%s 已存在且不是 socket 文件，拒绝覆盖", path);
                return -1;
            }
        }
    }

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        LOG_ERROR(CMD_SOCK_MOD, GW_ERR_IO, "socket() 失败: %s", strerror(errno));
        return -1;
    }

    (void)memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        LOG_ERROR(CMD_SOCK_MOD, GW_ERR_IO, "bind(%s) 失败: %s", path, strerror(errno));
        (void)close(fd);
        return -1;
    }

    /* ★ 权限 0666：UI 可能以非 root 跑（板子上一般都是 root，
     *   但给宽一点省得以后换用户跑不通）*/
    (void)chmod(path, 0666);

    if (listen(fd, (int)GW_CMD_SOCK_MAX_CLIENTS) < 0) {
        LOG_ERROR(CMD_SOCK_MOD, GW_ERR_IO, "listen() 失败: %s", strerror(errno));
        (void)close(fd);
        (void)unlink(path);
        return -1;
    }

    /* ★ 不给监听 fd 设超时：
     *   它由 reactor(epoll) 管理，只在真的有连接时才回调，
     *   不会阻塞在 accept 上。超时只对 accept 出来的连接有意义（见下面）。*/

    LOG_INFO(CMD_SOCK_MOD, GW_OK, "本地命令接口就绪: %s", path);
    return fd;
}

/*==============================================================================
 * 关闭（★ 同时删除 socket 文件）
 *==============================================================================*/
void cmd_socket_close(int fd)
{
    if (fd >= 0) {
        (void)close(fd);
    }
    /* 删掉文件，否则下次 bind 会 EADDRINUSE */
    (void)unlink(GW_CMD_SOCK_PATH);
}

/*==============================================================================
 * ★ 处理一个连接：收一行 → 解析 → 注入 → 回结果 → 关闭
 *==============================================================================*/
void cmd_socket_on_accept(int fd, void *ctx)
{
    rule_engine_t *re = (rule_engine_t *)ctx;
    int     cfd;
    ssize_t n;
    char    buf[CMD_SOCK_BUF];
    size_t  used = 0U;
    uint32_t cmd_id = 0U, addr = 0U, reg = 0U, value = 0U;
    int     rc;

    cfd = accept(fd, NULL, NULL);
    if (cfd < 0) {
        /* EAGAIN/EWOULDBLOCK：只是没连进来，正常 */
        return;
    }

    /* 设个 1 秒接收超时，防止对端连上不发数据 */
    {
        struct timeval tv;
        tv.tv_sec  = 1;
        tv.tv_usec = 0;
        (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }

    /* ---- 收一行（最多 CMD_SOCK_BUF-1 字节）---- */
    while (used < sizeof(buf) - 1U) {
        n = read(cfd, buf + used, (sizeof(buf) - 1U) - used);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;              /* 超时或出错 */
        }
        if (n == 0) {
            break;              /* 对端关闭 */
        }
        used += (size_t)n;
        if (memchr(buf, '\n', used) != NULL) {
            break;              /* 收到完整一行 */
        }
    }
    buf[used] = '\0';

    if (used == 0U) {
        (void)close(cfd);
        return;
    }

    /* ---- 解析 ---- */
    if (json_scan_u32(buf, "addr", &addr) != 0 ||
        json_scan_u32(buf, "reg", &reg) != 0 ||
        json_scan_u32(buf, "value", &value) != 0) {
        LOG_WARN(CMD_SOCK_MOD, GW_ERR_PARAM,
                 "本地命令字段不全（需要 addr/reg/value）: %.120s", buf);
        reply(cfd, 0, "param");
        (void)close(cfd);
        return;
    }

    /* command_id 可选：不填就由网关按 UI 段位编号 */
    if (json_scan_u32(buf, "command_id", &cmd_id) != 0 || cmd_id == 0U) {
        cmd_id = ui_next_cmd_id();
    }

    /* ---- 注入（★ 和云端命令同一条路：同一套幂等闸门 + 优先级队列）---- */
    rc = rule_engine_submit_cloud_cmd(re, cmd_id,
                                      (uint8_t)addr, (uint16_t)reg, (uint16_t)value,
                                      gw_now_ms());
    switch (rc) {
    case GW_OK:
        LOG_INFO(CMD_SOCK_MOD, GW_OK,
                 "本地(UI)命令 #%u 已入队 addr=%u reg=0x%04X val=%u",
                 cmd_id, (unsigned)addr, (unsigned)reg, (unsigned)value);
        reply(cfd, 1, "queued");
        break;

    case GW_ERR_DUPLICATE:
        LOG_WARN(CMD_SOCK_MOD, GW_ERR_DUPLICATE,
                 "本地(UI)命令 #%u 重复，未重复执行", cmd_id);
        reply(cfd, 0, "duplicate");
        break;

    case GW_ERR_QUEUE_FULL:
        LOG_ERROR(CMD_SOCK_MOD, GW_ERR_QUEUE_FULL,
                  "本地(UI)命令队列满，丢弃: addr=%u reg=0x%04X",
                  (unsigned)addr, (unsigned)reg);
        reply(cfd, 0, "queue_full");
        break;

    default:
        LOG_ERROR(CMD_SOCK_MOD, rc, "本地(UI)命令入队失败 rc=%d", rc);
        reply(cfd, 0, "param");
        break;
    }

    (void)close(cfd);
}
