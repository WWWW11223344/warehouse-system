/*==============================================================================
 * bsp_rs485.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : RS485 方向控制与收发实现（★ 等 TC 才能放 DE）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/bsp/ · 板级支持（严禁出现业务词）
 * 作用：RS485 方向控制与收发实现（★ 等 TC 才能放 DE）
 *==============================================================================*/

#include "bsp_rs485.h"
#include "bsp_uart.h"
#include "bsp_gpio.h"


/* 拉高 DE 之后等收发器把驱动器打开：约 10us。
 * ★ 自己数循环，不用 mcu_tick 的 Delay_us —— Delay_us 会改写 SysTick->LOAD，
 *   上层把 SysTick 当 ms 时基（或跑 FreeRTOS）时会被踩坏。 */
#define BSP_RS485_DIR_SETUP_LOOPS   600U


static bsp_rs485_t s_rs485;


/*----------------------------------------------------------------------------
 * 函数名 : dir_setup_delay
 * 功能   : 方向切换后的建立延时
 * 参数   : 无
 * 返回   : 无
 * 说明   : 从改 DE 到收发器真正翻转之间的空转等待
 *----------------------------------------------------------------------------*/
static void dir_setup_delay(void)
{
    volatile uint32_t i;

    for (i = 0U; i < BSP_RS485_DIR_SETUP_LOOPS; i++)
    {
        __NOP();
    }
}


/* DE 引脚只是 GPIO；bsp_gpio_init() 必须先跑过 */
static void de_set(uint8_t enable)
{
    bsp_gpio_rs485_de_set(enable);
    s_rs485.de_asserted = (enable != 0U) ? 1U : 0U;
}


/*==============================================================================
 * 方向
 *==============================================================================*/
int bsp_rs485_set_direction(uint8_t tx)
{
    if (s_rs485.initialized == 0U)
    {
        return BSP_RS485_ERR_STATE;
    }
    de_set(tx);
    return BSP_RS485_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_rs485_get_direction
 * 功能   : 取当前收发方向
 * 参数   : 无
 * 返回   : 1 发送；0 接收
 *----------------------------------------------------------------------------*/
uint8_t bsp_rs485_get_direction(void)
{
    return s_rs485.de_asserted;
}


/*==============================================================================
 * 初始化
 *==============================================================================*/
int bsp_rs485_init(uint32_t baudrate)
{
    int rc;

    if (baudrate == 0U)
    {
        baudrate = BSP_RS485_BAUD_DEFAULT;
    }

    /* ★ DE 只是个普通 GPIO：bsp_gpio_init() 没跑过的话它根本不是输出，
     *   方向控制会静默失效 —— 表现是"能收不能发"，或者干脆一直占着总线。 */
    if (bsp_gpio_is_ready() == 0U)
    {
        return BSP_RS485_ERR_STATE;
    }

    /* ★ 先把 DE 放到接收态：上电时绝不能让 485 驱动器占着总线，
     *   否则总线上别的主站一开机就发现"总线被拉住了"。 */
    bsp_gpio_rs485_de_set(0U);
    dir_setup_delay();

    /* USART3 接的就是板载 SP3485。?? DE 引脚待实测，见 bsp_gpio.h */
    rc = bsp_uart_port_init(BSP_UART_BUS, baudrate);
    if (rc != BSP_UART_OK)
    {
        return BSP_RS485_ERR_STATE;
    }

    s_rs485.initialized        = 1U;
    s_rs485.valid              = 1U;
    s_rs485.error_count        = 0U;
    s_rs485.consecutive_errors = 0U;
    s_rs485.tx_frames          = 0U;
    s_rs485.tx_bytes           = 0U;
    s_rs485.tx_timeout_count   = 0U;
    s_rs485.de_mismatch_count  = 0U;
    s_rs485.de_asserted        = 0U;
    s_rs485.baudrate           = baudrate;

    return BSP_RS485_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_rs485_get
 * 功能   : 取 RS485 控制块指针
 * 参数   : 无
 * 返回   : 控制块指针
 *----------------------------------------------------------------------------*/
bsp_rs485_t *bsp_rs485_get(void)
{
    return &s_rs485;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_rs485_is_ready
 * 功能   : 判断 RS485 是否已初始化
 * 参数   : 无
 * 返回   : 1 已就绪；0 未就绪
 *----------------------------------------------------------------------------*/
int bsp_rs485_is_ready(void)
{
    return (s_rs485.initialized != 0U) ? 1 : 0;
}


/*==============================================================================
 * 发送
 *==============================================================================*/
int bsp_rs485_send(const uint8_t *data, uint32_t len, uint32_t timeout_ms)
{
    int rc;

    if ((data == NULL) || (len == 0U))
    {
        return BSP_RS485_ERR_PARAM;
    }
    if (s_rs485.initialized == 0U)
    {
        return BSP_RS485_ERR_STATE;
    }
    if (timeout_ms == 0U)
    {
        timeout_ms = BSP_RS485_TX_TIMEOUT_MS;
    }

    /* 1) ★ 切到发送【之前】先关接收中断。
     *
     *   两个理由：
     *     ① 有些 485 模块接收器一直开着，会把刚发出去的内容收回来（回显），
     *        这些字节不该进接收缓冲；
     *     ② 更要紧：第 7 步原来有 bsp_uart_flush_rx()，它清掉的不只是回显，
     *        还有主站【已经开始发来的下一帧开头】。
     *        实测现象：整条固件流里随机丢 1 个字节，分帧器切出 136 字节的
     *        半截帧（正确是 137），从站只能回异常码 0x03，OTA 传到一半就断。
     *
     *   暂停期间字节直接不进环形缓冲，比"事后 flush"安全得多。 */
    bsp_uart_rx_pause(BSP_UART_BUS);
    /* 2) 切到发送：DE=1（/RE 通常和 DE 并在一起，接收器同时关掉） */
    de_set(BSP_RS485_DE_ACTIVE_HIGH);

    /* 3) 等收发器真的把驱动器打开，否则首字节会被吞掉 */
    dir_setup_delay();

    /* 4) 发数据（内部轮询 TXE） */
    rc = bsp_uart_write(BSP_UART_BUS, data, len, timeout_ms);
    if (rc != BSP_UART_OK)
    {
        s_rs485.tx_timeout_count++;
        s_rs485.error_count++;
        s_rs485.consecutive_errors++;
        s_rs485.valid = 0U;
        de_set(0U);                     /* ★ 失败也要放回接收，别占着总线 */
        bsp_uart_rx_resume(BSP_UART_BUS);  /* ★ 写失败也必须恢复接收，否则永久收不到 */
        return BSP_RS485_ERR_TIMEOUT;
    }

    /* 5) ★★ 等 TC（不是 TXE）
     *    TXE=1 时最后一个字节还在移位寄存器里；此时拉低 DE，
     *    收发器提前关断，尾部的位被削掉。现象：数据大部分对，CRC 永远错。 */
    rc = bsp_uart_wait_tx_complete(BSP_UART_BUS, timeout_ms);

    /* 6) 不管成不成功，都回到接收态 */
    de_set(0U);
    bsp_uart_rx_resume(BSP_UART_BUS);   /* ★ 恢复接收中断，否则再也收不到 */

    if (rc != BSP_UART_OK)
    {
        s_rs485.tx_timeout_count++;
        s_rs485.error_count++;
        s_rs485.consecutive_errors++;
        s_rs485.valid = 0U;
        return BSP_RS485_ERR_TIMEOUT;
    }

    /* 7) ★ 原来这里有一句 bsp_uart_flush_rx()，已删除。
     *   它清掉的不只是自己的回显，还有主站已经开始发来的下一帧开头
     *   —— 实测随机丢 1 字节，137 字节的数据帧被切成 136 字节，
     *      从站回异常码 0x03，OTA 传到一半就断。
     *   回显问题已由第 1 步的 bsp_uart_rx_pause() 从源头解决。 */

    s_rs485.tx_frames++;
    s_rs485.tx_bytes += len;
    s_rs485.consecutive_errors = 0U;
    s_rs485.valid = 1U;
    return BSP_RS485_OK;
}


/*==============================================================================
 * 接收
 *==============================================================================*/
uint32_t bsp_rs485_recv(uint8_t *buf, uint32_t max_len)
{
    if (buf == NULL)
    {
        return 0U;
    }
    return bsp_uart_read(BSP_UART_BUS, buf, max_len);
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_rs485_available
 * 功能   : 取接收缓冲可用字节数
 * 参数   : 无
 * 返回   : 字节数
 * 说明   : 实际读取的是 USART2 的接收缓冲
 *----------------------------------------------------------------------------*/
uint32_t bsp_rs485_available(void)
{
    return bsp_uart_available(BSP_UART_BUS);
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_rs485_flush_rx
 * 功能   : 清空 RS485 接收缓冲
 * 参数   : 无
 * 返回   : 无
 *----------------------------------------------------------------------------*/
void bsp_rs485_flush_rx(void)
{
    bsp_uart_flush_rx(BSP_UART_BUS);
}


/*==============================================================================
 * 周期检查
 *==============================================================================*/
int bsp_rs485_poll(bsp_rs485_t *dev, uint32_t now_ms)
{
    uint8_t expect_level;

    (void)now_ms;

    if (dev == NULL)
    {
        return BSP_RS485_ERR_PARAM;
    }
    if (dev->initialized == 0U)
    {
        return BSP_RS485_ERR_STATE;
    }

    /* DE 回读：影子说发送态，引脚本该是 DE 的有效电平。
     * ?? DE 引脚待实测；这里老报不符就先怀疑 BSP_RS485_DE_PIN 接错了。 */
    expect_level = (uint8_t)((dev->de_asserted != 0U) ? BSP_RS485_DE_ACTIVE_HIGH
                                                      : (1U - BSP_RS485_DE_ACTIVE_HIGH));
    if (bsp_gpio_rs485_de_level() != expect_level)
    {
        dev->de_mismatch_count++;
        dev->error_count++;
        dev->consecutive_errors++;
        dev->valid = 0U;
        return 1;
    }

    /* 本版本的 send() 是阻塞的，返回前一定把 DE 放下了。
     * poll 还能看到"发送态"，说明上次发送没走完 —— 总线正被我们占死，
     * 立刻放回接收，否则整条 485 上谁都发不出话。 */
    if (dev->de_asserted != 0U)
    {
        de_set(0U);
        dev->error_count++;
        dev->consecutive_errors++;
        dev->valid = 0U;
        return 1;
    }

    dev->valid = 1U;
    dev->consecutive_errors = 0U;
    return 0;
}
