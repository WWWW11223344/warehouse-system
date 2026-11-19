#include "crc16.h"


uint16_t crc16_modbus(const uint8_t *buf, size_t len)
{
    uint16_t crc = 0xFFFFU;
    for(size_t i = 0 ; i < len ; i++)
    {
        crc = crc ^ buf[i];
        for(uint8_t j = 0 ; j < 8 ; j++)
        {
            if(crc & 0x0001U)
            {
                crc = (crc >> 1) ^ 0xA001U;
            }
            else
            {
                crc = crc >> 1; 
            }
        }
    }
    return crc;    
}


uint16_t crc16_init(void)
{
    return 0xFFFFU;
    //U 代表这个常量是unsigned（无符号）类型
}

//update是状态更新而不是重头计算，是接着计算，这个函数一次处理1字节，用于边发送边处理
uint16_t crc16_update(uint16_t crc, uint8_t byte)
{
    crc ^= (uint16_t)byte;
    for (uint8_t bit = 0; bit < 8; bit++) 
    {
        if (crc & 0x0001U) 
        {
            crc = (uint16_t)((crc >> 1) ^ 0xA001U);
        } 
        else 
        {
            crc = (uint16_t)(crc >> 1);
        }
    }

    return crc;
}

uint16_t crc16_final(uint16_t crc)
{
    /* Modbus 不需要输出异或，直接返回。
     * 如果需要异或，这里应该写：return (uint16_t)(crc ^ 0xFFFFU); */
    return crc;
}

//获取低位数据
uint8_t crc16_get_lo(uint16_t crc)
{
    /* 与 0x00FF 取出低 8 位。
     * 强转成 uint8_t 是为了消除编译器的"隐式截断"警告。 */
    return (uint8_t)(crc & 0x00FFU);
}

//获取高位数据
uint8_t crc16_get_hi(uint16_t crc)
{
    /* 右移 8 位把高字节挪到低 8 位，再与 0x00FF 屏蔽。
     * 其实右移后高 8 位已经是 0 了，& 0x00FF 是为了可读性和一致性。 */
    return (uint8_t)((crc >> 8) & 0x00FFU);
}
