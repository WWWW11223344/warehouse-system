/*==============================================================================
 * test_modbus_slave_logic.c
 *
 * 所属：protocol/tests/ · 单元测试
 * 作用：验证 firmware/src/protocol/modbus_slave.c + reg_map.c 的从站逻辑（不需要硬件）
 *
 * 编译运行（MSYS2 / WSL / Linux）：
 *     cd C:/Users/we/Desktop/warehouse-system
 *     gcc -std=c99 -Wall -Wextra \
 *         -I protocol/include -I firmware/src/protocol \
 *         protocol/src/crc16.c protocol/src/modbus_codec.c \
 *         firmware/src/protocol/modbus_slave.c firmware/src/protocol/reg_map.c \
 *         protocol/tests/test_modbus_slave_logic.c \
 *         -o build/test_modbus_slave_logic
 *     ./build/test_modbus_slave_logic
 *
 * 【这个测试为什么重要】
 *   modbus_slave.c 是唯一"跑在 STM32 上、又很难在线调试"的模块：
 *   RS485 半双工，发错一帧就会和 WS231 抢总线，
 *   而现象只是"网关偶尔读不到数据"，非常难查。
 *   把逻辑搬到 PC 上测，能提前拦住绝大多数这类问题。
 *
 * ⚠️ 读 STM32 的寄存器时【不要用 modbus_parsed_t 的便捷字段】
 *   （temperature_x10 / humidity / smoke …）——
 *   那几个字段是按 WS231 的寄存器顺序（故障/温度/湿度…）映射的，
 *   STM32 的顺序是（状态/光照/人体/温度…），用便捷字段会张冠李戴。
 *   STM32 只用 p.data[] 按自己的下标取。
 *==============================================================================*/

#include <stdio.h>
#include <stdint.h>
#include "modbus_slave.h"
#include "reg_map.h"
#include "modbus.h"
#include "modbus_codec.h"

static int g_pass = 0;
static int g_fail = 0;

/*==============================================================================
 * 辅助：记一笔用例结果
 *==============================================================================*/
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

/*==============================================================================
 * 组帧辅助（CRC 一律现算，绝不手写死字节）
 *==============================================================================*/

/* 读保持/输入寄存器请求：地址 + fc + 起始(2) + 数量(2) + CRC */
static size_t build_read(uint8_t addr, uint8_t fc, uint16_t start, uint16_t cnt, uint8_t *out)
{
    out[0] = addr;
    out[1] = fc;
    out[2] = (uint8_t)(start >> 8);
    out[3] = (uint8_t)(start & 0xFFU);
    out[4] = (uint8_t)(cnt >> 8);
    out[5] = (uint8_t)(cnt & 0xFFU);
    (void)modbus_append_crc(out, 6U);
    return 8U;
}

/* 写单个寄存器请求：地址 + 0x06 + 寄存器(2) + 值(2) + CRC */
static size_t build_write_one(uint8_t addr, uint16_t reg, uint16_t val, uint8_t *out)
{
    out[0] = addr;
    out[1] = MODBUS_FC_WRITE_SINGLE_REG;
    out[2] = (uint8_t)(reg >> 8);
    out[3] = (uint8_t)(reg & 0xFFU);
    out[4] = (uint8_t)(val >> 8);
    out[5] = (uint8_t)(val & 0xFFU);
    (void)modbus_append_crc(out, 6U);
    return 8U;
}

/* 写多个寄存器请求：地址 + 0x10 + 起始(2) + 数量(2) + 字节数(1) + 数据 + CRC */
static size_t build_write_many(uint8_t addr, uint16_t start, uint16_t cnt,
                               const uint16_t *vals, uint8_t *out)
{
    out[0] = addr;
    out[1] = MODBUS_FC_WRITE_MULTIPLE_REGS;
    out[2] = (uint8_t)(start >> 8);
    out[3] = (uint8_t)(start & 0xFFU);
    out[4] = (uint8_t)(cnt >> 8);
    out[5] = (uint8_t)(cnt & 0xFFU);
    out[6] = (uint8_t)(cnt * 2U);
    for (uint16_t i = 0U; i < cnt; i++) {
        out[7U + i * 2U]      = (uint8_t)(vals[i] >> 8);
        out[7U + i * 2U + 1U] = (uint8_t)(vals[i] & 0xFFU);
    }
    (void)modbus_append_crc(out, 7U + (size_t)cnt * 2U);
    return (size_t)(9U + (size_t)cnt * 2U);
}

/* 任取一个功能码的裸帧（测不支持的功能码用） */
static size_t build_raw(uint8_t addr, uint8_t fc, const uint8_t *payload,
                        size_t payload_len, uint8_t *out)
{
    out[0] = addr;
    out[1] = fc;
    for (size_t i = 0U; i < payload_len; i++) {
        out[2U + i] = payload[i];
    }
    (void)modbus_append_crc(out, 2U + payload_len);
    return payload_len + 4U;
}

/* 从读响应里取第 idx 个寄存器（数据从 out[3] 开始，大端） */
static uint16_t resp_reg(const uint8_t *out, size_t idx)
{
    return (uint16_t)(((uint16_t)out[3U + idx * 2U] << 8) | out[4U + idx * 2U]);
}

/*==============================================================================
 * 断言辅助：必须是静默 / 必须是某个异常码
 *==============================================================================*/
static void expect_silent(const char *name, const uint8_t *req, size_t req_len)
{
    uint8_t out[64];
    size_t  out_len = 0xFFFFU;
    slave_action_t act = modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);

    if (act == SILENT && out_len == 0U) {
        g_pass++;
        printf("[通过] %s（静默）\n", name);
    } else {
        g_fail++;
        printf("[失败] %s：期望 SILENT/len=0，实际 act=%d len=%zu\n", name, (int)act, out_len);
        dump_hex("请求:", req, req_len);
    }
}

static void expect_exception(const char *name, const uint8_t *req, size_t req_len,
                             uint8_t expect_fc, uint8_t expect_exc)
{
    uint8_t out[300];
    size_t  out_len = 0U;
    slave_action_t act = modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);

    /* 异常响应固定 5 字节：地址 + (功能码|0x80) + 异常码 + CRC */
    int ok = (act == RESPOND) && (out_len == 5U) &&
             (out[0] == req[0]) &&
             (out[1] == (uint8_t)(expect_fc | MODBUS_EXCEPTION_FLAG)) &&
             (out[2] == expect_exc) &&
             (modbus_check_crc(out, out_len) == 1);

    if (ok) {
        g_pass++;
        printf("[通过] %s（异常码 0x%02X）\n", name, expect_exc);
    } else {
        g_fail++;
        printf("[失败] %s：期望 fc=0x%02X exc=0x%02X，实际 act=%d len=%zu",
               name, (uint8_t)(expect_fc | MODBUS_EXCEPTION_FLAG), expect_exc, (int)act, out_len);
        if (out_len >= 3U) {
            printf(" fc=0x%02X exc=0x%02X", out[1], out[2]);
        }
        printf("\n");
        dump_hex("请求:", req, req_len);
        if (out_len > 0U && out_len <= sizeof(out)) {
            dump_hex("响应:", out, out_len);
        }
    }
}


/*==============================================================================
 * 用例 1：读保持寄存器（先灌已知数据，再核对）
 *==============================================================================*/
static void test_read_holding(void)
{
    printf("\n--- 用例 1：读保持寄存器 ---\n");

    /* 灌入一组已知的采集值（app 层就是这么提交的） */
    reg_map_init();
    reg_map_commit_sensors(720U, 1U, 264, 55U, 0U, REG_STATUS_SENSOR_OK);
    reg_map_commit_fan_state(1U);

    uint8_t req[16];
    uint8_t out[300];
    size_t  req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 8U, req);
    size_t  out_len = 0U;

    slave_action_t act = modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);

    check("读 8 个寄存器 → RESPOND", act == RESPOND);
    check("响应长度 = 5 + 2*8 = 21", out_len == 21U);
    check("响应地址 = 1", out[0] == MODBUS_SLAVE_ADDR);
    check("响应功能码 = 0x03", out[1] == MODBUS_FC_READ_HOLDING_REGS);
    check("字节数字段 = 16", out[2] == 16U);
    check("响应 CRC 正确", modbus_check_crc(out, out_len) == 1);

    /* 逐项核对：寄存器的值必须和灌进去的一模一样 */
    check("STATUS = 0x0003（采集有效 + 风扇在转）", resp_reg(out, REG_STATUS) == 0x0003U);
    check("LIGHT = 720", resp_reg(out, REG_LIGHT) == 720U);
    check("PRESENCE = 1", resp_reg(out, REG_PRESENCE) == 1U);
    check("TEMP = 264", resp_reg(out, REG_TEMP) == 264U);
    check("HUMIDITY = 55", resp_reg(out, REG_HUMIDITY) == 55U);
    check("SMOKE = 0", resp_reg(out, REG_SMOKE) == 0U);
    check("FAN_STATE = 1", resp_reg(out, REG_FAN_STATE) == 1U);
    check("FAULT_CODE = 0", resp_reg(out, REG_FAULT_CODE) == 0U);

    /* 再用编解码层解一遍，确认"两条独立的代码路径"结论一致 */
    modbus_parsed_t p;
    int ret = modbus_parse_read_response(out, out_len, MODBUS_SLAVE_ADDR, 8U, &p);
    check("编解码层能解析这个响应", ret == MODBUS_OK && p.data_count == 8U);
    check("data[1]（光照）= 720", p.data[REG_LIGHT] == 720U);
    check("data[3]（温度）= 264", p.data[REG_TEMP] == 264U);

    /* 只读一个寄存器（子区间）也要对 */
    req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_HOLDING_REGS, REG_TEMP, 1U, req);
    act = modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);
    check("只读 TEMP → 长度 7", act == RESPOND && out_len == 7U);
    check("只读 TEMP 的值 = 264", resp_reg(out, 0) == 264U);
    check("字节数字段 = 2", out[2] == 2U);

    /* 0x04（读输入寄存器）在本项目里和 0x03 共用同一张表 */
    req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_INPUT_REGS, REG_LIGHT, 2U, req);
    act = modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);
    check("0x04 读光照+人体 → RESPOND", act == RESPOND && out_len == 9U);
    check("0x04 响应功能码仍是 0x04", out[1] == MODBUS_FC_READ_INPUT_REGS);
    check("0x04 数据与 0x03 一致", resp_reg(out, 0) == 720U && resp_reg(out, 1) == 1U);

    /* 读全部 12 个寄存器 —— 边界（start=0, count=REG_MAP_COUNT） */
    req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_HOLDING_REGS, 0x0000U,
                         REG_MAP_COUNT, req);
    act = modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);
    check("一次读全部 12 个寄存器 → RESPOND", act == RESPOND && out_len == 29U);
    check("全部读的字节数 = 24", out[2] == 24U);
    check("全部读的 CRC 正确", modbus_check_crc(out, out_len) == 1);
}


/*==============================================================================
 * 用例 2：地址不是我的 → 必须静默 ★
 *
 * 总线上还有 WS231（地址 2）。主站问它的时候我必须闭嘴，
 * 否则两个从站同时驱动 RS485 会撞车（半双工，谁都发不出去）。
 *==============================================================================*/
static void test_wrong_addr_silent(void)
{
    printf("\n--- 用例 2：地址不是我的 → 静默 ---\n");

    uint8_t req[16];
    size_t  req_len = 0U;

    modbus_slave_reset_stats();

    /* 地址 2（WS231 的） */
    req_len = build_read(0x02U, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 6U, req);
    expect_silent("读请求发给地址 2 → 静默", req, req_len);

    /* 地址 3、地址 0 也不行 */
    req_len = build_read(0x03U, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 6U, req);
    expect_silent("读请求发给地址 3 → 静默", req, req_len);
    req_len = build_read(0x00U, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 6U, req);
    expect_silent("广播地址 0（未实现广播）→ 静默", req, req_len);

    /* 写请求发给别人，也不能应答 */
    req_len = build_write_one(0x02U, REG_FAN_CMD, 1U, req);
    expect_silent("写请求发给地址 2 → 静默", req, req_len);

    /* ★ 静默了还要记一笔，否则线上出问题查不出来 */
    modbus_slave_stats_t st;
    modbus_slave_get_stats(&st);
    check("统计：dropped_addr = 4", st.dropped_addr == 4U);
    check("统计：frames_answered = 0（一个都没回）", st.frames_answered == 0U);
    check("统计：frames_in = 0（别人的帧不算我的）", st.frames_in == 0U);
}


/*==============================================================================
 * 用例 3：CRC 错 → 必须静默 ★
 *
 * 为什么 CRC 错也静默、而不是回一个异常帧：
 *   CRC 错说明整帧可能被干扰破坏，里面的地址和功能码【都不可信】——
 *   如果帧其实是问地址 2 的，我回一个异常帧就会和 WS231 撞车。
 *   规范也是这么要求的：这种情况保持静默。
 *==============================================================================*/
static void test_bad_crc_silent(void)
{
    printf("\n--- 用例 3：CRC 错 → 静默 ---\n");

    uint8_t req[16];
    size_t  req_len = 0U;

    modbus_slave_reset_stats();

    /* 帧本身合法，只把 CRC 砸坏 */
    req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 6U, req);
    req[req_len - 1U] ^= 0xFFU;
    expect_silent("CRC 高字节被破坏 → 静默", req, req_len);

    req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 6U, req);
    req[6] ^= 0x01U;                    /* 破坏数据域，CRC 自然对不上 */
    expect_silent("数据域被破坏 → 静默", req, req_len);

    /* 太短的帧：连 CRC 都不够，直接静默 */
    const uint8_t too_short[3] = { 0x01U, 0x03U, 0x00U };
    expect_silent("3 字节的残缺帧 → 静默", too_short, sizeof(too_short));

    const uint8_t garbage[6] = { 0xAAU, 0x55U, 0x0DU, 0x00U, 0x7FU, 0x01U };
    expect_silent("纯垃圾 → 静默", garbage, sizeof(garbage));

    /* 入参保护：空指针不能崩 */
    uint8_t out[64];
    size_t  out_len = 123U;
    check("rx=NULL → SILENT", modbus_slave_handle(NULL, 8U, out, sizeof(out), &out_len) == SILENT);
    check("out=NULL → SILENT", modbus_slave_handle(req, 8U, NULL, sizeof(out), &out_len) == SILENT);
    check("out_len=NULL → SILENT", modbus_slave_handle(req, 8U, out, sizeof(out), NULL) == SILENT);

    modbus_slave_stats_t st;
    modbus_slave_get_stats(&st);
    /* 只有 8 字节以上的坏帧才会走到 CRC 校验：3 字节的残缺帧在长度检查就被拦下，
     * 不计入 dropped_crc。所以这里是 3 不是 4。 */
    check("统计：dropped_crc = 3（3 个坏帧被记下）", st.dropped_crc == 3U);
    check("统计：exceptions_sent = 0（CRC 错不回异常）", st.exceptions_sent == 0U);
}


/*==============================================================================
 * 用例 4：写单个寄存器 —— 验证"只置标志不干活" ★
 *
 * 这是 reg_map 的设计核心：
 *   写命令寄存器时只置一个标志位，立刻回响应；
 *   真正的 GPIO/PWM 由 app 层在自己的周期里执行。
 *   所以写完以后 FAN_STATE 必须【还没变】—— 变了就说明协议层越权碰了外设。
 *==============================================================================*/
static void test_write_single(void)
{
    printf("\n--- 用例 4：写单个寄存器（只置标志不干活）---\n");

    reg_map_init();

    uint8_t req[16];
    uint8_t out[64];
    size_t  req_len = 0U;
    size_t  out_len = 0U;

    /* ---- 写 FAN_CMD = 1 ---- */
    req_len = build_write_one(MODBUS_SLAVE_ADDR, REG_FAN_CMD, 1U, req);
    slave_action_t act = modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);

    check("写 FAN_CMD → RESPOND", act == RESPOND);
    check("0x06 响应是 8 字节（原样回显）", out_len == 8U);
    check("响应与请求逐字节相同（回显）", out[0] == req[0] && out[1] == req[1] &&
          out[2] == req[2] && out[3] == req[3] && out[4] == req[4] && out[5] == req[5]);
    check("回显帧 CRC 正确", modbus_check_crc(out, out_len) == 1);

    /* ★★ 核心：命令只置了标志，外设状态此时【不能】变 */
    uint16_t v = 0U;
    (void)reg_map_read(REG_FAN_STATE, &v);
    check("★ 写 FAN_CMD 后 FAN_STATE 仍是 0（协议层没去开风扇）", v == 0U);
    (void)reg_map_read(REG_STATUS, &v);
    check("★ STATUS 的 FAN_ON 位仍是 0", (v & REG_STATUS_FAN_ON) == 0U);

    /* 标志确实置上了，app 层能取到，而且只取到一次 */
    uint8_t cmd = 0xFFU;
    check("app 层能取到风扇命令", reg_map_take_fan_cmd(&cmd) == 1);
    check("命令值 = 1", cmd == 1U);
    check("取过之后标志清零，不会再执行一次", reg_map_take_fan_cmd(&cmd) == 0);

    /* 命令镜像要更新，主站才能回读确认 */
    (void)reg_map_read(REG_FAN_CMD, &v);
    check("FAN_CMD 镜像 = 1（主站可回读）", v == 1U);

    /* ---- 写 BUZZER_CMD ---- */
    req_len = build_write_one(MODBUS_SLAVE_ADDR, REG_BUZZER_CMD, 1U, req);
    act = modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);
    check("写 BUZZER_CMD → RESPOND", act == RESPOND && out_len == 8U);
    check("蜂鸣器命令被置起", reg_map_take_buzzer_cmd(&cmd) == 1 && cmd == 1U);

    /* ---- 写 ALARM_RESET：自复位语义，读回来永远是 0 ---- */
    req_len = build_write_one(MODBUS_SLAVE_ADDR, REG_ALARM_RESET, 1U, req);
    act = modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);
    check("写 ALARM_RESET → RESPOND", act == RESPOND && out_len == 8U);
    check("告警复位请求被置起", reg_map_take_alarm_reset() == 1);
    check("取过之后不再重复触发", reg_map_take_alarm_reset() == 0);
    (void)reg_map_read(REG_ALARM_RESET, &v);
    check("ALARM_RESET 读回来是 0（自复位语义）", v == 0U);

    /* ---- 写 SEQ：原样保存，用于诊断主站是否还在轮询 ---- */
    req_len = build_write_one(MODBUS_SLAVE_ADDR, REG_SEQ, 0x1234U, req);
    act = modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);
    check("写 SEQ → RESPOND", act == RESPOND);
    check("SEQ 原样保存", reg_map_get_seq() == 0x1234U);

    /* ---- 写非法值：FAN_CMD 只接受 0/1 ---- */
    req_len = build_write_one(MODBUS_SLAVE_ADDR, REG_FAN_CMD, 2U, req);
    expect_exception("写 FAN_CMD = 2（非法值）→ 异常 0x02",
                     req, req_len, MODBUS_FC_WRITE_SINGLE_REG, MODBUS_EXC_ILLEGAL_DATA_ADDR);

    /* ---- 写越界地址 ---- */
    req_len = build_write_one(MODBUS_SLAVE_ADDR, 0x0100U, 1U, req);
    expect_exception("写不存在的地址 0x0100 → 异常 0x02",
                     req, req_len, MODBUS_FC_WRITE_SINGLE_REG, MODBUS_EXC_ILLEGAL_DATA_ADDR);
}


/*==============================================================================
 * 用例 5：写只读寄存器 → 异常码 0x02
 *==============================================================================*/
static void test_write_readonly(void)
{
    printf("\n--- 用例 5：写只读寄存器 → 异常 0x02 ---\n");

    reg_map_init();
    reg_map_commit_sensors(500U, 1U, 250, 50U, 0U, REG_STATUS_SENSOR_OK);

    uint8_t req[16];
    size_t  req_len = 0U;

    /* 只读区是 0x0000 ~ 0x0007（状态 + 采集值） */
    req_len = build_write_one(MODBUS_SLAVE_ADDR, REG_STATUS, 0xFFFFU, req);
    expect_exception("写 STATUS（只读）→ 异常 0x02",
                     req, req_len, MODBUS_FC_WRITE_SINGLE_REG, MODBUS_EXC_ILLEGAL_DATA_ADDR);

    req_len = build_write_one(MODBUS_SLAVE_ADDR, REG_TEMP, 999U, req);
    expect_exception("写 TEMP（只读）→ 异常 0x02",
                     req, req_len, MODBUS_FC_WRITE_SINGLE_REG, MODBUS_EXC_ILLEGAL_DATA_ADDR);

    req_len = build_write_one(MODBUS_SLAVE_ADDR, REG_LIGHT, 0U, req);
    expect_exception("写 LIGHT（只读）→ 异常 0x02",
                     req, req_len, MODBUS_FC_WRITE_SINGLE_REG, MODBUS_EXC_ILLEGAL_DATA_ADDR);

    req_len = build_write_one(MODBUS_SLAVE_ADDR, REG_FAULT_CODE, 0U, req);
    expect_exception("写 FAULT_CODE（只读）→ 异常 0x02",
                     req, req_len, MODBUS_FC_WRITE_SINGLE_REG, MODBUS_EXC_ILLEGAL_DATA_ADDR);

    /* ★ 只读保护真的挡住了：采集值一个都没被改掉 */
    uint16_t v = 0U;
    (void)reg_map_read(REG_TEMP, &v);
    check("★ 被拒的写没有污染 TEMP（仍 250）", v == 250U);
    (void)reg_map_read(REG_LIGHT, &v);
    check("★ 被拒的写没有污染 LIGHT（仍 500）", v == 500U);

    /* 可写区的边界：0x0008 是第一个可写寄存器 —— 必须 RESPOND，不能被当成只读 */
    req_len = build_write_one(MODBUS_SLAVE_ADDR, REG_FAN_CMD, 0U, req);
    uint8_t out[64];
    size_t  out_len = 0U;
    slave_action_t act = modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);
    check("0x0008（第一个可写寄存器）→ RESPOND", act == RESPOND && out_len == 8U);
}


/*==============================================================================
 * 用例 6：不支持的功能码 → 异常码 0x01
 *
 * 这里和 CRC 错的处理【不一样】：帧本身是完整可信的，
 * 只是功能不支持，所以必须告诉主站原因（0x01），否则主站只能干等超时。
 *==============================================================================*/
static void test_unsupported_fc(void)
{
    printf("\n--- 用例 6：不支持的功能码 → 异常 0x01 ---\n");

    reg_map_init();

    uint8_t req[16];
    size_t  req_len = 0U;
    const uint8_t payload4[4] = { 0x00U, 0x08U, 0xFFU, 0x00U };

    /* 0x05 写单个线圈 */
    req_len = build_raw(MODBUS_SLAVE_ADDR, 0x05U, payload4, 4U, req);
    expect_exception("功能码 0x05（写单线圈）→ 异常 0x01",
                     req, req_len, 0x05U, MODBUS_EXC_ILLEGAL_FUNCTION);

    /* 0x01 读线圈 */
    req_len = build_raw(MODBUS_SLAVE_ADDR, 0x01U, payload4, 4U, req);
    expect_exception("功能码 0x01（读线圈）→ 异常 0x01",
                     req, req_len, 0x01U, MODBUS_EXC_ILLEGAL_FUNCTION);

    /* 0x02 读离散输入 */
    req_len = build_raw(MODBUS_SLAVE_ADDR, 0x02U, payload4, 4U, req);
    expect_exception("功能码 0x02（读离散输入）→ 异常 0x01",
                     req, req_len, 0x02U, MODBUS_EXC_ILLEGAL_FUNCTION);

    /* 0x0F 写多个线圈 */
    req_len = build_raw(MODBUS_SLAVE_ADDR, 0x0FU, payload4, 4U, req);
    expect_exception("功能码 0x0F（写多线圈）→ 异常 0x01",
                     req, req_len, 0x0FU, MODBUS_EXC_ILLEGAL_FUNCTION);

    /* 0x11 报告从站 ID —— 很多主站会拿它探测设备。
     * 注意帧至少要 5 字节（否则连 CRC 都算不了，会被当成残缺帧静默丢掉）。 */
    const uint8_t payload1[1] = { 0x00U };
    req_len = build_raw(MODBUS_SLAVE_ADDR, 0x11U, payload1, 1U, req);
    expect_exception("功能码 0x11（报告从站ID）→ 异常 0x01",
                     req, req_len, 0x11U, MODBUS_EXC_ILLEGAL_FUNCTION);

    /* ★ 帧长不对（0x03 请求必须是 8 字节）也要回异常，而不是硬着头皮解析 */
    uint8_t short_req[8];
    short_req[0] = MODBUS_SLAVE_ADDR;
    short_req[1] = MODBUS_FC_READ_HOLDING_REGS;
    short_req[2] = 0x00U;
    short_req[3] = 0x00U;
    short_req[4] = 0x00U;
    (void)modbus_append_crc(short_req, 5U);     /* 7 字节的 0x03 请求 */
    expect_exception("0x03 请求只有 7 字节 → 异常 0x03",
                     short_req, 7U, MODBUS_FC_READ_HOLDING_REGS, MODBUS_EXC_ILLEGAL_DATA_VALUE);
}


/*==============================================================================
 * 用例 7：读越界 / 数量非法 / 缓冲不够 → 异常码
 *==============================================================================*/
static void test_read_range_errors(void)
{
    printf("\n--- 用例 7：读越界与非法数量 ---\n");

    reg_map_init();

    uint8_t req[16];
    size_t  req_len = 0U;

    /* 起始地址正好等于总数（0x000C = 12）*/
    req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_HOLDING_REGS, REG_MAP_COUNT, 1U, req);
    expect_exception("起始地址 = 12（越界）→ 异常 0x02",
                     req, req_len, MODBUS_FC_READ_HOLDING_REGS, MODBUS_EXC_ILLEGAL_DATA_ADDR);

    /* 起始合法但"起始+数量"越界：8 + 5 = 13 > 12 */
    req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_HOLDING_REGS,
                         REG_FAN_CMD, 5U, req);
    expect_exception("8 + 5 = 13（跨过边界）→ 异常 0x02",
                     req, req_len, MODBUS_FC_READ_HOLDING_REGS, MODBUS_EXC_ILLEGAL_DATA_ADDR);

    /* 从 0 读 13 个：差一个 */
    req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 13U, req);
    expect_exception("从 0 读 13 个（差一个）→ 异常 0x02",
                     req, req_len, MODBUS_FC_READ_HOLDING_REGS, MODBUS_EXC_ILLEGAL_DATA_ADDR);

    /* ★ 边界对照：正好读完最后一个（8 + 4 = 12）必须成功，不能误报越界 */
    uint8_t out[300];
    size_t  out_len = 0U;
    req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_HOLDING_REGS, 8U, 4U, req);
    slave_action_t act = modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);
    check("（对照）8 + 4 = 12 正好读完 → RESPOND", act == RESPOND && out_len == 13U);

    /* 数量 0：Modbus 规范不允许 */
    req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 0U, req);
    expect_exception("数量 0 → 异常 0x03（数据值非法）",
                     req, req_len, MODBUS_FC_READ_HOLDING_REGS, MODBUS_EXC_ILLEGAL_DATA_VALUE);

    /* 数量超过 125（MODBUS_MAX_READ_REGS） */
    req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 126U, req);
    expect_exception("数量 126（>125）→ 异常 0x03",
                     req, req_len, MODBUS_FC_READ_HOLDING_REGS, MODBUS_EXC_ILLEGAL_DATA_VALUE);

    /* ★ 调用方缓冲不够：宁可报异常，也绝不能写越界。
     *   读 8 个需要 21 字节，这里只给 20 字节。 */
    req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 8U, req);
    uint8_t small[20];
    out_len = 0U;
    act = modbus_slave_handle(req, req_len, small, sizeof(small), &out_len);
    check("输出缓冲不够 → 异常 0x04（从站故障）",
          act == RESPOND && out_len == 5U &&
          small[1] == (uint8_t)(MODBUS_FC_READ_HOLDING_REGS | MODBUS_EXCEPTION_FLAG) &&
          small[2] == MODBUS_EXC_SLAVE_FAILURE &&
          modbus_check_crc(small, 5U) == 1);
}


/*==============================================================================
 * 用例 8：写多个寄存器 0x10
 *==============================================================================*/
static void test_write_multiple(void)
{
    printf("\n--- 用例 8：写多个寄存器（0x10）---\n");

    reg_map_init();

    uint8_t req[64];
    uint8_t out[300];
    size_t  req_len = 0U;
    size_t  out_len = 0U;

    /* 一次写 FAN_CMD / BUZZER_CMD / ALARM_RESET / SEQ */
    const uint16_t vals[4] = { 1U, 1U, 1U, 0x1234U };
    req_len = build_write_many(MODBUS_SLAVE_ADDR, REG_FAN_CMD, 4U, vals, req);
    check("0x10 请求帧长 = 9 + 2*4 = 17", req_len == 17U);

    slave_action_t act = modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);
    check("0x10 → RESPOND", act == RESPOND);
    check("0x10 响应固定 8 字节（只回显起始和数量）", out_len == 8U);
    check("响应功能码 = 0x10", out[1] == MODBUS_FC_WRITE_MULTIPLE_REGS);
    check("回显起始地址 = 8", ((uint16_t)out[2] << 8 | out[3]) == REG_FAN_CMD);
    check("回显数量 = 4", ((uint16_t)out[4] << 8 | out[5]) == 4U);
    check("0x10 响应 CRC 正确", modbus_check_crc(out, out_len) == 1);

    /* 四个寄存器都真的生效了 */
    uint8_t cmd = 0U;
    check("FAN_CMD = 1 已生效", reg_map_take_fan_cmd(&cmd) == 1 && cmd == 1U);
    check("BUZZER_CMD = 1 已生效", reg_map_take_buzzer_cmd(&cmd) == 1 && cmd == 1U);
    check("ALARM_RESET 请求已置起", reg_map_take_alarm_reset() == 1);
    check("SEQ = 0x1234 已生效", reg_map_get_seq() == 0x1234U);

    uint16_t v = 0U;
    (void)reg_map_read(REG_FAN_CMD, &v);
    check("FAN_CMD 镜像 = 1", v == 1U);
    (void)reg_map_read(REG_SEQ, &v);
    check("SEQ 镜像 = 0x1234", v == 0x1234U);

    /* ---- 非法：帧长度和数量对不上（尾巴上多 2 个字节，CRC 重算成合法）----
     * 这样 CRC 能过、字节数字段也对，只有"总长度"这一条能拦住它。 */
    req_len = build_write_many(MODBUS_SLAVE_ADDR, REG_FAN_CMD, 2U, vals, req);
    check("（前置）0x10 写 2 个的帧长 = 13", req_len == 13U);
    req[13] = 0x00U;
    req[14] = 0x00U;
    (void)modbus_append_crc(req, 13U);          /* 把总长撑到 15，CRC 覆盖前 13 字节 */
    expect_exception("0x10 帧尾多 2 字节（长度与数量不符）→ 异常 0x03",
                     req, 15U, MODBUS_FC_WRITE_MULTIPLE_REGS, MODBUS_EXC_ILLEGAL_DATA_VALUE);

    /* ---- 非法：字节数字段与数量不一致 ---- */
    req_len = build_write_many(MODBUS_SLAVE_ADDR, REG_FAN_CMD, 3U, vals, req);
    req[6] = 0x04U;                             /* 声明 4 字节，但数量是 3（应为 6）*/
    (void)modbus_append_crc(req, req_len - 2U);
    expect_exception("0x10 数量 3 但字节数写 4 → 异常 0x03",
                     req, req_len, MODBUS_FC_WRITE_MULTIPLE_REGS, MODBUS_EXC_ILLEGAL_DATA_VALUE);

    /* ---- 非法：越界 ---- */
    req_len = build_write_many(MODBUS_SLAVE_ADDR, REG_SEQ, 2U, vals, req);
    expect_exception("0x10 写到 11+2=13（越界）→ 异常 0x02",
                     req, req_len, MODBUS_FC_WRITE_MULTIPLE_REGS, MODBUS_EXC_ILLEGAL_DATA_ADDR);

    /* ---- 非法：整段包含只读寄存器（8 起写 0x0007 —— 从只读的 FAULT_CODE 开始）*/
    req_len = build_write_many(MODBUS_SLAVE_ADDR, REG_FAULT_CODE, 2U, vals, req);
    expect_exception("0x10 从只读的 0x0007 起写 → 异常 0x02",
                     req, req_len, MODBUS_FC_WRITE_MULTIPLE_REGS, MODBUS_EXC_ILLEGAL_DATA_ADDR);

    /* ---- 非法：数量 0 ---- */
    req_len = build_write_many(MODBUS_SLAVE_ADDR, REG_FAN_CMD, 0U, vals, req);
    expect_exception("0x10 数量 0 → 异常 0x03",
                     req, req_len, MODBUS_FC_WRITE_MULTIPLE_REGS, MODBUS_EXC_ILLEGAL_DATA_VALUE);
}


/*==============================================================================
 * 用例 9：负温度全链路 ★（-50 灌进去，读出来还是 -50）
 *
 * -50 是"×10 之后的值"，也就是 -5.0°C（WS231 和本机都用 0.1°C 为单位）。
 * 如果哪一层用了 uint16_t，-50 会变成 65486，显示成 6548.6°C。
 * 这里走的是完整链路：组帧 → 从站 → 响应 → 解帧 → int16。
 *==============================================================================*/
static void test_negative_temperature(void)
{
    printf("\n--- 用例 9：负温度全链路（int16 有符号）---\n");

    const int16_t cases[4] = { -50, -1234, 309, 0 };
    const char *names[4] = { "-5.0°C", "-123.4°C", "+30.9°C", "0.0°C" };

    for (int i = 0; i < 4; i++) {
        reg_map_init();
        /* app 层提交采集结果：温度是有符号的 */
        reg_map_commit_sensors(300U, 0U, cases[i], 60U, 0U, REG_STATUS_SENSOR_OK);

        /* ① 组帧：读 REG_TEMP 一个寄存器 */
        uint8_t req[16];
        size_t  req_len = 0U;
        int ret = modbus_build_read_request(MODBUS_SLAVE_ADDR, REG_TEMP, 1U,
                                           req, sizeof(req), &req_len);
        check("组读温度请求", ret == MODBUS_OK && req_len == 8U);

        /* ② 从站处理 */
        uint8_t out[64];
        size_t  out_len = 0U;
        slave_action_t act = modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);
        if (act != RESPOND || out_len != 7U) {
            g_fail++;
            printf("[失败] %s：读温度失败 act=%d len=%zu\n", names[i], (int)act, out_len);
            continue;
        }

        /* ③ 解帧：先拿原始 16 位，再按 int16 解释 —— 这一步是易错点 */
        uint16_t raw = (uint16_t)(((uint16_t)out[3] << 8) | out[4]);
        int16_t  signed_val = (int16_t)raw;

        char name[96];
        snprintf(name, sizeof(name), "★ %s：读回 %d（原始 0x%04X）", names[i], (int)signed_val, raw);
        check(name, signed_val == cases[i]);

        /* ④ 负温度的字节模式必须是"补码"，不能被夹成 0 或 65535 */
        if (cases[i] < 0) {
            snprintf(name, sizeof(name), "   %s：高字节为 1（补码）", names[i]);
            check(name, out[3] >= 0x80U);
            snprintf(name, sizeof(name), "   %s：raw = %u（不能是负数/被截断）",
                     names[i], (unsigned)raw);
            check(name, raw == (uint16_t)cases[i]);
        }
    }

    /* 再走一遍"整块读"，确认温度在寄存器数组里也没被转丢符号 */
    reg_map_init();
    reg_map_commit_sensors(700U, 1U, -50, 40U, 0U, REG_STATUS_SENSOR_OK);
    reg_map_commit_fan_state(1U);

    uint8_t req[16];
    uint8_t out[300];
    size_t  req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 8U, req);
    size_t  out_len = 0U;
    slave_action_t act = modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);
    check("整块读 8 个寄存器 → RESPOND", act == RESPOND && out_len == 21U);

    uint16_t raw_temp = resp_reg(out, REG_TEMP);
    check("整块读：TEMP 原始值 = 0xFFCE", raw_temp == 0xFFCEU);
    check("整块读：按 int16 解释 = -50", (int16_t)raw_temp == -50);
    check("整块读：其它寄存器没被温度影响（LIGHT=700）", resp_reg(out, REG_LIGHT) == 700U);

    /* 编解码层解出来的原始 data[] 也必须是同一个补码值 */
    modbus_parsed_t p;
    int ret = modbus_parse_read_response(out, out_len, MODBUS_SLAVE_ADDR, 8U, &p);
    check("编解码层解析成功", ret == MODBUS_OK);
    check("★ data[3]（温度）= 0xFFCE，转 int16 = -50", p.data[REG_TEMP] == 0xFFCEU &&
          (int16_t)p.data[REG_TEMP] == -50);
}


/*==============================================================================
 * 用例 10：统计计数（诊断用）
 *==============================================================================*/
static void test_stats(void)
{
    printf("\n--- 用例 10：统计计数 ---\n");

    reg_map_init();
    modbus_slave_reset_stats();

    uint8_t req[16];
    uint8_t out[300];
    size_t  req_len = 0U;
    size_t  out_len = 0U;

    /* 1 个好帧 */
    req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 2U, req);
    (void)modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);
    /* 1 个别人的帧 */
    req_len = build_read(0x02U, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 2U, req);
    (void)modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);
    /* 1 个坏 CRC 帧 */
    req_len = build_read(MODBUS_SLAVE_ADDR, MODBUS_FC_READ_HOLDING_REGS, 0x0000U, 2U, req);
    req[0] ^= 0x01U;
    (void)modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);
    /* 1 个不支持的功能码（会发异常） */
    const uint8_t payload4[4] = { 0x00U, 0x08U, 0xFFU, 0x00U };
    req_len = build_raw(MODBUS_SLAVE_ADDR, 0x05U, payload4, 4U, req);
    (void)modbus_slave_handle(req, req_len, out, sizeof(out), &out_len);

    modbus_slave_stats_t st;
    modbus_slave_get_stats(&st);
    check("frames_in = 2（过 CRC 且地址是我的）", st.frames_in == 2U);
    check("frames_answered = 2", st.frames_answered == 2U);
    check("dropped_addr = 1", st.dropped_addr == 1U);
    check("dropped_crc = 1", st.dropped_crc == 1U);
    check("exceptions_sent = 1", st.exceptions_sent == 1U);

    modbus_slave_reset_stats();
    modbus_slave_get_stats(&st);
    check("reset 后统计全清零", st.frames_in == 0U && st.frames_answered == 0U &&
          st.dropped_addr == 0U && st.dropped_crc == 0U && st.exceptions_sent == 0U);

    modbus_slave_get_stats(NULL);       /* 不允许崩 */
    check("get_stats(NULL) 不崩", 1);
}


int main(void)
{
    printf("========================================\n");
    printf(" Modbus 从站逻辑单元测试（无需硬件）\n");
    printf(" 被测文件: firmware/src/protocol/modbus_slave.c + reg_map.c\n");
    printf("========================================\n");

    test_read_holding();            /* 1. 读保持寄存器 */
    test_wrong_addr_silent();       /* 2. 地址不符 → 静默 ★ */
    test_bad_crc_silent();          /* 3. CRC 错 → 静默 ★ */
    test_write_single();            /* 4. 写单个寄存器（只置标志）★ */
    test_write_readonly();          /* 5. 写只读 → 0x02 */
    test_unsupported_fc();          /* 6. 不支持的功能码 → 0x01 */
    test_read_range_errors();       /* 7. 读越界 / 数量非法 / 缓冲不够 */
    test_write_multiple();          /* 8. 写多个寄存器 0x10 */
    test_negative_temperature();    /* 9. 负温度全链路 ★ */
    test_stats();                   /* 10. 统计计数 */

    printf("\n========================================\n");
    printf(" 结果：通过 %d 项，失败 %d 项\n", g_pass, g_fail);
    printf("========================================\n");

    if (g_fail == 0) {
        printf("✅ 全部通过 —— 从站逻辑正确，可以用它测网关\n");
        return 0;
    }
    printf("❌ 有失败项 —— 从站逻辑有问题，先修再联调硬件\n");
    return 1;
}
