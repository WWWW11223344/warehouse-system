/*==============================================================================
 * bsp_clock.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 系统时钟配置 —— HSE + PLL -> 168MHz
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/bsp/ · 板级支持（严禁出现业务词）
 * 作用：系统时钟配置 —— HSE + PLL -> 168MHz
 *
 * 【时钟树】
 *   HSE 8MHz -> /PLLM(8) -> 1MHz -> xPLLN(336) -> 336MHz
 *            -> /PLLP(2) -> SYSCLK 168MHz
 *            -> /PLLQ(7) -> 48MHz (USB/SDIO，本阶段不用)
 *
 *   AHB  = SYSCLK / 1  = 168MHz
 *   APB1 = SYSCLK / 4  =  42MHz   ★ APB1 最高 42MHz，必须 >= 4 分频
 *   APB2 = SYSCLK / 2  =  84MHz   ★ APB2 最高 84MHz
 *
 *   ?? APB1 分频不是 1 的时候，定时器时钟 = 2 x PCLK1 = 84MHz。
 *      TIM3 挂 APB1，算 PWM 频率时别写成 42MHz。
 *
 * 【必须最先做】
 *   所有外设时钟都来源于这里。时钟配错（比如实际只有 16MHz），
 *   串口波特率会偏差 10 倍，表现为"收到的全是乱码"，
 *   而你会以为是接线或协议问题 —— 所以这一步必须先验证。
 *==============================================================================*/

/*------------------------------------------------------------------------------
 * 外部晶振频率
 *
 * ★ 本板是 8MHz。
 *   依据：板子原厂 system_stm32f4xx.c 里 PLL_M = 8，就是按 8MHz 配的。
 *
 * ?? 容易搞错的地方：板子上有一颗 25MHz 晶振（丝印 Q25.00），
 *    那是【以太网 PHY（LAN8720 之类）】的晶振，不是 MCU 的！
 *    别看到 25MHz 就去改这里。
 *
 * 放在这里而不是改厂商库的 stm32f4xx.h：
 * 库文件里是 #if !defined(HSE_VALUE)，这里先定义就能覆盖，
 * 以后升级/替换标准外设库的时候不会被冲掉。
 *
 * 这个值同时决定两件事：
 *   1) PLL 配置里的 PLLM 分频（VCO 输入必须落在 1~2MHz）
 *   2) SystemCoreClock 的计算 —— 所有延时、超时、波特率都基于它
 *------------------------------------------------------------------------------*/
#ifndef HSE_VALUE
#define HSE_VALUE    ((uint32_t)8000000U)    /* 8MHz 晶振 */
#endif

#include "bsp_clock.h"

#include "stm32f4xx.h"
#include "stm32f4xx_rcc.h"
#include "stm32f4xx_pwr.h"
#include "stm32f4xx_flash.h"

/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名，不许直接写裸数字）
 *============================================================================*/
#define BSP_CLK_HZ_PER_MHZ       1000000U    /* 每 MHz 的赫兹数，PLLM = HSE / 此值 */
#define BSP_CLK_PLL_N            336U        /* PLLN：VCO 输出 336MHz */
#define BSP_CLK_HSI_HZ           16000000U   /* HSI 频率，HSE 起振失败时回退用 */
#define BSP_CLK_SYSCLK_MIN_HZ    100000000U  /* SYSCLK 合理下限 100MHz */
#define BSP_CLK_SYSCLK_MAX_HZ    200000000U  /* SYSCLK 合理上限 200MHz */
#define BSP_CLK_MS_PER_SEC       1000U       /* 每秒毫秒数，用于 1ms 重装值 */
#define BSP_CLK_VERIFY_TICKS     10U         /* 校验时等 10 次 SysTick 溢出，约 10ms */
#define BSP_CLK_WAIT_GUARD       2000000U    /* 等 COUNTFLAG 的防死等上限 */
#define BSP_CLK_10MS_DIV         100U        /* 10ms 是 1/100 秒 */
#define BSP_CLK_TOL_DIV          50U         /* 允许偏差 1/50 = 2% */


/*==============================================================================
 * 超时保护
 *
 * ★ 为什么每个等待都要有超时：
 *   如果板子上没焊晶振、或晶振坏了，HSE 永远不会就绪。
 *   没有超时的话程序就死在这一行 —— 上电后什么反应都没有，
 *   而且看门狗也救不回来（喂狗代码在后面）。
 *==============================================================================*/
#define HSE_STARTUP_TIMEOUT_LOOPS   0x0500U
#define PLL_READY_TIMEOUT_LOOPS     0x10000U
#define VOS_READY_TIMEOUT_LOOPS     0x100000U


/*==============================================================================
 * 缓存的复位原因
 *
 * ★ 必须在 bsp_clock_init() 里读一次并存起来：
 *   RCC_CSR 读完之后要 RCC_ClearFlag() 清掉，之后就读不到了。
 *   而 IWDG 复位这个信息在调试时极有价值。
 *==============================================================================*/
static uint32_t s_reset_cause = BSP_RESET_UNKNOWN;


/*==============================================================================
 * 内部：等待 HSE 就绪，带超时
 *
 * 返回：1 = 起振成功，0 = 超时失败
 *==============================================================================*/
static int hse_wait_ready(void)
{
    uint32_t loops = 0U;

    /* 打开 HSE */
    RCC->CR |= RCC_CR_HSEON; //启动外部晶振

    while (((RCC->CR & RCC_CR_HSERDY) == 0U) &&
           (loops < HSE_STARTUP_TIMEOUT_LOOPS)) {
        loops++;
    }

    if ((RCC->CR & RCC_CR_HSERDY) == 0U)
    {
        /* 没起振：关掉 HSE，后面回退用 HSI */
        RCC->CR &= ~RCC_CR_HSEON;
        return 0;
    }
    return 1;
}


/*==============================================================================
 * 配置系统时钟到 168MHz
 *
 * 返回：0 = HSE 成功；-1 = HSE 失败已回退 HSI；-2 = PLL 没锁上；-3 = 切换失败
 *==============================================================================*/
int bsp_clock_init(void)
{
    int      hse_ok;
    uint32_t loops;

    /*==========================================================================
     * 步骤 1：读复位原因并清标志
     *
     * ★ 必须最早做：清掉之后 RCC_CSR 就归零了，以后再也读不到。
     *========================================================================*/
    s_reset_cause = BSP_RESET_UNKNOWN;      //默认复位原因未知

    if (RCC_GetFlagStatus(RCC_FLAG_PORRST) != RESET)
    {
        s_reset_cause |= BSP_RESET_POWER_ON;
    }
    if (RCC_GetFlagStatus(RCC_FLAG_PINRST) != RESET)
    {
        s_reset_cause |= BSP_RESET_PIN;
    }
    if (RCC_GetFlagStatus(RCC_FLAG_SFTRST) != RESET)
    {
        s_reset_cause |= BSP_RESET_SOFTWARE;
    }
    if (RCC_GetFlagStatus(RCC_FLAG_IWDGRST) != RESET)
    {
        s_reset_cause |= BSP_RESET_IWDG;
    }
    if (RCC_GetFlagStatus(RCC_FLAG_WWDGRST) != RESET)
    {
        s_reset_cause |= BSP_RESET_WWDG;
    }
    if (RCC_GetFlagStatus(RCC_FLAG_LPWRRST) != RESET)
    {
        s_reset_cause |= BSP_RESET_LOW_POWER;
    }
        //清除全部标志复位，否则下次上电还会存在
    RCC_ClearFlag();

    /*==========================================================================
     * 步骤 2：打开 HSE（板载 8MHz），失败则回退 HSI
     *========================================================================*/
    hse_ok = hse_wait_ready();
        //只要函数内失败，自动切换回HSI
    /*==========================================================================
     * 步骤 3：配置 AHB / APB 分频
     *
     * ?? APB1 必须 >= 4 分频：APB1 最高 42MHz，168 / 4 = 42MHz 正好。
     *    写成 Div2 会变成 84MHz —— 超规格，外设会不正常。
     *========================================================================*/
    RCC_HCLKConfig(RCC_SYSCLK_Div1);        /* AHB  = SYSCLK / 1 = 168MHz */
    RCC_PCLK1Config(RCC_HCLK_Div4);         /* APB1 = AHB / 4    =  42MHz */
    RCC_PCLK2Config(RCC_HCLK_Div2);         /* APB2 = AHB / 2    =  84MHz */

    /*==========================================================================
     * 步骤 4：配置电压调节 + Flash 等待周期
     *
     * ★ 顺序要求：先开 PWR 时钟 -> 再设电压等级 -> 等 VOSRDY -> 最后设 Flash
     * ★ 168MHz 下 Flash 需要 5 个等待周期 @ 2.7~3.6V。
     *   设少了会取指出错（现象是程序行为随机错乱，极难查）。
     *========================================================================*/
    RCC_APB1PeriphClockCmd(RCC_APB1Periph_PWR, ENABLE);
        //这里PWR是电源控制外设，挂载在APB1总线

    /* 切到 Scale1（168MHz 必需Ｉ设置电压调节器 */
    PWR_MainRegulatorModeConfig(PWR_Regulator_Voltage_Scale1);

    /* ★ 必须等 VOSRDY —— 库函数只写寄存器，不等稳定。
     *   不等的话后续把时钟拉到 168MHz 时电压可能还没上来，行为不确定。 */
    loops = 0U;
        //RESET是没有稳定，这里没有在循环之后判断电压是否稳定
    while ((PWR_GetFlagStatus(PWR_FLAG_VOSRDY) == RESET) &&
           (loops < VOS_READY_TIMEOUT_LOOPS)) {
        loops++;
    }
        //这里需要加入一个判断电压稳定，是个疏忽

    /* 让 CPU 等待 Flash 控制器 */
    FLASH_SetLatency(FLASH_Latency_5);      /* ★ 5 个等待周期 */
        //等待周期需要查看电压档位和频率对应的周期
    FLASH_PrefetchBufferCmd(ENABLE);        /* 预取，提升取指效率 */
    FLASH_InstructionCacheCmd(ENABLE);      /* 指令缓存 */
    FLASH_DataCacheCmd(ENABLE);             /* 数据缓存 */

    /*==========================================================================
     * 步骤 5：配置 PLL
     *
     * 目标：8MHz HSE -> 168MHz SYSCLK
     *
     *   VCO 输入 = HSE / PLLM = 8 / 8     = 1MHz   （必须 1~2MHz）
     *   VCO 输出 = 1MHz * PLLN = 1 * 336   = 336MHz （必须 100~432MHz）
     *   SYSCLK   = 336 / PLLP = 336 / 2    = 168MHz
     *   USB/SDIO = 336 / PLLQ = 336 / 7    = 48MHz
     *
     * ★★ 注意 PLLP 参数：直接传数字 2 / 4 / 6 / 8
     *    库里【没有】RCC_PLLP_Div2 这样的枚举！
     *
     * ★ PLLM 用 HSE_VALUE 算出来，不写死数字 ——
     *   以后换晶振只改 HSE_VALUE 一处，这里自动跟上。
     *========================================================================*/
    if (hse_ok != 0)
    {
        RCC_PLLConfig(RCC_PLLSource_HSE,
                      (HSE_VALUE / BSP_CLK_HZ_PER_MHZ),   /* PLLM = 8 -> VCO 输入 1MHz */
                      BSP_CLK_PLL_N,                     /* PLLN -> VCO 输出 336MHz */
                      2U,                       /* PLLP -> SYSCLK 168MHz */
                      7U);                      /* PLLQ -> 48MHz */
    }
    else
    {
        /* HSE 失败：回退到 HSI。
         * HSI 是 16MHz，16/16 * 336 / 2 = 168MHz 也能得到同样频率，
         * 只是 HSI 精度差（±1%），串口波特率会有偏差但能工作。 */
        RCC_PLLConfig(RCC_PLLSource_HSI, 16U, 336U, 2U, 7U);
    }

    /*==========================================================================
     * 步骤 6：使能 PLL 并等待锁定
     *========================================================================*/
    RCC_PLLCmd(ENABLE);
        //这里记住要使能PLL

    loops = 0U;
        //判断是否上锁与超时
    while (((RCC->CR & RCC_CR_PLLRDY) == 0U)
        && (loops < PLL_READY_TIMEOUT_LOOPS))
    {
        loops++;
    }

    if ((RCC->CR & RCC_CR_PLLRDY) == 0U)
    {
        /* PLL 没锁上：参数有问题或硬件故障。
         * 保持 HSI 上跑，让上层至少还能打印出错信息。 */
        RCC_PLLCmd(DISABLE);
        SystemCoreClock = BSP_CLK_HSI_HZ;//手动把全局系统时种赋值
        return -2;
    }

    /*==========================================================================
     * 步骤 7：切换系统时钟到 PLL
     *========================================================================*/
    RCC_SYSCLKConfig(RCC_SYSCLKSource_PLLCLK);

    /* 等 SWS 字段确认切换成功（0x08 = PLL 作为系统时钟） */
    loops = 0U;
    while ((RCC_GetSYSCLKSource() != 0x08U)
        && (loops < PLL_READY_TIMEOUT_LOOPS))
    {
        loops++;
    }

    if (RCC_GetSYSCLKSource() != 0x08U)
    {
        SystemCoreClock = BSP_CLK_HSI_HZ;
        return -3;
    }

    /*==========================================================================
     * 步骤 8：更新 SystemCoreClock
     *
     * ★ 这个全局变量是所有延时 / 超时 / 波特率换算的基础，必须刷新。
     *========================================================================*/
    SystemCoreClockUpdate();

    /* 兜底：万一算出离谱的值，强制成目标值（bsp_clock_verify 还会再校验） */
    if ((SystemCoreClock < BSP_CLK_SYSCLK_MIN_HZ)
        || (SystemCoreClock > BSP_CLK_SYSCLK_MAX_HZ))
    {
        SystemCoreClock = BSP_TARGET_SYSCLK_HZ;
    }

    return (hse_ok != 0) ? 0 : -1;
}


/*==============================================================================
 * 读取复位原因
 *==============================================================================*/
uint32_t bsp_clock_get_reset_cause(void)
{
    return s_reset_cause;
}


/*==============================================================================
 * 校验实际时钟是否达到目标
 *
 * 【怎么做到的】
 *   用 SysTick 数【10ms】当参考时间，同时用 DWT->CYCCNT 数 CPU 周期：
 *     10ms @168MHz 应该数到约 1,680,000 个周期。
 *   偏差在 ±2% 以内就判合格。
 *
 * ★ 结束时会把 SysTick 和 CYCCNT 都关掉：
 *   main.c 之后用 SysTick_Config() 重配成 1ms 中断；
 *   bsp_uart / scheduler 自己会重开 CYCCNT。
 *==============================================================================*/
int bsp_clock_verify(void)
{
    uint32_t i;
    uint32_t cyc_start;
    uint32_t cyc_end;
    uint32_t cycles;
    uint32_t expect;
    uint32_t diff;

    /* ---- 1. 开 DWT 周期计数器（数 CPU 周期） ---- */
        //DWT是Cotex-M内核里的调试/跟踪组件
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0U;
    DWT->CTRL  |= DWT_CTRL_CYCCNTENA_Msk;

    /* ---- 2. 配 SysTick 为 1ms 周期，不开中断 ---- */
    SysTick->CTRL = 0U;                                     /* 先停 */
    SysTick->LOAD = (SystemCoreClock / BSP_CLK_MS_PER_SEC) - 1U;         /* 1ms 重装值 */
    SysTick->VAL  = 0U;
    SysTick->CTRL = SysTick_CTRL_CLKSOURCE_Msk |            /* 时钟源 = HCLK */
                    SysTick_CTRL_ENABLE_Msk;

    cyc_start = DWT->CYCCNT;

    /* ---- 3. 等 SysTick 溢出 10 次（约 10ms） ----
     * 用 COUNTFLAG 判断（读 CTRL 会顺带清这个标志）。
     * guard 只是兜底，防止万一 SysTick 没跑起来时死等。 */
    for (i = 0U; i < BSP_CLK_VERIFY_TICKS; i++)
    {
        uint32_t guard = 0U;

        while ((SysTick->CTRL & SysTick_CTRL_COUNTFLAG_Msk) == 0U)
        {
            guard++;
            if (guard > BSP_CLK_WAIT_GUARD)
            {
                break;
            }
        }
    }

    cyc_end = DWT->CYCCNT;

    /* ---- 4. 清理 ---- */
    SysTick->CTRL = 0U;
    SysTick->VAL  = 0U;
    DWT->CTRL &= ~DWT_CTRL_CYCCNTENA_Msk;

    /* ---- 5. 判定 ---- */
    cycles = cyc_end - cyc_start;       /* 无符号减法，回绕也正确 */
    expect = SystemCoreClock / BSP_CLK_10MS_DIV;    /* 10ms = 1/100 秒 */

    if (expect == 0U)
    {
        return 0;
    }

    diff = (cycles > expect) ? (cycles - expect) : (expect - cycles);

    return (diff <= (expect / BSP_CLK_TOL_DIV)) ? 1 : 0;    /* 2% 以内算通过 */
}
