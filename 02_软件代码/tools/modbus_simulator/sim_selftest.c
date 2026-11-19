/*==============================================================================
 * sim_selftest.c
 *
 * 所属：tools/modbus_simulator/ · PC 侧工具
 * 作用：模拟器自检 —— 不用串口、不用硬件，直接喂帧验证从站逻辑和故障注入
 *
 * 为什么需要它：
 *   模拟器本身是"用来测别人的工具"，如果它自己是错的，
 *   就会带着整个联调跑偏（典型现象：网关明明写对了却一直超时）。
 *   所以模拟器也要能被验证，而且要在没有硬件、没有虚拟串口时就能验。
 *
 * 编译运行（MSYS2 / WSL / Linux）：
 *     cd tools/modbus_simulator
 *     gcc -std=c99 -Wall -Wextra -I../../protocol/include -I. \
 *         sim_selftest.c sim_common.c slave_stm32.c slave_ws231.c fault_inject.c \
 *         ../../protocol/src/crc16.c ../../protocol/src/modbus_codec.c \
 *         -o sim_selftest
 *     ./sim_selftest
 *==============================================================================*/

#include <stdio.h>
#include <string.h>
#include "sim_types.h"
#include "slave_stm32.h"
#include "slave_ws231.h"
#include "fault_inject.h"
#include "modbus.h"
#include "modbus_codec.h"

static int g_pass = 0;
static int g_fail = 0;

static void check(const char *name, int ok)
{
    if (ok) {
        g_pass++;
        printf("[通过] %s\n", name);
    } else {
        g_fail++;
        printf("[失败] %s\n", name);
    }
}

static void dump_hex(const char *tag, const uint8_t *b, size_t n)
{
    printf("       %s", tag);
    for (size_t i = 0; i < n; i++) {
        printf("%02X ", b[i]);
    }
    printf("\n");
}

static int bytes_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

/* 组一个读请求 / 写单寄存器请求（CRC 现算） */
static size_t mk_read(uint8_t addr, uint8_t fc, uint16_t start, uint16_t cnt, uint8_t *out)
{
    out[0] = addr; out[1] = fc;
    sim_put_u16_be(&out[2], start);
    sim_put_u16_be(&out[4], cnt);
    return sim_finish_frame(out, 6U);
}

static size_t mk_write(uint8_t addr, uint16_t reg, uint16_t val, uint8_t *out)
{
    out[0] = addr; out[1] = MODBUS_FC_WRITE_SINGLE_REG;
    sim_put_u16_be(&out[2], reg);
    sim_put_u16_be(&out[4], val);
    return sim_finish_frame(out, 6U);
}


/*==============================================================================
 * 自检 1：STM32 从站 —— 默认寄存器值
 *==============================================================================*/
static void test_stm32_defaults(void)
{
    printf("\n--- 自检 1：STM32 从站默认寄存器 ---\n");

    slave_stm32_t s;
    slave_stm32_init(&s, 1U);

    uint8_t req[16], out[300];
    size_t  req_len = mk_read(1U, MODBUS_FC_READ_HOLDING_REGS, 0U, SIM_STM32_REG_COUNT, req);
    size_t  out_len = 0U;

    sim_action_t act = slave_stm32_handle(&s, req, req_len, out, sizeof(out), &out_len);
    check("读 12 个寄存器 → RESPOND", act == SIM_RESPOND);
    check("响应长度 5+24=29", out_len == 29U);
    check("响应 CRC 正确", modbus_check_crc(out, out_len) == 1);

    uint16_t r[SIM_STM32_REG_COUNT];
    for (uint16_t i = 0U; i < SIM_STM32_REG_COUNT; i++) {
        r[i] = sim_get_u16_be(&out[3U + (size_t)i * 2U]);
    }
    check("STATUS = 0x0001（采集有效）", r[SIM_STM32_STATUS] == SIM_STATUS_SENSOR_OK);
    check("LIGHT = 720 lx", r[SIM_STM32_LIGHT] == 720U);
    check("TEMP = 264（26.4°C）", r[SIM_STM32_TEMP] == 264U);
    check("HUMIDITY = 55", r[SIM_STM32_HUMIDITY] == 55U);
    check("FAN_STATE = 0", r[SIM_STM32_FAN_STATE] == 0U);
    check("FAULT_CODE = 0", r[SIM_STM32_FAULT_CODE] == 0U);

    /* 地址不符 / CRC 错 → 静默 */
    req_len = mk_read(2U, MODBUS_FC_READ_HOLDING_REGS, 0U, 2U, req);
    out_len = 0U;
    check("发给地址 2 → 静默", slave_stm32_handle(&s, req, req_len, out, sizeof(out), &out_len) == SIM_SILENT);
    check("静默时 out_len = 0", out_len == 0U);

    req_len = mk_read(1U, MODBUS_FC_READ_HOLDING_REGS, 0U, 2U, req);
    req[req_len - 1U] ^= 0xFFU;
    check("CRC 错 → 静默", slave_stm32_handle(&s, req, req_len, out, sizeof(out), &out_len) == SIM_SILENT);
    check("静默计数被记录", s.dropped_addr == 1U && s.dropped_crc == 1U);
}


/*==============================================================================
 * 自检 2：STM32 从站 —— 数据漂移
 *==============================================================================*/
static void test_stm32_drift(void)
{
    printf("\n--- 自检 2：STM32 数据漂移 ---\n");

    slave_stm32_t s;
    slave_stm32_init(&s, 1U);

    /* 漂移关闭：数值一动不动 */
    uint16_t t0 = s.regs[SIM_STM32_TEMP];
    for (int i = 0; i < 50; i++) {
        slave_stm32_tick(&s, 100U, 0);
    }
    check("drift=0 时温度不变", s.regs[SIM_STM32_TEMP] == t0);

    /* 漂移开启：走 3 秒，温度必须变过 */
    slave_stm32_init(&s, 1U);
    uint16_t tmin = 0xFFFFU, tmax = 0U;
    for (int i = 0; i < 30; i++) {
        slave_stm32_tick(&s, 100U, 1);
        uint16_t t = s.regs[SIM_STM32_TEMP];
        if (t < tmin) { tmin = t; }
        if (t > tmax) { tmax = t; }
    }
    check("drift=1 时温度在变（3 秒内至少变过）", tmax > tmin);
    check("温度落在 200~350（20.0~35.0°C）", tmin >= 200U && tmax <= 350U);

    /* 走满一个完整来回（温度半周期 150 步 = 15 秒），确认能到两端 */
    slave_stm32_init(&s, 1U);
    tmin = 0xFFFFU; tmax = 0U;
    uint16_t hmin = 0xFFFFU, hmax = 0U, lmin = 0xFFFFU, lmax = 0U;
    for (int i = 0; i < 320; i++) {              /* 32 秒 */
        slave_stm32_tick(&s, 100U, 1);
        uint16_t t = s.regs[SIM_STM32_TEMP];
        uint16_t h = s.regs[SIM_STM32_HUMIDITY];
        uint16_t l = s.regs[SIM_STM32_LIGHT];
        if (t < tmin) { tmin = t; } if (t > tmax) { tmax = t; }
        if (h < hmin) { hmin = h; } if (h > hmax) { hmax = h; }
        if (l < lmin) { lmin = l; } if (l > lmax) { lmax = l; }
    }
    check("温度摆到过 200 和 350 两端", tmin == 200U && tmax == 350U);
    check("湿度落在 30~70", hmin >= 30U && hmax <= 70U);
    check("光照落在 100~1900", lmin >= 100U && lmax <= 1900U);
    check("采集有效位一直保持", (s.regs[SIM_STM32_STATUS] & SIM_STATUS_SENSOR_OK) != 0U);
}


/*==============================================================================
 * 自检 3：STM32 从站 —— 写命令 / 只读 / 异常
 *==============================================================================*/
static void test_stm32_write(void)
{
    printf("\n--- 自检 3：STM32 写命令与异常 ---\n");

    slave_stm32_t s;
    slave_stm32_init(&s, 1U);

    uint8_t req[16], out[64];
    size_t  req_len = mk_write(1U, SIM_STM32_FAN_CMD, 1U, req);
    size_t  out_len = 0U;

    sim_action_t act = slave_stm32_handle(&s, req, req_len, out, sizeof(out), &out_len);
    check("写 FAN_CMD=1 → RESPOND", act == SIM_RESPOND && out_len == 8U);
    check("响应原样回显", bytes_equal(out, req, 6U));
    check("响应 CRC 正确", modbus_check_crc(out, out_len) == 1);
    check("命令标志被置起", s.fan_cmd_latched == 1U && s.fan_cmd_value == 1U);
    check("★ FAN_STATE 同步为 1（模拟真设备行为）", s.regs[SIM_STM32_FAN_STATE] == 1U);
    check("★ STATUS 的 FAN_ON 位被置起", (s.regs[SIM_STM32_STATUS] & SIM_STATUS_FAN_ON) != 0U);

    /* 关风扇：状态位要跟着清 */
    req_len = mk_write(1U, SIM_STM32_FAN_CMD, 0U, req);
    (void)slave_stm32_handle(&s, req, req_len, out, sizeof(out), &out_len);
    check("写 FAN_CMD=0 后 FAN_STATE 回到 0", s.regs[SIM_STM32_FAN_STATE] == 0U);
    check("FAN_ON 位被清掉", (s.regs[SIM_STM32_STATUS] & SIM_STATUS_FAN_ON) == 0U);

    /* 非法值：和真固件一致，回异常 0x02 */
    req_len = mk_write(1U, SIM_STM32_FAN_CMD, 2U, req);
    (void)slave_stm32_handle(&s, req, req_len, out, sizeof(out), &out_len);
    check("写 FAN_CMD=2 → 异常 0x02", out_len == 5U && out[1] == 0x86U && out[2] == 0x02U);

    /* 写只读寄存器 */
    req_len = mk_write(1U, SIM_STM32_TEMP, 999U, req);
    (void)slave_stm32_handle(&s, req, req_len, out, sizeof(out), &out_len);
    check("写 TEMP（只读）→ 异常 0x02", out_len == 5U && out[2] == 0x02U);

    /* 不支持的功能码：0x05 写单线圈 */
    uint8_t raw[8];
    raw[0] = 1U; raw[1] = 0x05U; raw[2] = 0U; raw[3] = 8U; raw[4] = 0xFFU; raw[5] = 0U;
    size_t raw_len = sim_finish_frame(raw, 6U);
    (void)slave_stm32_handle(&s, raw, raw_len, out, sizeof(out), &out_len);
    check("功能码 0x05 → 异常 0x01", out_len == 5U && out[1] == 0x85U && out[2] == 0x01U);

    /* 读越界 */
    req_len = mk_read(1U, MODBUS_FC_READ_HOLDING_REGS, SIM_STM32_REG_COUNT, 1U, req);
    (void)slave_stm32_handle(&s, req, req_len, out, sizeof(out), &out_len);
    check("读越界 → 异常 0x02", out_len == 5U && out[2] == 0x02U);
}


/*==============================================================================
 * 自检 4：WS231 从站 —— 响应帧必须和手册原帧逐字节一致 ★
 *
 * 手册实测：01 03 0C 00 00 01 35 00 28 00 00 00 01 00 00 50 26
 *           故障=0 温度=309(30.9°C) 湿度=40 水浸=0 门磁=1 烟雾=0
 *==============================================================================*/
static void test_ws231_matches_manual(void)
{
    printf("\n--- 自检 4：WS231 响应帧与手册原帧对照 ---\n");

    const uint8_t manual[17] = {
        0x01, 0x03, 0x0C,
        0x00, 0x00,           /* 故障 = 0 */
        0x01, 0x35,           /* 温度 = 309 → 30.9°C */
        0x00, 0x28,           /* 湿度 = 40 */
        0x00, 0x00,           /* 水浸 = 0 */
        0x00, 0x01,           /* 门磁 = 1 */
        0x00, 0x00,           /* 烟雾 = 0 */
        0x50, 0x26            /* CRC */
    };

    slave_ws231_t w;
    slave_ws231_init(&w, 1U, 0U);
    w.fault_flag = 0U;
    w.temp_x10   = 309;
    w.humidity   = 40U;
    w.water      = 0U;
    w.door       = 1U;
    w.smoke      = 0U;

    /* (a) 0x03 读响应 */
    uint8_t req[16], out[64];
    size_t  req_len = mk_read(1U, MODBUS_FC_READ_HOLDING_REGS, 0U, 6U, req);
    size_t  out_len = 0U;
    sim_action_t act = slave_ws231_handle(&w, req, req_len, out, sizeof(out), &out_len);
    check("WS231 读 6 个寄存器 → RESPOND", act == SIM_RESPOND && out_len == 17U);
    check("★ 响应帧与手册原帧逐字节一致", bytes_equal(out, manual, 17U));
    if (!bytes_equal(out, manual, 17U)) {
        dump_hex("期望:", manual, 17U);
        dump_hex("实际:", out, out_len);
    }

    /* (b) 主动上报帧必须和 0x03 响应【完全一样】——
     *     这正是接收端只能靠"有没有在途请求"来区分的原因 */
    uint8_t rep[32];
    size_t  rep_len = slave_ws231_build_report(&w, rep, sizeof(rep));
    check("主动上报帧长 17", rep_len == 17U);
    check("★ 上报帧与读响应完全相同（格式歧义的根源）", bytes_equal(rep, manual, 17U));
}


/*==============================================================================
 * 自检 5：WS231 —— 负温度 / 改地址 / 主动上报节流
 *==============================================================================*/
static void test_ws231_behaviour(void)
{
    printf("\n--- 自检 5：WS231 负温度 / 改地址 / 主动上报 ---\n");

    slave_ws231_t w;
    slave_ws231_init(&w, 2U, 0U);

    /* ---- 负温度：按 int16 存取 ---- */
    w.temp_x10 = -50;                   /* -5.0°C */
    uint8_t req[16], out[64];
    size_t  req_len = mk_read(2U, MODBUS_FC_READ_HOLDING_REGS, SIM_WS231_TEMP, 1U, req);
    size_t  out_len = 0U;
    (void)slave_ws231_handle(&w, req, req_len, out, sizeof(out), &out_len);

    uint16_t raw = sim_get_u16_be(&out[3]);
    check("负温度原始值 = 0xFFCE", raw == 0xFFCEU);
    check("★ 按 int16 解释 = -50", (int16_t)raw == -50);

    /* ---- 改地址：改了真生效，但响应仍用旧地址 ---- */
    slave_ws231_init(&w, 2U, 0U);
    req_len = mk_write(2U, SIM_WS231_DEV_ADDR, 7U, req);
    (void)slave_ws231_handle(&w, req, req_len, out, sizeof(out), &out_len);
    check("改址响应 8 字节且回显请求", out_len == 8U && bytes_equal(out, req, 6U));
    check("★ 响应里的地址还是旧地址 2", out[0] == 2U);
    check("★ 从站地址真的变成了 7", w.addr == 7U);
    check("改址计数 +1", w.addr_changed == 1U);

    req_len = mk_read(2U, MODBUS_FC_READ_HOLDING_REGS, 0U, 1U, req);
    check("再用旧地址 2 问 → 静默（网关改址后必须换地址）",
          slave_ws231_handle(&w, req, req_len, out, sizeof(out), &out_len) == SIM_SILENT);

    req_len = mk_read(7U, MODBUS_FC_READ_HOLDING_REGS, 0U, 1U, req);
    check("用新地址 7 问 → RESPOND",
          slave_ws231_handle(&w, req, req_len, out, sizeof(out), &out_len) == SIM_RESPOND);

    /* ---- 主动上报：到点 + 无在途请求才发 ---- */
    slave_ws231_init(&w, 2U, 0U);
    uint8_t rep[32];
    size_t  rlen = slave_ws231_tick(&w, 500U, 1000U, 0, 0, rep, sizeof(rep));
    check("未到周期不发上报", rlen == 0U);
    rlen = slave_ws231_tick(&w, 600U, 1000U, 0, 0, rep, sizeof(rep));
    check("到周期且无在途请求 → 发一帧占 17 字节", rlen == 17U);
    check("上报帧 CRC 正确", modbus_check_crc(rep, rlen) == 1);
    check("上报计数 +1", w.reports_sent == 1U);

    rlen = slave_ws231_tick(&w, 1000U, 1000U, 1, 0, rep, sizeof(rep));
    check("★ 有在途请求时不上报（避免和响应撞车）", rlen == 0U);

    rlen = slave_ws231_tick(&w, 1000U, 0U, 0, 0, rep, sizeof(rep));
    check("--report-ms 0 → 主动上报关闭", rlen == 0U);

    /* ---- 读配置窗口 ---- */
    req_len = mk_read(2U, MODBUS_FC_READ_HOLDING_REGS, SIM_WS231_DEV_ADDR, 3U, req);
    (void)slave_ws231_handle(&w, req, req_len, out, sizeof(out), &out_len);
    check("读配置 0x0010~0x0012 → RESPOND", out_len == 11U);
    check("配置里读到的地址 = 2", sim_get_u16_be(&out[3]) == 2U);
    check("配置里读到的波特率编码 = 0（9600）", sim_get_u16_be(&out[5]) == 0U);
    check("配置里读到的版本号 = 0x0100", sim_get_u16_be(&out[7]) == 0x0100U);

    /* 跨窗口读（0x0005~0x0010 中间是空洞）→ 异常 0x02 */
    req_len = mk_read(2U, MODBUS_FC_READ_HOLDING_REGS, SIM_WS231_SMOKE, 3U, req);
    (void)slave_ws231_handle(&w, req, req_len, out, sizeof(out), &out_len);
    check("跨空洞读 → 异常 0x02", out_len == 5U && out[2] == 0x02U);
}


/*==============================================================================
 * 自检 6：故障注入
 *==============================================================================*/
static void test_fault_inject(void)
{
    printf("\n--- 自检 6：故障注入 ---\n");

    uint8_t req[16], frame[32];
    size_t  req_len = mk_read(1U, MODBUS_FC_READ_HOLDING_REGS, 0U, 6U, req);
    size_t  flen = req_len;
    memcpy(frame, req, req_len);

    sim_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));

    /* ---- 丢包：每 2 次丢 1 次 ---- */
    fault_inject_t fi;
    cfg.drop_n = 2U;
    fault_inject_init(&fi, &cfg);
    fi_action_t act;
    fault_inject_apply(&fi, frame, flen, &act);
    check("丢包：第 1 次正常发出", act.drop == 0U && act.nseg == 1U);
    fault_inject_apply(&fi, frame, flen, &act);
    check("丢包：第 2 次被丢弃", act.drop == 1U && act.nseg == 0U);
    check("丢包统计 = 1", fi.dropped == 1U);

    /* ---- 延迟 ---- */
    memset(&cfg, 0, sizeof(cfg));
    cfg.delay_ms = 120U;
    fault_inject_init(&fi, &cfg);
    fault_inject_apply(&fi, frame, flen, &act);
    check("延迟：第 1 段的 delay_ms = 120", act.nseg == 1U && act.seg[0].delay_ms == 120U);
    check("延迟：内容没被改动", bytes_equal(act.seg[0].data, frame, flen));
    check("延迟统计 = 1", fi.delayed == 1U);

    /* ---- 拆包：每 1 次都拆 ---- */
    memset(&cfg, 0, sizeof(cfg));
    cfg.split_n = 1U;
    fault_inject_init(&fi, &cfg);
    fault_inject_apply(&fi, frame, flen, &act);
    check("拆包：变成 2 段", act.nseg == 2U);
    check("拆包：两段长度之和 = 原帧长",
          (act.seg[0].len + act.seg[1].len) == flen);
    check("拆包：拼接后与原帧一致",
          bytes_equal(act.seg[0].data, frame, act.seg[0].len) &&
          bytes_equal(act.seg[1].data, frame + act.seg[0].len, act.seg[1].len));
    check("拆包：第 2 段带 5ms 延迟", act.seg[1].delay_ms == 5U);
    check("拆包统计 = 1", fi.split == 1U);

    /* ---- 粘包：每 2 次合并一次 ----
     * 语义：第 seq%n==0 次的那一帧【攒住不发】，下一次响应时带着它一起发。 */
    memset(&cfg, 0, sizeof(cfg));
    cfg.merge_n = 2U;
    fault_inject_init(&fi, &cfg);
    fault_inject_apply(&fi, frame, flen, &act);
    check("粘包：第 1 帧正常发出", act.nseg == 1U && act.seg[0].len == flen);
    fault_inject_apply(&fi, frame, flen, &act);
    check("粘包：第 2 帧被攒起来（本次什么都不发）", act.nseg == 0U && act.drop == 0U);
    check("粘包：滞留帧已就位", fi.hold_len == flen);
    fault_inject_apply(&fi, frame, flen, &act);
    check("粘包：第 3 帧带着滞留帧一起发（一次写两帧）",
          act.nseg == 1U && act.seg[0].len == flen * 2U);
    check("粘包：合并内容 = 两帧顺序拼接",
          bytes_equal(act.seg[0].data, frame, flen) &&
          bytes_equal(act.seg[0].data + flen, frame, flen));
    check("粘包统计 = 2（一次滞留 + 一次合并）", fi.merged == 2U);

    /* 退出前 flush 必须把滞留帧吐出来 */
    memset(&cfg, 0, sizeof(cfg));
    cfg.merge_n = 1U;
    fault_inject_init(&fi, &cfg);
    fault_inject_apply(&fi, frame, flen, &act);
    check("粘包（每 1 次）：第 1 帧滞留", act.nseg == 0U);
    fault_inject_flush(&fi, &act);
    check("flush 把滞留帧冲出来", act.nseg == 1U && act.seg[0].len == flen);
    check("flush 后 hold 清空", fi.hold_len == 0U);

    /* ---- 坏 CRC：每 1 次都改坏 ---- */
    memset(&cfg, 0, sizeof(cfg));
    cfg.badcrc_n = 1U;
    fault_inject_init(&fi, &cfg);
    fault_inject_apply(&fi, frame, flen, &act);
    check("坏CRC：还是一段", act.nseg == 1U && act.seg[0].len == flen);
    check("★ 坏CRC：改后的帧 CRC 校验失败",
          modbus_check_crc(act.seg[0].data, act.seg[0].len) == 0);
    check("坏CRC：只动了最后 1 个字节（数据域没被改）",
          bytes_equal(act.seg[0].data, frame, flen - 1U) &&
          act.seg[0].data[flen - 1U] != frame[flen - 1U]);
    check("坏CRC 统计 = 1", fi.badcrc == 1U);

    /* ---- 全关：原样透传 ---- */
    memset(&cfg, 0, sizeof(cfg));
    fault_inject_init(&fi, &cfg);
    fault_inject_apply(&fi, frame, flen, &act);
    check("全关时原样透传", act.nseg == 1U && act.seg[0].delay_ms == 0U &&
          bytes_equal(act.seg[0].data, frame, flen));
}


int main(void)
{
    printf("========================================\n");
    printf(" 双从站模拟器自检（不需要串口/硬件）\n");
    printf("========================================\n");

    test_stm32_defaults();
    test_stm32_drift();
    test_stm32_write();
    test_ws231_matches_manual();
    test_ws231_behaviour();
    test_fault_inject();

    printf("\n========================================\n");
    printf(" 结果：通过 %d 项，失败 %d 项\n", g_pass, g_fail);
    printf("========================================\n");

    if (g_fail == 0) {
        printf("✅ 全部通过 —— 模拟器行为可信，可以用它联调网关\n");
        return 0;
    }
    printf("❌ 有失败项 —— 先修模拟器，否则会把网关带偏\n");
    return 1;
}
