/*==============================================================================
 * gateway_types.h
 *
 * 所属：gateway/ · GEC6818 Linux 网关
 * 作用：公共类型：错误码、设备快照、命令结构
 *==============================================================================*/

#ifndef __GATEWAY_TYPES_H__
#define __GATEWAY_TYPES_H__

#include <stdint.h>
#include <stddef.h>

#include "transport.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 统一错误码（各模块分段，避免撞车）
 *
 *   0        成功
 *   -1 ~ -29 通用
 *   -30 ~ -59 protocol/ 协议层（已在各头文件定义，网关不再占用）
 *   -60 ~ -79 transport 传输层
 *   -80 ~ -89 device_manager
 *   -90 ~ -99 modbus_master
 *   -100 ~ -109 rule_engine
 *   -110 ~ -119 storage
 *   -120 ~ -129 mqtt
 *   -130 ~ -139 config
 *==============================================================================*/
#define GW_OK                  0
#define GW_ERR_PARAM           (-1)    /* 空指针 / 非法参数 */
#define GW_ERR_NO_MEM          (-2)    /* 静态资源耗尽（队列满等） */
#define GW_ERR_NOT_FOUND       (-3)    /* 查不到（设备、记录等） */
#define GW_ERR_STATE           (-4)    /* 当前状态不允许该操作 */
#define GW_ERR_IO              (-5)    /* 通用 IO 失败 */

/* ---- device_manager ---- */
#define GW_ERR_DEV_UNKNOWN     (-80)   /* 从站地址不在设备表里 */
#define GW_ERR_FIELD_RANGE     (-81)   /* 字段偏移超出寄存器个数 */

/* ---- modbus_master ---- */
#define GW_ERR_BUSY            (-90)   /* 已有在途请求（RS485 半双工，禁止并发）*/
#define GW_ERR_TIMEOUT         (-91)   /* 响应超时 */
#define GW_ERR_BAD_FRAME       (-92)   /* 帧非法（CRC/地址/功能码）*/
#define GW_ERR_EXCEPTION       (-93)   /* 从站异常响应 */

/* ---- rule_engine ---- */
#define GW_ERR_QUEUE_FULL      (-100)  /* 命令队列满 */
#define GW_ERR_DUPLICATE       (-101)  /* 幂等命中，未重复执行 */

/* ---- storage ---- */
#define GW_ERR_DB              (-110)  /* SQLite 打开/执行失败 */
#define GW_ERR_DISK_FULL       (-111)  /* 磁盘满（SQLITE_FULL / ENOSPC）*/

/* ---- mqtt ---- */
#define GW_ERR_MQTT_CONN       (-120)  /* 未连接 broker */
#define GW_ERR_MQTT_PUB        (-121)  /* 发布失败 */

/*==============================================================================
 * 设备快照
 *
 * 描述表翻译的结果：值已按 field.milli_per_unit 换算成【整数毫值】。
 *
 *   value_milli = 寄存器原始值 × field.milli_per_unit
 *
 *   milli_per_unit = 100  → 寄存器单位 0.1°C（温度）：
 *                           309 = 30.9°C → 3090
 *                           0xFFCE(-50) = -5.0°C → -5000
 *   milli_per_unit = 1000 → 寄存器就是整数（湿度 %RH、光照 lx）：
 *                           65 = 65 → 65000，1234 = 1234 → 1234000
 *
 * 为什么不用"小数位数"或"放大倍数"这类间接写法：
 *   温度寄存器是 0.1°C（每单位 = 100 毫摄氏度），
 *   湿度寄存器是 1%RH（每单位 = 1000 毫 %RH），
 *   两者换算关系不同，用一个字段表达两件事必然会算错一位。
 *   直接写"每个寄存器单位等于多少毫单位"，谁都算不错。
 *
 * 为什么统一成毫值：规范禁止浮点，而不同字段小数位不同。
 * 全放大成整数后再由 MQTT/看板按 milli_per_unit 还原，比较与存储都不丢精度。
 *==============================================================================*/
#define GW_MAX_FIELDS          12U    /* 单个设备最多几个字段 */
#define GW_MAX_DEVICE_NAME     24U
#define GW_MAX_FIELD_NAME      20U

typedef enum {
    GW_FIELD_U16 = 0,   /* 无符号，如光照、湿度、烟雾 */
    GW_FIELD_I16 = 1,   /* ★ 有符号，如温度（负温度高位为 1）*/
    GW_FIELD_BITS = 2   /* 按位解释，如状态字、故障码 */
} gw_field_type_t;

/* 字段描述（设备描述表的表项，不是设备表） */
typedef struct {
    uint16_t        reg_offset;      /* 相对设备起始寄存器的偏移 */
    gw_field_type_t type;
    uint16_t        milli_per_unit;  /* ★ 每个寄存器单位 = 多少【毫单位】
                                      *   温度(0.1°C) = 100；整数(%RH/lx) = 1000 */
    const char     *unit;            /* 单位字符串，可为 NULL */
    const char     *name;            /* 字段名，用于 SQLite / MQTT */
} gw_field_desc_t;

/* 单个设备的一份快照 */
typedef struct {
    uint8_t  addr;                          /* 从站地址 */
    uint8_t  online;                        /* 1 = 在线 */
    uint8_t  valid;                         /* 1 = 本次数据可信 */
    uint8_t  field_count;
    int32_t  value_milli[GW_MAX_FIELDS];    /* 翻译后的整数毫值 */
    uint64_t ts_ms;                         /* 采样时刻（单调毫秒）*/
    uint64_t last_seen_ms;                  /* 任何合法帧都会刷新它 */
    uint32_t fail_count;                    /* 连续失败次数 */
    uint32_t ok_count;                      /* 成功次数（诊断用）*/
} gw_device_snapshot_t;

/*==============================================================================
 * 命令
 *
 * command_id 由 rule_engine 自增生成，幂等去重就靠它。
 *==============================================================================*/
typedef enum {
    GW_PRIO_CLOUD = 0,     /* 云端命令，最低 */
    GW_PRIO_THERMAL = 1,   /* 温控 */
    GW_PRIO_FIRE = 2       /* ★ 消防最高 */
} gw_prio_t;

typedef enum {
    GW_CMD_STATE_PENDING = 0,  /* 已入队，未下发 */
    GW_CMD_STATE_SENT,         /* 已写进 Modbus 请求 */
    GW_CMD_STATE_DONE,         /* 从站已确认 */
    GW_CMD_STATE_FAILED,       /* 重试用尽仍失败 */
    GW_CMD_STATE_DUP           /* 幂等命中，未执行 */
} gw_cmd_state_t;

typedef struct {
    uint32_t  command_id;   /* ★ 自增，幂等键 */
    uint8_t   source;       /* gw_prio_t */
    uint8_t   device_addr;  /* 目标从站 */
    uint16_t  reg;          /* 目标寄存器 */
    uint16_t  value;        /* 写入值 */
    gw_cmd_state_t state;
    uint8_t   retry;        /* 已重试次数 */
    uint64_t  ts_ms;        /* 生成时刻 */
    const char *reason;     /* 产生原因，仅用于日志（静态字符串，不拷贝）*/
} gw_command_t;

/*==============================================================================
 * 事件（告警 / 状态变化）
 *
 * code 是事件类型码，msg 是给人看的一句话。
 *==============================================================================*/
#define GW_EVENT_MSG_LEN       96U

typedef struct {
    uint64_t ts_ms;
    uint8_t  level;         /* log_level_t（见 logger.h）：WARN/ERROR 才算告警 */
    uint8_t  device_addr;   /* 0 = 网关自身 */
    uint16_t code;
    char     msg[GW_EVENT_MSG_LEN];
} gw_event_t;

/* 事件码（用于 SQLite events.code 与 MQTT 上报） */
#define GW_EVT_TEMP_HIGH       0x0001U  /* 温度超上限 */
#define GW_EVT_TEMP_RECOVER    0x0002U  /* 温度回到滞回下限 */
#define GW_EVT_SMOKE_ALARM     0x0003U  /* ★ 烟雾告警 */
#define GW_EVT_SMOKE_CLEAR     0x0004U  /* 烟雾解除 */
#define GW_EVT_DEV_OFFLINE     0x0010U  /* 设备判离线 */
#define GW_EVT_DEV_ONLINE      0x0011U  /* 设备恢复 */
#define GW_EVT_CMD_FAILED      0x0020U  /* 命令下发失败 */
#define GW_EVT_QUEUE_FULL      0x0030U  /* 命令队列满 */
#define GW_EVT_DB_ERROR        0x0040U  /* 存储写失败 */
#define GW_EVT_DISK_FULL       0x0041U  /* ★ 磁盘满 */
#define GW_EVT_DB_OK           0x0042U  /* ★ 存储恢复正常（与 DB_ERROR 配对，便于状态翻转上报）*/
#define GW_EVT_MQTT_DOWN       0x0050U  /* MQTT 断线 */
#define GW_EVT_MQTT_UP         0x0051U  /* MQTT 恢复 */
#define GW_EVT_HEALTH           0x0060U  /* 健康监控异常 */
#define GW_EVT_RAW_UPLINK      0x0070U  /* ★ 无在途请求时收到的主动上报 */

#define GW_ADDR_GATEWAY        0U       /* 网关自身（事件源）*/

/*==============================================================================
 * 时钟
 *
 * 单调毫秒，从进程启动算起。业务判断只用【差值】，所以与墙上时间无关，
 * 这样单元测试可以直接传 0 / 1000 / 2000 来驱动规则引擎。
 *
 * 放头文件里 inline 是为了让单元测试不被拖进 POSIX 依赖。
 *==============================================================================*/
#include <time.h>

static inline uint64_t gw_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0U;
    }
    return (uint64_t)ts.tv_sec * 1000U + (uint64_t)(ts.tv_nsec / 1000000L);
}

#ifdef __cplusplus
}
#endif

#endif /* __GATEWAY_TYPES_H__ */
