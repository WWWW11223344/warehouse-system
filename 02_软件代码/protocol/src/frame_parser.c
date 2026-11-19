/*==============================================================================
 * frame_parser.c
 *
 * 所属：protocol/ · 协议层（唯一真源）
 * 作用：Modbus RTU 分帧实现（半包 / 粘包 / 垃圾重同步）
 *==============================================================================*/

#include "frame_parser.h"
#include "modbus_codec.h"
#include "modbus.h"


/*==============================================================================
 * 内部辅助：根据功能码算出这一帧的【预期总长度】
 *
 * 返回：
 *   > 0  —— 预期的整帧字节数（含 CRC）
 *   0    —— 这个功能码的长度无法预测，需要调用方用"扫描找 CRC"的方式兜底
 *
 * 【长度推导表】（地址已占 1 字节）
 *   请求帧（主→从）:
 *     0x03/0x04 读保持/输入寄存器   固定 8 字节
 *     0x06      写单个寄存器        固定 8 字节
 *     0x10      写多个寄存器        9 + 2*N（N 在 frame[6]，无法从帧头直接算）
 *   响应帧（从→主）:
 *     0x03/0x04 正常响应  5 + frame[2]（frame[2] 是字节数）
 *     0x06      正常响应  固定 8 字节（原样回显）
 *     0x83/0x84/0x86 等异常响应  固定 5 字节
 *
 * ?? 同一个功能码在请求和响应里长度可能不同（比如 0x03 请求固定 8，
 *    响应是变长）。本函数优先按"响应"来解释，因为分帧器主要用于接收。
 *    如果首字节是"我们的从站地址"（地址 1），则主站发来的可能也是它，
 *    但两种情况下长度预测都不会跑偏太多，靠 CRC 校验兜底即可。
 *==============================================================================*/
static uint16_t frame_expected_len(const uint8_t *buf, size_t avail)
{
    /* 至少要能看到 2 个字节（地址 + 功能码）才能预测 */
    if (avail < 2U) 
    {
        return 0U;
    }

    uint8_t fc = buf[1];

    /* ---- 先判断异常响应：功能码最高位为 1 → 固定 5 字节 ---- */
    if ((fc & MODBUS_EXCEPTION_FLAG) != 0U) 
    {
        return 5U;
    }

    switch (fc) 
    {
    case MODBUS_FC_READ_HOLDING_REGS:   /* 0x03 */
    case MODBUS_FC_READ_INPUT_REGS:     /* 0x04 */
        /* 响应：地址(1)+功能码(1)+字节数(1)+数据(N)+CRC(2) = 5 + N，变长
         * 请求：地址(1)+功能码(1)+起始(2)+数量(2)+CRC(2) = 8，固定
         *
         * 用第 3 个字节区分：
         *   是"字节数"     —— 2 ~ 250 之间的偶数
         *   是"起始地址高字节" —— 请求里通常是 0x00，但 0x00 也是偶数！
         *
         * ★ 所以这里必须【优先按响应解释】：
         *   只要 buf[2] 落在合法的字节数区间，就先按变长帧算长度。
         *   如果因为"字节数小"（如 2 → 帧长 7）而退回固定 8，
         *   那么收到这种小响应的前半段时会把 buf[0..7] 当帧去校验 CRC，
         *   失败后又只丢 1 字节重试 —— 整帧被误丢（真机上表现为偶发丢响应）。
         *
         *   反过来，如果实际是请求帧（buf[2]=0x00），长度会算成 5，
         *   校验必然失败，由 frame_parser_next 的"丢 1 字节重同步"兜底，
         *   最终仍能切出 8 字节的请求帧。 */
        if (avail >= 3U)
        {
            uint8_t bc = buf[2];
            if ((bc % 2U) == 0U && bc >= 2U && bc <= 250U)
            {
                /* 长度上限 5+250 = 255 < MODBUS_MAX_ADU_LENGTH(256) */
                return (uint16_t)(5U + bc);
            }
        }
        /* buf[2] 不像是合法字节数 → 按请求帧的固定长度 8 */
        return 8U;

    case MODBUS_FC_WRITE_SINGLE_REG:    /* 0x06 */
        /* 请求和响应都是固定 8 字节（响应是原样回显） */
        return 8U;

    case MODBUS_FC_READ_COILS:          /* 0x01 */
    case MODBUS_FC_WRITE_MULTIPLE_REGS: /* 0x10 */
        /* 这两个长度不规则，交给"扫描找 CRC"兜底 */
        return 0U;

    /*---------------------------------------------------------------- 私有功能码
     * 0x41~0x44 是 OTA 用的。请求和响应长度不同，靠 FRAME_PARSER_SLAVE_SIDE
     * 在编译期区分方向 —— 长度直接定死，不再靠 CRC 猜（理由见 frame_parser.h）。
     *---------------------------------------------------------------*/
    case 0x41U:                                    /* OTA BEGIN */
#if FRAME_PARSER_SLAVE_SIDE
        return 16U;                                /* 从站收到请求：固定 16 字节 */
#else
        return 9U;                                 /* 主站收到响应：status+u32+crc */
#endif

    case 0x42U:                                    /* OTA DATA */
#if FRAME_PARSER_SLAVE_SIDE
        /* 从站收到请求：地址1 + 功能码1 + offset4 + len1 + data[len] + CRC2 */
        if (avail >= 7U)
        {
            return (uint16_t)(9U + (uint16_t)buf[6]);
        }
        return 0U;                                 /* 还看不到 len 字段，继续等 */
#else
        return 9U;                                 /* 主站收到响应：固定 9 字节 */
#endif

    case 0x43U:                                    /* OTA END */
#if FRAME_PARSER_SLAVE_SIDE
        return 4U;                                 /* 从站收到请求：地址+功能码+CRC2 */
#else
        return 9U;
#endif

    case 0x44U:                                    /* OTA QUERY */
#if FRAME_PARSER_SLAVE_SIDE
        return 4U;
#else
        return 13U;                                /* 响应带 total+written */
#endif

    default:
        /* 不认识的（含 0x05 写单线圈等）也无法预测 */
        return 0U;
    }
}


/*==============================================================================
 * 初始化
 *==============================================================================*/
int frame_parser_init(frame_parser_t *fp)
{
    if (fp == NULL) 
    {
        return FP_ERR_PARAM;
    }
    fp->len           = 0U;
    fp->frames_ok     = 0U;
    fp->bytes_dropped = 0U;
    fp->resync_count  = 0U;
    return FP_OK;
}


/*==============================================================================
 * 清空状态
 *==============================================================================*/
void frame_parser_reset(frame_parser_t *fp)
{
    if (fp == NULL) 
    {
        return;
    }
    fp->len           = 0U;
    fp->frames_ok     = 0U;
    fp->bytes_dropped = 0U;
    fp->resync_count  = 0U;
}


/*==============================================================================
 * 内部辅助：丢掉缓冲头部的 1 个字节（重新同步用）
 *==============================================================================*/
static void drop_one_byte(frame_parser_t *fp)
{
    if (fp->len == 0U) 
    {
        return;
    }
    /* 把后面所有字节前移 1 位。
     * 512 字节的 memmove 在 STM32 上是微秒级，可以接受；
     * 且只在"遇到垃圾数据"时才走这条路，不是常态。 */
    for (uint16_t i = 1U; i < fp->len; i++) 
    {
        fp->buf[i - 1U] = fp->buf[i];
    }
    fp->len--;
    fp->bytes_dropped++;
}


/*==============================================================================
 * 喂入数据
 *==============================================================================*/
int frame_parser_feed(frame_parser_t *fp, const uint8_t *data, size_t len)
{
    if (fp == NULL || data == NULL) 
    {
        return FP_ERR_PARAM;
    }

    for (size_t i = 0U; i < len; i++) 
    {
        if (fp->len < FP_BUFFER_SIZE) 
        {
            /* 正常路径：还有空间，直接追加 */
            fp->buf[fp->len] = data[i];
            fp->len++;
        } 
        else 
        {
            /* ★ 缓冲满了 —— 这时候说明前面全是垃圾（否则早该切出帧了）。
             *   策略：丢【最旧的】1 个字节，为最新的字节腾位置。
             *   为什么不丢新的：新字节才可能是"下一帧的开头"。 */
            drop_one_byte(fp);
            fp->resync_count++;
            fp->buf[fp->len] = data[i];
            fp->len++;
        }
    }
    return FP_OK;
}


/*==============================================================================
 * 取出一帧 ★核心
 *==============================================================================*/
int frame_parser_next(frame_parser_t *fp, uint8_t *out, size_t out_cap, size_t *out_len)
{
    /* ---- 入参检查 ---- */
    if (fp == NULL || out == NULL || out_len == NULL) 
    {
        return FP_ERR_PARAM;
    }
    *out_len = 0U;

    /* ---- 循环尝试，直到切出一帧或确认没有完整帧 ---- */
    for (;;) 
    {

        /* 连最小帧都凑不齐，直接告诉调用方"继续收" */
        if (fp->len < FP_MIN_FRAME_LEN) 
        {
            return FP_ERR_NO_FRAME;
        }

        /* ---- ① 预测这一帧的长度 ---- */
        uint16_t expect = frame_expected_len(fp->buf, (size_t)fp->len);

        if (expect >= FP_MIN_FRAME_LEN) 
        {

            /* 长度已知，但还没收全 → 继续等 */
            if (fp->len < expect) 
            {
                return FP_ERR_NO_FRAME;
            }

            /* ---- ② 长度够了，验 CRC ---- */
            if (modbus_check_crc(fp->buf, (size_t)expect)) 
            {

                /* 找到一帧真正的帧！ */
                if (out_cap < (size_t)expect) 
                {
                    /* 调用方缓冲不够 —— 把这一帧丢掉避免死循环，
                     * 并明确报错让调用方去改缓冲大小 */
                    for (uint16_t i = 0U; i < expect; i++) 
                    {
                        drop_one_byte(fp);
                    }
                    return FP_ERR_BUF_SMALL;
                }

                /* 拷出这一帧 */
                for (uint16_t i = 0U; i < expect; i++) 
                {
                    out[i] = fp->buf[i];
                }
                *out_len = (size_t)expect;

                /* 从缓冲里移除这 expect 个字节 */
                for (uint16_t i = expect; i < fp->len; i++) 
                {
                    fp->buf[i - expect] = fp->buf[i];
                }
                fp->len = (uint16_t)(fp->len - expect);
                fp->frames_ok++;

                return FP_OK;
            }

            /* ---- ③ CRC 不过 → 这是"假帧头"，丢 1 个字节重新同步 ---- */
            drop_one_byte(fp);
            fp->resync_count++;
            continue;       /* 回到循环顶部，从新的位置重新预测 */
        }

        /* ---- ④ 功能码无法预测长度 → 扫描找 CRC ----
         * 从最小帧长开始逐个试，找到第一个 CRC 正确的就当它是帧。
         * 这在协议里很少走（只有 0x01 / 0x10 等），作为兜底。 */
        int found = 0;
        for (uint16_t cand = FP_MIN_FRAME_LEN; cand <= fp->len; cand++) 
        {
            if (modbus_check_crc(fp->buf, (size_t)cand)) 
            {
                expect = cand;
                found  = 1;
                break;
            }
        }

        if (!found)
        {
            /*--------------------------------------------------------------------------
             * 私有功能码 0x41~0x44：按【已知候选长度】精确切帧
             *
             * 为什么不能用"从头逐个长度试 CRC"：
             *   ① 0x42 的数据帧有 137 字节，逐个试要试 130 多次，白烧 CPU；
             *   ② 更要紧——只要某个前缀恰好 CRC 对上，就会【提前切出半截帧】。
             *      半截帧比丢帧危险得多：上层会拿它当有效数据，
             *      表现为"帧到了但长度不对"，从站只能回异常码 0x03。
             *
             * 私有功能码的请求与响应长度不同，无法从帧头唯一推出，
             * 但两者的长度是【协议里固定就这几种】，所以列出候选逐个校验 CRC：
             *     0x41 BEGIN  请求 16        / 响应 9
             *     0x42 DATA   请求 9+len[6]  / 响应 9
             *     0x43 END    请求 4         / 响应 9
             *     0x44 QUERY  请求 4         / 响应 13
             * 只有 CRC 对得上才算数，所以不会误判；对不上就继续等。
             *------------------------------------------------------------------------*/
            uint16_t cands[4];
            uint8_t  ncand = 0U;
            uint8_t  k;

            switch (fp->buf[1])
            {
            case 0x41U:                                  /* OTA BEGIN */
                cands[ncand++] = 16U;
                cands[ncand++] = 9U;
                break;

            case 0x42U:                                  /* OTA DATA */
                if (fp->len >= 7U)
                {
                    cands[ncand++] = (uint16_t)(9U + (uint16_t)fp->buf[6]);
                }
                cands[ncand++] = 9U;
                break;

            case 0x43U:                                  /* OTA END */
                cands[ncand++] = 9U;
                cands[ncand++] = 4U;
                break;

            case 0x44U:                                  /* OTA QUERY */
                cands[ncand++] = 13U;
                cands[ncand++] = 4U;
                break;

            default:
                break;
            }

            for (k = 0U; k < ncand; k++)
            {
                uint16_t c = cands[k];

                if ((c < FP_MIN_FRAME_LEN) || (c > (uint16_t)MODBUS_MAX_ADU_LENGTH))
                {
                    continue;
                }
                if ((size_t)c > fp->len)
                {
                    continue;            /* 这个候选还没收全，下面统一等 */
                }
                if (modbus_check_crc(fp->buf, (size_t)c))
                {
                    expect = c;
                    found  = 1;
                    break;
                }
            }

            if (!found)
            {
                /* 没有任何候选能对上：要么帧还没收完，要么是垃圾。
                 * ★ 一律先【等】—— 真的垃圾由 frame_parser_timeout() 在帧间
                 *   静默后清理；只有缓冲堆到 ADU 上限才丢 1 字节重同步。 */
                if (fp->len < (uint16_t)MODBUS_MAX_ADU_LENGTH)
                {
                    return FP_ERR_NO_FRAME;
                }

                drop_one_byte(fp);
                fp->bytes_dropped++;
                fp->resync_count++;
                continue;
            }
        }

        /* 扫描找到了合法帧，走和 ② 一样的拷出逻辑 */
        if (out_cap < (size_t)expect) 
        {
            for (uint16_t i = 0U; i < expect; i++) 
            {
                drop_one_byte(fp);
            }
            return FP_ERR_BUF_SMALL;
        }
        for (uint16_t i = 0U; i < expect; i++) 
        {
            out[i] = fp->buf[i];
        }
        *out_len = (size_t)expect;
        for (uint16_t i = expect; i < fp->len; i++) 
        {
            fp->buf[i - expect] = fp->buf[i];
        }
        fp->len = (uint16_t)(fp->len - expect);
        fp->frames_ok++;
        return FP_OK;
    }
}
//调用方需要用while()循环多次调用


/*==============================================================================
 * 帧间空隙（静默超时）
 *
 * 【什么时候调用】
 *   主站的事件循环里挂个 50~100ms 的定时器，超时调一次本函数。
 *
 * 【为什么要这么做】
 *   如果线上有干扰产生了一堆垃圾字节，它们凑不成合法帧，
 *   会一直占着缓冲。靠"帧间空隙"清掉，保证缓冲不会被垃圾塞满。
 *==============================================================================*/
uint32_t frame_parser_timeout(frame_parser_t *fp)
{
    if (fp == NULL) 
    {
        return 0U;
    }

    uint32_t dropped = 0U;

    /* 尝试切帧，把所有能切出的都切掉（但本函数不返回它们，
     * 只负责清理 —— 调用方应该先用 frame_parser_next 取完）*/
    uint8_t tmp[FP_BUFFER_SIZE];
    size_t  tmp_len = 0U;
    while (frame_parser_next(fp, tmp, sizeof(tmp), &tmp_len) == FP_OK) 
    {
        /* 有完整帧却没被调用方取走 —— 这属于用法问题，
         * 这里只能默默丢弃，保证缓冲健康 */
        (void)tmp;
    }

    /* 剩下的残留字节构不成完整帧 → 清掉 */
    if (fp->len > 0U) 
    {
        dropped = (uint32_t)fp->len;
        fp->bytes_dropped += dropped;
        fp->len = 0U;
    }
    return dropped;
}
