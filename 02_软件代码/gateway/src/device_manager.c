/*==============================================================================
 * device_manager.c
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：M23 设备表 + 描述表翻译实现
 *==============================================================================*/

#include "device_manager.h"
#include "logger.h"
#include "gateway_types.h"

#include <string.h>

#define DEV_MGR_MOD "device_mgr"

/*==============================================================================
 * 字段名（静态字符串，MQTT/SQLite 直接引用，不拷贝）
 *==============================================================================*/
#define FN_STATUS    "status"
#define FN_LIGHT     "light"
#define FN_PRESENCE  "presence"
#define FN_TEMP      "temp"
#define FN_HUMIDITY  "humidity"
#define FN_SMOKE     "smoke"
#define FN_FAN       "fan"
#define FN_FAULT     "fault"
/* WS231 特有字段（2026-10-10 补）*/
#define FN_WATER     "water"        /* 水浸（预留位）*/
#define FN_DOOR      "door"         /* 门磁（预留位）*/

/*==============================================================================
 * ★ 描述表 —— STM32（自研从站，地址 1）
 *
 * 顺序与 firmware/src/protocol/reg_map.h 的 REG_STATUS..REG_FAULT_CODE 一致，
 * 所以 reg_offset 就是 0..7。改一侧必须同步改另一侧。
 *
 * milli_per_unit：温度寄存器单位是 0.1°C -> 100 毫摄氏度；
 *                 光照/湿度/状态寄存器就是整数 -> 1000 毫单位。
 *==============================================================================*/
static const gw_field_desc_t STM32_FIELDS[] = {
    /*  reg_off  type          milli/u  unit   name        */
    {   0U, GW_FIELD_BITS,       1U,    NULL,  FN_STATUS   },  /* REG_STATUS 位域 */
    {   1U, GW_FIELD_U16,     1000U,    "lx",  FN_LIGHT    },  /* REG_LIGHT 整数 lx */
    {   2U, GW_FIELD_U16,     1000U,    NULL,  FN_PRESENCE },
    {   3U, GW_FIELD_I16,      100U,    "C",   FN_TEMP     },  /* ★ 有符号，0.1°C */
    {   4U, GW_FIELD_U16,     1000U,    "%RH", FN_HUMIDITY },
    {   5U, GW_FIELD_U16,     1000U,    NULL,  FN_SMOKE    },
    {   6U, GW_FIELD_U16,     1000U,    NULL,  FN_FAN      },  /* 实际状态，不是命令 */
    {   7U, GW_FIELD_U16,     1000U,    NULL,  FN_FAULT    }
};

/*==============================================================================
 * ★ 描述表 —— WS231（第三方光电感烟探测器，地址 2）
 *
 * 【寄存器布局（以真机与模拟器 sim_types.h 为准）】
 *     0x0000 = FAULT      故障标记（0=正常 1=温湿度传感器异常）
 *     0x0001 = TEMP       温度 ×10，【int16 有符号】，单位 0.1°C
 *     0x0002 = HUMIDITY   湿度 %RH（整数）
 *     0x0003 = WATER      水浸（预留）
 *     0x0004 = DOOR       门磁（预留）
 *     0x0005 = SMOKE      烟雾
 *
 * ★★ 2026-10-10 修复：原来这张表【整体错位了 1 个寄存器】★★
 *
 *   错误版本（已改正）：
 *       { 0U, I16,  100U, "C",   FN_TEMP     }   ← 把 FAULT 当温度
 *       { 1U, U16, 1000U, "%RH", FN_HUMIDITY }   ← 把 TEMP  当湿度
 *       { 2U, U16, 1000U, NULL,  FN_FAULT    }   ← 把 HUMIDITY 当故障
 *       { 3U, U16, 1000U, NULL,  FN_SMOKE    }   ← 把 WATER 当烟雾
 *
 *   实测异常（socat + modbus_sim 联调时发现）：
 *       temp     = 0        ← 其实是 FAULT 寄存器（正常就是 0）
 *       humidity = 293 %RH  ← 不可能；其实是温度寄存器被当成湿度
 *       fault    = 57       ← 其实是湿度寄存器
 *       烟雾告警永远不触发（读的是 WATER 预留位）
 *
 *   ★ 教训：设备表是"双方约定的接口"，抄的时候必须【逐条对照从站源码】，
 *     而且要核对【起始偏移】和【字段个数】两件事；只对了类型与缩放是不够的。
 *     最有效的发现方式就是跑一次模拟器：真机布局和网关假设不一致时，
 *     读数会呈现出"数值完全不合理但类型看起来对"的特征。
 *==============================================================================*/
static const gw_field_desc_t WS231_FIELDS[] = {
    /*  reg_off  type          milli/u  unit   name        */
    {   0U, GW_FIELD_U16,     1000U,    NULL,  FN_FAULT    },  /* 0x0000 故障标记 */
    {   1U, GW_FIELD_I16,      100U,    "C",   FN_TEMP     },  /* 0x0001 ★ int16，0.1°C */
    {   2U, GW_FIELD_U16,     1000U,    "%RH", FN_HUMIDITY },  /* 0x0002 湿度 %RH */
    {   3U, GW_FIELD_U16,     1000U,    NULL,  FN_WATER    },  /* 0x0003 水浸（预留）*/
    {   4U, GW_FIELD_U16,     1000U,    NULL,  FN_DOOR     },  /* 0x0004 门磁（预留）*/
    {   5U, GW_FIELD_U16,     1000U,    NULL,  FN_SMOKE    }   /* 0x0005 烟雾 */
};

static const device_desc_t DEVICE_TABLE[] = {
    {
        DEV_STM32_ADDR,
        "stm32",
        0x0000U,            /* 只读区起点 */
        DEV_STM32_REG_COUNT,
        1000U,              /* poll.period.stm32 */
        0U,                 /* 被动应答，不主动上报 */
        (uint8_t)(sizeof(STM32_FIELDS) / sizeof(STM32_FIELDS[0])),
        STM32_FIELDS
    },
    {
        DEV_WS231_ADDR,
        "ws231",
        0x0000U,
        DEV_WS231_REG_COUNT,
        2000U,              /* poll.period.ws231 */
        1U,                 /* ★ 会主动上报，必须走双路径接收 */
        (uint8_t)(sizeof(WS231_FIELDS) / sizeof(WS231_FIELDS[0])),
        WS231_FIELDS
    }
};

#define DEVICE_TABLE_COUNT ((uint8_t)(sizeof(DEVICE_TABLE) / sizeof(DEVICE_TABLE[0])))

/* 当前挂载的表（默认指向内置表） */
static const device_desc_t *g_table = DEVICE_TABLE;
static uint8_t              g_count = DEVICE_TABLE_COUNT;

/* 设备状态存储：按描述表下标索引，不做哈希（最多 8 个设备） */
static gw_device_snapshot_t g_store[DEV_MGR_MAX_DEVICES];


/*==============================================================================
 * 初始化
 *==============================================================================*/
int device_manager_init(const device_desc_t *table, uint8_t count)
{
    uint8_t i;

    if (table == NULL || count == 0U || count > DEV_MGR_MAX_DEVICES) {
        return GW_ERR_PARAM;
    }
    g_table = table;
    g_count = count;
    device_manager_store_init();

    /* ★ 预置成"在线"：进程刚起来时给每个从站一次机会。
     *   若一上来就置 0，第一条合法响应也产生不了"离线 -> 在线"的状态变化，
     *   而且失败计数得撞两次阈值才会告警。
     *   真不响应的设备会在连续失败到阈值时转离线。 */
    for (i = 0U; i < count; i++) {
        g_store[i].addr   = table[i].addr;
        g_store[i].online = 1U;
    }

    LOG_INFO(DEV_MGR_MOD, GW_OK, "设备表已挂载：%u 个从站", (unsigned)count);
    return GW_OK;
}


const device_desc_t *device_manager_default_table(uint8_t *out_count)
{
    if (out_count != NULL) {
        *out_count = DEVICE_TABLE_COUNT;
    }
    return DEVICE_TABLE;
}


const device_desc_t *device_manager_find_by_addr(uint8_t addr)
{
    uint8_t i;

    for (i = 0U; i < g_count; i++) {
        if (g_table[i].addr == addr) {
            return &g_table[i];
        }
    }
    return NULL;
}


const device_desc_t *device_manager_get(uint8_t index)
{
    return (index < g_count) ? &g_table[index] : NULL;
}


uint8_t device_manager_count(void)
{
    return g_count;
}


int device_manager_field_index(const device_desc_t *desc, const char *name)
{
    uint8_t i;

    if (desc == NULL || name == NULL) {
        return -1;
    }
    for (i = 0U; i < desc->field_count; i++) {
        if (desc->fields[i].name != NULL && strcmp(desc->fields[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}


/*==============================================================================
 * ★ 翻译
 *
 * 原始寄存器 -> value_milli（= 工程值 × 1000）：
 *
 *   value_milli = 寄存器 × milli_per_unit
 *
 *   温度（milli_per_unit=100，寄存器单位 0.1°C）：
 *       309  -> 30.9°C  -> 3090 毫摄氏度
 *       0xFFCE(-50) -> -5.0°C -> -5000
 *   湿度（milli_per_unit=1000，寄存器就是整 %RH）：65   -> 65000
 *   光照（milli_per_unit=1000，寄存器就是整 lx）  ：1234 -> 1234000
 *
 * 【为什么必须整数运算】规范禁止浮点；而且 0.1 在二进制里不能精确表示，
 * 用 double 攒久了会得到 30.899999 这种脏数据。
 *==============================================================================*/
static int32_t translate_one(const gw_field_desc_t *fd, uint16_t raw)
{
    int32_t v;
    int32_t per_unit = (int32_t)fd->milli_per_unit;

    if (per_unit <= 0) {
        per_unit = 1;
    }

    switch (fd->type) {
    case GW_FIELD_I16:
        /* ★ 必须先转 int16 再算：0xFFCE -> -50 -> -5000 = -5.0°C。
         *   按 uint16 解析会得到 65486，换算后就成 6548.6°C 了。 */
        v = (int32_t)(int16_t)raw;
        break;

    case GW_FIELD_U16:
        v = (int32_t)raw;
        break;

    case GW_FIELD_BITS:
        return (int32_t)raw;        /* 位域不换算，调用方按位取 */

    default:
        return 0;
    }

    return v * per_unit;
}


int device_manager_translate(const device_desc_t *desc,
                             const uint16_t *regs, uint8_t count,
                             gw_device_snapshot_t *out)
{
    uint8_t i;

    if (desc == NULL || regs == NULL || out == NULL) {
        return GW_ERR_PARAM;
    }

    out->addr        = desc->addr;
    out->valid       = 1U;      /* ★ 先假定完整，发现字段缺失再降级 */
    out->field_count = 0U;
    for (i = 0U; i < GW_MAX_FIELDS; i++) {
        out->value_milli[i] = 0;
    }

    for (i = 0U; i < desc->field_count && i < GW_MAX_FIELDS; i++) {
        const gw_field_desc_t *fd  = &desc->fields[i];
        uint16_t               raw = 0U;

        /* 字段的寄存器超出了本次读回的范围：保留 0 并把 valid 置 0。
         * 不 return —— 别的字段仍然是好的，整帧扔掉更浪费。
         * 但【不能】假装数据完整，否则坏帧会被当成正常值去联动。 */
        if (fd->reg_offset < count) {
            raw = regs[fd->reg_offset];
        } else {
            LOG_WARN(DEV_MGR_MOD, GW_ERR_FIELD_RANGE,
                     "%s 字段 %s 偏移 %u 超出本次读回 %u 个寄存器",
                     desc->name, (fd->name != NULL) ? fd->name : "?",
                     (unsigned)fd->reg_offset, (unsigned)count);
            out->valid = 0U;
        }
        out->value_milli[i] = translate_one(fd, raw);
        out->field_count++;
    }

    return GW_OK;
}


/*==============================================================================
 * 设备状态存储
 *==============================================================================*/
void device_manager_store_init(void)
{
    memset(g_store, 0, sizeof(g_store));
}


static gw_device_snapshot_t *store_find(uint8_t addr)
{
    uint8_t i;

    for (i = 0U; i < DEV_MGR_MAX_DEVICES; i++) {
        if (g_store[i].addr == addr) {
            return &g_store[i];
        }
    }
    /* 没登记过：找空位补登。addr==0 表示空位（从站地址从 1 开始）*/
    for (i = 0U; i < DEV_MGR_MAX_DEVICES; i++) {
        if (g_store[i].addr == 0U) {
            g_store[i].addr = addr;
            /* ★ 新设备默认【在线】。
             *   不能靠 memset 留下的 0 —— online==0 表示"已离线"，
             *   那样新设备一上来就是离线态，mark_fail 的"上升沿"
             *   判断（online != 0 && fail_count >= threshold）永远不成立，
             *   结果就是【离线告警永远发不出来】。
             *   初始态应该是"乐观在线"，等真的连续失败再翻成离线。 */
            g_store[i].online = 1U;
            return &g_store[i];
        }
    }
    return NULL;
}


int device_manager_touch(uint8_t addr, uint64_t now_ms)
{
    gw_device_snapshot_t *s = store_find(addr);

    if (s == NULL) {
        return GW_ERR_NO_MEM;
    }
    /* ★ 收到任何合法帧（含主动上报）都刷新这里，
     *   否则会出现"设备在应答却被判离线"。 */
    s->last_seen_ms = now_ms;
    s->online       = 1U;
    return GW_OK;
}


int device_manager_mark_ok(uint8_t addr)
{
    gw_device_snapshot_t *s = store_find(addr);

    if (s == NULL) {
        return 0;
    }
    s->ok_count++;
    s->fail_count = 0U;     /* ★ 成功必须清零，否则"累计失败"会误判离线 */
    s->online     = 1U;
    return 0;
}


int device_manager_mark_fail(uint8_t addr, uint8_t offline_threshold)
{
    gw_device_snapshot_t *s = store_find(addr);
    uint8_t               threshold = (offline_threshold == 0U) ? 1U : offline_threshold;

    if (s == NULL) {
        return 0;
    }
    s->fail_count++;

    /* 只在【跨过阈值的那一次】返回 1：告警要报上升沿，不能每轮刷屏 */
    if (s->online != 0U && s->fail_count >= threshold) {
        s->online = 0U;
        return 1;
    }
    return 0;
}


int device_manager_get_snapshot(uint8_t addr, gw_device_snapshot_t *out)
{
    gw_device_snapshot_t *s;

    if (out == NULL) {
        return GW_ERR_PARAM;
    }
    s = store_find(addr);
    if (s == NULL) {
        return GW_ERR_NO_MEM;
    }
    *out = *s;
    return GW_OK;
}


uint32_t device_manager_success_permille(uint8_t addr)
{
    gw_device_snapshot_t *s = store_find(addr);
    uint32_t              total;

    if (s == NULL) {
        return 0U;
    }
    total = s->ok_count + s->fail_count;
    if (total == 0U) {
        return 0U;
    }
    return (uint32_t)(((uint64_t)s->ok_count * 1000U) / total);
}


int device_manager_status_is_valid(uint16_t status_word)
{
    return ((status_word & DEV_STATUS_SENSOR_OK) != 0U) ? 1 : 0;
}
