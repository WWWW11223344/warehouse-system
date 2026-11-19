/*==============================================================================
 * config.h
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：配置读取（gateway.conf · key=value 文本）
 *
 * 真正的配置结构在 include/gateway_config.h，本头文件只是实现侧的入口别名，
 * 保持"每个 .c 配一个同名 .h"的目录约定。
 *==============================================================================*/

#ifndef __GATEWAY_CONFIG_IMPL_H__
#define __GATEWAY_CONFIG_IMPL_H__

#include "../include/gateway_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 配置文件默认搜索路径（按顺序试，第一个能打开的赢） */
#define GW_CONFIG_PATH_LOCAL    "gateway.conf"
#define GW_CONFIG_PATH_CONF     "./config/gateway.conf"
#define GW_CONFIG_PATH_ETC      "/etc/warehouse-gateway.conf"

/*==============================================================================
 * 搜索并加载
 *
 * 参数：
 *   cfg     —— 输出
 *   forced  —— 指定路径；NULL/空串则按上面三个默认路径依次试
 *
 * 返回：GW_OK / GW_ERR_IO（一个都没找到，此时 cfg 已是默认值，仍可用）
 *==============================================================================*/
int config_load_auto(gateway_config_t *cfg, const char *forced);

/* 返回实际加载到的路径（没加载成功返回 ""） */
const char *config_loaded_path(void);

#ifdef __cplusplus
}
#endif

#endif /* __GATEWAY_CONFIG_IMPL_H__ */
