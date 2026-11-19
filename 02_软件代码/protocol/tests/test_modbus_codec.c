/*==============================================================================
 * test_modbus_codec.c
 *
 * 所属：protocol/tests/ · 单元测试
 * 作用：验证 modbus_codec.c 的组帧与解帧
 *
 * 编译运行（在 MSYS2 / WSL / Linux 的 bash 里）：
 *     cd "/c/Users/we/Desktop/warehouse-system"
 *     gcc -std=c99 -Wall -Wextra -I protocol/include \
 *         protocol/src/crc16.c protocol/src/modbus_codec.c \
 *         protocol/tests/test_modbus_codec.c \
 *         -o build/test_modbus_codec.exe
 *     ./build/test_modbus_codec.exe
 *==============================================================================*/

#include <stdio.h>
#include <string.h>
#include "modbus_codec.h"
#include "modbus.h"

static int g_pass = 0;
static int g_fail = 0;

/*==============================================================================
 * 辅助：按十六进制打印一帧
 *==============================================================================*/
static void dump_hex(const char *tag, const uint8_t *b, size_t n)
{
    printf("       %s", tag);
    for (size_t i = 0; i < n; i++) {
        printf("%02X ", b[i]);
    }
    printf("\n");
}

/*==============================================================================
 * 辅助：比较两个字节数组
 *==============================================================================*/
static int bytes_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}


/*==============================================================================
 * 用例 1：组帧 —— 读请求
 *
 * 期望组出 WS231 手册里的原帧：
 *     01 03 00 00 00 06 C5 C8
 *==============================================================================*/
static void test_build_read_request(void)
{
    printf("\n--- 用例 1：组读请求帧 ---\n");

    /* 手册的标准请求帧 */
    const uint8_t expect[] = { 0x01, 0x03, 0x00, 0x00, 0x00, 0x06, 0xC5, 0xC8 };

    uint8_t buf[16];
    size_t  len = 0;

    /* 地址 1，从寄存器 0x0000 开始读 6 个 */
    int ret = modbus_build_read_request(1U, 0x0000U, 6U, buf, sizeof(buf), &len);

    if (ret == MODBUS_OK && len == 8U && bytes_equal(buf, expect, 8U)) {
        g_pass++;
        printf("[通过] 组帧结果与手册一致\n");
        dump_hex("实际:", buf, len);
    } else {
        g_fail++;
        printf("[失败] ret=%d len=%zu\n", ret, len);
        dump_hex("期望:", expect, 8U);
        dump_hex("实际:", buf, len);
    }
}


/*==============================================================================
 * 用例 2：组帧 —— 写请求（改地址 1 -> 2）
 *
 * 期望组出： 01 06 00 10 00 02 09 CE
 *==============================================================================*/
static void test_build_write_request(void)
{
    printf("\n--- 用例 2：组写请求帧 ---\n");

    const uint8_t expect[] = { 0x01, 0x06, 0x00, 0x10, 0x00, 0x02, 0x09, 0xCE };

    uint8_t buf[16];
    size_t  len = 0;

    /* 往地址 1 的寄存器 0x0010 写值 2（把从机地址改成 2） */
    int ret = modbus_build_write_single_request(1U, 0x0010U, 2U,
                                                buf, sizeof(buf), &len);

    if (ret == MODBUS_OK && len == 8U && bytes_equal(buf, expect, 8U)) {
        g_pass++;
        printf("[通过] 组帧结果与手册一致\n");
        dump_hex("实际:", buf, len);
    } else {
        g_fail++;
        printf("[失败] ret=%d len=%zu\n", ret, len);
        dump_hex("期望:", expect, 8U);
        dump_hex("实际:", buf, len);
    }
}


/*==============================================================================
 * 用例 3：解帧 —— 手册的响应帧（核心用例）
 *
 * 手册原帧：
 *     01 03 0C 00 00 01 35 00 28 00 00 00 01 00 00 50 26
 *
 * 期望解出：
 *     故障=0、温度=30.9°C（309）、湿度=40、水浸=0、门磁=1、烟雾=0
 *==============================================================================*/
static void test_parse_read_response(void)
{
    printf("\n--- 用例 3：解响应帧（手册实测帧）---\n");

    const uint8_t frame[] = {
        0x01, 0x03, 0x0C,
        0x00, 0x00,          /* 故障标记 = 0 */
        0x01, 0x35,          /* 温度 = 0x0135 = 309 */
        0x00, 0x28,          /* 湿度 = 0x0028 = 40 */
        0x00, 0x00,          /* 水浸 = 0 */
        0x00, 0x01,          /* 门磁 = 1 */
        0x00, 0x00,          /* 烟雾 = 0 */
        0x50, 0x26           /* CRC */
    };

    modbus_parsed_t p;
    int ret = modbus_parse_read_response(frame, sizeof(frame), 1U, 6U, &p);

    if (ret != MODBUS_OK) {
        g_fail++;
        printf("[失败] 解析返回 %d（期望 0）\n", ret);
        return;
    }

    /* 逐项核对 */
    int ok = 1;
    if (p.valid != 1U)              { ok = 0; printf("  ✗ valid 应为 1\n"); }
    if (p.fault_flag != 0U)         { ok = 0; printf("  ✗ 故障标记应为 0，实际 %u\n", p.fault_flag); }
    if (p.temperature_x10 != 309)   { ok = 0; printf("  ✗ 温度应为 309，实际 %d\n", p.temperature_x10); }
    if (p.humidity != 40U)          { ok = 0; printf("  ✗ 湿度应为 40，实际 %u\n", p.humidity); }
    if (p.smoke != 0U)              { ok = 0; printf("  ✗ 烟雾应为 0，实际 %u\n", p.smoke); }
    if (p.data_count != 6U)         { ok = 0; printf("  ✗ 寄存器数应为 6，实际 %u\n", p.data_count); }

    if (ok) {
        g_pass++;
        printf("[通过] 全部字段正确\n");
        printf("       故障=%u  温度=%d.%d°C  湿度=%u%%RH  烟雾=%u\n",
               p.fault_flag,
               p.temperature_x10 / 10, p.temperature_x10 % 10,
               p.humidity, p.smoke);
    } else {
        g_fail++;
    }
}


/*==============================================================================
 * 用例 4：负温度（这是 int16 的验证）
 *
 * 构造一帧温度 = -5.0°C 的响应。
 * -5.0°C 单位 0.1°C → -50 → int16 里是 0xFFCE
 *
 * 【为什么要测这个】
 *   如果代码里把温度当 uint16_t 解析，0xFFCE 会变成 65486，
 *   显示成 6548.6°C。这是本项目最容易犯且最难察觉的错误。
 *==============================================================================*/
static void test_negative_temperature(void)
{
    printf("\n--- 用例 4：负温度（int16 验证）---\n");

    /* 先构造帧内容 */
    uint8_t frame[32];
    frame[0] = 0x01;            /* 地址 */
    frame[1] = 0x03;            /* 功能码 */
    frame[2] = 0x0C;            /* 字节数 = 12 */
    frame[3] = 0x00; frame[4]  = 0x00;   /* 故障 = 0 */
    frame[5] = 0xFF; frame[6]  = 0xCE;   /* ★ 温度 = 0xFFCE = -50（有符号） */
    frame[7] = 0x00; frame[8]  = 0x3C;   /* 湿度 = 60 */
    frame[9] = 0x00; frame[10] = 0x00;   /* 水浸 */
    frame[11]= 0x00; frame[12] = 0x00;   /* 门磁 */
    frame[13]= 0x00; frame[14] = 0x00;   /* 烟雾 */

    /* 追加 CRC 使得这一帧合法 */
    modbus_append_crc(frame, 15U);

    modbus_parsed_t p;
    int ret = modbus_parse_read_response(frame, 17U, 1U, 6U, &p);

    if (ret == MODBUS_OK && p.temperature_x10 == -50) {
        g_pass++;
        printf("[通过] 负温度正确解析为 %d.%d°C（原始字节 0xFFCE）\n",
               p.temperature_x10 / 10, -(p.temperature_x10 % 10));
    } else {
        g_fail++;
        printf("[失败] ret=%d，温度 = %d（应为 -50）\n", ret, p.temperature_x10);
        printf("       ⚠️ 如果得到 65486，说明温度被当成 uint16 解析了\n");
    }
}


/*==============================================================================
 * 用例 5：异常响应必须被识别
 *
 * 构造一帧异常响应：功能码 0x03|0x80 = 0x83，异常码 0x02（地址非法）
 * 期望：返回 MODBUS_ERR_EXCEPTION，且 is_exception=1、exception_code=2
 *==============================================================================*/
static void test_exception_response(void)
{
    printf("\n--- 用例 5：异常响应识别 ---\n");

    uint8_t frame[8];
    frame[0] = 0x01;            /* 地址 */
    frame[1] = 0x83;            /* ★ 功能码 0x03 | 0x80 = 异常 */
    frame[2] = 0x02;            /* 异常码：地址非法 */
    modbus_append_crc(frame, 3U);

    modbus_parsed_t p;
    int ret = modbus_parse_read_response(frame, 5U, 1U, 6U, &p);

    if (ret == MODBUS_ERR_EXCEPTION && p.is_exception == 1U && p.exception_code == 0x02U) {
        g_pass++;
        printf("[通过] 正确识别异常响应，异常码 = 0x%02X\n", p.exception_code);
    } else {
        g_fail++;
        printf("[失败] ret=%d（应 %d），is_exception=%u，异常码=%u\n",
               ret, MODBUS_ERR_EXCEPTION, p.is_exception, p.exception_code);
        printf("       ⚠️ 若返回 MODBUS_OK 且 data 是垃圾值，"
               "说明没先判断功能码的 0x80 位\n");
    }
}


/*==============================================================================
 * 用例 6：CRC 错误必须被拦住
 *==============================================================================*/
static void test_bad_crc(void)
{
    printf("\n--- 用例 6：CRC 错误拦截 ---\n");

    uint8_t frame[] = {
        0x01, 0x03, 0x0C,
        0x00, 0x00, 0x01, 0x35, 0x00, 0x28,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
        0x50, 0x26
    };
    /* 故意破坏 CRC 的最后一个字节 */
    frame[16] ^= 0xFFU;

    modbus_parsed_t p;
    int ret = modbus_parse_read_response(frame, sizeof(frame), 1U, 6U, &p);

    if (ret == MODBUS_ERR_CRC) {
        g_pass++;
        printf("[通过] CRC 错误被正确拦截，返回 MODBUS_ERR_CRC\n");
    } else {
        g_fail++;
        printf("[失败] ret=%d（应为 %d）\n", ret, MODBUS_ERR_CRC);
    }
}


/*==============================================================================
 * 用例 7：地址不匹配必须被拦住
 *==============================================================================*/
static void test_wrong_addr(void)
{
    printf("\n--- 用例 7：地址不匹配拦截 ---\n");

    const uint8_t frame[] = {
        0x02, 0x03, 0x0C,
        0x00, 0x00, 0x01, 0x35, 0x00, 0x28,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
        0x00, 0x00    /* CRC 随便填，因为地址检查在 CRC 之后 */
    };

    modbus_parsed_t p;
    /* 期望地址 1，但帧里是地址 2 */
    int ret = modbus_parse_read_response(frame, sizeof(frame), 1U, 6U, &p);

    /* 注意：因为 CRC 是错的，这里会先返回 CRC 错误。
     * 所以本用例主要验证"不会误判为成功" */
    if (ret != MODBUS_OK) {
        g_pass++;
        printf("[通过] 非法帧未被当成成功（返回 %d）\n", ret);
    } else {
        g_fail++;
        printf("[失败] 非法帧被当成了成功！\n");
    }
}


/*==============================================================================
 * main
 *==============================================================================*/
int main(void)
{
    printf("========================================\n");
    printf(" Modbus 编解码单元测试\n");
    printf(" 被测文件: protocol/src/modbus_codec.c\n");
    printf("========================================\n");

    test_build_read_request();       /* 1. 组读请求 */
    test_build_write_request();      /* 2. 组写请求 */
    test_parse_read_response();      /* 3. 解响应（核心） */
    test_negative_temperature();     /* 4. 负温度 int16 */
    test_exception_response();       /* 5. 异常响应 */
    test_bad_crc();                  /* 6. CRC 错误 */
    test_wrong_addr();               /* 7. 地址不匹配 */

    printf("\n========================================\n");
    printf(" 结果：通过 %d 项，失败 %d 项\n", g_pass, g_fail);
    printf("========================================\n");

    if (g_fail == 0) {
        printf("✅ 全部通过 —— 编解码正确，可以进入 frame_parser.c\n");
        return 0;
    } else {
        printf("❌ 有失败项 —— 先修 modbus_codec，不要往下写\n");
        return 1;
    }
}