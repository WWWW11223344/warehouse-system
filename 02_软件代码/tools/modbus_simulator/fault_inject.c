/*==============================================================================
 * fault_inject.c
 *
 * 所属：tools/modbus_simulator/ · PC 侧工具
 * 作用：故障注入实现
 *
 * 【处理顺序（不能乱）】
 *   ① 攒帧复位 → ② 丢包 → ③ 与滞留帧合并（粘包）→ ④ 粘包滞留
 *   → ⑤ 改坏 CRC → ⑥ 拆包
 *   先丢包再改 CRC：被丢掉的帧不该再算一次"改坏 CRC"。
 *   先合并再拆包：粘包和拆包同时开时，拆的是合并后的那一大段 —— 这才符合
 *   "线上同时存在两种异常"的真实情况。
 *==============================================================================*/

#include <stdio.h>
#include <string.h>
#include "fault_inject.h"


/*==============================================================================
 * 初始化
 *==============================================================================*/
void fault_inject_init(fault_inject_t *fi, const sim_config_t *cfg)
{
    if (fi == NULL) {
        return;
    }
    memset(fi, 0, sizeof(*fi));
    if (cfg != NULL) {
        fi->drop_n   = cfg->drop_n;
        fi->delay_ms = cfg->delay_ms;
        fi->split_n  = cfg->split_n;
        fi->merge_n  = cfg->merge_n;
        fi->badcrc_n = cfg->badcrc_n;
    }
}


/*==============================================================================
 * 内部辅助：把一段数据放进指定的段里
 *==============================================================================*/
static void put_segment(fi_action_t *act, uint8_t idx, const uint8_t *data,
                        size_t len, uint32_t delay_ms)
{
    if (idx >= FI_MAX_SEG || len > FI_BUF_SIZE) {
        return;
    }
    memcpy(act->seg[idx].data, data, len);
    act->seg[idx].len      = len;
    act->seg[idx].delay_ms = delay_ms;
    act->nseg              = (uint8_t)(idx + 1U);
}


/*==============================================================================
 * 核心：算这一帧怎么发
 *==============================================================================*/
void fault_inject_apply(fault_inject_t *fi, const uint8_t *frame, size_t len,
                        fi_action_t *act)
{
    if (fi == NULL || act == NULL || frame == NULL || len == 0U || len > FI_BUF_SIZE) {
        return;
    }
    memset(act, 0, sizeof(*act));
    fi->seq++;

    /* 工作缓冲：后面所有改动都作用在它上面，不动调用方的数据 */
    uint8_t work[FI_BUF_SIZE];
    memcpy(work, frame, len);
    size_t  work_len = len;
    int     combined = 0;

    /* ---- ① 丢包：每 n 次丢 1 次。丢了就什么都不发 ---- */
    if (fi->drop_n > 0U && (fi->seq % fi->drop_n) == 0U) {
        act->drop = 1U;
        fi->dropped++;
        return;
    }

    /* ---- ② 和滞留帧合并（上一次粘包攒下来的）---- */
    if (fi->hold_len > 0U && (fi->hold_len + work_len) <= FI_BUF_SIZE) {
        memmove(&work[fi->hold_len], work, work_len);   /* 先挪后面，再填前面 */
        memcpy(work, fi->hold, fi->hold_len);
        work_len += fi->hold_len;
        fi->hold_len = 0U;
        combined = 1;
        fi->merged++;
    }

    /* ---- ③ 粘包：本次不发，攒起来等下一帧一起发 ---- */
    if (combined == 0 && fi->merge_n > 0U && (fi->seq % fi->merge_n) == 0U) {
        memcpy(fi->hold, work, work_len);
        fi->hold_len = work_len;
        fi->merged++;
        return;                     /* nseg = 0 且 drop = 0 → 本次什么都不发 */
    }

    /* ---- ④ CRC 错：砸掉 CRC 的一个字节，让主站校验不过 ----
     * 注意必须改【最后两个字节之一】，改数据域的话主站算出来的 CRC 也会变，
     * 就变成"内容错了但 CRC 对"，那是另一种故障，不是这个开关的意图。 */
    if (fi->badcrc_n > 0U && (fi->seq % fi->badcrc_n) == 0U && work_len >= 5U) {
        work[work_len - 1U] ^= 0xFFU;
        fi->badcrc++;
    }

    /* ---- ⑤ 延迟：整帧统一延迟（拆包时每段各自再叠加）---- */
    uint32_t seg_delay = 0U;
    if (fi->delay_ms > 0U) {
        seg_delay = fi->delay_ms;
        fi->delayed++;
    }

    /* ---- ⑥ 拆包：把一帧劈成两段，中间隔几毫秒再发第二段 ---- */
    if (fi->split_n > 0U && (fi->seq % fi->split_n) == 0U && work_len >= 2U) {
        size_t half = work_len / 2U;
        put_segment(act, 0U, work, half, seg_delay);
        put_segment(act, 1U, &work[half], work_len - half, 5U);   /* 第二段隔 5ms */
        fi->split++;
        return;
    }

    put_segment(act, 0U, work, work_len, seg_delay);
}


/*==============================================================================
 * 退出前把滞留的帧冲出去
 *
 * 粘包一旦打开，最后总会有一帧攒在 hold 里没发出去。
 * 不冲出去的话模拟器一退出，主站就永远等不到那个响应。
 *==============================================================================*/
void fault_inject_flush(fault_inject_t *fi, fi_action_t *act)
{
    if (fi == NULL || act == NULL) {
        return;
    }
    memset(act, 0, sizeof(*act));
    if (fi->hold_len == 0U) {
        return;
    }
    put_segment(act, 0U, fi->hold, fi->hold_len, 0U);
    fi->hold_len = 0U;
}


/*==============================================================================
 * 打印开关与统计
 *==============================================================================*/
void fault_inject_print(const fault_inject_t *fi)
{
    if (fi == NULL) {
        return;
    }
    printf("  故障注入开关：");
    if (fi->drop_n == 0U && fi->delay_ms == 0U && fi->split_n == 0U &&
        fi->merge_n == 0U && fi->badcrc_n == 0U) {
        printf("全关（正常模式）\n");
    } else {
        printf("\n");
        if (fi->drop_n   > 0U) { printf("    丢包    每 %u 次丢 1 次\n", (unsigned)fi->drop_n); }
        if (fi->delay_ms > 0U) { printf("    延迟    每次响应延迟 %u ms\n", (unsigned)fi->delay_ms); }
        if (fi->split_n  > 0U) { printf("    拆包    每 %u 次拆成两次发\n", (unsigned)fi->split_n); }
        if (fi->merge_n  > 0U) { printf("    粘包    每 %u 次把两帧合并发\n", (unsigned)fi->merge_n); }
        if (fi->badcrc_n > 0U) { printf("    坏 CRC  每 %u 次改坏一帧\n", (unsigned)fi->badcrc_n); }
    }
    printf("  故障注入统计：响应 %u 次｜丢 %u｜延迟 %u｜拆包 %u｜粘包 %u｜坏CRC %u\n",
           (unsigned)fi->seq, (unsigned)fi->dropped, (unsigned)fi->delayed,
           (unsigned)fi->split, (unsigned)fi->merged, (unsigned)fi->badcrc);
}
