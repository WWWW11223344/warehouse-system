/*==============================================================================
 * transport.c
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：传输层抽象的统一入口（空指针保护 + 错误码归一）
 *
 * 一阶段只有串口实现（serial_port.c）；TCP / CAN 由二、三阶段补 ops 表。
 *==============================================================================*/

#include "../include/transport.h"
#include "gateway_types.h"
#include "logger.h"

#include <stdio.h>
#include <string.h>

#define TRANSPORT_MOD "transport"


int transport_open(transport_t *t, const char *uri, uint32_t baud)
{
    int rc;

    if (t == NULL || t->ops == NULL || t->ops->open == NULL) {
        return TRANSPORT_ERR_PARAM;
    }
    if (uri != NULL) {
        (void)snprintf(t->name, sizeof(t->name), "%s", uri);
    }

    rc = t->ops->open(t, uri, baud);
    if (rc != TRANSPORT_OK) {
        LOG_ERROR(TRANSPORT_MOD, rc, "传输层打开失败: %s", t->name);
    }
    return rc;
}


int transport_recv(transport_t *t, uint8_t *buf, size_t cap, int timeout_ms)
{
    if (t == NULL || t->ops == NULL || t->ops->recv == NULL) {
        return TRANSPORT_ERR_PARAM;
    }
    return t->ops->recv(t, buf, cap, timeout_ms);
}


int transport_send(transport_t *t, const uint8_t *buf, size_t len)
{
    if (t == NULL || t->ops == NULL || t->ops->send == NULL) {
        return TRANSPORT_ERR_PARAM;
    }
    return t->ops->send(t, buf, len);
}


void transport_close(transport_t *t)
{
    if (t == NULL || t->ops == NULL || t->ops->close == NULL) {
        return;
    }
    t->ops->close(t);
    t->ctx = NULL;
}
