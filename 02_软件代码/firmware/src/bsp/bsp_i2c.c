/*==============================================================================
 * bsp_i2c.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 软件模拟 I2C 主机实现（开漏 + 每步超时 + 总线恢复 + 地址扫描）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/bsp/ · 板级支持（严禁出现业务词）
 * 作用：软件模拟 I2C 主机实现（开漏 + 每步超时 + 总线恢复 + 地址扫描）
 *==============================================================================*/

#include "bsp_i2c.h"
#include "bsp_gpio.h"
#include "stm32f4xx_rcc.h"
#include "stm32f4xx_gpio.h"

/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名，不许直接写裸数字）
 *============================================================================*/
#define I2C_BIT_MSB              0x80U       /* 一个字节的最高位，逐位发送时先判它 */
#define I2C_BIT_LSB              0x01U       /* 一个字节的最低位，逐位接收时填它 */
#define I2C_ADDR_READ            0x01U       /* 从机地址末位为 1 表示读操作 */


/* 半周期延时循环次数：约 2us @168MHz → SCL 约 250kHz（器件都支持 400kHz，留了余量）。
 * ★ 不用 mcu_tick 的 Delay_us：它会改写 SysTick->LOAD，把上层的 ms 时基踩坏。
 *   通信不稳时先用示波器量 SCL 频率，再调这个数。 */
#define BSP_I2C_DELAY_LOOPS         30U

/* 等从机释放 SCL（时钟拉伸）的轮询上限：约 1ms，超了就报错，绝不死等 */
#define BSP_I2C_SCL_WAIT_LOOPS      20000U

/* 总线恢复最多打几个时钟（I2C 规范：9 个足够把从机没发完的字节冲出去） */
#define BSP_I2C_RECOVER_CLOCKS      9U


static bsp_i2c_t s_i2c;


/*==============================================================================
 * 引脚操作
 *
 * ★ 开漏只能"拉低"或"释放"：
 *   SetBits = 释放（靠上拉变高），ResetBits = 拉低。
 *   读电平必须读 IDR（引脚真实电平），ODR 只知道我们想让它怎样。
 *==============================================================================*/
/*----------------------------------------------------------------------------
 * 函数名 : scl_high
 * 功能   : 把 SCL 释放为高（开漏 + 上拉）
 * 参数   : 无
 * 返回   : 无
 * 说明   : 开漏输出只能拉低或释放，置高要靠外部上拉电阻
 *----------------------------------------------------------------------------*/
static void scl_high(void)
{
    GPIO_SetBits(BSP_I2C_SCL_PORT, BSP_I2C_SCL_PIN);
}
/*----------------------------------------------------------------------------
 * 函数名 : scl_low
 * 功能   : 把 SCL 拉低
 * 参数   : 无
 * 返回   : 无
 * 说明   : 时钟线的下降沿之后才是数据有效窗口
 *----------------------------------------------------------------------------*/
static void scl_low(void)
{
    GPIO_ResetBits(BSP_I2C_SCL_PORT, BSP_I2C_SCL_PIN);
}
/*----------------------------------------------------------------------------
 * 函数名 : sda_high
 * 功能   : 把 SDA 释放为高（开漏 + 上拉）
 * 参数   : 无
 * 返回   : 无
 * 说明   : 释放前必须先确认从机已经松手，否则会和从机抢总线
 *----------------------------------------------------------------------------*/
static void sda_high(void)
{
    GPIO_SetBits(BSP_I2C_SDA_PORT, BSP_I2C_SDA_PIN);
}
/*----------------------------------------------------------------------------
 * 函数名 : sda_low
 * 功能   : 把 SDA 拉低
 * 参数   : 无
 * 返回   : 无
 * 说明   : 起始/停止条件与写 0 都靠这一句
 *----------------------------------------------------------------------------*/
static void sda_low(void)
{
    GPIO_ResetBits(BSP_I2C_SDA_PORT, BSP_I2C_SDA_PIN);
}

/*----------------------------------------------------------------------------
 * 函数名 : scl_read
 * 功能   : 读 SCL 引脚电平
 * 参数   : 无
 * 返回   : 0 低；1 高
 *----------------------------------------------------------------------------*/
static uint8_t scl_read(void)
{
    return (uint8_t)GPIO_ReadInputDataBit(BSP_I2C_SCL_PORT, BSP_I2C_SCL_PIN);
}

/*----------------------------------------------------------------------------
 * 函数名 : sda_read
 * 功能   : 读 SDA 引脚电平
 * 参数   : 无
 * 返回   : 0 低；1 高
 *----------------------------------------------------------------------------*/
static uint8_t sda_read(void)
{
    return (uint8_t)GPIO_ReadInputDataBit(BSP_I2C_SDA_PORT, BSP_I2C_SDA_PIN);
}


/*----------------------------------------------------------------------------
 * 函数名 : i2c_delay
 * 功能   : 软件 I2C 的半周期延时
 * 参数   : 无
 * 返回   : 无
 * 说明   : 用 volatile 计数加 NOP，防止被编译器优化掉
 *----------------------------------------------------------------------------*/
static void i2c_delay(void)
{
    volatile uint32_t i;
        //防止编译优化把空循环优化掉

    for (i = 0U; i < BSP_I2C_DELAY_LOOPS; i++)
    {
        __NOP();
            //让循环体有一条指令，空指令
    }
}


/* 等 SCL 真的变高。从机可能在做时钟拉伸，所以必须等、且必须带超时 */
static int i2c_wait_scl_high(void)
{
    uint32_t loops = 0U;

    while (scl_read() == 0U)
    {
        if (++loops > BSP_I2C_SCL_WAIT_LOOPS)
        {
            return BSP_I2C_ERR_TIMEOUT;
        }
    }
    return BSP_I2C_OK;
}


/*==============================================================================
 * 时序基本单元
 *==============================================================================*/
static int i2c_start(void)
{
    sda_high();
    scl_high();
    i2c_delay();

    /* 空闲时两根线都该是高；有从机把它们拉死时不能硬发 START */
    if ((sda_read() == 0U) || (scl_read() == 0U))
    {
        return BSP_I2C_ERR_BUS;
    }

    sda_low();          /* SCL 为高时 SDA 由高变低 = START */
    i2c_delay();
    scl_low();
    i2c_delay();
    return BSP_I2C_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : i2c_stop
 * 功能   : 产生 STOP 时序
 * 参数   : 无
 * 返回   : 无
 * 说明   : SCL 高电平期间 SDA 由低变高即为 STOP
 *----------------------------------------------------------------------------*/
static void i2c_stop(void)
{
    sda_low();
    i2c_delay();
    scl_high();         /* SCL 为高时 SDA 由低变高 = STOP */
    (void)i2c_wait_scl_high();
    i2c_delay();
    sda_high();
    i2c_delay();
}


/* 写 1 字节 + 收 ACK。返回 0 = 从机应答了 */
static int i2c_write_byte(uint8_t byte)
{
    uint8_t i;
    uint8_t ack;

    for (i = 0U; i < 8U; i++)
    {
        if ((byte & I2C_BIT_MSB) != 0U)
        {
            sda_high();
        }
        else
        {
            sda_low();
        }
        byte = (uint8_t)(byte << 1);

        i2c_delay();
        scl_high();
        if (i2c_wait_scl_high() != BSP_I2C_OK)
        {
            return BSP_I2C_ERR_TIMEOUT;
        }
        i2c_delay();
        scl_low();
        i2c_delay();
    }

    /* 第 9 个时钟：主机释放 SDA，从机拉低表示 ACK */
    sda_high();
    i2c_delay();
    scl_high();
    if (i2c_wait_scl_high() != BSP_I2C_OK)
    {
        return BSP_I2C_ERR_TIMEOUT;
    }
    i2c_delay();
    ack = sda_read();
    scl_low();
    i2c_delay();

    return (ack == 0U) ? BSP_I2C_OK : BSP_I2C_ERR_NACK;
}


/* 读 1 字节。第 9 个时钟由主机给：ack=1 回 ACK（后面还要读），0 回 NACK（最后一个） */
static int i2c_read_byte(uint8_t *out, uint8_t ack)
{
    uint8_t byte = 0U;
    uint8_t i;

    sda_high();         /* 释放 SDA，交给从机驱动 */

    for (i = 0U; i < 8U; i++)
    {
        byte = (uint8_t)(byte << 1);

        scl_high();
        if (i2c_wait_scl_high() != BSP_I2C_OK)
        {
            return BSP_I2C_ERR_TIMEOUT;
        }
        i2c_delay();

        if (sda_read() != 0U)
        {
            byte |= I2C_BIT_LSB;
        }

        scl_low();
        i2c_delay();
    }

    if (ack != 0U)
    {
        sda_low();      /* ACK */
    }
    else
    {
        sda_high();     /* NACK */
    }
    i2c_delay();
    scl_high();
    if (i2c_wait_scl_high() != BSP_I2C_OK)
    {
        return BSP_I2C_ERR_TIMEOUT;
    }
    i2c_delay();
    scl_low();
    i2c_delay();
    sda_high();

    *out = byte;
    return BSP_I2C_OK;
}


/*==============================================================================
 * 通用事务
 *
 * wlen>0 先写（通常是寄存器地址），rlen>0 再读（用重复 START 换方向）。
 * wlen=0 且 rlen=0 就是"只探一下地址"。
 * ★ 失败路径也要发 STOP，不然总线会一直挂在那里，后面全失败。
 *==============================================================================*/
static int i2c_transfer_once(uint8_t dev_addr, const uint8_t *w, uint32_t wlen,
                             uint8_t *r, uint32_t rlen)
{
    uint32_t i;
    int rc;

    rc = i2c_start();
    if (rc != BSP_I2C_OK)
    {
        return rc;
    }

    rc = i2c_write_byte((uint8_t)((dev_addr << 1) | 0x00U));
    if (rc != BSP_I2C_OK)
    {
        i2c_stop();
        return rc;
    }

    for (i = 0U; i < wlen; i++)
    {
        rc = i2c_write_byte(w[i]);
        if (rc != BSP_I2C_OK)
        {
            i2c_stop();
            return rc;
        }
    }

    if (rlen > 0U)
    {
        rc = i2c_start();                       /* 重复 START */
        if (rc != BSP_I2C_OK)
        {
            i2c_stop();
            return rc;
        }

        rc = i2c_write_byte((uint8_t)((dev_addr << 1) | I2C_ADDR_READ));
        if (rc != BSP_I2C_OK)
        {
            i2c_stop();
            return rc;
        }

        for (i = 0U; i < rlen; i++)
        {
            rc = i2c_read_byte(&r[i], (uint8_t)((i + 1U < rlen) ? 1U : 0U));
            if (rc != BSP_I2C_OK)
            {
                i2c_stop();
                return rc;
            }
        }
    }

    i2c_stop();
    return BSP_I2C_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : i2c_stat
 * 功能   : 登记一次传输的结果
 * 参数   : rc 本次结果码
 * 返回   : 无
 * 说明   : 维护成功计数、连续错误计数与 valid 标志，供上层判健康
 *----------------------------------------------------------------------------*/
static void i2c_stat(int rc)
{
    s_i2c.last_error = (int32_t)rc;

    if (rc == BSP_I2C_OK)
    {
        s_i2c.ok_count++;
        s_i2c.consecutive_errors = 0U;
        s_i2c.valid = 1U;
        return;
    }

    s_i2c.error_count++;
    s_i2c.consecutive_errors++;
    s_i2c.valid = 0U;

    if (rc == BSP_I2C_ERR_NACK)
    {
        s_i2c.nack_count++;
    } else if (rc == BSP_I2C_ERR_TIMEOUT)
    {
        s_i2c.timeout_count++;
    } else if (rc == BSP_I2C_ERR_BUS)
    {
        s_i2c.bus_error_count++;
    }
}


/* 只有"总线被拉死"才值得恢复重试；NACK 是器件的事，重试还是 NACK */
static int i2c_transfer(uint8_t dev_addr, const uint8_t *w, uint32_t wlen,
                        uint8_t *r, uint32_t rlen)
{
    int rc;

    if (s_i2c.initialized == 0U)
    {
        return BSP_I2C_ERR_STATE;
    }
    if ((dev_addr < BSP_I2C_ADDR_MIN) || (dev_addr > BSP_I2C_ADDR_MAX))
    {
        return BSP_I2C_ERR_PARAM;
    }
    /* 写了就要有数据，读了就要有缓冲 */
    if (((wlen > 0U) && (w == NULL)) || ((rlen > 0U) && (r == NULL)))
    {
        return BSP_I2C_ERR_PARAM;
    }

    rc = i2c_transfer_once(dev_addr, w, wlen, r, rlen);
    if (rc == BSP_I2C_ERR_BUS)
    {
        if (bsp_i2c_bus_recover() == BSP_I2C_OK)
        {
            rc = i2c_transfer_once(dev_addr, w, wlen, r, rlen);
        }
    }

    i2c_stat(rc);
    return rc;
}


/*==============================================================================
 * 初始化
 *==============================================================================*/
int bsp_i2c_init(void)
{
    GPIO_InitTypeDef gpio;

    RCC_AHB1PeriphClockCmd(RCC_AHB1Periph_GPIOB, ENABLE);

    /* ★ 先把 ODR 写成"释放"（高），再配成开漏输出：
     *   否则配置完成的瞬间引脚会拉低总线一下。 */
    scl_high();
    sda_high();

    /* ★ 必须开漏（GPIO_OType_OD）！
     *   推挽的话主机输出高、从机输出低，两个管子直接对打，短路发热。
     *   开漏只能拉低，"高"靠上拉电阻（模块上的 4.7k；板内 40k 只是兜底）。 */
    gpio.GPIO_Mode  = GPIO_Mode_OUT;
    gpio.GPIO_OType = GPIO_OType_OD;
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    gpio.GPIO_PuPd  = GPIO_PuPd_UP;
    gpio.GPIO_Pin   = BSP_I2C_SCL_PIN | BSP_I2C_SDA_PIN;
    GPIO_Init(BSP_I2C_SCL_PORT, &gpio);

    i2c_delay();

    s_i2c.initialized        = 1U;
    s_i2c.valid              = 1U;
    s_i2c.error_count        = 0U;
    s_i2c.consecutive_errors = 0U;
    s_i2c.ok_count           = 0U;
    s_i2c.nack_count         = 0U;
    s_i2c.timeout_count      = 0U;
    s_i2c.bus_error_count    = 0U;
    s_i2c.recover_count      = 0U;
    s_i2c.last_error         = 0;
    s_i2c.bus_low_flag       = 0U;
    s_i2c.bus_low_since_ms   = 0U;

    return BSP_I2C_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_i2c_get
 * 功能   : 取 I2C 控制块指针
 * 参数   : 无
 * 返回   : 控制块指针
 *----------------------------------------------------------------------------*/
bsp_i2c_t *bsp_i2c_get(void)
{
    return &s_i2c;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_i2c_is_ready
 * 功能   : 判断 I2C 是否已初始化
 * 参数   : 无
 * 返回   : 1 已就绪；0 未就绪
 *----------------------------------------------------------------------------*/
int bsp_i2c_is_ready(void)
{
    return (s_i2c.initialized != 0U) ? 1 : 0;
}


/*==============================================================================
 * 总线恢复
 *
 * 现象：从机在传输中间被打断（复位、掉电），会把 SDA 一直拉低，
 *       主机再也发不出 START —— 表现为"重启后第一次读永远失败"。
 * 办法：手工打 9 个 SCL 时钟，让从机把没发完的位移出去，再补一个 STOP。
 *==============================================================================*/
int bsp_i2c_bus_recover(void)
{
    uint8_t i;

    if (s_i2c.initialized == 0U)
    {
        return BSP_I2C_ERR_STATE;
    }

    sda_high();
    scl_high();
    i2c_delay();

    for (i = 0U; i < BSP_I2C_RECOVER_CLOCKS; i++)
    {
        if (sda_read() != 0U)
        {
            break;                  /* 从机已经放手，不用再打了 */
        }
        scl_low();
        i2c_delay();
        scl_high();
        if (i2c_wait_scl_high() != BSP_I2C_OK)
        {
            s_i2c.recover_count++;
            return BSP_I2C_ERR_BUS;
        }
        i2c_delay();
    }

    i2c_stop();                     /* 补 STOP，让总线回到空闲态 */
    sda_high();
    scl_high();
    i2c_delay();

    s_i2c.recover_count++;

    if ((sda_read() == 0U) || (scl_read() == 0U))
    {
        return BSP_I2C_ERR_BUS;     /* 还是拉不起来：查上拉、接线、器件 */
    }
    return BSP_I2C_OK;
}


/*==============================================================================
 * 对外事务
 *==============================================================================*/
int bsp_i2c_write(uint8_t dev_addr, const uint8_t *buf, uint32_t len)
{
    if ((buf == NULL) || (len == 0U))
    {
        return BSP_I2C_ERR_PARAM;
    }
    return i2c_transfer(dev_addr, buf, len, NULL, 0U);
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_i2c_write_reg
 * 功能   : 向从机的单个寄存器写一个字节
 * 参数   : dev_addr 从机地址；reg 寄存器；value 待写值
 * 返回   : 0 成功；负数为错误码
 *----------------------------------------------------------------------------*/
int bsp_i2c_write_reg(uint8_t dev_addr, uint8_t reg, uint8_t value)
{
    uint8_t buf[2];

    buf[0] = reg;
    buf[1] = value;
    return i2c_transfer(dev_addr, buf, 2U, NULL, 0U);
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_i2c_read_regs
 * 功能   : 从指定寄存器起连续读多个字节
 * 参数   : dev_addr 从机地址；reg 起始寄存器；buf 输出缓冲；len 读取长度
 * 返回   : 0 成功；负数为错误码
 *----------------------------------------------------------------------------*/
int bsp_i2c_read_regs(uint8_t dev_addr, uint8_t reg, uint8_t *buf, uint32_t len)
{
    if ((buf == NULL) || (len == 0U))
    {
        return BSP_I2C_ERR_PARAM;
    }
    return i2c_transfer(dev_addr, &reg, 1U, buf, len);
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_i2c_read_direct
 * 功能   : 不发寄存器地址，直接读
 * 参数   : dev_addr 从机地址；buf 输出缓冲；len 读取长度
 * 返回   : 0 成功；负数为错误码
 * 说明   : 适用于按流方式返回数据的器件
 *----------------------------------------------------------------------------*/
int bsp_i2c_read_direct(uint8_t dev_addr, uint8_t *buf, uint32_t len)
{
    if ((buf == NULL) || (len == 0U))
    {
        return BSP_I2C_ERR_PARAM;
    }
    /* 不发寄存器地址，直接"地址+读"然后连续读 */
    return i2c_transfer(dev_addr, NULL, 0U, buf, len);
}


int bsp_i2c_probe(uint8_t dev_addr)
{
    return i2c_transfer(dev_addr, NULL, 0U, NULL, 0U);
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_i2c_scan
 * 功能   : 扫描总线上的从机地址
 * 参数   : found 输出地址数组；max_count 数组容量；out_count 输出实际个数
 * 返回   : 0 成功；负数为错误码
 * 说明   : 调试接线时用来确认器件在线
 *----------------------------------------------------------------------------*/
int bsp_i2c_scan(uint8_t *found, uint32_t max_count, uint32_t *out_count)
{
    uint32_t addr;
    uint32_t nbytes = 0U;

    if (s_i2c.initialized == 0U)
    {
        return BSP_I2C_ERR_STATE;
    }

    for (addr = (uint32_t)BSP_I2C_ADDR_MIN;
         addr <= (uint32_t)BSP_I2C_ADDR_MAX;
         addr++)
    {
        /* 扫描用不带恢复重试的版本：一轮 100 多个地址，重试会把耗时拖很长 */
        if (i2c_transfer_once((uint8_t)addr, NULL, 0U, NULL, 0U) == BSP_I2C_OK)
        {
            if ((found != NULL) && (nbytes < max_count))
            {
                found[nbytes] = (uint8_t)addr;
            }
            nbytes++;
        }
    }

    if (out_count != NULL)
    {
        *out_count = nbytes;
    }
    return BSP_I2C_OK;
}


/*==============================================================================
 * 周期检查：总线卡死检测
 *==============================================================================*/
int bsp_i2c_poll(bsp_i2c_t *dev, uint32_t now_ms)
{
    if (dev == NULL)
    {
        return BSP_I2C_ERR_PARAM;
    }
    if (dev->initialized == 0U)
    {
        return BSP_I2C_ERR_STATE;
    }

    /* 空闲时两根线都该被上拉拉高；都低 = 有器件把总线压住了。
     * 这里只报不做恢复：恢复会打时钟，可能干扰正在进行的传输。 */
    if ((scl_read() == 0U) && (sda_read() == 0U))
    {
        if (dev->bus_low_flag == 0U)
        {
            dev->bus_low_flag     = 1U;
            dev->bus_low_since_ms = now_ms;
        }
        else if ((now_ms - dev->bus_low_since_ms) > BSP_I2C_BUS_STUCK_MS)
        {
            dev->valid = 0U;
            dev->error_count++;
            dev->consecutive_errors++;
            return 1;               /* 总线疑似卡死 */
        }
        return 0;
    }

    dev->bus_low_flag       = 0U;
    dev->valid              = 1U;
    dev->consecutive_errors = 0U;
    return 0;
}
