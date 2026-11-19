/*==============================================================================
 * test_device_manager.c
 *
 * 所属：gateway/tests/ · 单元测试
 * 作用：设备表查找 + 描述表翻译（含 int16 负温度）+ 状态记账
 *
 * 编译运行：
 *   gcc -std=c99 -I../src -I../include -I../../protocol/include \
 *       test_device_manager.c ../src/device_manager.c ../src/logger.c -o t && ./t
 *==============================================================================*/

#include "../src/device_manager.h"
#include "../src/logger.h"

/* 从站侧寄存器地址表的唯一真源：STM32 工程里的 reg_map.h。
 * 测试直接引它，是为了保证"网关的字段偏移"和"从站的实际布局"对得上 ——
 * 抄错一位现场根本查不出来。 */
#include "../../firmware/src/protocol/reg_map.h"

#include <stdio.h>
#include <string.h>

static int g_fail = 0;
static int g_pass = 0;

#define CHECK(cond, ...)                                        \
    do {                                                        \
        if (cond) {                                             \
            g_pass++;                                           \
        } else {                                                \
            g_fail++;                                           \
            (void)printf("  [FAIL] %s:%d ", __FILE__, __LINE__);\
            (void)printf(__VA_ARGS__);                          \
            (void)printf("\n");                                 \
        }                                                       \
    } while (0)


/*==============================================================================
 * 用例 1：按地址查表
 *==============================================================================*/
static void test_find_by_addr(void)
{
    const device_desc_t *d;

    (void)printf("用例1 设备表查找\n");

    d = device_manager_find_by_addr(DEV_STM32_ADDR);
    CHECK(d != NULL, "addr=1 应该查得到");
    CHECK(d != NULL && strcmp(d->name, "stm32") == 0, "addr=1 名字应为 stm32");
    CHECK(d != NULL && d->reg_count == DEV_STM32_REG_COUNT,
          "STM32 应读 %u 个寄存器，实际 %u",
          DEV_STM32_REG_COUNT, (d != NULL) ? d->reg_count : 0U);
    CHECK(d != NULL && d->poll_period_ms == 1000U, "STM32 轮询周期应为 1000ms");

    d = device_manager_find_by_addr(DEV_WS231_ADDR);
    CHECK(d != NULL, "addr=2 应该查得到");
    CHECK(d != NULL && strcmp(d->name, "ws231") == 0, "addr=2 名字应为 ws231");
    CHECK(d != NULL && d->is_reporting == 1U, "★ WS231 必须标记为会主动上报");
    CHECK(d != NULL && d->poll_period_ms == 2000U, "WS231 轮询周期应为 2000ms");

    /* 没登记的地址必须返回 NULL，调用方才有机会判空 */
    CHECK(device_manager_find_by_addr(9U) == NULL, "addr=9 不应查得到");
    CHECK(device_manager_count() == 2U, "默认设备表应有 2 个从站");

    /* 按字段名取下标 */
    CHECK(device_manager_field_index(device_manager_find_by_addr(1U), "temp") == 3,
          "STM32 的 temp 字段下标应为 3");
    /* ★ 2026-10-10 设备表修过一次错位：WS231 的寄存器布局是
     *   0=FAULT 1=TEMP 2=HUMIDITY 3=WATER 4=DOOR 5=SMOKE
     *   所以 smoke 落在【下标 5】，不是早期版本以为的 3。 */
    CHECK(device_manager_field_index(device_manager_find_by_addr(2U), "smoke") == 5,
          "WS231 的 smoke 字段下标应为 5");
    CHECK(device_manager_field_index(device_manager_find_by_addr(2U), "temp") == 1,
          "WS231 的 temp 字段下标应为 1（下标 0 是 FAULT）");
    CHECK(device_manager_field_index(device_manager_find_by_addr(1U), "nonexist") == -1,
          "不存在的字段应返回 -1");
}


/*==============================================================================
 * 用例 2：★ 温度必须按 int16 解析
 *
 * 这是本模块最值钱的一个用例：
 *   正温度 309  -> 30.9°C
 *   负温度 0xFFCE(-50) -> -5.0°C（按 uint16 会变成 6548.6°C）
 *==============================================================================*/
static void test_int16_temperature(void)
{
    const device_desc_t *ws = device_manager_find_by_addr(DEV_WS231_ADDR);
    gw_device_snapshot_t snap;
    uint16_t             regs[DEV_WS231_REG_COUNT];
    int                  ti;

    (void)printf("用例2 int16 温度解析\n");
    CHECK(ws != NULL, "需要 WS231 描述表");
    if (ws == NULL) {
        return;
    }
    ti = device_manager_field_index(ws, "temp");
    CHECK(ti >= 0, "WS231 应有 temp 字段");
    if (ti < 0) {
        return;
    }

    /* 正温度：寄存器 309 = 30.9°C，单位 0.1°C = 100 毫摄氏度 -> 30900
     * ★ 必须写进 temp 字段【自己的】寄存器（ti），不能假设它是 0：
     *   WS231 的下标 0 是 FAULT，把温度写进 0 只会读到故障标记。 */
    memset(regs, 0, sizeof(regs));
    regs[ti] = 309U;
    CHECK(device_manager_translate(ws, regs, DEV_WS231_REG_COUNT, &snap) == GW_OK,
          "翻译应成功");
    CHECK(snap.value_milli[ti] == 30900,
          "30.9C 应翻译成 30900 毫摄氏度，实际 %ld", (long)snap.value_milli[ti]);

    /* 零度 */
    regs[ti] = 0U;
    (void)device_manager_translate(ws, regs, DEV_WS231_REG_COUNT, &snap);
    CHECK(snap.value_milli[ti] == 0, "0C 应为 0，实际 %ld", (long)snap.value_milli[ti]);

    /* ★ 负温度：0xFFCE = -50 -> -5.0°C -> -5000 毫摄氏度
     *   若按 uint16 解析会得到 65486 -> 6548600 这种荒唐值 */
    regs[ti] = 0xFFCEU;
    (void)device_manager_translate(ws, regs, DEV_WS231_REG_COUNT, &snap);
    CHECK(snap.value_milli[ti] == -5000,
          "★ -5.0C 应翻译成 -5000，实际 %ld（若得正的大数说明按 uint16 解析了）",
          (long)snap.value_milli[ti]);
    CHECK(snap.value_milli[ti] < 0, "★ 负温度必须解析成负数");

    /* -0.1°C：最容易在整数运算里被截成 0 的边界 */
    regs[ti] = 0xFFFFU;
    (void)device_manager_translate(ws, regs, DEV_WS231_REG_COUNT, &snap);
    CHECK(snap.value_milli[ti] == -100,
          "-0.1C 应翻译成 -100，实际 %ld", (long)snap.value_milli[ti]);

    /* STM32 侧温度字段同样必须是有符号的 */
    {
        const device_desc_t *st = device_manager_find_by_addr(DEV_STM32_ADDR);
        uint16_t             sregs[DEV_STM32_REG_COUNT];
        int                  si = device_manager_field_index(st, "temp");

        CHECK(si == (int)REG_TEMP, "STM32 的 temp 字段应落在 REG_TEMP(=3)");
        memset(sregs, 0, sizeof(sregs));
        sregs[REG_TEMP] = 0xFF9CU;      /* 寄存器 -100 -> -10.0°C -> -10000 毫摄氏度 */
        (void)device_manager_translate(st, sregs, DEV_STM32_REG_COUNT, &snap);
        CHECK(snap.value_milli[si] == -10000,
              "STM32 -10.0C 应为 -10000，实际 %ld", (long)snap.value_milli[si]);
    }
}


/*==============================================================================
 * 用例 3：uint16 字段不做符号扩展 + 缩放规则
 *==============================================================================*/
static void test_uint16_and_scale(void)
{
    const device_desc_t *st = device_manager_find_by_addr(DEV_STM32_ADDR);
    gw_device_snapshot_t snap;
    uint16_t             regs[DEV_STM32_REG_COUNT];
    int                  li, hi, sti;

    (void)printf("用例3 uint16 与缩放\n");

    li  = device_manager_field_index(st, "light");
    hi  = device_manager_field_index(st, "humidity");
    sti = device_manager_field_index(st, "status");

    memset(regs, 0, sizeof(regs));
    regs[REG_LIGHT]    = 1234U;
    regs[REG_HUMIDITY] = 65U;
    regs[REG_STATUS]   = REG_STATUS_SENSOR_OK | REG_STATUS_FAN_ON;

    (void)device_manager_translate(st, regs, DEV_STM32_REG_COUNT, &snap);

    CHECK(snap.value_milli[li] == 1234000, "1234 lx 应为 1234000，实际 %ld",
          (long)snap.value_milli[li]);
    CHECK(snap.value_milli[hi] == 65000, "65%%RH 应为 65000，实际 %ld",
          (long)snap.value_milli[hi]);
    /* ★ 位域不做缩放，调用方按位取 —— 缩放会把 bit0 变成 bit0*1000 */
    CHECK(snap.value_milli[sti] == (int32_t)(REG_STATUS_SENSOR_OK | REG_STATUS_FAN_ON),
          "状态位域不应缩放，实际 %ld", (long)snap.value_milli[sti]);
    CHECK(device_manager_status_is_valid((uint16_t)snap.value_milli[sti]) == 1,
          "SENSOR_OK 位应判为有效");
    CHECK(snap.field_count == DEV_STM32_REG_COUNT, "字段数应为 %u，实际 %u",
          DEV_STM32_REG_COUNT, snap.field_count);
    CHECK(snap.valid == 1U, "翻译成功应置 valid");
}


/*==============================================================================
 * 用例 4：寄存器个数不足时不越界，且只影响相关字段
 *==============================================================================*/
static void test_short_frame(void)
{
    const device_desc_t *st = device_manager_find_by_addr(DEV_STM32_ADDR);
    gw_device_snapshot_t snap;
    uint16_t             regs[2];

    (void)printf("用例4 寄存器不足的短帧\n");

    regs[0] = REG_STATUS_SENSOR_OK;
    regs[1] = 500U;

    /* 只给了 2 个寄存器，描述表要 8 个 —— 不能读越界，必须如实标出来 */
    CHECK(device_manager_translate(st, regs, 2U, &snap) == GW_OK,
          "短帧也应返回 GW_OK（部分字段可用）");
    CHECK(snap.value_milli[0] == (int32_t)REG_STATUS_SENSOR_OK,
          "第 0 个字段仍应正确");
    CHECK(snap.value_milli[1] == 500000, "第 1 个字段仍应正确");
    CHECK(snap.valid == 0U, "★ 字段缺失必须把 valid 置 0，不能假装数据完整");
}


/*==============================================================================
 * 用例 5：last_seen / 在线状态记账
 *
 * ★ 核心不变量 1：收到任何合法帧都刷 last_seen，
 *   否则会出现"设备明明活着却被判离线"。
 * ★ 核心不变量 2：连续失败到阈值才算离线，且只在【上升沿】返回 1 ——
 *   单次超时可能只是总线干扰，立刻判离线会让告警疯狂抖动。
 *
 * 注意这里【不调 device_manager_store_init()】：
 *   初始化时已把从站预置成"在线"（给新设备一次机会），
 *   手动清空会把 online 打回 0，上升沿就永远不出现了。
 *==============================================================================*/
static void test_touch_and_fail(void)
{
    gw_device_snapshot_t snap;
    int                  i;

    (void)printf("用例5 last_seen 与失败计数\n");

    /* 初始化后应预置为在线 */
    (void)device_manager_get_snapshot(DEV_STM32_ADDR, &snap);
    CHECK(snap.online == 1U, "★ 初始化后从站应预置为在线（否则上升沿判不出来）");

    (void)device_manager_touch(DEV_WS231_ADDR, 1111U);
    CHECK(device_manager_get_snapshot(DEV_WS231_ADDR, &snap) == GW_OK, "应能取到快照");
    CHECK(snap.last_seen_ms == 1111U, "last_seen 应为 1111，实际 %llu",
          (unsigned long long)snap.last_seen_ms);
    CHECK(snap.online == 1U, "touch 后应为在线");

    /* 连续失败：前两次不该判离线（阈值 3），第三次才是上升沿 */
    CHECK(device_manager_mark_fail(DEV_STM32_ADDR, 3U) == 0, "第 1 次失败不应判离线");
    CHECK(device_manager_mark_fail(DEV_STM32_ADDR, 3U) == 0, "第 2 次失败不应判离线");
    CHECK(device_manager_mark_fail(DEV_STM32_ADDR, 3U) == 1, "★ 第 3 次失败应判离线（上升沿）");
    CHECK(device_manager_mark_fail(DEV_STM32_ADDR, 3U) == 0, "★ 已离线后不应重复报上升沿");

    (void)device_manager_get_snapshot(DEV_STM32_ADDR, &snap);
    CHECK(snap.online == 0U, "应已离线");
    CHECK(snap.fail_count == 4U, "失败计数应为 4，实际 %u", snap.fail_count);

    /* 成功必须把失败计数清零，否则"累计失败"会误判离线 */
    (void)device_manager_mark_ok(DEV_STM32_ADDR);
    (void)device_manager_get_snapshot(DEV_STM32_ADDR, &snap);
    CHECK(snap.fail_count == 0U, "★ 成功后 fail_count 必须清零");
    CHECK(snap.online == 1U, "成功后应在线");

    /* 成功率（千分数，避免浮点） */
    for (i = 0; i < 3; i++) {
        (void)device_manager_mark_ok(DEV_STM32_ADDR);
    }
    CHECK(device_manager_success_permille(DEV_STM32_ADDR) > 500U,
          "成功率应大于 50%%，实际 %u", device_manager_success_permille(DEV_STM32_ADDR));
}


int main(void)
{
    /* 测试里不要被日志刷屏 */
    (void)logger_init(LOG_LEVEL_ERROR, NULL, 1);

    (void)printf("=== test_device_manager ===\n");

    /* 挂载内置描述表（真实表，不用假表） */
    {
        uint8_t              n = 0U;
        const device_desc_t *t = device_manager_default_table(&n);
        CHECK(device_manager_init(t, n) == GW_OK, "设备表挂载应成功");
    }

    test_find_by_addr();
    test_int16_temperature();
    test_uint16_and_scale();
    test_short_frame();
    test_touch_and_fail();

    (void)printf("=== 通过 %d / 失败 %d ===\n", g_pass, g_fail);
    logger_close();
    return (g_fail == 0) ? 0 : 1;
}
