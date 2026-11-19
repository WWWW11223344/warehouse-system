#include "ring_buffer.h"

/*==============================================================================
 * 内部辅助：判断 size 是不是 2 的幂
 *
 * 技巧：2 的幂减去 1 后，所有低位都是 1，与原值相与必为 0。
 *   8  = 1000b，8-1 = 0111b，1000 & 0111 = 0  → 是 2 的幂
 *   10 = 1010b，10-1= 1001b，1010 & 1001 = 1000 ≠ 0 → 不是
 *==============================================================================*/
static int is_power_of_two(uint32_t v)
{
    return (v != 0U) && ((v & (v - 1U)) == 0U);
}

//初始化环形队列缓冲区
int ring_init(ring_buffer_t *rb, uint8_t *buf, uint32_t size)
{
    if (rb == NULL || buf == NULL) 
    {
        return RING_ERR_PARAM;
    }
    /* 容量必须是 2 的幂，否则掩码法取模就是错的 */
    if (!is_power_of_two(size)) 
    {
        return RING_ERR_PARAM;
    }

    rb->buf     = buf;
    rb->size    = size;
    rb->head    = 0U;
    rb->tail    = 0U;
    rb->overrun = 0U;

    return RING_OK;
}
//清空
void ring_reset(ring_buffer_t *rb)
{
    if (rb == NULL) 
    {
        return;
    }
    /* 读指针追上写指针，等价于"缓冲区空了"。
     * 不把两个指针都归零，是为了让并发读写的语义更简单。 */
    rb->tail = rb->head;
    /* 注意：不重置 overrun，它用于诊断"丢了多少"，清掉就查不出来了 */
}


/*==============================================================================
 * 当前可读字节数
 *
 * 用无符号减法可以自动处理"写指针回绕到读指针之前"的情况：
 *   head=2, tail=254, size=256
 *   2 - 254 = -252，按 uint32 解释 = 4294967044
 *   4294967044 & 255 = 4 
 *==============================================================================*/
uint32_t ring_count(const ring_buffer_t *rb)
{
    if (rb == NULL) 
    {
        return 0U;
    }
    return (rb->head - rb->tail) & (rb->size - 1U);
}


/*==============================================================================
 * 剩余可写空间
 *
 * 【注意：为什么是 size-1 而不是 size】
 *   环形缓冲用"head == tail"表示空。
 *   如果允许写满 size 个字节，head 就会等于 tail，无法区分"空"和"满"。
 *   所以故意留 1 个字节不用 → 实际容量 = size - 1。
 *==============================================================================*/

//计算剩余可写空间
uint32_t ring_space(const ring_buffer_t *rb)
{
    if (rb == NULL) 
    {
        return 0U;
    }
    return (rb->size - 1U) - ring_count(rb);
}


/*==============================================================================
 * 写 1 个字节
 *==============================================================================*/
int ring_put(ring_buffer_t *rb, uint8_t byte)
{
    if (rb == NULL) 
    {
        return RING_ERR_PARAM;
    }

    /* 先算下一个写位置 */
    uint32_t next = (rb->head + 1U) & (rb->size - 1U);

    /* 如果下一个位置就是读指针，说明满了。
     * ★ 这里丢【新】数据，不覆盖旧数据：
     *   旧数据可能已经是一帧的前半部分，覆盖它会让整帧报废；
     *   丢新数据只损失最新字节，调用方还能靠 overrun 计数发现。 */
    if (next == rb->tail) 
    {
        rb->overrun++;      /* 记一笔，便于诊断 */
        return RING_ERR_FULL;
    }

    rb->buf[rb->head] = byte;
    rb->head = next;
    return RING_OK;
}


/*==============================================================================
 * 读 1 个字节
 *==============================================================================*/
int ring_get(ring_buffer_t *rb, uint8_t *byte)
{
    if (rb == NULL || byte == NULL) 
    {
        return RING_ERR_PARAM;
    }

    /* 读写指针相等 = 空 */
    if (rb->head == rb->tail) 
    {
        return RING_ERR_PARAM;
    }

    *byte = rb->buf[rb->tail];
    rb->tail = (rb->tail + 1U) & (rb->size - 1U);
    return RING_OK;
}


/*==============================================================================
 * 批量写入
 *==============================================================================*/
uint32_t ring_write(ring_buffer_t *rb, const uint8_t *data, uint32_t len)
{
    if (rb == NULL || data == NULL) 
    {
        return 0U;
    }

    uint32_t written = 0U;
    /* 逐个写。可以优化成"分两段 memcpy"，但为了不引入 string.h、
     * 也为了在 ISR 里行为可预测，这里保持简单。 */
    while (written < len) 
    {
        if (ring_put(rb, data[written]) != RING_OK) 
        {
            break;      /* 满了就停，返回已写入的数量 */
        }
        written++;
    }
    return written;
}


/*==============================================================================
 * 查看但不消费
 *
 * 【为什么分帧需要 peek】
 *   分帧器要先"看一眼帧头那几个字节"来算出整帧长度，
 *   但这时候还不能消费 —— 因为整帧可能还没收全。
 *   所以需要"只看不取"，等确认收全了再一次性消费。
 *==============================================================================*/
uint32_t ring_peek(const ring_buffer_t *rb, uint8_t *out, uint32_t n)
{
    if (rb == NULL || out == NULL) 
    {
        return 0U;
    }

    /* 最多只能看到"当前有的字节数" */
    uint32_t avail = ring_count(rb);
    if (n > avail) 
    {
        n = avail;
    }

    /* 从读指针开始逐个拷贝，但不动 tail */
    uint32_t idx = rb->tail;
    for (uint32_t i = 0U; i < n; i++) 
    {
        out[i] = rb->buf[idx];
        idx = (idx + 1U) & (rb->size - 1U);
    }
    return n;
}


/*==============================================================================
 * 丢弃 n 个字节
 *==============================================================================*/
void ring_discard(ring_buffer_t *rb, uint32_t n)
{
    if (rb == NULL) 
    {
        return;
    }

    uint32_t avail = ring_count(rb);
    if (n > avail) 
    {
        n = avail;      /* 最多丢到空为止 */
    }
    rb->tail = (rb->tail + n) & (rb->size - 1U);
}
