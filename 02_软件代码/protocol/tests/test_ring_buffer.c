/*==============================================================================
 * test_ring_buffer.c
 *
 * 所属：protocol/tests/ · 单元测试
 * 作用：验证 ring_buffer.c —— 基本读写、2 的幂校验、回绕、溢出策略、peek/discard、批量写
 *
 * 编译运行（MSYS2 / WSL / Linux）：
 *     cd C:/Users/we/Desktop/warehouse-system
 *     gcc -std=c99 -Wall -Wextra -I protocol/include \
 *         protocol/src/ring_buffer.c protocol/tests/test_ring_buffer.c \
 *         -o build/test_ring_buffer
 *     ./build/test_ring_buffer
 *
 * 【本文件反复验证的一条约定】
 *   容量为 size 的环缓冲【只有 size-1 个字节可用】——
 *   要留 1 个字节让 head==tail 能表示"空"，否则分不清空和满。
 *   所以下面凡是核对容量，用的都是 size-1。
 *==============================================================================*/

#include <stdio.h>
#include <stdint.h>
#include "ring_buffer.h"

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


/*==============================================================================
 * 用例 1：基本读写 + 空/满判定 + 入参检查 + reset
 *==============================================================================*/
static void test_basic(void)
{
    printf("\n--- 用例 1：基本读写 ---\n");

    uint8_t buf[16];
    ring_buffer_t rb;

    /* 入参检查：空指针必须被拒绝 */
    check("ring_init(NULL, buf, 16) 被拒绝", ring_init(NULL, buf, 16U) == RING_ERR_PARAM);
    check("ring_init(&rb, NULL, 16) 被拒绝", ring_init(&rb, NULL, 16U) == RING_ERR_PARAM);

    check("ring_init 成功", ring_init(&rb, buf, sizeof(buf)) == RING_OK);
    check("初始为空：count=0", ring_count(&rb) == 0U);
    check("初始全空：space=size-1=15", ring_space(&rb) == 15U);
    check("初始 overrun=0", rb.overrun == 0U);

    /* 空缓冲读必须失败 —— 返回 RING_ERR_PARAM，且不改动输出 */
    uint8_t v = 0xFFU;
    check("空缓冲 ring_get 返回 RING_ERR_PARAM", ring_get(&rb, &v) == RING_ERR_PARAM);
    check("空缓冲读失败时不改动输出", v == 0xFFU);
    check("ring_get(&rb, NULL) 被拒绝", ring_get(&rb, NULL) == RING_ERR_PARAM);

    /* 写 3 个字节 */
    check("ring_put('A') 成功", ring_put(&rb, 'A') == RING_OK);
    check("ring_put('B') 成功", ring_put(&rb, 'B') == RING_OK);
    check("ring_put('C') 成功", ring_put(&rb, 'C') == RING_OK);
    check("写入 3 字节后 count=3", ring_count(&rb) == 3U);
    check("写入 3 字节后 space=12", ring_space(&rb) == 12U);

    /* ★ 先进先出：读出来的顺序必须和写进去的一致 */
    int ok = 1;
    const uint8_t exp[3] = { 'A', 'B', 'C' };
    for (int i = 0; i < 3; i++) {
        if (ring_get(&rb, &v) != RING_OK || v != exp[i]) {
            ok = 0;
        }
    }
    check("读出顺序与写入一致（FIFO）", ok);
    check("读空后 count=0", ring_count(&rb) == 0U);

    /* reset 的语义：清空数据，但 overrun 是累计统计，不动它 */
    (void)ring_put(&rb, 0x11U);
    (void)ring_put(&rb, 0x22U);
    ring_reset(&rb);
    check("reset 后 count=0", ring_count(&rb) == 0U);
    check("reset 后 space 恢复满", ring_space(&rb) == 15U);
    check("reset 不动 overrun 统计", rb.overrun == 0U);

    ring_reset(NULL);       /* 不允许崩：能走到下一行就算通过 */
    check("ring_reset(NULL) 不崩", 1);
}


/*==============================================================================
 * 用例 2：容量必须是 2 的幂
 *
 * 为什么必须卡这一条：
 *   实现里用 &(size-1) 代替 %size。size 不是 2 的幂时，
 *   size-1 的高位不是全 1，掩码会算错，读写指针会跑到数组外面。
 *   所以宁可在初始化时就拒绝，也不能"先跑起来再说"。
 *==============================================================================*/
static void test_power_of_two(void)
{
    printf("\n--- 用例 2：容量必须是 2 的幂 ---\n");

    uint8_t buf[256];
    ring_buffer_t rb;

    /* ★ 核心用例：10 必须被拒绝 */
    check("size=10 被拒绝（不是 2 的幂）", ring_init(&rb, buf, 10U) == RING_ERR_PARAM);
    check("size=3 被拒绝", ring_init(&rb, buf, 3U) == RING_ERR_PARAM);
    check("size=100 被拒绝", ring_init(&rb, buf, 100U) == RING_ERR_PARAM);
    check("size=255 被拒绝", ring_init(&rb, buf, 255U) == RING_ERR_PARAM);
    check("size=0 被拒绝", ring_init(&rb, buf, 0U) == RING_ERR_PARAM);

    /* 2 的幂必须被接受，且 space 是 size-1 */
    check("size=2 被接受", ring_init(&rb, buf, 2U) == RING_OK);
    check("size=2 时 space=1", ring_space(&rb) == 1U);
    check("size=16 被接受", ring_init(&rb, buf, 16U) == RING_OK);
    check("size=16 时 space=15", ring_space(&rb) == 15U);
    check("size=256 被接受", ring_init(&rb, buf, 256U) == RING_OK);
    check("size=256 时 space=255", ring_space(&rb) == 255U);

    /* 边界：1 也是 2 的幂，会被接受，但可用空间是 0 —— 这种缓冲写不进东西。
     * 记下这个行为，避免以后误用一个 size=1 的缓冲。 */
    check("size=1 被接受（2^0）", ring_init(&rb, buf, 1U) == RING_OK);
    check("size=1 时 space=0，写不进", ring_put(&rb, 0x01U) == RING_ERR_FULL);
}


/*==============================================================================
 * 用例 3：回绕读写
 *
 * 先把读写指针推到数组尾部，再读写一轮 —— 这时候的读写必然跨越
 * "数组末尾回到开头"的边界，能验证 &(size-1) 掩码在回绕时是否正确。
 *==============================================================================*/
static void test_wrap_around(void)
{
    printf("\n--- 用例 3：回绕读写 ---\n");

    uint8_t buf[16];            /* 可用 15 字节 */
    ring_buffer_t rb;
    (void)ring_init(&rb, buf, sizeof(buf));

    /* 第一轮：写满 15 个再读完，此时 head=tail=15（贴着尾部） */
    int ok = 1;
    for (uint32_t i = 0; i < 15U; i++) {
        if (ring_put(&rb, (uint8_t)(0x10U + i)) != RING_OK) {
            ok = 0;
        }
    }
    check("第一轮写满 15 字节", ok && ring_count(&rb) == 15U);

    ok = 1;
    uint8_t v = 0U;
    for (uint32_t i = 0; i < 15U; i++) {
        if (ring_get(&rb, &v) != RING_OK || v != (uint8_t)(0x10U + i)) {
            ok = 0;
        }
    }
    check("第一轮读完，内容正确", ok && ring_count(&rb) == 0U);
    check("读空后 head 与 tail 重合", rb.head == rb.tail);

    /* 第二轮：指针已经回绕，这一轮的读写跨越数组边界 */
    for (uint32_t i = 0; i < 15U; i++) {
        (void)ring_put(&rb, (uint8_t)(0xA0U + i));
    }
    ok = 1;
    for (uint32_t i = 0; i < 15U; i++) {
        if (ring_get(&rb, &v) != RING_OK || v != (uint8_t)(0xA0U + i)) {
            ok = 0;
        }
    }
    check("回绕后写满 15 字节再读回，内容正确", ok);

    /* 第三轮：写 10 读 5，保持 5 个在库里，指针落在中间 */
    for (uint32_t i = 0; i < 10U; i++) {
        (void)ring_put(&rb, (uint8_t)i);
    }
    ok = 1;
    for (uint32_t i = 0; i < 5U; i++) {
        if (ring_get(&rb, &v) != RING_OK || v != (uint8_t)i) {
            ok = 0;
        }
    }
    check("回绕后写10读5，前 5 个值正确", ok);
    check("库内还剩 5 个", ring_count(&rb) == 5U);

    /* 剩下的必须是 5,6,7,8,9 —— 不能因为回绕就错位 */
    uint8_t peek[5] = { 0 };
    check("peek 到剩余 5 个", ring_peek(&rb, peek, 5U) == 5U);
    ok = 1;
    for (uint32_t i = 0; i < 5U; i++) {
        if (peek[i] != (uint8_t)(5U + i)) {
            ok = 0;
        }
    }
    check("剩余值正确（5..9）", ok);
}


/*==============================================================================
 * 用例 4：溢出策略 —— 丢【新】不丢【旧】★重点
 *
 * 为什么是这个策略：
 *   旧字节可能已经是一帧的前半部分，覆盖它会让整帧报废；
 *   丢新字节只损失最新到达的那几个，主站重发即可。
 *   所以满的时候 ring_put 必须返回错误并且【什么都不写】。
 *==============================================================================*/
static void test_overflow_drop_new(void)
{
    printf("\n--- 用例 4：溢出策略（丢新不丢旧）---\n");

    uint8_t buf[8];             /* 可用 7 字节 */
    ring_buffer_t rb;
    (void)ring_init(&rb, buf, sizeof(buf));

    /* 写满 7 个：0xA0 ~ 0xA6 */
    int ok = 1;
    for (uint32_t i = 0; i < 7U; i++) {
        if (ring_put(&rb, (uint8_t)(0xA0U + i)) != RING_OK) {
            ok = 0;
        }
    }
    check("写满 7 字节（size-1）全部成功", ok);
    check("满时 count=7", ring_count(&rb) == 7U);
    check("满时 space=0", ring_space(&rb) == 0U);

    /* ★ 再写必须失败，并且不写入 */
    check("满时 ring_put 返回 RING_ERR_FULL", ring_put(&rb, 0x5AU) == RING_ERR_FULL);
    check("满时 overrun 累加到 1", rb.overrun == 1U);
    check("失败后 count 不变（没写进去）", ring_count(&rb) == 7U);

    /* ★★ 核心断言：旧数据必须完好无损，且缓冲里找不到那个被拒的 0x5A */
    uint8_t peek[8] = { 0 };
    uint32_t n = ring_peek(&rb, peek, 8U);
    int old_ok = (n == 7U);
    int has_new = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (peek[i] != (uint8_t)(0xA0U + i)) {
            old_ok = 0;
        }
        if (peek[i] == 0x5AU) {
            has_new = 1;
        }
    }
    check("溢出不覆盖旧数据（仍是 0xA0..0xA6）", old_ok);
    check("被拒的新字节没有出现在缓冲里", has_new == 0);

    /* 批量写：满了返回 0。注意 ring_write 遇到第一个写不进去的字节就停，
     * 所以 overrun 只 +1（不是 +5）—— 这也是"丢新"策略的体现。 */
    const uint8_t more[5] = { 1U, 2U, 3U, 4U, 5U };
    check("满时 ring_write 返回 0", ring_write(&rb, more, 5U) == 0U);
    check("ring_write 满时 overrun 只 +1（1+1=2）", rb.overrun == 2U);

    /* 腾出 3 个位置，再批量写 5 个 —— 只能进去 3 个（部分成功） */
    uint8_t tmp[3];
    (void)ring_peek(&rb, tmp, 3U);
    ring_discard(&rb, 3U);
    check("腾出空间后 count=4", ring_count(&rb) == 4U);
    check("批量写 5 个只成功 3 个", ring_write(&rb, more, 5U) == 3U);
    check("部分成功后 count=7（又满了）", ring_count(&rb) == 7U);
    check("部分写入又触发一次 overrun（2+1=3）", rb.overrun == 3U);

    /* 剩下的 4 个旧数据（0xA3..0xA6）后面应跟着新写入的 1,2,3 */
    ok = 1;
    const uint8_t exp[7] = { 0xA3U, 0xA4U, 0xA5U, 0xA6U, 1U, 2U, 3U };
    for (uint32_t i = 0; i < 7U; i++) {
        uint8_t v = 0U;
        if (ring_get(&rb, &v) != RING_OK || v != exp[i]) {
            ok = 0;
        }
    }
    check("溢出后整体顺序正确（旧4个 + 新3个）", ok);
}


/*==============================================================================
 * 用例 5：peek 不消费 + discard
 *
 * 分帧就靠这一对：先 peek 看帧头算出整帧长度，确认收全了再 discard。
 * 所以 peek 绝对不能动读指针。
 *==============================================================================*/
static void test_peek_and_discard(void)
{
    printf("\n--- 用例 5：peek 不消费 + discard ---\n");

    uint8_t buf[16];
    ring_buffer_t rb;
    (void)ring_init(&rb, buf, sizeof(buf));

    const uint8_t data[5] = { 1U, 2U, 3U, 4U, 5U };
    check("写入 5 字节", ring_write(&rb, data, 5U) == 5U);

    /* peek 3 个 */
    uint8_t out[16] = { 0 };
    check("peek(3) 返回 3", ring_peek(&rb, out, 3U) == 3U);
    check("peek 内容正确", out[0] == 1U && out[1] == 2U && out[2] == 3U);
    check("★ peek 后 count 不变（仍 5）", ring_count(&rb) == 5U);

    /* 要得比有的多，只能给到有的那么多 */
    check("peek(10) 被截断到 5", ring_peek(&rb, out, 10U) == 5U);

    /* 空 / 非法入参 peek 返回 0，不是错误码 */
    check("peek(&rb, out, 0) 返回 0", ring_peek(&rb, out, 0U) == 0U);
    check("peek(&rb, NULL, 3) 返回 0", ring_peek(&rb, NULL, 3U) == 0U);
    check("ring_peek(NULL, out, 3) 返回 0", ring_peek(NULL, out, 3U) == 0U);

    /* 重复 peek 结果必须一样（真的没消费） */
    uint8_t a[3] = { 0 };
    uint8_t b[3] = { 0 };
    (void)ring_peek(&rb, a, 3U);
    (void)ring_peek(&rb, b, 3U);
    check("连续两次 peek 结果一致", a[0] == b[0] && a[1] == b[1] && a[2] == b[2]);

    /* discard 2 个：1、2 被丢掉，下一个读出来应该是 3 */
    ring_discard(&rb, 2U);
    check("discard(2) 后 count=3", ring_count(&rb) == 3U);
    uint8_t v = 0U;
    (void)ring_get(&rb, &v);
    check("discard 后读出的第一个是 3", v == 3U);

    /* discard 超过现有数量：丢到空为止，不能变成"负库存" */
    ring_discard(&rb, 100U);
    check("discard 超量后 count=0", ring_count(&rb) == 0U);
    check("discard 超量后 space 回满", ring_space(&rb) == 15U);
    check("清空后 ring_get 返回错误", ring_get(&rb, &v) == RING_ERR_PARAM);

    ring_discard(NULL, 5U);     /* 不允许崩 */
    check("ring_discard(NULL, n) 不崩", 1);
}


/*==============================================================================
 * 用例 6：批量写入
 *
 * 串口 ISR 里往往一次搬多个字节，走的就是 ring_write。
 * 它必须返回"真正写进去了几个"，调用方据此知道丢了多少。
 *==============================================================================*/
static void test_bulk_write(void)
{
    printf("\n--- 用例 6：批量写入 ---\n");

    uint8_t buf[16];            /* 可用 15 */
    ring_buffer_t rb;
    (void)ring_init(&rb, buf, sizeof(buf));

    uint8_t data[10];
    for (uint32_t i = 0; i < 10U; i++) {
        data[i] = (uint8_t)(0x30U + i);
    }

    check("批量写 10 个返回 10", ring_write(&rb, data, 10U) == 10U);
    check("批量写后 count=10", ring_count(&rb) == 10U);

    /* 只剩 5 个位置，再写 10 个只能进去 5 个 */
    check("空间不足时返回实际写入数 5", ring_write(&rb, data, 10U) == 5U);
    check("部分写入后 count=15（满）", ring_count(&rb) == 15U);

    /* 逐字节核对：先 0x30..0x39，再 0x30..0x34 */
    const uint8_t exp[15] = {
        0x30U, 0x31U, 0x32U, 0x33U, 0x34U, 0x35U, 0x36U, 0x37U, 0x38U, 0x39U,
        0x30U, 0x31U, 0x32U, 0x33U, 0x34U
    };
    int ok = 1;
    for (uint32_t i = 0; i < 15U; i++) {
        uint8_t v = 0U;
        if (ring_get(&rb, &v) != RING_OK || v != exp[i]) {
            ok = 0;
        }
    }
    check("批量写入的内容与顺序都正确", ok);

    /* 入参检查 */
    check("ring_write(&rb, NULL, 3) 返回 0", ring_write(&rb, NULL, 3U) == 0U);
    check("ring_write(NULL, data, 3) 返回 0", ring_write(NULL, data, 3U) == 0U);
    check("ring_write(..., len=0) 返回 0", ring_write(&rb, data, 0U) == 0U);

    /* 边界：一次写入正好填满（size-1），必须全部成功 */
    ring_reset(&rb);
    uint8_t full[15];
    for (uint32_t i = 0; i < 15U; i++) {
        full[i] = (uint8_t)i;
    }
    check("一次写满 size-1 个全部成功", ring_write(&rb, full, 15U) == 15U);
    check("write 满后 space=0", ring_space(&rb) == 0U);
}


int main(void)
{
    printf("========================================\n");
    printf(" 环形缓冲单元测试\n");
    printf(" 被测文件: protocol/src/ring_buffer.c\n");
    printf("========================================\n");

    test_basic();                 /* 1. 基本读写 + 空/满 + 入参 */
    test_power_of_two();          /* 2. 容量必须是 2 的幂 */
    test_wrap_around();           /* 3. 回绕读写 */
    test_overflow_drop_new();     /* 4. 溢出策略：丢新不丢旧 ★ */
    test_peek_and_discard();      /* 5. peek 不消费 + discard */
    test_bulk_write();            /* 6. 批量写入 */

    printf("\n========================================\n");
    printf(" 结果：通过 %d 项，失败 %d 项\n", g_pass, g_fail);
    printf("========================================\n");

    if (g_fail == 0) {
        printf("✅ 全部通过 —— 环缓冲可用，可以进入 frame_parser\n");
        return 0;
    }
    printf("❌ 有失败项 —— 先修 ring_buffer，不要往下写\n");
    return 1;
}
