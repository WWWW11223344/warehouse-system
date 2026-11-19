/*==============================================================================
 * test_rule_engine.c
 *
 * 所属：gateway/tests/ · 单元测试
 * 作用：规则引擎：温度滞回 / 烟雾立即告警 / 优先级 / command_id 幂等 / 队列有界
 *
 * 编译运行：
 *   gcc -std=c99 -I../src -I../include -I../../protocol/include \
 *       test_rule_engine.c ../src/rule_engine.c ../src/logger.c -o t && ./t
 *==============================================================================*/

#include "../src/rule_engine.h"
#include "../src/logger.h"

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

/* 测试参数：30.0°C 开、28.0°C 关、持续 5s */
#define ON_X10     300
#define OFF_X10    280
#define LINGER_MS  5000U
#define WS_ADDR    2U
#define ST_ADDR    1U

static rule_engine_t g_re;

/* 事件计数：滞回测试要确认"只报一次" */
static uint32_t g_ev_smoke_alarm;
static uint32_t g_ev_temp_high;
static uint32_t g_ev_temp_recover;


static void on_event(const gw_event_t *ev, void *ctx)
{
    (void)ctx;
    switch (ev->code) {
    case GW_EVT_SMOKE_ALARM:  g_ev_smoke_alarm++;  break;
    case GW_EVT_TEMP_HIGH:    g_ev_temp_high++;    break;
    case GW_EVT_TEMP_RECOVER: g_ev_temp_recover++; break;
    default: break;
    }
}


static void setup(void)
{
    rule_config_t cfg;

    rule_config_defaults(&cfg);
    cfg.temp_on_x10    = ON_X10;
    cfg.temp_off_x10   = OFF_X10;
    cfg.temp_linger_ms = LINGER_MS;
    cfg.temp_addr      = WS_ADDR;
    cfg.smoke_addr     = ST_ADDR;
    cfg.actuator_addr  = ST_ADDR;
    cfg.fan_cmd_reg    = 0x0008U;

    (void)rule_engine_init(&g_re, &cfg);
    rule_engine_set_event_hook(&g_re, on_event, NULL);

    g_ev_smoke_alarm  = 0U;
    g_ev_temp_high    = 0U;
    g_ev_temp_recover = 0U;
}


static void feed_temp(int16_t temp_x10, uint64_t now_ms)
{
    rule_device_view_t v;

    memset(&v, 0, sizeof(v));
    v.addr     = WS_ADDR;
    v.online   = 1U;
    v.temp_x10 = temp_x10;
    (void)rule_engine_on_device(&g_re, &v, now_ms);
}


static void feed_smoke(uint8_t smoke, uint64_t now_ms)
{
    rule_device_view_t v;

    memset(&v, 0, sizeof(v));
    v.addr   = ST_ADDR;
    v.online = 1U;
    v.smoke  = smoke;
    (void)rule_engine_on_device(&g_re, &v, now_ms);
}


/*==============================================================================
 * 用例 1：★ 温度滞回 + 持续时间
 *
 *   ① 越过开阈值不立刻动作，要【持续】到 linger_ms
 *   ② 29.5°C 落在死区 → 保持原状态，绝不反复开关
 *   ③ 回到 28.0°C 才关，不是回到 30.0 就关（这就是滞回）
 *==============================================================================*/
static void test_hysteresis(void)
{
    gw_command_t cmd;

    (void)printf("用例1 温度滞回\n");
    setup();

    /* --- 刚到 30.5°C：不应立刻出命令 --- */
    feed_temp(305, 1000U);
    CHECK(rule_engine_queue_depth(&g_re) == 0U,
          "刚到阈值不应立刻出命令，深度=%u", rule_engine_queue_depth(&g_re));

    /* 持续 4.9s（还差一点）→ 仍不出 */
    feed_temp(305, 1000U + LINGER_MS - 100U);
    CHECK(rule_engine_queue_depth(&g_re) == 0U,
          "未满持续时间不应出命令，深度=%u", rule_engine_queue_depth(&g_re));

    /* 满 5s → 出"开风扇" */
    feed_temp(305, 1000U + LINGER_MS);
    CHECK(rule_engine_queue_depth(&g_re) == 1U,
          "满足持续时间应出 1 条命令，深度=%u", rule_engine_queue_depth(&g_re));
    CHECK(rule_engine_pop_highest(&g_re, &cmd) == GW_OK, "应能取出命令");
    CHECK(cmd.reg == 0x0008U, "应写风扇命令寄存器 0x0008，实际 0x%04X", cmd.reg);
    CHECK(cmd.value == 1U, "应写 1（开），实际 %u", cmd.value);
    CHECK(cmd.source == (uint8_t)GW_PRIO_THERMAL, "来源应为温控");
    CHECK(cmd.device_addr == ST_ADDR, "应写给 STM32，实际 %u", cmd.device_addr);
    CHECK(g_ev_temp_high == 1U, "温度超限事件应报 1 次，实际 %u", g_ev_temp_high);

    /* --- 死区 29.5 / 29.0°C：保持开，绝不出"关"命令 --- */
    feed_temp(295, 20000U);
    feed_temp(295, 30000U);
    feed_temp(290, 40000U);
    CHECK(rule_engine_queue_depth(&g_re) == 0U,
          "★ 死区内不应产生任何命令，深度=%u", rule_engine_queue_depth(&g_re));
    CHECK(rule_engine_fan_state(&g_re) == 1U, "死区内风扇应保持开");

    /* --- 降到 28.0°C 才开始计"关"的持续时间 --- */
    feed_temp(280, 50000U);
    CHECK(rule_engine_queue_depth(&g_re) == 0U, "刚到关阈值不应立刻关");
    feed_temp(280, 50000U + LINGER_MS);
    CHECK(rule_engine_queue_depth(&g_re) == 1U,
          "满足持续时间应出关风扇命令，深度=%u", rule_engine_queue_depth(&g_re));
    CHECK(rule_engine_pop_highest(&g_re, &cmd) == GW_OK, "应能取出关命令");
    CHECK(cmd.value == 0U, "应写 0（关），实际 %u", cmd.value);
    CHECK(rule_engine_fan_state(&g_re) == 0U, "风扇逻辑状态应为关");
    CHECK(g_ev_temp_recover == 1U, "温度恢复事件应报 1 次，实际 %u", g_ev_temp_recover);

    /* --- 幂等：已在目标状态时继续喂同样的值，不应重复出命令 --- */
    feed_temp(280, 50000U + LINGER_MS + 1000U);
    feed_temp(280, 50000U + LINGER_MS + 2000U);
    CHECK(rule_engine_queue_depth(&g_re) == 0U,
          "★ 已在目标状态时不应重复出命令，深度=%u", rule_engine_queue_depth(&g_re));
}


/*==============================================================================
 * 用例 2：★ 持续时间被中断必须清零（是"连续"而不是"累计"）
 *
 * 若实现成累计，车间温度在阈值附近抖十次就能凑够 5s，风扇会莫名其妙启动。
 *==============================================================================*/
static void test_linger_reset(void)
{
    (void)printf("用例2 持续时间中断清零\n");
    setup();

    feed_temp(305, 0U);                         /* 开始计时 */
    feed_temp(305, 2000U);                      /* 已持续 2s */
    feed_temp(290, 2500U);                      /* ★ 掉回死区：计时必须清零 */
    feed_temp(305, 3000U);                      /* 重新计时 */
    feed_temp(305, 3000U + LINGER_MS - 100U);   /* 只持续了 4.9s */
    CHECK(rule_engine_queue_depth(&g_re) == 0U,
          "★ 中断后重新计时，4.9s 不应出命令（累计实现会误触发）");

    feed_temp(305, 3000U + LINGER_MS);
    CHECK(rule_engine_queue_depth(&g_re) == 1U, "重新计满后应出命令");
}


/*==============================================================================
 * 用例 3：★ 烟雾 = 1 立即告警（不等持续时间）
 *==============================================================================*/
static void test_smoke_immediate(void)
{
    (void)printf("用例3 烟雾立即告警\n");
    setup();

    /* 第一毫秒就该报，不走 5s 的 linger */
    feed_smoke(1U, 1U);
    CHECK(g_ev_smoke_alarm == 1U, "★ 烟雾=1 应立刻报 1 次，实际 %u", g_ev_smoke_alarm);

    /* 持续有烟：只报上升沿，不刷屏 */
    feed_smoke(1U, 100U);
    feed_smoke(1U, 200U);
    CHECK(g_ev_smoke_alarm == 1U, "★ 持续有烟不应重复报警，实际 %u", g_ev_smoke_alarm);

    /* 解除 */
    feed_smoke(0U, 300U);
    CHECK(g_ev_smoke_alarm == 1U, "解除不应增加告警次数");

    /* 再来一次 → 新的上升沿，应该再报 */
    feed_smoke(1U, 400U);
    CHECK(g_ev_smoke_alarm == 2U, "新的上升沿应再报 1 次，实际 %u", g_ev_smoke_alarm);
}


/*==============================================================================
 * 用例 4：设备离线时规则必须冻结
 *
 * 离线意味着数据不可信。若还拿最后一帧的值去联动，
 * 就会出现"设备拔了线，风扇却被打开"这种荒唐事。
 *==============================================================================*/
static void test_offline_frozen(void)
{
    rule_device_view_t v;
    uint64_t           t;

    (void)printf("用例4 离线冻结\n");
    setup();

    memset(&v, 0, sizeof(v));
    v.addr     = WS_ADDR;
    v.online   = 0U;            /* 离线 */
    v.temp_x10 = 400;           /* 40°C 也不该动作 */

    for (t = 0U; t < 60000U; t += 5000U) {
        (void)rule_engine_on_device(&g_re, &v, t);
    }
    CHECK(rule_engine_queue_depth(&g_re) == 0U,
          "★ 离线时不应产生任何命令，深度=%u", rule_engine_queue_depth(&g_re));
    CHECK(rule_engine_fan_state(&g_re) == 0U, "离线时风扇状态应保持不变");
}


/*==============================================================================
 * 用例 5：★ 优先级 消防 > 温控 > 云端
 *
 * 出队必须按优先级而不是入队顺序：否则一条云端"关风扇"排在消防前面，
 * 着火时风扇就关了。
 *==============================================================================*/
static void test_priority(void)
{
    gw_command_t cmd;

    (void)printf("用例5 优先级出队\n");
    setup();

    /* 故意按"低 → 高"入队 */
    CHECK(rule_engine_push(&g_re, (uint8_t)GW_PRIO_CLOUD, ST_ADDR, 0x0009U, 1U, "cloud", 1U) == GW_OK,
          "云端命令应入队");
    CHECK(rule_engine_push(&g_re, (uint8_t)GW_PRIO_THERMAL, ST_ADDR, 0x0008U, 1U, "thermal", 2U) == GW_OK,
          "温控命令应入队");
    CHECK(rule_engine_push(&g_re, (uint8_t)GW_PRIO_FIRE, ST_ADDR, 0x0008U, 1U, "fire", 3U) == GW_OK,
          "消防命令应入队");
    CHECK(rule_engine_queue_depth(&g_re) == 3U, "队列应有 3 条");

    (void)rule_engine_pop_highest(&g_re, &cmd);
    CHECK(cmd.source == (uint8_t)GW_PRIO_FIRE, "★ 第一条应是消防，实际 prio=%u", cmd.source);
    CHECK(cmd.command_id == 3U, "应是第 3 条，实际 #%u", cmd.command_id);

    (void)rule_engine_pop_highest(&g_re, &cmd);
    CHECK(cmd.source == (uint8_t)GW_PRIO_THERMAL, "第二条应是温控，实际 prio=%u", cmd.source);

    (void)rule_engine_pop_highest(&g_re, &cmd);
    CHECK(cmd.source == (uint8_t)GW_PRIO_CLOUD, "第三条应是云端，实际 prio=%u", cmd.source);

    CHECK(rule_engine_pop_highest(&g_re, &cmd) == GW_ERR_NOT_FOUND, "队列应已空");

    /* 同级必须 FIFO */
    (void)rule_engine_push(&g_re, (uint8_t)GW_PRIO_CLOUD, ST_ADDR, 1U, 1U, "a", 10U);
    (void)rule_engine_push(&g_re, (uint8_t)GW_PRIO_CLOUD, ST_ADDR, 2U, 2U, "b", 11U);
    (void)rule_engine_pop_highest(&g_re, &cmd);
    CHECK(cmd.reg == 1U, "★ 同优先级应 FIFO，第一条应是先入队的 reg=1，实际 %u", cmd.reg);
    (void)rule_engine_pop_highest(&g_re, &cmd);
    CHECK(cmd.reg == 2U, "第二条应是 reg=2，实际 %u", cmd.reg);
}


/*==============================================================================
 * 用例 6：★ command_id 幂等
 *
 * MQTT 用 QoS1 时 broker 会重发。没有幂等，"告警复位"会被执行两遍，
 * 第二遍会把刚产生的新告警清掉。
 *==============================================================================*/
static void test_idempotent(void)
{
    gw_command_t cmd;

    (void)printf("用例6 command_id 幂等\n");
    setup();

    CHECK(rule_engine_submit_cloud_cmd(&g_re, 1001U, ST_ADDR, 0x000AU, 1U, 1U) == GW_OK,
          "首次云端命令应被接受");
    CHECK(rule_engine_queue_depth(&g_re) == 1U, "队列深度应为 1");

    /* ★ 同一个 command_id 再来（QoS1 重发） */
    CHECK(rule_engine_submit_cloud_cmd(&g_re, 1001U, ST_ADDR, 0x000AU, 1U, 2U) == GW_ERR_DUPLICATE,
          "★ 重复的 command_id 必须被拒");
    CHECK(rule_engine_queue_depth(&g_re) == 1U,
          "★ 重复命令不能进队列，深度=%u", rule_engine_queue_depth(&g_re));
    CHECK(rule_engine_total_dup(&g_re) == 1U, "重复计数应为 1，实际 %u",
          rule_engine_total_dup(&g_re));
    CHECK(rule_engine_is_duplicate(&g_re, 1001U) == 1, "查询应报告已存在");

    /* 不同的 id 正常通过 */
    CHECK(rule_engine_submit_cloud_cmd(&g_re, 1002U, ST_ADDR, 0x000AU, 1U, 3U) == GW_OK,
          "不同 id 应被接受");
    CHECK(rule_engine_queue_depth(&g_re) == 2U, "队列深度应为 2");

    (void)rule_engine_pop_highest(&g_re, &cmd);
    CHECK(cmd.command_id == 1001U, "应先出 1001");
    CHECK(cmd.source == (uint8_t)GW_PRIO_CLOUD, "云端命令来源应是 CLOUD");

    /* 规则自己生成的 id 也不能撞车 */
    CHECK(rule_engine_push(&g_re, (uint8_t)GW_PRIO_THERMAL, ST_ADDR, 0x0008U, 1U, "r", 9U) == GW_OK,
          "规则命令应入队");
    CHECK(rule_engine_queue_depth(&g_re) == 2U, "队列深度应为 2");
}


/*==============================================================================
 * 用例 7：★ 队列有界 —— 满了返回错误且必须计数，不能静默丢弃
 *==============================================================================*/
static void test_queue_bounded(void)
{
    uint8_t  i;
    int      rc = GW_OK;
    uint32_t ok_count = 0U;

    (void)printf("用例7 队列有界\n");
    setup();

    for (i = 0U; i < (uint8_t)(RULE_CMD_QUEUE_DEPTH + 4U); i++) {
        rc = rule_engine_push(&g_re, (uint8_t)GW_PRIO_CLOUD, ST_ADDR,
                              0x0009U, 1U, "flood", (uint64_t)i);
        if (rc == GW_OK) {
            ok_count++;
        }
    }
    CHECK(ok_count == RULE_CMD_QUEUE_DEPTH, "★ 应只接受 %u 条，实际 %u",
          RULE_CMD_QUEUE_DEPTH, ok_count);
    CHECK(rc == GW_ERR_QUEUE_FULL, "★ 满后必须返回 GW_ERR_QUEUE_FULL，实际 %d", rc);
    CHECK(rule_engine_queue_depth(&g_re) == RULE_CMD_QUEUE_DEPTH, "深度应封顶");
    CHECK(rule_engine_total_dropped(&g_re) == 4U,
          "★ 被丢弃的必须计数（不能静默丢），实际 %u", rule_engine_total_dropped(&g_re));

    /* 非法优先级应被拒 */
    CHECK(rule_engine_push(&g_re, 99U, ST_ADDR, 1U, 1U, "bad", 0U) == GW_ERR_PARAM,
          "非法优先级应被拒");
}


/*==============================================================================
 * 用例 8：坏帧保护
 *
 * 一个按 uint16 解析出的 6548.6°C（对应 raw=3000）不该触发告警 ——
 * 那是解析错误，不是真的着火。
 *==============================================================================*/
static void test_temp_sanity(void)
{
    (void)printf("用例8 温度范围保护\n");
    setup();

    feed_temp((int16_t)3000, 0U);       /* 300.0°C，明显是坏数据 */
    feed_temp((int16_t)3000, 100000U);
    CHECK(rule_engine_queue_depth(&g_re) == 0U,
          "★ 超范围温度不应触发命令，深度=%u", rule_engine_queue_depth(&g_re));

    /* 正常范围内的较高值仍应工作 */
    feed_temp(600, 200000U);
    feed_temp(600, 200000U + LINGER_MS);
    CHECK(rule_engine_queue_depth(&g_re) == 1U, "60.0C 应正常触发");
}


/*==============================================================================
 * 用例 9：reset 后状态干净、命令号重置，但事件钩子保留
 *==============================================================================*/
static void test_reset(void)
{
    (void)printf("用例9 reset 语义\n");
    setup();

    feed_smoke(1U, 0U);
    CHECK(g_ev_smoke_alarm == 1U, "应先报一次");
    CHECK(rule_engine_total_events(&g_re) >= 1U, "事件计数应增长");

    rule_engine_reset(&g_re);
    CHECK(rule_engine_queue_depth(&g_re) == 0U, "reset 后队列应清空");
    CHECK(rule_engine_fan_state(&g_re) == 0U, "reset 后风扇状态应清零");

    /* 钩子必须还在：reset 不该把上报通道切断 */
    feed_smoke(1U, 10U);
    CHECK(g_ev_smoke_alarm == 2U, "★ reset 后事件钩子应仍然有效");

    /* reset 后风扇时序也能重新工作 */
    feed_temp(305, 1000U);
    feed_temp(305, 1000U + LINGER_MS);
    CHECK(rule_engine_queue_depth(&g_re) == 1U, "reset 后滞回应照常工作");
}


int main(void)
{
    (void)logger_init(LOG_LEVEL_ERROR, NULL, 1);

    (void)printf("=== test_rule_engine ===\n");

    test_hysteresis();
    test_linger_reset();
    test_smoke_immediate();
    test_offline_frozen();
    test_priority();
    test_idempotent();
    test_queue_bounded();
    test_temp_sanity();
    test_reset();

    (void)printf("=== 通过 %d / 失败 %d ===\n", g_pass, g_fail);
    logger_close();
    return (g_fail == 0) ? 0 : 1;
}
