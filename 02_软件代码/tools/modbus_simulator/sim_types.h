/*==============================================================================
 * sim_types.h
 *
 * 所属：tools/modbus_simulator/ · PC 侧工具
 * 作用：公共类型 + 两个从站的寄存器地址表 + 跨平台小工具声明
 *
 * 【★ 寄存器地址必须和真设备一致】
 *   节点 1（STM32）的表就是 firmware/src/protocol/reg_map.h，
 *   节点 2（WS231）的表来自《WS231 产品数据手册》。
 *   模拟器一旦和真设备不一致，就会出现"模拟器能通、真设备不通"，
 *   所以改这里之前先去对 reg_map.h。
 *==============================================================================*/

#ifndef __SIM_TYPES_H__
#define __SIM_TYPES_H__

#include <stdint.h>
#include <stddef.h>

/*==============================================================================
 * 节点 1：STM32（默认地址 1）
 *
 * ★ 与 firmware/src/protocol/reg_map.h 逐项对应，顺序、地址都不能改。
 *==============================================================================*/
enum {
    SIM_STM32_STATUS      = 0x0000,  /* bit0 采集有效 bit1 风扇开 bit2 告警 bit3 故障 */
    SIM_STM32_LIGHT       = 0x0001,  /* 光照 lx */
    SIM_STM32_PRESENCE    = 0x0002,  /* 人体：0 无人 1 有人 */
    SIM_STM32_TEMP        = 0x0003,  /* ★ 温度 ×10，有符号 */
    SIM_STM32_HUMIDITY    = 0x0004,  /* 湿度 %RH */
    SIM_STM32_SMOKE       = 0x0005,  /* 烟雾：0 无烟 1 有烟 */
    SIM_STM32_FAN_STATE   = 0x0006,  /* 风扇实际状态 */
    SIM_STM32_FAULT_CODE  = 0x0007,  /* 故障码 */
    SIM_STM32_FAN_CMD     = 0x0008,  /* 只写：风扇命令 */
    SIM_STM32_BUZZER_CMD  = 0x0009,  /* 只写：蜂鸣器命令 */
    SIM_STM32_ALARM_RESET = 0x000A,  /* 只写：写 1 复位告警 */
    SIM_STM32_SEQ         = 0x000B   /* 只写：主站序号 */
};

#define SIM_STM32_REG_COUNT   12U
#define SIM_STM32_ADDR_DEF    1U

/* REG_STATUS 的位（同 reg_map.h） */
#define SIM_STATUS_SENSOR_OK  0x0001U
#define SIM_STATUS_FAN_ON     0x0002U
#define SIM_STATUS_ALARM      0x0004U
#define SIM_STATUS_FAULT      0x0008U

/* 只读区上界：小于它的地址只读（同 reg_map.c 的 REG_READONLY_END） */
#define SIM_STM32_READONLY_END  SIM_STM32_FAN_CMD

/*==============================================================================
 * 节点 2：WS231（默认地址 2）
 *
 * 两段窗口：0x0000~0x0005 是传感器数据，0x0010~0x0012 是配置。
 *==============================================================================*/
enum {
    SIM_WS231_FAULT    = 0x0000,  /* 故障标记：0 正常 1 温湿度传感器异常 */
    SIM_WS231_TEMP     = 0x0001,  /* ★ 温度 ×10，int16 有符号 */
    SIM_WS231_HUMIDITY = 0x0002,  /* 湿度 %RH */
    SIM_WS231_WATER    = 0x0003,  /* 水浸（预留） */
    SIM_WS231_DOOR     = 0x0004,  /* 门磁（预留） */
    SIM_WS231_SMOKE    = 0x0005,  /* 烟雾 */
    SIM_WS231_DEV_ADDR = 0x0010,  /* ★ 从机地址寄存器（可写，改了真生效） */
    SIM_WS231_BAUDRATE = 0x0011,  /* 波特率代码 */
    SIM_WS231_VERSION  = 0x0012   /* 版本号 */
};

#define SIM_WS231_DATA_COUNT   6U      /* 0x0000~0x0005 */
#define SIM_WS231_CFG_COUNT    3U      /* 0x0010~0x0012 */
#define SIM_WS231_ADDR_DEF     2U

/*==============================================================================
 * 从站处理结果
 *
 * 0 = 静默（不是给我的 / CRC 错）—— main.c 靠"SILENT 就给下一个从站"来分发。
 *==============================================================================*/
typedef enum {
    SIM_SILENT  = 0,
    SIM_RESPOND = 1
} sim_action_t;

/*==============================================================================
 * 模拟器配置（命令行解析结果）
 *==============================================================================*/
typedef struct {
    const char *port;        /* 串口设备：COM10 / /dev/ttyUSB0 */
    uint32_t baud;           /* 波特率，默认 9600 */
    uint8_t  addr_stm32;     /* 节点 1 地址，默认 1 */
    uint8_t  addr_ws231;     /* 节点 2 地址，默认 2 */
    int      drift;          /* 1 = 数据随时间缓慢漂移（默认开） */
    uint32_t report_ms;      /* WS231 主动上报周期 ms，0 = 关闭 */
    int      verbose;        /* 1 = 每帧都打印 */

    /* ---- 故障注入（0 = 关闭）---- */
    uint32_t drop_n;         /* 每 n 次丢 1 次响应 */
    uint32_t delay_ms;       /* 响应统一延迟 ms */
    uint32_t split_n;        /* 每 n 次把响应拆成两次发 */
    uint32_t merge_n;        /* 每 n 次把两帧合并成一次发 */
    uint32_t badcrc_n;       /* 每 n 次改坏 CRC */

    /* ---- ★ 传感器注入（-1 = 不注入，用漂移值）----
     *
     * 【为什么需要】
     *   故障注入只管"通信层"（丢包/延迟/拆包/坏CRC），
     *   但验证"烟雾告警 → 规则引擎 → MQTT 事件"这条链，
     *   必须让从站【真的报出烟雾】。加这几个选项就能做到。
     *
     * 用法：
     *   ./modbus_sim --port /dev/pts/2 --smoke 1          # 节点2 报烟雾
     *   ./modbus_sim --port /dev/pts/2 --temp 350         # 节点2 温度 35.0°C
     *   ./modbus_sim --port /dev/pts/2 --stm32-temp 350   # 节点1 温度 35.0°C
     */
    int32_t  inj_ws_smoke;    /* 节点2 烟雾 */
    int32_t  inj_ws_water;    /* 节点2 水浸 */
    int32_t  inj_ws_door;     /* 节点2 门磁 */
    int32_t  inj_ws_temp_x10; /* 节点2 温度 ×10 */
    int32_t  inj_ws_humidity; /* 节点2 湿度 */
    int32_t  inj_ws_fault;    /* 节点2 故障标记 */
    int32_t  inj_st_temp_x10; /* 节点1 温度 ×10 */
    int32_t  inj_st_humidity; /* 节点1 湿度 */
    int32_t  inj_st_light;    /* 节点1 光照 lx */
    int32_t  inj_st_smoke;    /* 节点1 烟雾 */
    int32_t  inj_st_presence; /* 节点1 人体 */
} sim_config_t;

/*==============================================================================
 * 跨平台小工具（实现在 sim_common.c）
 *==============================================================================*/

/* 给已填好的帧追加 CRC（len 为不含 CRC 的长度），返回含 CRC 的总长 */
size_t sim_finish_frame(uint8_t *frame, size_t len);

/* 大端读写：Modbus 寄存器是【高字节在前】的 */
uint16_t sim_get_u16_be(const uint8_t *p);
void     sim_put_u16_be(uint8_t *p, uint16_t v);

/* 可移植的毫秒计时 / 休眠 —— Windows 用 GetTickCount/Sleep，POSIX 用 clock_gettime/usleep */
uint32_t sim_now_ms(void);
void     sim_sleep_ms(uint32_t ms);

/* 把波特率转成 WS231 的波特率寄存器编码（0=9600 … 4=115200），不认识返回 -1 */
int      sim_baud_to_code(uint32_t baud);
uint32_t sim_baud_from_code(int code);

#endif /* __SIM_TYPES_H__ */
