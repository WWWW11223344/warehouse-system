#include "modbus_codec.h"
#include "modbus.h"
#include "crc16.h"

//小端
static void put_u16_be(uint8_t *p,uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xFFU);//高八位放低地址
    p[1] = (uint8_t)(v  & 0xFFU);//低八位放高地址
}

static uint16_t get_u16_be(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
    //p两个元素互换位置，获取小端数据
}

//组帧，读保持寄存器请求
int modbus_build_read_request(uint8_t slave_addr,    //从站地址    WS231 = 2,STM32 = 1
                              uint16_t start_reg,    //起始寄存器地址
                              uint16_t reg_count,    //读取寄存器的数量
                              uint8_t *out,          //输出缓冲区指针
                              size_t out_size,       //输出缓冲区大小
                              size_t *out_len)       //实际帧长度
{
    if(out == NULL || out_len == NULL)
    {
        return MODBUS_ERR_PARAM;
    }
    if(out_size < MODBUS_READ_REQ_LEN)
    {
        return MODBUS_ERR_BUF_SMALL;
    }
    if(reg_count == 0U || reg_count > MODBUS_MAX_READ_REGS)
    {
        return MODBUS_ERR_RANGE;
    }

    out[0] = slave_addr;    //从机地址
    out[1] = MODBUS_FC_READ_HOLDING_REGS;  //功能码0x03
    put_u16_be(&out[2],start_reg);
    put_u16_be(&out[4],reg_count);

    int ret = modbus_append_crc(out ,6U);
    if(ret != MODBUS_OK)
    {
        return ret;
    }

    *out_len = MODBUS_READ_REQ_LEN;
    return MODBUS_OK;
}

//组帧，写单个保持寄存器请求
int modbus_build_write_single_request(uint8_t slave_addr,
                                     uint16_t reg_addr,
                                     uint16_t value,
                                     uint8_t *out,
                                     size_t out_size,
                                     size_t *out_len)
{
    if(out == NULL || out_len == NULL)
    {
        return MODBUS_ERR_PARAM;
    }
    if(out_size < MODBUS_WRITE_SINGLE_REQ_LEN)
    {
        return MODBUS_ERR_BUF_SMALL;
    }

    out[0] = slave_addr;
    out[1] = MODBUS_FC_WRITE_SINGLE_REG;
    put_u16_be(&out[2],reg_addr);
    put_u16_be(&out[4],value);

    int ret = modbus_append_crc(out,6U);
    if(ret != MODBUS_OK)
    {
        return ret;
    }
    *out_len = MODBUS_WRITE_SINGLE_REQ_LEN;
    return MODBUS_OK;
}

//校验一帧的CRC,frame帧缓冲区，存放一整个帧
//最短合法帧 地址+功能码+异常码+CRC = 5字节
int modbus_check_crc(const uint8_t *frame,size_t frame_len)
{
    /*--------------------------------------------------------------------------
     * 最短合法 RTU 帧是 4 字节：地址(1) + 功能码(1) + CRC(2)
     *
     * ★★ 2026-11-02 修复：原来写的是 frame_len < 5U ★★
     *   5 字节的下限把"没有数据段的帧"全判成 CRC 错，而本项目 OTA 用的
     *   私有功能码正好落在这个区间：
     *       0x43 END   请求 = 4 字节（地址+功能码+CRC）
     *       0x44 QUERY 请求 = 4 字节
     *   后果：这两个功能码【永远不可能工作】。
     *   真机现象：0x41 和 0x42 全部正常（它们都 ≥5 字节），
     *   212 片数据 100% 传完，最后发 0x43 时从站一声不响，
     *   主站等到超时；设备端表现为 drop+4、resync+1（4 字节被当垃圾丢了）。
     *
     *   同时这也和 frame_parser.h 里的 FP_MIN_FRAME_LEN = 4 自相矛盾。
     *------------------------------------------------------------------------*/
    if(frame == NULL || frame_len < 4U)
    {
        return 0;
    }

    uint16_t cale = crc16_modbus(frame,frame_len-2U);

    uint16_t recv = (uint16_t)((uint16_t)frame[frame_len-2U] | (uint16_t)((uint16_t)frame[frame_len-1U] << 8));

    return (recv == cale) ? 1 : 0;
}

int modbus_append_crc(uint8_t *frame,size_t len)
{
    if(frame == NULL)
    {
        return MODBUS_ERR_PARAM;
    }
    if(len < MODBUS_HEADER_LEN)
    {
        return MODBUS_ERR_TOO_SHORT;
    }
    uint16_t crc = crc16_modbus(frame,len);

    frame[len] = crc16_get_lo(crc);
    frame[len+1U] = crc16_get_hi(crc);

    return MODBUS_OK;
}

/*==============================================================================
 * 【解帧】解析 0x03 / 0x04 的响应帧
 *
 * 正常响应格式：
 *   地址(1) + 功能码(1) + 字节数(1) + 数据(N) + CRCLo(1) + CRCHi(1)
 *   总长 = 5 + N
 *
 * 异常响应格式：
 *   地址(1) + (功能码|0x80)(1) + 异常码(1) + CRCLo(1) + CRCHi(1)
 *   总长 = 5（没有字节数字段！）
 *==============================================================================*/
int modbus_parse_read_response(const uint8_t *frame, size_t frame_len,
                               uint8_t expect_addr, uint16_t reg_count,
                               modbus_parsed_t *out)
{
    /* ---- 入参检查 ---- */
    if (frame == NULL || out == NULL) 
    {
        return MODBUS_ERR_PARAM;
    }

    /* 先把输出结构清零，避免调用方读到未初始化的垃圾值。
     * 这一步很重要：出错返回时调用方可能仍然去看 out->valid。
     *    清零后 valid=0，语义明确。 */
    for (size_t i = 0; i < sizeof(modbus_parsed_t); i++) 
    {
        ((uint8_t *)out)[i] = 0U;
    }

    /* ---- ① 长度检查：最短 5 字节 ---- */
    if (frame_len < 5U) 
    {
        return MODBUS_ERR_TOO_SHORT;
    }
    /* 上限检查，防止畸形帧导致后续按大长度读取 */
    if (frame_len > MODBUS_MAX_ADU_LENGTH) 
    {
        return MODBUS_ERR_RANGE;
    }

    /* ---- ② CRC 校验（必须最先，CRC 不过后面字段都不可信）---- */
    if (!modbus_check_crc(frame, frame_len)) 
    {
        return MODBUS_ERR_CRC;
    }

    /* ---- ③ 地址匹配 ---- */
    if (frame[0] != expect_addr) 
    {
        return MODBUS_ERR_ADDR;
    }
    out->slave_addr = frame[0];

    /* ---- ④ 判断是否为异常响应 ---- */
    if ((frame[1] & MODBUS_EXCEPTION_FLAG) != 0U) 
    {
        /* 异常响应：功能码最高位为 1，第 3 个字节是异常码 */
        out->is_exception   = 1U;
        out->exception_code = frame[2];
        out->valid          = 0U;   /* 异常帧没有可用数据 */
        return MODBUS_ERR_EXCEPTION;
    }

    /* ---- ⑤ 功能码检查 ---- */
    if (frame[1] != MODBUS_FC_READ_HOLDING_REGS &&
        frame[1] != MODBUS_FC_READ_INPUT_REGS) 
    {
        return MODBUS_ERR_FUNC;
    }

    /* ---- ⑥ 字节数校验 ---- */
    uint8_t byte_count = frame[2];          /* 从站声明后面有几个数据字节 */

    /* 字节数必须是偶数（每个寄存器 2 字节）*/
    if ((byte_count % 2U) != 0U) 
    {
        return MODBUS_ERR_BYTE_COUNT;
    }
    /* 帧实际长度必须等于 地址1+功能码1+字节数1+数据N+CRC2 = 5 + N */
    if (frame_len != (size_t)(byte_count + 5U)) 
    {
        return MODBUS_ERR_BYTE_COUNT;
    }
    /* 解出的寄存器个数 */
    uint8_t regs_got = (uint8_t)(byte_count / 2U);
    if (regs_got > 8U) 
    {
        /* 本结构的 data[] 只能装 8 个，多了就截断（够本项目用） */
        regs_got = 8U;
    }

    /* 如果调用方给了期望数量，就核对一下 */
    if (reg_count != 0U && reg_count != (uint16_t)(byte_count / 2U)) 
    {
        return MODBUS_ERR_BYTE_COUNT;
    }

    /* ---- ⑦ 逐寄存器取值（大端）---- */
    out->data_count = regs_got;
    for (uint8_t i = 0; i < regs_got; i++) 
    {
        /* 数据从 frame[3] 开始，每个寄存器 2 字节 */
        out->data[i] = get_u16_be(&frame[3U + (size_t)i * 2U]);
    }

    /* ---- ⑧ 按 WS231 的寄存器顺序填充便捷字段 ----
     * 顺序（来自数据手册）：
     *   data[0] 故障标记
     *   data[1] 温度  ← ★ 有符号！
     *   data[2] 湿度
     *   data[3] 水浸（预留）
     *   data[4] 门磁（预留）
     *   data[5] 烟雾
     */
    if (out->data_count >= 6U) 
    {
        out->fault_flag = out->data[0];

        /* ★★ 关键：温度必须按【有符号】解析。
         *    WS231 手册写明：温度是 int16，单位 0.1°C。
         *    负温度时最高位为 1，例如 -5.0°C 存的是 0xFFCE = 65534。
         *    这里先把 uint16_t 转成 int16_t，才能得到 -50。 */
        out->temperature_x10 = (int16_t)out->data[1];

        out->humidity = out->data[2];
        out->smoke    = out->data[5];

        out->valid    = 1U;     /* 数据可用 */
    } 
    else 
    {
        /* 寄存器数不够 6 个，无法映射便捷字段。
         * 但原始 data[] 已经填好了，调用方仍可自行使用。 */
        out->valid = 0U;
    }

    return MODBUS_OK;
}
