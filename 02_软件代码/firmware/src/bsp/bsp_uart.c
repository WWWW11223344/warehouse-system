/*==============================================================================
 * bsp_uart.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 三串口初始化 + 中断收字节进环形缓冲 + 带超时的发送/TC 等待
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/bsp/ · 板级支持（严禁出现业务词）
 * 作用：三串口初始化 + 中断收字节进环形缓冲 + 带超时的发送/TC 等待
 *==============================================================================*/

#include "bsp_uart.h"
#include "bsp_gpio.h"
#include "stm32f4xx_rcc.h"
#include "stm32f4xx_gpio.h"
#include "stm32f4xx_usart.h"
#include "misc.h"
#include <stdio.h>
#include <stddef.h>


/*------------------------------------------------------------------------------
 * 中断抢占优先级
 *
 * ★ 分组由 App 决定，本项目 App 用的是 NVIC_PriorityGroup_2（2 bit 抢占），
 *   所以合法范围只有 0~3。取 1：比 1ms 节拍的 SysTick 中断高一级，
 *   256000 波特率下（一个字节 39us）不会因为被节拍打断而丢字节；
 *   留出 0 给将来真正要硬实时的中断。
 * ?? 改成 FreeRTOS + Group_4 后，如果要在 ISR 里调内核的 FromISR 接口，
 *    这个值必须 ≥ configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY（本项目是 5）。
 *    本模块的 ISR 不调任何内核接口，所以现在取小的值是安全的。
 *------------------------------------------------------------------------------*/
#define BSP_UART_IRQ_PRIORITY       1U

/* 超时上限（ms）。再长就该去查接线，而不是等 */
#define BSP_UART_WAIT_MAX_MS        10000U

/* 等标志的轮询次数上限：DWT 万一没跑起来时的兜底，防止死等 */
#define BSP_UART_MAX_POLL_LOOPS     20000000U


static bsp_uart_t s_ports[BSP_UART_PORT_COUNT];


/*==============================================================================
 * 端口 -> 硬件资源
 *==============================================================================*/
static USART_TypeDef *instance_of(bsp_uart_port_t port)
{
    switch (port)
    {
        case BSP_UART_DEBUG:  return USART1;
        case BSP_UART_SENSOR: return USART3;      /* ★ 雷达搬到 USART3 */
        case BSP_UART_BUS:    return USART2;      /* ★ RS485 用 USART2（参考例程确认）*/
        default:              return NULL;
    }
}


static uint8_t irqn_of(bsp_uart_port_t port)
{
    switch (port)
    {
        case BSP_UART_DEBUG:  return (uint8_t)USART1_IRQn;
        case BSP_UART_SENSOR: return (uint8_t)USART3_IRQn;   /* ★ */
        case BSP_UART_BUS:    return (uint8_t)USART2_IRQn;   /* ★ */
        default:              return 0xFFU;
    }
}


static uint32_t default_baud_of(bsp_uart_port_t port)
{
    switch (port)
    {
        case BSP_UART_DEBUG:  return BSP_UART_BAUD_DEBUG;
        case BSP_UART_SENSOR: return BSP_UART_BAUD_SENSOR;
        case BSP_UART_BUS:    return BSP_UART_BAUD_BUS;
        default:              return BSP_UART_BAUD_DEBUG;
    }
}


static void clock_enable(bsp_uart_port_t port)
{
    /* ★ USART2/3 挂在 APB1，USART1 挂在 APB2 —— 开错总线就是"完全不工作" */
    switch (port)
    {
    case BSP_UART_DEBUG:
        RCC_APB2PeriphClockCmd(RCC_APB2Periph_USART1, ENABLE);
        break;
    case BSP_UART_SENSOR:
        RCC_APB1PeriphClockCmd(RCC_APB1Periph_USART3, ENABLE);   /* ★ 雷达 = USART3 */
        break;
    case BSP_UART_BUS:
        RCC_APB1PeriphClockCmd(RCC_APB1Periph_USART2, ENABLE);   /* ★ RS485 = USART2 */
        break;
    default:
        break;
    }
}


static void gpio_config(bsp_uart_port_t port)
{
    GPIO_InitTypeDef gpio;

    gpio.GPIO_Mode  = GPIO_Mode_AF;
    gpio.GPIO_OType = GPIO_OType_PP;
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    gpio.GPIO_PuPd  = GPIO_PuPd_UP;      /* RX 上拉：线没接时不会收悬空噪声 */

    switch (port)
    {
    case BSP_UART_DEBUG:
        RCC_AHB1PeriphClockCmd(RCC_AHB1Periph_GPIOA, ENABLE);
        gpio.GPIO_Pin = BSP_UART1_TX_PIN | BSP_UART1_RX_PIN;
        GPIO_Init(BSP_UART1_PORT, &gpio);
        GPIO_PinAFConfig(BSP_UART1_PORT, GPIO_PinSource9,  GPIO_AF_USART1);
        GPIO_PinAFConfig(BSP_UART1_PORT, GPIO_PinSource10, GPIO_AF_USART1);
        break;

    case BSP_UART_SENSOR:
        /* ★ 雷达（LD2410C）现在用 USART3: PB10(TX)/PB11(RX) */
        RCC_AHB1PeriphClockCmd(RCC_AHB1Periph_GPIOB, ENABLE);
        gpio.GPIO_Pin = BSP_UART3_TX_PIN | BSP_UART3_RX_PIN;
        GPIO_Init(BSP_UART3_PORT, &gpio);
        GPIO_PinAFConfig(BSP_UART3_PORT, GPIO_PinSource10, GPIO_AF_USART3);
        GPIO_PinAFConfig(BSP_UART3_PORT, GPIO_PinSource11, GPIO_AF_USART3);
        break;

    case BSP_UART_BUS:
        /* ★ RS485 现在用 USART2: PA2(TX)/PA3(RX)（参考例程 16_RS485 确认）*/
        RCC_AHB1PeriphClockCmd(RCC_AHB1Periph_GPIOA, ENABLE);
        gpio.GPIO_Pin = BSP_UART2_TX_PIN | BSP_UART2_RX_PIN;
        GPIO_Init(BSP_UART2_PORT, &gpio);
        GPIO_PinAFConfig(BSP_UART2_PORT, GPIO_PinSource2, GPIO_AF_USART2);
        GPIO_PinAFConfig(BSP_UART2_PORT, GPIO_PinSource3, GPIO_AF_USART2);
        break;

    default:
        break;
    }
}


/*==============================================================================
 * 超时用的周期计数
 *
 * ★ 不用 mcu_tick 的 Delay_us 做计时：它会改写 SysTick->LOAD，
 *   上层把 SysTick 当 ms 时基（或 FreeRTOS）时会被踩坏。
 *   DWT 是内核独立的周期计数器，不碰任何人的配置。
 * ★ bsp_clock_verify() 结束时会把 CYCCNTENA 关掉，所以每次等之前重新开一遍。
 *==============================================================================*/
static void dwt_restart(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0U;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}


static uint32_t dwt_budget(uint32_t timeout_ms)
{
    uint32_t ms = timeout_ms;

    if (ms == 0U)
    {
        ms = 1U;
    }
    if (ms > BSP_UART_WAIT_MAX_MS)
    {
        ms = BSP_UART_WAIT_MAX_MS;       /* 168MHz 下 CYCCNT 约 25s 回绕 */
    }
    return (SystemCoreClock / 1000U) * ms;
}


/* 等 SR 里某个标志置位。超时返回 BSP_UART_ERR_TIMEOUT */
static int uart_wait_flag(USART_TypeDef *inst, uint16_t flag, uint32_t timeout_ms)
{
    uint32_t budget = dwt_budget(timeout_ms);
    uint32_t loops  = 0U;

    dwt_restart();

    while ((inst->SR & flag) == 0U)
    {
        if (DWT->CYCCNT > budget)
        {
            return BSP_UART_ERR_TIMEOUT;
        }
        if (++loops > BSP_UART_MAX_POLL_LOOPS)
        {
            return BSP_UART_ERR_TIMEOUT;
        }
    }
    return BSP_UART_OK;
}


/*==============================================================================
 * 初始化
 *==============================================================================*/
int bsp_uart_port_init(bsp_uart_port_t port, uint32_t baudrate)
{
    USART_InitTypeDef usart;
    NVIC_InitTypeDef  nvic;
    bsp_uart_t       *u;
    USART_TypeDef    *inst;

    if ((uint32_t)port >= (uint32_t)BSP_UART_PORT_COUNT)
    {
        return BSP_UART_ERR_PARAM;
    }

    if (baudrate == 0U)
    {
        baudrate = default_baud_of(port);
    }

    u    = &s_ports[port];
    inst = instance_of(port);

    clock_enable(port);
    gpio_config(port);

    usart.USART_BaudRate            = baudrate;
    usart.USART_WordLength          = USART_WordLength_8b;
    usart.USART_StopBits            = USART_StopBits_1;
    usart.USART_Parity              = USART_Parity_No;
    usart.USART_Mode                = USART_Mode_Rx | USART_Mode_Tx;
    usart.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
    USART_Init(inst, &usart);

    /* 只开接收中断。ORE 在 RXNEIE=1 时同样会触发中断，不用另开 EIE。
     * 发送走轮询 TXE + 等 TC：逻辑简单，出问题一眼能看出来卡在哪。 */
    USART_ITConfig(inst, USART_IT_RXNE, ENABLE);

    /* 清上电残留标志：★ 先 SR 再 DR（顺序反了 ORE 清不掉） */
    (void)inst->SR;
    (void)inst->DR;

    u->instance           = inst;
    u->baudrate           = baudrate;
    u->rx_bytes           = 0U;
    u->tx_bytes           = 0U;
    u->overrun_count      = 0U;
    u->overrun_reported   = 0U;
    u->error_count        = 0U;
    u->consecutive_errors = 0U;
    u->valid              = 1U;

    /* ★ 环形缓冲必须在开 NVIC 之前建好，否则第一个字节进来就是野指针 */
    ring_init(&u->rx_ring, u->rx_buf, BSP_UART_RX_BUF_SIZE);
    u->initialized = 1U;

    /* 优先级分组由 App 决定（FreeRTOS 用 Group4），这里只给抢占优先级 */
    nvic.NVIC_IRQChannel                   = irqn_of(port);
    nvic.NVIC_IRQChannelPreemptionPriority = BSP_UART_IRQ_PRIORITY;
    nvic.NVIC_IRQChannelSubPriority        = 0U;
    nvic.NVIC_IRQChannelCmd                = ENABLE;
    NVIC_Init(&nvic);

    USART_Cmd(inst, ENABLE);
    return BSP_UART_OK;
}


int bsp_uart_init(void)
{
    uint32_t i;
    int rc;

    for (i = 0U; i < (uint32_t)BSP_UART_PORT_COUNT; i++)
    {
        rc = bsp_uart_port_init((bsp_uart_port_t)i, 0U);
        if (rc != BSP_UART_OK)
        {
            return rc;
        }
    }
    return BSP_UART_OK;
}


bsp_uart_t *bsp_uart_get(bsp_uart_port_t port)
{
    if ((uint32_t)port >= (uint32_t)BSP_UART_PORT_COUNT)
    {
        return NULL;
    }
    return &s_ports[port];
}


int bsp_uart_is_ready(bsp_uart_port_t port)
{
    bsp_uart_t *u = bsp_uart_get(port);

    if (u == NULL)
    {
        return 0;
    }
    return (u->initialized != 0U) ? 1 : 0;
}


/*==============================================================================
 * 发送
 *==============================================================================*/
int bsp_uart_write_byte(bsp_uart_port_t port, uint8_t byte, uint32_t timeout_ms)
{
    return bsp_uart_write(port, &byte, 1U, timeout_ms);
}


int bsp_uart_write(bsp_uart_port_t port, const uint8_t *data, uint32_t len,
                   uint32_t timeout_ms)
{
    bsp_uart_t *u = bsp_uart_get(port);
    uint32_t i;

    if ((u == NULL) || (data == NULL) || (len == 0U))
    {
        return BSP_UART_ERR_PARAM;
    }
    if (u->initialized == 0U)
    {
        return BSP_UART_ERR_STATE;
    }

    for (i = 0U; i < len; i++)
    {
        /* TXE=1 表示 DR 空了，可以放下一个字节 */
        if (uart_wait_flag(u->instance, USART_FLAG_TXE, timeout_ms) != BSP_UART_OK)
        {
            u->error_count++;
            u->consecutive_errors++;
            u->valid = 0U;
            return BSP_UART_ERR_TIMEOUT;
        }
        USART_SendData(u->instance, (uint16_t)data[i]);
    }

    u->tx_bytes += len;
    u->consecutive_errors = 0U;
    u->valid = 1U;
    return BSP_UART_OK;
}


int bsp_uart_wait_tx_complete(bsp_uart_port_t port, uint32_t timeout_ms)
{
    bsp_uart_t *u = bsp_uart_get(port);
    int rc;

    if (u == NULL)
    {
        return BSP_UART_ERR_PARAM;
    }
    if (u->initialized == 0U)
    {
        return BSP_UART_ERR_STATE;
    }

    /* ★ 等 TC 不是 TXE：TC=1 表示最后一位停止位已经发完，线路真的空了 */
    rc = uart_wait_flag(u->instance, USART_FLAG_TC, timeout_ms);
    if (rc != BSP_UART_OK)
    {
        u->error_count++;
        u->consecutive_errors++;
        u->valid = 0U;
    }
    return rc;
}


/*==============================================================================
 * 接收
 *==============================================================================*/
uint32_t bsp_uart_read(bsp_uart_port_t port, uint8_t *buf, uint32_t max_len)
{
    bsp_uart_t *u = bsp_uart_get(port);
    uint32_t n = 0U;

    if ((u == NULL) || (buf == NULL))
    {
        return 0U;
    }

    while ((n < max_len) && (ring_get(&u->rx_ring, &buf[n]) == RING_OK))
    {
        n++;
    }
    return n;
}


int bsp_uart_read_byte(bsp_uart_port_t port, uint8_t *byte)
{
    bsp_uart_t *u = bsp_uart_get(port);

    if ((u == NULL) || (byte == NULL))
    {
        return BSP_UART_ERR_PARAM;
    }
    if (ring_get(&u->rx_ring, byte) != RING_OK)
    {
        return BSP_UART_ERR_STATE;       /* 空 */
    }
    return BSP_UART_OK;
}


uint32_t bsp_uart_available(bsp_uart_port_t port)
{
    bsp_uart_t *u = bsp_uart_get(port);

    if (u == NULL)
    {
        return 0U;
    }
    return ring_count(&u->rx_ring);
}


void bsp_uart_flush_rx(bsp_uart_port_t port)
{
    bsp_uart_t *u = bsp_uart_get(port);

    if (u != NULL)
    {
        ring_reset(&u->rx_ring);
    }
}


void bsp_uart_rx_pause(bsp_uart_port_t port)
{
    bsp_uart_t *u = bsp_uart_get(port);

    if (u != NULL)
    {
        /* 只关接收中断：字节不再进环形缓冲。发送期间总线本来就归我，
         * 收到的只可能是自己的回显或别人违规抢发，都不该缓冲。 */
        USART_ITConfig(u->instance, USART_IT_RXNE, DISABLE);
    }
}


void bsp_uart_rx_resume(bsp_uart_port_t port)
{
    bsp_uart_t *u = bsp_uart_get(port);
    volatile uint32_t sr;
    volatile uint32_t dr;

    if (u == NULL)
    {
        return;
    }

    /* ★ 清掉发送期间可能置起的 ORE / RXNE。
     *   ORE 的清零条件是"先读 SR 再读 DR"，顺序反了清不掉。 */
    sr = u->instance->SR;
    dr = u->instance->DR;
    (void)sr;
    (void)dr;

    USART_ITConfig(u->instance, USART_IT_RXNE, ENABLE);
}


uint32_t bsp_uart_get_overrun(bsp_uart_port_t port)
{
    bsp_uart_t *u = bsp_uart_get(port);

    if (u == NULL)
    {
        return 0U;
    }
    return u->overrun_count;
}


ring_buffer_t *bsp_uart_get_rx_ring(bsp_uart_port_t port)
{
    bsp_uart_t *u = bsp_uart_get(port);

    if (u == NULL)
    {
        return NULL;
    }
    return &u->rx_ring;
}


/*==============================================================================
 * 周期检查
 *==============================================================================*/
int bsp_uart_poll(bsp_uart_t *dev, uint32_t now_ms)
{
    (void)now_ms;        /* 溢出是累计量，不需要时间 */

    if (dev == NULL)
    {
        return BSP_UART_ERR_PARAM;
    }
    if (dev->initialized == 0U)
    {
        return BSP_UART_ERR_STATE;
    }

    if (dev->overrun_count != dev->overrun_reported)
    {
        dev->overrun_reported = dev->overrun_count;
        dev->error_count++;
        dev->consecutive_errors++;
        dev->valid = 0U;
        return 1;                        /* 有新的接收溢出 */
    }

    dev->consecutive_errors = 0U;
    dev->valid = 1U;
    return 0;
}


/*==============================================================================
 * 中断：只搬字节，不解析
 *
 * ★ 中断里绝不能做：解析协议、算 CRC、查表、翻 LED、printf。
 *   那些动辄几百微秒，会把下一个字节挤掉（表现为"偶尔丢一帧"）。
 *==============================================================================*/
static void uart_isr(bsp_uart_t *u)
{
    USART_TypeDef *inst = u->instance;
    uint16_t sr;
    uint32_t dr;

    if ((u->initialized == 0U) || (inst == NULL))
    {
        return;
    }

    /* ★ 先读 SR，再读 DR —— 顺序不能反：
     *   ORE 的清零条件是"读 SR 之后读 DR"。反了 ORE 一直是 1，
     *   中断会被反复触发，主循环被饿死（看起来像死机）。
     *   这一次 DR 读同时把 RXNE 也清了。 */
    sr = (uint16_t)inst->SR;
    dr = (uint32_t)inst->DR;

    if ((sr & USART_FLAG_ORE) != 0U)
    {
        /* 溢出丢掉的是"后来到的"字节；DR 里这个字节仍然有效，所以照收并记数 */
        u->overrun_count++;
    }

    if ((sr & USART_FLAG_RXNE) != 0U)
    {
        if (ring_put(&u->rx_ring, (uint8_t)dr) != RING_OK)
        {
            u->overrun_count++;          /* 缓冲满：丢新数据，保住旧帧 */
        }
        else
        {
            u->rx_bytes++;
        }
    }
}


void USART1_IRQHandler(void)
{
    uart_isr(&s_ports[BSP_UART_DEBUG]);
}


void USART2_IRQHandler(void)
{
    uart_isr(&s_ports[BSP_UART_BUS]);      /* ★ USART2 现在是 RS485 总线 */
}


void USART3_IRQHandler(void)
{
    uart_isr(&s_ports[BSP_UART_SENSOR]);   /* ★ USART3 现在是雷达 */
}


/*==============================================================================
 * printf 重定向（Keil/ARMCC 走 fputc）
 *
 * 不需要的话把 BSP_UART_ENABLE_PRINTF 置 0：标准库的格式化代码不小，
 * 而且 printf 本身是阻塞的，别在中断或时序敏感的地方用。
 *==============================================================================*/
#if (BSP_UART_ENABLE_PRINTF != 0)

int fputc(int ch, FILE *f)
{
    (void)f;
    (void)bsp_uart_write_byte(BSP_UART_DEBUG, (uint8_t)ch, BSP_UART_PRINTF_TIMEOUT_MS);
    return ch;
}

#endif /* BSP_UART_ENABLE_PRINTF */
