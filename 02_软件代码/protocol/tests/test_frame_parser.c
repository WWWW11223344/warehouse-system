/*==============================================================================
 * test_frame_parser.c
 *
 * 所属：protocol/tests/ · 单元测试
 * 作用：验证 frame_parser.c —— 整帧 / 半包 / 粘包 / 垃圾重同步 / 坏帧 / 边界 / 输出缓冲过小
 *
 * 编译运行（MSYS2 / WSL / Linux）：
 *     cd C:/Users/we/Desktop/warehouse-system
 *     gcc -std=c99 -Wall -Wextra -I protocol/include \
 *         protocol/src/crc16.c protocol/src/modbus_codec.c \
 *         protocol/src/frame_parser.c protocol/tests/test_frame_parser.c \
 *         -o build/test_frame_parser
 *     ./build/test_frame_parser
 *
 * 【为什么测试帧不手写死字节】
 *   手写 CRC 一定会写错，而且错了还不知道是"帧写错了"还是"分帧器错了"。
 *   所以下面的合法帧全部用 modbus_append_crc() 现算 ——
 *   顺便把"组帧"和"分帧"这两个模块的配合也一起验证了。
 *   唯一手写死字节的地方是 01 03 00 00 00 06 C5 C8 这种手册原帧，
 *   用作"组帧正确性"的锚点。
 *==============================================================================*/

#include <stdio.h>
#include <stdint.h>
/*------------------------------------------------------------------------------
 * ★ 本测试针对【从站侧】分帧器（STM32 收到的是请求）
 *
 *   私有功能码 0x41~0x44 的请求/响应长度不同，靠 frame_parser.h 里的
 *   FRAME_PARSER_SLAVE_SIDE 在编译期区分方向。
 *
 *   ⚠️ 编译【整个测试】时必须加 -DFRAME_PARSER_SLAVE_SIDE=1，
 *      因为 frame_parser.c 是单独的编译单元，看不到本文件的宏。
 *      run_tests.sh 里已经加好了；手工编译时别忘了：
 *
 *      gcc -DFRAME_PARSER_SLAVE_SIDE=1 ... test_frame_parser.c \
 *          crc16.c modbus_codec.c frame_parser.c
 *
 *   网关（主站侧）不加这个宏，走响应长度分支。
 *---------------------------------------------------------------------------*/

#include "frame_parser.h"
#include "modbus_codec.h"
#include "modbus.h"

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

/* 辅助：十六进制打印（失败时定位用） */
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


/*==============================================================================
 * 帧构造辅助（全部用 modbus_append_crc 现算 CRC，共 8/17/5 三种长度）
 *==============================================================================*/

/* 读请求：地址 + 0x03 + 起始(2) + 数量(2) + CRC = 8 字节 */
static size_t build_read_req(uint8_t addr, uint16_t start, uint16_t cnt, uint8_t *out)
{
    out[0] = addr;
    out[1] = MODBUS_FC_READ_HOLDING_REGS;
    out[2] = (uint8_t)(start >> 8);
    out[3] = (uint8_t)(start & 0xFFU);
    out[4] = (uint8_t)(cnt >> 8);
    out[5] = (uint8_t)(cnt & 0xFFU);
    (void)modbus_append_crc(out, 6U);
    return 8U;
}

/* 读响应（按 WS231 的 6 个寄存器顺序）：地址+0x03+0x0C+12 字节数据+CRC = 17 字节 */
static size_t build_read_resp(uint8_t addr, int16_t temp_x10, uint16_t humidity, uint8_t *out)
{
    out[0] = addr;
    out[1] = MODBUS_FC_READ_HOLDING_REGS;
    out[2] = 0x0CU;                                  /* 字节数 = 12 */
    out[3] = 0x00U; out[4]  = 0x00U;                 /* 故障标记 */
    out[5] = (uint8_t)((uint16_t)temp_x10 >> 8);     /* ★ 温度，有符号 */
    out[6] = (uint8_t)((uint16_t)temp_x10 & 0xFFU);
    out[7] = (uint8_t)(humidity >> 8);               /* 湿度 */
    out[8] = (uint8_t)(humidity & 0xFFU);
    out[9] = 0x00U; out[10] = 0x00U;                 /* 水浸 */
    out[11]= 0x00U; out[12] = 0x01U;                 /* 门磁 */
    out[13]= 0x00U; out[14] = 0x00U;                 /* 烟雾 */
    (void)modbus_append_crc(out, 15U);
    return 17U;
}

/* 异常响应：地址 + (功能码|0x80) + 异常码 + CRC = 5 字节 */
static size_t build_exception(uint8_t addr, uint8_t fc, uint8_t exc, uint8_t *out)
{
    out[0] = addr;
    out[1] = (uint8_t)(fc | MODBUS_EXCEPTION_FLAG);
    out[2] = exc;
    (void)modbus_append_crc(out, 3U);
    return 5U;
}

/*==============================================================================
 * 辅助：把分帧器里能切出的帧全部收出来，返回收了几帧
 *
 * 带 guard 计数：调用 next() 超过 limit 次就停下 ——
 * 万一实现"切不出帧又不消费字节"，这里会看到 guard 用尽，而不是死循环。
 *==============================================================================*/
#define MAX_COLLECT   8
#define MAX_FRAME_LEN 64

static size_t collect(frame_parser_t *fp, uint8_t frames[][MAX_FRAME_LEN],
                      size_t *lens, size_t max)
{
    size_t n = 0U;
    size_t len = 0U;
    int guard = 0;

    while (n < max && guard < 64) {
        guard++;
        int ret = frame_parser_next(fp, frames[n], MAX_FRAME_LEN, &len);
        if (ret == FP_OK) {
            lens[n] = len;
            n++;
            continue;
        }
        break;      /* NO_FRAME / BUF_SMALL / 出错都停 */
    }
    return n;
}


/*==============================================================================
 * 用例 1：一次喂完整帧
 *==============================================================================*/
static void test_whole_frame(void)
{
    printf("\n--- 用例 1：一次喂完整帧 ---\n");

    uint8_t frame[32];
    uint8_t out[MAX_FRAME_LEN];
    size_t  out_len = 0U;

    /* (a) 8 字节读请求。先用 modbus_build_read_request 组，
     *     再和手册原帧 01 03 00 00 00 06 C5 C8 对一次 —— 锚点。 */
    const uint8_t manual[8] = { 0x01, 0x03, 0x00, 0x00, 0x00, 0x06, 0xC5, 0xC8 };
    size_t flen = 0U;
    int ret = modbus_build_read_request(1U, 0x0000U, 6U, frame, sizeof(frame), &flen);
    check("组出的读请求与手册原帧一致", ret == MODBUS_OK && flen == 8U &&
          bytes_equal(frame, manual, 8U));

    frame_parser_t fp;
    frame_parser_init(&fp);
    check("feed 8 字节返回 FP_OK", frame_parser_feed(&fp, frame, flen) == FP_OK);

    ret = frame_parser_next(&fp, out, sizeof(out), &out_len);
    check("一次喂完整帧 → 切出一帧", ret == FP_OK);
    check("帧长度 = 8", out_len == 8U);
    check("帧内容与喂进去的一致", bytes_equal(out, frame, 8U));
    check("frames_ok = 1", fp.frames_ok == 1U);
    check("没有丢字节", fp.bytes_dropped == 0U);
    check("没有重新同步", fp.resync_count == 0U);
    check("再取一次 → FP_ERR_NO_FRAME", frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_ERR_NO_FRAME);
    check("NO_FRAME 时 out_len 被清零", out_len == 0U);

    /* (b) 17 字节读响应（变长帧：长度靠 frame[2] 的字节数推出来） */
    frame_parser_init(&fp);
    flen = build_read_resp(0x01, 309, 40U, frame);
    check("响应帧长 17 字节", flen == 17U);
    (void)frame_parser_feed(&fp, frame, flen);
    ret = frame_parser_next(&fp, out, sizeof(out), &out_len);
    check("变长响应帧能一次切出", ret == FP_OK && out_len == 17U);
    check("响应帧内容一致", bytes_equal(out, frame, 17U));

    /* (c) 5 字节异常响应（长度 5 固定） */
    frame_parser_init(&fp);
    flen = build_exception(0x01, MODBUS_FC_READ_HOLDING_REGS, MODBUS_EXC_ILLEGAL_DATA_ADDR, frame);
    check("异常帧长 5 字节", flen == 5U);
    (void)frame_parser_feed(&fp, frame, flen);
    ret = frame_parser_next(&fp, out, sizeof(out), &out_len);
    check("异常帧能切出", ret == FP_OK && out_len == 5U);
    check("异常帧内容一致", bytes_equal(out, frame, 5U));
}


/*==============================================================================
 * 用例 2：半包（分两次喂）★
 *
 * 串口一次只给一半是常态（USB 转串口的延迟 16~32ms）。
 * 分帧器在"长度不够"时必须返回 NO_FRAME 并且【不消费】任何字节。
 *==============================================================================*/
static void test_split_packet(void)
{
    printf("\n--- 用例 2：半包（分两次喂）---\n");

    uint8_t frame[32];
    uint8_t out[MAX_FRAME_LEN];
    size_t  out_len = 0U;
    size_t  flen = build_read_req(0x01, 0x0000U, 6U, frame);

    frame_parser_t fp;
    frame_parser_init(&fp);

    /* 前半 4 字节 */
    (void)frame_parser_feed(&fp, frame, 4U);
    check("只喂前半 → FP_ERR_NO_FRAME", frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_ERR_NO_FRAME);
    check("半包不被消费掉（缓冲里仍是 4 字节）", fp.len == 4U);
    check("半包不算成功帧", fp.frames_ok == 0U);
    check("半包不算丢字节", fp.bytes_dropped == 0U);

    /* 后半 4 字节 */
    (void)frame_parser_feed(&fp, frame + 4U, flen - 4U);
    int ret = frame_parser_next(&fp, out, sizeof(out), &out_len);
    check("补齐后能切出完整帧", ret == FP_OK && out_len == 8U);
    check("切出的帧内容正确", bytes_equal(out, frame, 8U));
    check("frames_ok = 1", fp.frames_ok == 1U);

    /* 逐字节喂 8 字节读请求：只有喂完最后一个字节才允许出现 FP_OK */
    frame_parser_init(&fp);
    flen = build_read_req(0x01, 0x0000U, 6U, frame);
    int premature = 0;              /* 提前切出帧的次数 */
    int final_ok = 0;
    for (size_t i = 0U; i < flen; i++) {
        (void)frame_parser_feed(&fp, &frame[i], 1U);
        ret = frame_parser_next(&fp, out, sizeof(out), &out_len);
        if (ret == FP_OK) {
            if (i != flen - 1U) {
                premature++;
            } else {
                final_ok = 1;
            }
        }
    }
    check("逐字节喂 8 字节：最后 1 个字节到齐才切出", final_ok == 1 && premature == 0);
    check("逐字节喂出来的帧内容正确", final_ok == 1 && bytes_equal(out, frame, 8U));

    /* 17 字节的变长响应在 4/13 处切开：能拼回来 */
    frame_parser_init(&fp);
    flen = build_read_resp(0x01, 264, 55U, frame);
    (void)frame_parser_feed(&fp, frame, 4U);
    check("响应帧只喂前 4 字节 → NO_FRAME", frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_ERR_NO_FRAME);
    check("前 4 字节没被丢掉", fp.len == 4U);
    (void)frame_parser_feed(&fp, frame + 4U, flen - 4U);
    ret = frame_parser_next(&fp, out, sizeof(out), &out_len);
    check("响应帧 4+13 拼起来能切出", ret == FP_OK && out_len == 17U && bytes_equal(out, frame, 17U));

    /* ★ 回归测试：17 字节的变长响应如果在【第 8 个字节】处被切开，必须能拼回来。
     *
     *   这里曾经有个 bug：预测长度时把 buf[2]（字节数 0x0C）当成了
     *   "请求帧的起始地址高字节"，于是按固定 8 字节去验 CRC；
     *   验不过就把累计的 8 字节当成"假帧头"丢 1 字节重试 —— 整帧被误丢。
     *   真机上的表现是"偶发丢响应"，而且抓不到规律。
     *
     *   现在改成：buf[2] 落在合法字节数区间时【优先按变长响应解释】，
     *   所以前半段到达时它会继续等，不会误判。 */
    frame_parser_init(&fp);
    flen = build_read_resp(0x01, 264, 55U, frame);
    (void)frame_parser_feed(&fp, frame, 8U);
    ret = frame_parser_next(&fp, out, sizeof(out), &out_len);
    check("只收到变长响应的前 8 字节 → 继续等（不当成假帧头）", ret == FP_ERR_NO_FRAME);
    check("等待期间一个字节都没丢", fp.bytes_dropped == 0U);
    check("等待期间没有触发重同步", fp.resync_count == 0U);

    (void)frame_parser_feed(&fp, frame + 8U, flen - 8U);
    int ret2 = frame_parser_next(&fp, out, sizeof(out), &out_len);
    check("★ 补齐后整帧切出（8 字节处切开也能拼回来）", ret2 == FP_OK && out_len == 17U);
    check("拼回来的帧内容正确", ret2 == FP_OK && bytes_equal(out, frame, 17U));

    /* 1 + 7 这种极不均匀的切法也要能拼起来 */
    frame_parser_init(&fp);
    flen = build_read_req(0x01, 0x0000U, 6U, frame);
    (void)frame_parser_feed(&fp, frame, 1U);
    check("只喂 1 字节 → NO_FRAME", frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_ERR_NO_FRAME);
    (void)frame_parser_feed(&fp, frame + 1U, flen - 1U);
    ret = frame_parser_next(&fp, out, sizeof(out), &out_len);
    check("1+7 拼起来能切出", ret == FP_OK && out_len == 8U && bytes_equal(out, frame, 8U));
}


/*==============================================================================
 * 用例 3：粘包（一次喂两帧/三帧）★
 *
 * 最典型的场景：WS231 主动上报的那一帧，和主站这次轮询的响应
 * 挤在同一次 read() 里回来。
 * 约定：帧能一个字节都不丢地全部切出来。
 *==============================================================================*/
static void test_sticky_packets(void)
{
    printf("\n--- 用例 3：粘包（一次喂多帧）---\n");

    uint8_t req[8], resp[17], exc[5];
    size_t  req_len  = build_read_req(0x01, 0x0000U, 6U, req);
    size_t  resp_len = build_read_resp(0x01, 309, 40U, resp);
    size_t  exc_len  = build_exception(0x01, MODBUS_FC_READ_HOLDING_REGS, MODBUS_EXC_ILLEGAL_DATA_ADDR, exc);

    uint8_t blob[128];
    uint8_t frames[MAX_COLLECT][MAX_FRAME_LEN];
    size_t  lens[MAX_COLLECT];
    size_t  n = 0U;

    /* (a) 两个相同的读请求 */
    frame_parser_t fp;
    frame_parser_init(&fp);
    for (size_t i = 0U; i < req_len; i++) {
        blob[i]          = req[i];
        blob[i + req_len] = req[i];
    }
    (void)frame_parser_feed(&fp, blob, req_len * 2U);
    n = collect(&fp, frames, lens, MAX_COLLECT);
    check("两帧粘包 → 切出 2 帧", n == 2U);
    check("两帧长度都是 8", n == 2U && lens[0] == 8U && lens[1] == 8U);
    check("两帧内容都与原帧一致", n == 2U &&
          bytes_equal(frames[0], req, 8U) && bytes_equal(frames[1], req, 8U));
    check("frames_ok = 2，零丢弃", fp.frames_ok == 2U && fp.bytes_dropped == 0U);

    /* (b) 三帧粘包 */
    frame_parser_init(&fp);
    for (size_t i = 0U; i < req_len; i++) {
        blob[i]              = req[i];
        blob[i + req_len]    = req[i];
        blob[i + req_len*2U] = req[i];
    }
    (void)frame_parser_feed(&fp, blob, req_len * 3U);
    n = collect(&fp, frames, lens, MAX_COLLECT);
    check("三帧粘包 → 切出 3 帧", n == 3U && fp.frames_ok == 3U);
    check("三帧内容都对", n == 3U &&
          bytes_equal(frames[0], req, 8U) &&
          bytes_equal(frames[1], req, 8U) &&
          bytes_equal(frames[2], req, 8U));

    /* (c) 短帧 + 长帧粘包（8 字节请求 + 17 字节响应）——
     *     这一条最重要：它验证"变长帧不会吃掉后面那帧的开头" */
    frame_parser_init(&fp);
    for (size_t i = 0U; i < req_len; i++) {
        blob[i] = req[i];
    }
    for (size_t i = 0U; i < resp_len; i++) {
        blob[req_len + i] = resp[i];
    }
    (void)frame_parser_feed(&fp, blob, req_len + resp_len);
    n = collect(&fp, frames, lens, MAX_COLLECT);
    check("8+17 粘包 → 切出 2 帧", n == 2U);
    check("第一帧长 8、第二帧长 17", n == 2U && lens[0] == 8U && lens[1] == 17U);
    check("两帧内容都对（变长帧没吃掉下一帧）", n == 2U &&
          bytes_equal(frames[0], req, 8U) && bytes_equal(frames[1], resp, 17U));

    /* (d) 异常帧(5) + 正常帧(8) 粘包 */
    frame_parser_init(&fp);
    for (size_t i = 0U; i < exc_len; i++) {
        blob[i] = exc[i];
    }
    for (size_t i = 0U; i < req_len; i++) {
        blob[exc_len + i] = req[i];
    }
    (void)frame_parser_feed(&fp, blob, exc_len + req_len);
    n = collect(&fp, frames, lens, MAX_COLLECT);
    check("5+8 粘包 → 切出 2 帧", n == 2U && lens[0] == 5U && lens[1] == 8U);
    check("异常帧 + 正常帧内容都对", n == 2U &&
          bytes_equal(frames[0], exc, 5U) && bytes_equal(frames[1], req, 8U));

    /* (e) 分多次喂也能攒出多帧（模拟 read() 的任意切分） */
    frame_parser_init(&fp);
    for (size_t i = 0U; i < req_len; i++) {
        blob[i] = req[i];
    }
    for (size_t i = 0U; i < req_len; i++) {
        blob[req_len + i] = req[i];
    }
    (void)frame_parser_feed(&fp, blob, 5U);                  /* 第 1 段：5 字节 */
    n = collect(&fp, frames, lens, MAX_COLLECT);
    check("只喂 5 字节时一帧都切不出", n == 0U);
    (void)frame_parser_feed(&fp, blob + 5U, 11U);            /* 第 2 段：剩下 11 字节 */
    n = collect(&fp, frames, lens, MAX_COLLECT);
    check("补齐后两帧都切出（跨 feed 边界）", n == 2U && fp.frames_ok == 2U);
}


/*==============================================================================
 * 用例 4：垃圾数据后重同步
 *
 * 【本实现的行为（2026-11-02 修正后）】
 *   ① "长度可预测 + CRC 不过"时，每次只丢【1 个字节】再重试；
 *   ② "长度无法预测"（私有功能码 0x41~0x44 等）时，扫不到 CRC 就【等】，
 *      绝不在帧还没收完时丢数据 —— 9600 下 16 字节要 16.7ms，
 *      而本函数每 10ms 就被调一次，"扫不到"是常态而不是异常；
 *   ③ 缓冲堆到 Modbus ADU 上限（256 字节）仍凑不出帧 → 才丢 1 字节重同步；
 *   ④ 线上真正的垃圾由 frame_parser_timeout() 在帧间静默后清理。
 *
 * ★ 修正前的行为（是 bug，不要退回去）：
 *   落到兜底扫描分支且扫不到 CRC 时，立刻把缓冲清到只剩最后 1 个字节。
 *   后果：OTA 的 0x41（16 字节）永远进不来 —— 主站明明发了，
 *   从站 frames_in 一直是 0、crc 也是 0，升级永远失败。
 *   回归测试见用例 8。
 *==============================================================================*/
static void test_resync_after_garbage(void)
{
    printf("\n--- 用例 4：垃圾数据后重同步 ---\n");

    uint8_t good[8];
    uint8_t out[MAX_FRAME_LEN];
    size_t  out_len = 0U;
    size_t  glen = build_read_req(0x01, 0x0000U, 6U, good);

    /* (a) 一堆纯垃圾：绝不能吐出任何"帧" */
    const uint8_t garbage[5] = { 0xAAU, 0x55U, 0x0DU, 0x00U, 0x7FU };
    frame_parser_t fp;
    frame_parser_init(&fp);
    (void)frame_parser_feed(&fp, garbage, sizeof(garbage));
    check("纯垃圾 → FP_ERR_NO_FRAME", frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_ERR_NO_FRAME);
    check("垃圾不算成功帧", fp.frames_ok == 0U);
    /* ★ 2026-11-02 修正：这时【还不该】丢 —— 这 5 个字节可能是一帧的开头，
     *   只是还没收完。以前这里立刻丢，导致 OTA 的 0x41 永远收不到。 */
    check("垃圾先留在缓冲里等，不立刻丢", fp.bytes_dropped == 0U);
    check("垃圾还在缓冲中待定（len=5）", fp.len == 5U);

    /* (b) ★ 安全不变式：只要 next() 报 FP_OK，那一帧的 CRC 必须是对的。
     *         分帧器绝不能吐"半截帧"——半截帧比丢帧危险得多，
     *         因为上层会拿它当有效数据。 */
    check("(b) 垃圾场景下也没吐出假帧（CRC 都对）", fp.frames_ok == 0U);

    /* (c) 帧间静默超时清掉残留，然后就能对上帧头了 */
    uint32_t dropped = frame_parser_timeout(&fp);
    check("timeout() 丢掉残留字节（返回 > 0）", dropped > 0U);
    check("timeout() 后缓冲清空", fp.len == 0U);
    check("timeout() 把垃圾计入 bytes_dropped", fp.bytes_dropped == 5U);

    (void)frame_parser_feed(&fp, good, glen);
    int ret = frame_parser_next(&fp, out, sizeof(out), &out_len);
    check("清干净后喂好帧 → 切出（重同步成功）", ret == FP_OK && out_len == 8U);
    check("重同步后帧内容正确", ret == FP_OK && bytes_equal(out, good, 8U));
    check("frames_ok = 1", fp.frames_ok == 1U);

    /* (d) 垃圾与好帧挤在同一次 feed 里（USB 转串口常这样）——
     *     断言的是"安全不变式"而不是"必须切出好帧"：
     *     吐出来的每一帧都必须 CRC 正确；一帧都不吐也是可接受的
     *     （代价是丢一帧，主站超时重发即可）。 */
    uint8_t blob[64];
    for (size_t i = 0U; i < 3U; i++) {
        blob[i] = garbage[i];
    }
    for (size_t i = 0U; i < glen; i++) {
        blob[3U + i] = good[i];
    }
    frame_parser_init(&fp);
    (void)frame_parser_feed(&fp, blob, 3U + glen);

    uint8_t frames[MAX_COLLECT][MAX_FRAME_LEN];
    size_t  lens[MAX_COLLECT];
    size_t  n = collect(&fp, frames, lens, MAX_COLLECT);
    int all_valid = 1;
    for (size_t i = 0U; i < n; i++) {
        if (!modbus_check_crc(frames[i], lens[i])) {
            all_valid = 0;
            dump_hex("CRC 不过的帧: ", frames[i], lens[i]);
        }
    }
    check("(d) 垃圾+好帧同批喂入：吐出的帧 CRC 全部正确（绝不吐假帧）", all_valid == 1);
    if (n == 0U) {
        printf("       说明：本实现把这一批整段丢弃了（帧头错位无法自救），\n");
        printf("             上线时必须在两个 read() 之间调 frame_parser_timeout()。\n");
    }

    /* (e) 全垃圾 + timeout 之后必须还能正常工作 —— 不能"一次垃圾永久瘫痪" */
    frame_parser_init(&fp);
    uint8_t junk[100];
    for (size_t i = 0U; i < sizeof(junk); i++) {
        junk[i] = 0xAAU;
    }
    (void)frame_parser_feed(&fp, junk, sizeof(junk));
    check("100 字节垃圾 → NO_FRAME", frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_ERR_NO_FRAME);
    check("垃圾不撑爆缓冲（len <= 512）", fp.len <= FP_BUFFER_SIZE);
    (void)frame_parser_timeout(&fp);
    check("timeout 后缓冲清空", fp.len == 0U);
    (void)frame_parser_feed(&fp, good, glen);
    ret = frame_parser_next(&fp, out, sizeof(out), &out_len);
    check("垃圾风暴之后仍能正常切帧", ret == FP_OK && out_len == 8U && bytes_equal(out, good, 8U));
}


/*==============================================================================
 * 用例 5：坏帧之后能救回好帧
 *
 * 关键是两条：
 *   ① 坏帧绝不能被当成好帧吐出去（那是"假数据"，比丢帧严重得多）；
 *   ② 坏帧清理掉之后，后面的好帧必须照常能切出来。
 *==============================================================================*/
static void test_bad_frame_then_good(void)
{
    printf("\n--- 用例 5：坏帧之后能救回好帧 ---\n");

    uint8_t bad[8];
    uint8_t good[8];
    uint8_t out[MAX_FRAME_LEN];
    size_t  out_len = 0U;
    size_t  glen = build_read_req(0x01, 0x0000U, 6U, good);

    /* 坏帧 1：内容合法但 CRC 被干扰破坏 */
    (void)build_read_req(0x01, 0x0000U, 6U, bad);
    bad[7] ^= 0xFFU;                    /* 砸掉 CRC 高字节 */
    check("坏帧的 CRC 确实过不了", modbus_check_crc(bad, 8U) == 0);

    frame_parser_t fp;
    frame_parser_init(&fp);
    (void)frame_parser_feed(&fp, bad, 8U);
    check("坏帧不能被当成好帧（NO_FRAME）", frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_ERR_NO_FRAME);
    check("坏帧不计入 frames_ok", fp.frames_ok == 0U);
    check("坏帧被计入 bytes_dropped", fp.bytes_dropped > 0U);

    /* 清残留，再喂好帧 */
    (void)frame_parser_timeout(&fp);
    check("清残留后缓冲为空", fp.len == 0U);
    (void)frame_parser_feed(&fp, good, glen);
    int ret = frame_parser_next(&fp, out, sizeof(out), &out_len);
    check("坏帧之后好帧照常切出", ret == FP_OK && out_len == 8U);
    check("救回来的帧内容正确", ret == FP_OK && bytes_equal(out, good, 8U));

    /* 坏帧 2：CRC 正确、功能码不认识（<0x80）。
     * 分帧器【不解释业务】，只要长度和 CRC 对得上就该切出来 ——
     * 认不认识功能码是 modbus_slave / codec 的事，不是分帧器的事。 */
    uint8_t weird[8];
    weird[0] = 0x01U;
    weird[1] = 0x08U;                   /* 未知但最高位为 0 的功能码 */
    weird[2] = 0x01U; weird[3] = 0x02U;
    weird[4] = 0x03U; weird[5] = 0x04U;
    (void)modbus_append_crc(weird, 6U);
    check("功能码 0x08 的帧 CRC 是对的", modbus_check_crc(weird, 8U) == 1);

    frame_parser_init(&fp);
    (void)frame_parser_feed(&fp, weird, 8U);
    ret = frame_parser_next(&fp, out, sizeof(out), &out_len);
    check("CRC 对但功能码未知的帧照样切出（兜底扫描分支）", ret == FP_OK && out_len == 8U);
    check("切出的确实是那一帧", ret == FP_OK && bytes_equal(out, weird, 8U));

    /* 坏帧 3：功能码最高位为 1（0x99）。
     * 分帧器会按"异常响应固定 5 字节"去预测长度，所以这种帧切不出来。
     * 仍然只断言安全不变式：绝不吐半截帧。 */
    uint8_t msb[8];
    msb[0] = 0x01U;
    msb[1] = 0x99U;                     /* ★ 最高位为 1 → 被当成异常帧 */
    msb[2] = 0x01U; msb[3] = 0x02U;
    msb[4] = 0x03U; msb[5] = 0x04U;
    (void)modbus_append_crc(msb, 6U);

    frame_parser_init(&fp);
    (void)frame_parser_feed(&fp, msb, 8U);
    ret = frame_parser_next(&fp, out, sizeof(out), &out_len);
    check("功能码 >=0x80 的 8 字节帧不会被吐成半截帧",
          (ret == FP_OK && out_len == 8U && bytes_equal(out, msb, 8U)) || ret == FP_ERR_NO_FRAME);

    /* 坏帧 4：长度合法但数据域被打断（CRC 错）+ 紧跟好帧，断言不吐假帧 */
    uint8_t blob[16];
    (void)build_read_req(0x01, 0x0000U, 6U, bad);
    bad[4] ^= 0x55U;                    /* 破坏数量字段，CRC 随之失效 */
    for (size_t i = 0U; i < 8U; i++) {
        blob[i]     = bad[i];
        blob[8U + i] = good[i];
    }
    frame_parser_init(&fp);
    (void)frame_parser_feed(&fp, blob, 16U);

    uint8_t frames[MAX_COLLECT][MAX_FRAME_LEN];
    size_t  lens[MAX_COLLECT];
    size_t  n = collect(&fp, frames, lens, MAX_COLLECT);
    int all_valid = 1;
    for (size_t i = 0U; i < n; i++) {
        if (!modbus_check_crc(frames[i], lens[i])) {
            all_valid = 0;
            dump_hex("CRC 不过的帧: ", frames[i], lens[i]);
        }
    }
    check("坏帧+好帧同批：吐出的帧 CRC 全部正确", all_valid == 1);

    /* 坏帧之后（清残留）好帧仍然可切 */
    (void)frame_parser_timeout(&fp);
    frame_parser_init(&fp);
    (void)frame_parser_feed(&fp, bad, 8U);
    (void)frame_parser_next(&fp, out, sizeof(out), &out_len);
    (void)frame_parser_timeout(&fp);
    (void)frame_parser_feed(&fp, good, glen);
    ret = frame_parser_next(&fp, out, sizeof(out), &out_len);
    check("数据域被破坏的坏帧之后，好帧仍能切出", ret == FP_OK && bytes_equal(out, good, 8U));
}


/*==============================================================================
 * 用例 6：边界（空 / 1 字节 / 3 字节 / 4 字节 / 全垃圾 + timeout）
 *==============================================================================*/
static void test_boundaries(void)
{
    printf("\n--- 用例 6：边界情况 ---\n");

    uint8_t out[MAX_FRAME_LEN];
    size_t  out_len = 0U;
    uint8_t one = 0x01U;

    /* 入参检查 */
    check("frame_parser_init(NULL) 返回 FP_ERR_PARAM", frame_parser_init(NULL) == FP_ERR_PARAM);
    frame_parser_t fp;
    frame_parser_init(&fp);
    check("feed(NULL, ...) 返回 FP_ERR_PARAM", frame_parser_feed(NULL, &one, 1U) == FP_ERR_PARAM);
    check("feed(&fp, NULL, 1) 返回 FP_ERR_PARAM", frame_parser_feed(&fp, NULL, 1U) == FP_ERR_PARAM);
    check("feed(&fp, data, 0) 返回 FP_OK（0 字节合法）", frame_parser_feed(&fp, &one, 0U) == FP_OK);
    check("next(NULL, ...) 返回 FP_ERR_PARAM", frame_parser_next(NULL, out, sizeof(out), &out_len) == FP_ERR_PARAM);
    check("next(&fp, NULL, ...) 返回 FP_ERR_PARAM", frame_parser_next(&fp, NULL, sizeof(out), &out_len) == FP_ERR_PARAM);
    check("next(..., NULL) 返回 FP_ERR_PARAM", frame_parser_next(&fp, out, sizeof(out), NULL) == FP_ERR_PARAM);
    check("空缓冲 next() 返回 FP_ERR_NO_FRAME", frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_ERR_NO_FRAME);
    frame_parser_timeout(NULL);         /* 不允许崩 */
    frame_parser_reset(NULL);           /* 不允许崩 */
    check("timeout(NULL)/reset(NULL) 不崩", 1);

    /* 1 字节 / 2 字节 / 3 字节：都不够一个最小帧 */
    for (size_t len = 1U; len <= 3U; len++) {
        frame_parser_init(&fp);
        uint8_t partial[3] = { 0x01U, 0x03U, 0x00U };
        (void)frame_parser_feed(&fp, partial, len);
        char name[64];
        snprintf(name, sizeof(name), "只喂 %zu 字节 → FP_ERR_NO_FRAME", len);
        check(name, frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_ERR_NO_FRAME);
        check("不足最小帧的数据一个都不丢", fp.bytes_dropped == 0U);
    }

    /* 4 字节：刚够 FP_MIN_FRAME_LEN，但读请求要 8 字节，必须继续等 */
    frame_parser_init(&fp);
    uint8_t four[4] = { 0x01U, 0x03U, 0x00U, 0x00U };
    (void)frame_parser_feed(&fp, four, 4U);
    check("4 字节（凑够最小帧但不够 8）→ 继续等", frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_ERR_NO_FRAME);
    check("等待时数据保留在缓冲里", fp.len == 4U);

    /* 全垃圾 + timeout：timeout 必须把缓冲清空，并累计到 bytes_dropped */
    frame_parser_init(&fp);
    uint8_t junk[64];
    for (size_t i = 0U; i < sizeof(junk); i++) {
        junk[i] = (uint8_t)(0x5AU);
    }
    (void)frame_parser_feed(&fp, junk, sizeof(junk));
    (void)frame_parser_next(&fp, out, sizeof(out), &out_len);
    uint32_t before = fp.bytes_dropped;
    uint32_t dropped = frame_parser_timeout(&fp);
    check("全垃圾 + timeout → 缓冲清空", fp.len == 0U);
    check("timeout 返回值 = 清掉的字节数", dropped > 0U && fp.bytes_dropped == before + dropped);
    check("timeout 后 next() 仍返回 NO_FRAME", frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_ERR_NO_FRAME);

    /* reset 必须连统计一起清掉 */
    frame_parser_reset(&fp);
    check("reset 清空所有统计", fp.len == 0U && fp.frames_ok == 0U &&
          fp.bytes_dropped == 0U && fp.resync_count == 0U);
}


/*==============================================================================
 * 用例 7：输出缓冲过小时返回 FP_ERR_BUF_SMALL，且不能死循环 ★
 *
 * 死循环的成因：如果实现"发现缓冲不够就什么都不做"，调用方 while 循环
 * 再调一次，还是同一帧、还是不够 —— 永远出不来。
 * 所以约定是：必须把这一帧【丢掉】再报错，让状态往前走。
 *==============================================================================*/
static void test_small_out_buffer(void)
{
    printf("\n--- 用例 7：输出缓冲过小 ---\n");

    uint8_t req[8];
    uint8_t resp[17];
    size_t  req_len  = build_read_req(0x01, 0x0000U, 6U, req);
    size_t  resp_len = build_read_resp(0x01, 309, 40U, resp);

    /* (a) 8 字节帧，只给 4 字节缓冲 */
    uint8_t small[4];
    size_t  out_len = 0U;
    frame_parser_t fp;
    frame_parser_init(&fp);
    (void)frame_parser_feed(&fp, req, req_len);

    check("缓冲过小 → FP_ERR_BUF_SMALL", frame_parser_next(&fp, small, sizeof(small), &out_len) == FP_ERR_BUF_SMALL);

    /* ★ 关键：不能死循环。再调几次必须收敛到 NO_FRAME */
    int ret = FP_ERR_BUF_SMALL;
    int calls = 0;
    while (ret != FP_ERR_NO_FRAME && calls < 8) {
        ret = frame_parser_next(&fp, small, sizeof(small), &out_len);
        calls++;
    }
    check("重复调用会收敛（不死循环，<= 8 次内到 NO_FRAME）", ret == FP_ERR_NO_FRAME && calls <= 8);
    check("报 BUF_SMALL 时这一帧已被丢掉（缓冲清空）", fp.len == 0U);

    /* (b) 17 字节帧，给 16 字节缓冲 */
    frame_parser_init(&fp);
    uint8_t small2[16];
    (void)frame_parser_feed(&fp, resp, resp_len);
    check("17 字节帧 + 16 字节缓冲 → FP_ERR_BUF_SMALL",
          frame_parser_next(&fp, small2, sizeof(small2), &out_len) == FP_ERR_BUF_SMALL);
    check("报错后 17 字节帧也被丢掉", fp.len == 0U);

    /* (c) 边界：缓冲【正好】等于帧长时必须成功 */
    frame_parser_init(&fp);
    uint8_t exact[17];
    (void)frame_parser_feed(&fp, resp, resp_len);
    ret = frame_parser_next(&fp, exact, sizeof(exact), &out_len);
    check("缓冲正好等于帧长 → FP_OK", ret == FP_OK && out_len == 17U);
    check("正好装下的帧内容完整", ret == FP_OK && bytes_equal(exact, resp, 17U));

    /* (d) 缓冲过小之后，分帧器要能继续处理后面的帧 */
    frame_parser_init(&fp);
    uint8_t blob[25];
    for (size_t i = 0U; i < req_len; i++) {
        blob[i] = req[i];
    }
    for (size_t i = 0U; i < resp_len; i++) {
        blob[req_len + i] = resp[i];
    }
    (void)frame_parser_feed(&fp, blob, req_len + resp_len);
    /* 先用小缓冲把第一帧顶掉 */
    check("第一帧因缓冲小被拒", frame_parser_next(&fp, small, sizeof(small), &out_len) == FP_ERR_BUF_SMALL);
    /* 再用足够大的缓冲取第二帧 */
    uint8_t big[32];
    ret = frame_parser_next(&fp, big, sizeof(big), &out_len);
    check("缓冲过小之后仍能取出下一帧", ret == FP_OK && out_len == 17U);
    check("取出的正是第二帧（响应）", ret == FP_OK && bytes_equal(big, resp, 17U));
}


/*==============================================================================
 * 用例 8：★ 回归测试 —— 私有功能码（0x41）分片到达时必须能拼出整帧
 *
 * 【这个用例抓的是哪个 bug】
 *   2026-11-02 之前，frame_parser 在"长度无法预测"的兜底扫描分支里，
 *   一旦扫不到 CRC 就把缓冲清到只剩 1 个字节。而 task_modbus 每 10ms
 *   调一次 next()，9600 波特率下 16 字节要 16.7ms —— 于是：
 *
 *     第 10ms：到达约 10 字节 → 扫不到 → 【数据被丢】
 *     第 20ms：剩下 6 字节 → 还是扫不到 → 再丢
 *     帧间静默后：全清
 *     → 主站发了，从站 frames_in = 0，永远升级不了
 *
 *   为什么 0x03 没事：它长度可预测（8 字节），走"没收全就等"的分支。
 *   所以这个 bug 只在私有功能码上暴露 —— 极容易漏测。
 *==============================================================================*/
static void test_private_fc_partial_arrival(void)
{
    uint8_t        f[16];
    uint8_t        out[MAX_FRAME_LEN];
    size_t         out_len = 0U;
    frame_parser_t fp;

    printf("\n--- 用例 8：私有功能码 0x41 分片到达（回归测试）---\n");

    /* 0x41 BEGIN：addr,0x41,total_len(4B BE),crc32(4B BE),version(4B BE),CRC16(2B) */
    f[0]  = 0x01U;                          /* 从站地址 */
    f[1]  = 0x41U;                          /* 私有功能码 BEGIN */
    f[2]  = 0x00U; f[3]  = 0x00U;           /* total_len = 27092 = 0x000069D4 */
    f[4]  = 0x69U; f[5]  = 0xD4U;
    f[6]  = 0xE7U; f[7]  = 0x6EU;           /* crc32 = 0xE76EE48A */
    f[8]  = 0xE4U; f[9]  = 0x8AU;
    f[10] = 0x00U; f[11] = 0x04U;           /* version = 0x00040000 */
    f[12] = 0x00U; f[13] = 0x00U;
    (void)modbus_append_crc(f, 14U);        /* 追加 2 字节 CRC16 → 共 16 字节 */

    /* ---- 分 3 段到达，模拟每 10ms 轮询一次 ---- */
    frame_parser_init(&fp);

    (void)frame_parser_feed(&fp, f, 3U);
    check("第 1 段(3B) 不吐帧",
          frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_ERR_NO_FRAME);
    check("★ 第 1 段后 3 个字节一个都不能丢",
          fp.len == 3U && fp.bytes_dropped == 0U);

    (void)frame_parser_feed(&fp, f + 3U, 5U);
    check("第 2 段(5B) 不吐帧",
          frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_ERR_NO_FRAME);
    check("★ 第 2 段后累计 8 字节仍在缓冲",
          fp.len == 8U && fp.bytes_dropped == 0U);

    (void)frame_parser_feed(&fp, f + 8U, 8U);
    check("第 3 段补齐 → 切出整帧",
          frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_OK && out_len == 16U);
    check("切出的帧与原始 0x41 帧逐字节一致", bytes_equal(out, f, 16U));
    check("切出后缓冲清空、无丢弃", fp.len == 0U && fp.bytes_dropped == 0U);

    /* ---- 逐字节喂（最极端的到达节奏）也必须能拼出来 ---- */
    frame_parser_init(&fp);
    {
        int ok_frames = 0;
        size_t k;

        for (k = 0U; k < 16U; k++) {
            (void)frame_parser_feed(&fp, f + k, 1U);
            if (frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_OK) {
                ok_frames++;
            }
        }
        check("逐字节喂 16 次 → 正好切出 1 帧", ok_frames == 1);
        check("逐字节喂也不丢字节", fp.bytes_dropped == 0U);
    }

    /* ---- 0x42 数据帧（长度可由字节 6 推导）同样要能分片拼出 ---- */
    frame_parser_init(&fp);
    {
        uint8_t d[13];

        d[0] = 0x01U; d[1] = 0x42U;
        d[2] = 0x00U; d[3] = 0x00U; d[4] = 0x00U; d[5] = 0x00U;  /* offset = 0 */
        d[6] = 4U;                                                /* 本片 4 字节 */
        d[7] = 0xAAU; d[8] = 0xBBU; d[9] = 0xCCU; d[10] = 0xDDU;
        (void)modbus_append_crc(d, 11U);                          /* → 13 字节 */

        (void)frame_parser_feed(&fp, d, 6U);
        check("0x42 只到 6 字节 → 不吐帧",
              frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_ERR_NO_FRAME);
        (void)frame_parser_feed(&fp, d + 6U, 7U);
        check("0x42 补齐 → 切出 13 字节帧",
              frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_OK && out_len == 13U);
    }

    /* ---- ★ 137 字节的 0x42 数据帧，按 10 字节一批到达（模拟 9600 下的真实节奏）---- */
    frame_parser_init(&fp);
    {
        uint8_t big[137];
        uint8_t big_out[256];      /* ★ 必须 >= 帧长：MAX_FRAME_LEN 只有 64 */
        size_t  o;
        size_t  built = 0U;
        int     got = 0;

        big[0] = 0x01U; big[1] = 0x42U;
        big[2] = 0x00U; big[3] = 0x00U; big[4] = 0x00U; big[5] = 0x00U;  /* offset=0 */
        big[6] = 128U;                                                    /* len=128 */
        for (o = 0U; o < 128U; o++) {
            big[7U + o] = (uint8_t)(o * 7U + 3U);                         /* 假数据 */
        }
        (void)modbus_append_crc(big, 135U);                               /* → 137 字节 */

        for (o = 0U; o < 137U; o += 10U) {
            size_t seg = (137U - o > 10U) ? 10U : (137U - o);
            (void)frame_parser_feed(&fp, big + o, seg);
            if (frame_parser_next(&fp, big_out, sizeof(big_out), &out_len) == FP_OK) {
                got++;
                built = out_len;
            }
        }
        check("137B 的 0x42 分 14 批到达 → 只切出 1 帧", got == 1);
        check("★ 切出的长度必须正好是 137（不能是半截帧）", built == 137U);
        check("137B 长帧没有丢字节", fp.bytes_dropped == 0U);
    }

    /* ---- ★ 4 字节的 0x43 END 帧：必须能切出（回归测试）----
     *
     * 抓的是 modbus_check_crc() 把长度下限写成 5 的 bug：
     * 4 字节帧（地址+功能码+CRC）是合法 RTU 帧，却被判成 CRC 错，
     * 于是 0x43 / 0x44 两个功能码永远不可能工作。
     * 真机现象：212 片数据全传完，0x43 发过去毫无反应，主站超时。 */
    frame_parser_init(&fp);
    {
        uint8_t e4[4];

        e4[0] = 0x01U;
        e4[1] = 0x43U;
        (void)modbus_append_crc(e4, 2U);          /* → 4 字节：01 43 41 D1 */
        check("0x43 的 CRC 尾字节应为 41 D1", e4[2] == 0x41U && e4[3] == 0xD1U);

        (void)frame_parser_feed(&fp, e4, 4U);
        check("★ 4 字节的 0x43 END 帧必须能切出",
              frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_OK && out_len == 4U);
        check("切出的 0x43 帧内容正确", bytes_equal(out, e4, 4U));
        check("4 字节帧不丢字节、不重同步",
              fp.bytes_dropped == 0U && fp.resync_count == 0U);
    }

    /* ---- 4 字节的 0x44 QUERY 帧同样要能切出 ---- */
    frame_parser_init(&fp);
    {
        uint8_t q4[4];

        q4[0] = 0x01U;
        q4[1] = 0x44U;
        (void)modbus_append_crc(q4, 2U);

        (void)frame_parser_feed(&fp, q4, 4U);
        check("★ 4 字节的 0x44 QUERY 帧必须能切出",
              frame_parser_next(&fp, out, sizeof(out), &out_len) == FP_OK && out_len == 4U);
    }
}


int main(void)
{
    printf("========================================\n");
    printf(" Modbus 分帧器单元测试\n");
    printf(" 被测文件: protocol/src/frame_parser.c\n");
    printf("========================================\n");

    test_whole_frame();             /* 1. 一次喂完整帧 */
    test_split_packet();            /* 2. 半包（分两次喂） */
    test_sticky_packets();          /* 3. 粘包（一次喂多帧） */
    test_resync_after_garbage();    /* 4. 垃圾数据后重同步 */
    test_bad_frame_then_good();     /* 5. 坏帧之后能救回好帧 */
    test_boundaries();              /* 6. 边界 */
    test_small_out_buffer();        /* 7. 输出缓冲过小 */
    test_private_fc_partial_arrival(); /* 8. ★ 私有功能码分片（回归） */

    printf("\n========================================\n");
    printf(" 结果：通过 %d 项，失败 %d 项\n", g_pass, g_fail);
    printf("========================================\n");

    if (g_fail == 0) {
        printf("✅ 全部通过 —— 分帧正确，可以进入 modbus_slave\n");
        return 0;
    }
    printf("❌ 有失败项 —— 先修 frame_parser，不要往下写\n");
    return 1;
}
