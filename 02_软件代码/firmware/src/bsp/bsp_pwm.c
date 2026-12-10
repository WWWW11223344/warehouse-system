/*==============================================================================
 * bsp_pwm.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : TIM3_CH3（PB0 / AF2）PWM 输出实现
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/bsp/ · 板级支持（严禁出现业务词）
 * 作用：TIM3_CH3（PB0 / AF2）PWM 输出实现
 *==============================================================================*/

#include "bsp_pwm.h"
#include "stm32f4xx_rcc.h"
#include "stm32f4xx_gpio.h"
#include "stm32f4xx_tim.h"

/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名，不许直接写裸数字）
 *============================================================================*/
#define BSP_PWM_PRE_BIT          0x08U       /* PPRE 编码的 bit3：为 1 表示有分频 */
#define BSP_PWM_PRE_MASK         0x07U       /* PPRE 编码低 3 位，用作分频表下标 */
#define BSP_PWM_TIM3_CLK_HZ      84000000UL  /* 读不到 RCC 时的兜底：TIM3 挂 APB1 = 84MHz */
#define BSP_PWM_CNT_HZ           1000000U    /* 计数器时钟先降到 1MHz，便于用 ARR 定频率 */
#define BSP_PWM_PERCENT_MAX      100U        /* 占空比以百分比表示，满量程 100 */


static bsp_pwm_t s_pwm;


/*==============================================================================
 * 定时器时钟换算
 *
 * ★ 规则：APB 分频不为 1 时，该总线上的定时器时钟 = 2 × PCLK。
 *   本项目 APB1 = 42MHz，所以 TIM3 的时钟是 84MHz —— 不是 42MHz。
 *   按 42MHz 算 PSC 会把频率做低一倍，PWM 变成 500Hz。
 *   这里从 RCC 寄存器现算，改分频也不会算错。
 *==============================================================================*/
static uint32_t rcc_div_of(uint32_t code)
{
    /* RCC 的 HPRE/PPRE 是编码值不是分频数：0xxx = 不分频，1xxx 见表 */
    static const uint16_t div_tab[8] = { 2U, 4U, 8U, 16U, 64U, 128U, 256U, 512U };
    //0不分频
    if ((code & BSP_PWM_PRE_BIT) == 0U)
    {
        return 1U;
    }
    return (uint32_t)div_tab[code & BSP_PWM_PRE_MASK];
        //去掉code最高位即bit3转化为数组下标
}


static uint32_t tim3_clock_hz(void)
{
    uint32_t hpre  = (RCC->CFGR & RCC_CFGR_HPRE) >> 4;
        //右移4位对齐bit0，是rcc_div_of(code),AHB分频
    uint32_t ppre1 = (RCC->CFGR & RCC_CFGR_PPRE1) >> 10;
        //PPRE1，APB1分频，3位，PPRE2，APB2分频
    uint32_t hclk  = SystemCoreClock / rcc_div_of(hpre);
    uint32_t pclk1 = hclk / rcc_div_of(ppre1);

    if (rcc_div_of(ppre1) != 1U)
    {
        return pclk1 * 2U;
    }
    return pclk1;
}


/*==============================================================================
 * 初始化
 *==============================================================================*/
int bsp_pwm_init(void)
{
    GPIO_InitTypeDef        gpio;
    TIM_TimeBaseInitTypeDef tb;     //配置定时器的时基
    TIM_OCInitTypeDef       oc;     //输出比较通道
    uint32_t tim_clk;
    uint32_t psc;
    uint32_t arr;

    /* ★ 必须先跑 bsp_gpio_init()：PB0 的"关断电平"是那边先写进 ODR 的，
     *   少了这一步，切到 AF2 的瞬间输出电平是未定义的。 */
    if (bsp_gpio_is_ready() == 0U)
    {
        return BSP_PWM_ERR_STATE;
    }

    RCC_APB1PeriphClockCmd(RCC_APB1Periph_TIM3, ENABLE);    /* TIM3 在 APB1 */
    RCC_AHB1PeriphClockCmd(RCC_AHB1Periph_GPIOB, ENABLE);

    tim_clk = tim3_clock_hz();
    if (tim_clk == 0U)
    {
        tim_clk = BSP_PWM_TIM3_CLK_HZ;
    }

    /* 先分频到 1MHz，再用 ARR 定出 1kHz */
    psc = tim_clk / BSP_PWM_CNT_HZ;
    if (psc == 0U)
    {
        psc = 1U;
    }
    psc -= 1U;

    arr = tim_clk / (psc + 1U) / BSP_PWM_FREQ_HZ;
    if (arr == 0U)
    {
        arr = 1U;
    }
    if (arr > 0xFFFFU)
    {
        arr = 0xFFFFU;
    }
    arr -= 1U;

    /*==========================================================================
     * ★ 先把 CCR 设 0，再让输出生效。
     *   定时器复位后 CCR=0 本来就是关的，但万一这是重新初始化
     *   （CCR 里还留着上次的 999），一使能输出就是满占空比 —— 风扇"轰"一下。
     *========================================================================*/
    TIM_SetCompare3(TIM3, 0U);

    tb.TIM_Prescaler     = (uint16_t)psc;
    tb.TIM_CounterMode   = TIM_CounterMode_Up;
    tb.TIM_Period        = arr;
    tb.TIM_ClockDivision = TIM_CKD_DIV1;
    tb.TIM_RepetitionCounter = 0U;
    TIM_TimeBaseInit(TIM3, &tb);

    oc.TIM_OCMode      = TIM_OCMode_PWM1;
    oc.TIM_OutputState = TIM_OutputState_Enable;
    oc.TIM_OutputNState = TIM_OutputNState_Disable;
    oc.TIM_Pulse       = 0U;                    /* ★ 0 = 关断电平 */
    oc.TIM_OCPolarity  = (BSP_PWM_ACTIVE_HIGH != 0U) ? TIM_OCPolarity_High
                                                     : TIM_OCPolarity_Low;
    oc.TIM_OCNPolarity = TIM_OCNPolarity_High;
    oc.TIM_OCIdleState = TIM_OCIdleState_Reset;
    oc.TIM_OCNIdleState = TIM_OCNIdleState_Reset;
    TIM_OC3Init(TIM3, &oc);

    TIM_OC3PreloadConfig(TIM3, TIM_OCPreload_Enable);
    TIM_ARRPreloadConfig(TIM3, ENABLE);
    TIM_Cmd(TIM3, ENABLE);

    /* PB0 从普通 GPIO 切到 TIM3 的 AF2。
     * ★ 切之前 bsp_gpio_init 已经把 ODR 写成关断电平、CCR 也是 0，
     *   所以这一下不会有毛刺。
     * 下拉：MCU 复位/悬空时让栅极保持关断，别被干扰忽悠开。 */
    gpio.GPIO_Mode  = GPIO_Mode_AF;
    gpio.GPIO_OType = GPIO_OType_PP;
    gpio.GPIO_Speed = GPIO_Speed_100MHz;
    gpio.GPIO_PuPd  = GPIO_PuPd_DOWN;
    gpio.GPIO_Pin   = BSP_PWR_OUT_PIN;
    GPIO_Init(BSP_PWR_OUT_PORT, &gpio);
    GPIO_PinAFConfig(BSP_PWR_OUT_PORT, GPIO_PinSource0, GPIO_AF_TIM3);

    /* 告诉 bsp_gpio：PB0 现在归 AF 管，改 ODR 不再有效 */
    bsp_gpio_pwr_out_claim_af();

    s_pwm.initialized        = 1U;
    s_pwm.valid              = 1U;
    s_pwm.error_count        = 0U;
    s_pwm.consecutive_errors = 0U;
    s_pwm.enabled            = 1U;
    s_pwm.duty               = 0U;
    s_pwm.arr                = (uint16_t)arr;
    s_pwm.ccr                = 0U;
    s_pwm.freq_hz            = tim_clk / ((psc + 1U) * (arr + 1U));

    return BSP_PWM_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_pwm_get
 * 功能   : 取 PWM 控制块指针
 * 参数   : 无
 * 返回   : 控制块指针
 *----------------------------------------------------------------------------*/
bsp_pwm_t *bsp_pwm_get(void)
{
    return &s_pwm;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_pwm_is_ready
 * 功能   : 判断 PWM 是否已初始化
 * 参数   : 无
 * 返回   : 1 已就绪；0 未就绪
 *----------------------------------------------------------------------------*/
int bsp_pwm_is_ready(void)
{
    return (s_pwm.initialized != 0U) ? 1 : 0;
}


/*==============================================================================
 * 占空比
 *==============================================================================*/
int bsp_pwm_set_duty(uint8_t duty_percent)
{
    uint32_t ccr;

    if (s_pwm.initialized == 0U)
    {
        return BSP_PWM_ERR_STATE;
    }
    if (duty_percent > BSP_PWM_DUTY_MAX)
    {
        s_pwm.error_count++;
        s_pwm.consecutive_errors++;
        return BSP_PWM_ERR_RANGE;
    }

    /* duty=100 时 CCR = arr+1 > arr，输出恒为有效电平（真正 100%） */
    ccr = ((uint32_t)s_pwm.arr + 1U) * (uint32_t)duty_percent / BSP_PWM_PERCENT_MAX;

    s_pwm.duty = duty_percent;
    s_pwm.ccr  = (uint16_t)ccr;
    TIM_SetCompare3(TIM3, s_pwm.ccr);

    s_pwm.consecutive_errors = 0U;
    s_pwm.valid = 1U;
    return BSP_PWM_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_pwm_set_raw
 * 功能   : 直接写比较寄存器 CCR
 * 参数   : ccr 比较值（0~ARR）
 * 返回   : 0 成功；负数为错误码
 * 说明   : 超过 ARR 返回 BSP_PWM_ERR_RANGE
 *----------------------------------------------------------------------------*/
int bsp_pwm_set_raw(uint16_t ccr)
{
    if (s_pwm.initialized == 0U)
    {
        return BSP_PWM_ERR_STATE;
    }
    if (ccr > s_pwm.arr)
    {
        return BSP_PWM_ERR_RANGE;
    }

    s_pwm.ccr  = ccr;
    s_pwm.duty = (uint8_t)((uint32_t)ccr * BSP_PWM_PERCENT_MAX / ((uint32_t)s_pwm.arr + 1U));
    TIM_SetCompare3(TIM3, ccr);
    return BSP_PWM_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_pwm_get_duty
 * 功能   : 取当前占空比
 * 参数   : 无
 * 返回   : 占空比百分比 0~100
 *----------------------------------------------------------------------------*/
uint8_t bsp_pwm_get_duty(void)
{
    return s_pwm.duty;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_pwm_is_enabled
 * 功能   : 取定时器是否在输出
 * 参数   : 无
 * 返回   : 1 已启动；0 已停止
 *----------------------------------------------------------------------------*/
uint8_t bsp_pwm_is_enabled(void)
{
    return s_pwm.enabled;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_pwm_get_freq_hz
 * 功能   : 取当前 PWM 频率
 * 参数   : 无
 * 返回   : 频率 Hz
 *----------------------------------------------------------------------------*/
uint32_t bsp_pwm_get_freq_hz(void)
{
    return s_pwm.freq_hz;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_pwm_start
 * 功能   : 启动定时器输出
 * 参数   : 无
 * 返回   : 0 成功；负数为错误码
 *----------------------------------------------------------------------------*/
int bsp_pwm_start(void)
{
    if (s_pwm.initialized == 0U)
    {
        return BSP_PWM_ERR_STATE;
    }

    TIM_Cmd(TIM3, ENABLE);
    s_pwm.enabled = 1U;
    return BSP_PWM_OK;
}


/*----------------------------------------------------------------------------
 * 函数名 : bsp_pwm_stop
 * 功能   : 停止定时器输出
 * 参数   : 无
 * 返回   : 0 成功；负数为错误码
 * 说明   : 必须先清 CCR 再停计数器；直接停会让输出卡在开启态，风扇关不掉
 *----------------------------------------------------------------------------*/
int bsp_pwm_stop(void)
{
    if (s_pwm.initialized == 0U)
    {
        return BSP_PWM_ERR_STATE;
    }

    /* ★ 不能直接关定时器：CEN=0 时计数器冻结，如果此刻 CNT < CCR，
     *   输出会永久停在"开"的状态 —— 关不掉的风扇。
     *   顺序必须是：先把 CCR 清 0（输出立刻回到关断电平），再停计数器。 */
    s_pwm.ccr  = 0U;
    s_pwm.duty = 0U;
    TIM_SetCompare3(TIM3, 0U);

    TIM_Cmd(TIM3, DISABLE);
    s_pwm.enabled = 0U;
    return BSP_PWM_OK;
}


/*==============================================================================
 * 周期检查：输出回读自检
 *==============================================================================*/
int bsp_pwm_poll(bsp_pwm_t *dev, uint32_t now_ms)
{
    uint16_t ccr;

    (void)now_ms;

    if (dev == NULL)
    {
        return BSP_PWM_ERR_PARAM;
    }
    if (dev->initialized == 0U)
    {
        return BSP_PWM_ERR_STATE;
    }

    ccr = (uint16_t)TIM3->CCR3;

    /* 该跑的时候没跑，或者 CCR 和我们设的不一样：都不是好现象 */
    if ((dev->enabled != 0U) && ((TIM3->CR1 & TIM_CR1_CEN) == 0U))
    {
        dev->valid = 0U;
        dev->error_count++;
        dev->consecutive_errors++;
        return 1;
    }
    if (ccr != dev->ccr)
    {
        dev->valid = 0U;
        dev->error_count++;
        dev->consecutive_errors++;
        return 1;
    }

    dev->valid = 1U;
    dev->consecutive_errors = 0U;
    return 0;
}
