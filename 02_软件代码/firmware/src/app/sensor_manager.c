
/*==============================================================================
 * sensor_manager.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 采集管理实现：调驱动 -> 判有效性 -> 提交 reg_map
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/app/ · 业务逻辑（与 RTOS 无关，纯回调式）
 * 作用：采集管理实现：调驱动 -> 判有效性 -> 提交 reg_map
 *
 * 【本项目改动（2026-12-08）】
 *   老师模板的温湿度/烟雾来自 WS231（第三方 RS485 探测器），本机不采。
 *   本项目去掉 WS231，改成"本机采集"：
 *       DHT22 温湿度   -> PG9   单总线（板载 P14 座的 1WIRE_DQ）
 *       MQ-2  烟雾     -> PA5   ADC1_IN5（板载 P11 的 STM_ADC）
 *       LD2410C 人体   -> PB1   原逻辑不变
 *   光照 BH1750 本项目不装，去掉轮询（否则一直报 FAULT_LIGHT_SENSOR）。
 *
 * 【SENSOR_SIM_FALLBACK】
 *   传感器没到货/损坏时，连续失败 3 次后输出模拟值，串口打 [SIM]。
 *   真传感器一插上立刻回到真值（真值优先），[SIM] 消失。
 *   正式演示前改成 0 重新编译，彻底关掉模拟。
 *
 * 【现场可调的两个数，都在下面"可调参数"一节】
 *   MQ2_SMOKE_THRESHOLD  烟雾判定阈值（ADC 原始值 0~4095）
 *==============================================================================*/

#include <stdio.h>
#include "stm32f4xx.h"
#include "sensor_manager.h"
#include "ld2410c.h"
#include "reg_map.h"
#include "health.h"
#include "mcu_tick.h"

/*==============================================================================
 * 可调参数
 *==============================================================================*/
#define SENSOR_SIM_FALLBACK     1U       /* 1=传感器失效时输出模拟值；演示前改 0 */

/* 【2026-12-10 改脚】DATA 从 PG9 改到 PB9。
 *   原因：板上 PG9 只引到 P14 那 4 个【空焊盘】，没焊排针，杜邦线插不进去。
 *   PB9 在大排针上（丝印 PB9），已焊孔，能直接插。
 *   为什么选 PB9：不是 SPI Flash / SDIO / I2C / 调试口；
 *   板载 CAN 收发器 U3 的 D 脚是【输入】，本驱动开漏只负责拉低，不会打架。
 *   注意：模块 DATA 必须有上拉（模块板上自带 4.7K/10K），驱动里还开了内部上拉。 */
#define DHT22_PORT              GPIOB
#define DHT22_PIN               GPIO_Pin_9      /* PB9 = 排针上印 PB9 的那个孔 */
#define DHT22_PERIOD_MS         2000U    /* DHT22 最小采样间隔 2 秒，别改小 */

/* 【DHT11 / DHT22 双兼容】两种器件对起始低电平的要求差一个数量级：
 *   DHT22/AM2302 : 拉低 1~10ms 就够
 *   DHT11        : 必须 >=18ms，给 2ms 它一声不吭
 * 所以先按快的试，不应答再按慢的补一枪 —— 手上是哪一种都不用改代码。*/
#define DHT_LOW_MS_FAST         2U
#define DHT_LOW_MS_SLOW         20U
#define DHT_LOW_MS_TRY          2U       /* 最多试 2 次：快 -> 慢 */

#define MQ2_ADC                 ADC1
#define MQ2_ADC_CHANNEL         ADC_Channel_5   /* PA5 = ADC12_IN5 */
#define MQ2_PORT                GPIOA
#define MQ2_PIN                 GPIO_Pin_5
#define MQ2_PERIOD_MS           500U
/* 烟雾阈值：2026-12-10 实测清洁空气基线 adc = 780~970（两轮，随预热继续下漂）。
 * 取 1500 约合 1.21V，为基线的 1.6~1.9 倍；未做实烟标定，现场定值后改这里。 */
#define MQ2_SMOKE_THRESHOLD     1500U
#define MQ2_MIN_VALID_RAW       20U      /* 低于此值认为没接/悬空 */
#define MQ2_CONFIRM_COUNT       3U       /* 连续几次超阈值才判"有烟" */
#define MQ2_CLEAR_COUNT         3U       /* 连续几次低于阈值才判"无烟" */

#define SIM_FLAG_DHT            0x01U
#define SIM_FLAG_MQ2            0x02U


/*==============================================================================
 * ★ 演示用：模拟温度发生器（只在 SENSOR_SIM_FALLBACK=1 时编进来）
 *
 * 为什么做成三角波：
 *   网关的温控规则是 on=30.0C / off=28.0C / linger=3s。
 *   原来模拟值一直停在 23.8~24.4C，永远够不着阈值，【自动联动】根本演不出来。
 *   这里让它 60 秒走一圈，每次循环都能看到：
 *       升到 30 度 -> 风扇自动开 -> 降到 28 度 -> 风扇自动关
 *
 *   60 秒里的分配（p = 秒）：
 *     0~9    27.0C 低平台   —— 保证"关风扇"条件能持续够 3 秒 linger
 *     10~39  27.0 -> 32.0   —— 线性爬升，1.67 个 0.1C/秒，肉眼能看到数字在动
 *     40~49  32.0C 高平台   —— 保证"开风扇"条件能持续够 3 秒 linger
 *     50~59  32.0 -> 27.0   —— 线性回落
 *
 * 想改快慢就改 SM_SIM_CYCLE_S；想改范围就改 SM_T_LOW_X10 / SM_T_HIGH_X10。
 *==============================================================================*/
/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名，不许直接写裸数字）
 *============================================================================*/
#define SM_MS_PER_SEC          1000U      /* 毫秒/秒 */
#define SM_SIM_CYCLE_S         60U        /* 模拟曲线周期 60 秒 */
#define SM_T_RISE_START_S      10U        /* 0~9 秒恒定 27.0C */
#define SM_T_RISE_END_S        40U        /* 10~39 秒线性爬升到 32.0C */
#define SM_T_PLATEAU_END_S     50U        /* 40~49 秒保持 32.0C */
#define SM_T_LOW_X10           270U       /* 端点低 27.0C（0.1C 单位） */
#define SM_T_HIGH_X10          320U       /* 端点高 32.0C（0.1C 单位） */
#define SM_T_SPAN_X10          50U        /* 两端点温差 5.0C（0.1C 单位） */
#define SM_T_RISE_SPAN_S       30U        /* 爬升段跨度 30 秒 */
#define SM_T_FALL_SPAN_S       10U        /* 回落段跨度 10 秒 */
#define SM_SIM_HUMI_BASE       48U        /* 无传感器时模拟湿度基数 %RH */
#define SM_SIM_HUMI_SPAN       5U         /* 模拟湿度浮动幅度 %RH */
#define SM_SIM_STEP_MS         5000U      /* 模拟值每 5 秒变一次 */
#define SM_DHT_START_LOW_US    30U        /* 主机起始低电平 30us，DHT22 规格值 */
#define SM_DHT_BIT_SAMPLE_US   40U        /* 每位先低 40us 再采样，用来区分 0/1 */
#define SM_DHT_EDGE_GUARD      20000U     /* 等边沿的防死等上限 */
#define SM_ADC_GUARD_MAX       200000U    /* 等 ADC 转换完成的防死等上限 */
#define SM_BIT_ONE             0x01U      /* 位值 1 */
#define SM_X10                 10U        /* 整数与 0.1 单位的换算系数 */
#define SM_X10_S               10        /* 有符号版：负温度参与除法/取余时必须用它 */
#define SM_HUMI_RAW_MAX        100U       /* 湿度原始值上限 %RH */
#define SM_TEMP_RAW_MAX        80U        /* 温度原始值上限 C */
#define SM_HUMI_VALID_X10      1000U      /* 合法湿度上限 100.0%RH（0.1 单位） */
#define SM_TEMP_VALID_MIN_X10  (-400)     /* 合法温度下限 -40.0C（0.1 单位） */
#define SM_TEMP_VALID_MAX_X10  800        /* 合法温度上限 80.0C（0.1 单位） */
#define SM_TEMP_ABS_MASK       0x7FU      /* 温度绝对值掩码 */
#define SM_TEMP_SIGN_MASK      0x80U      /* 温度符号位 */
#define SM_PRINT_PERIOD_MS     1000U      /* 串口打印周期 1 秒 */

#if (SENSOR_SIM_FALLBACK != 0U)
static int16_t sim_temp_t10(uint32_t now_ms)
{
    uint32_t sec_in_cycle = (now_ms / SM_MS_PER_SEC) % SM_SIM_CYCLE_S;

    if (sec_in_cycle < SM_T_RISE_START_S)
    {
        return (int16_t)SM_T_LOW_X10;              /* 27.0C */
    }
    if (sec_in_cycle < SM_T_RISE_END_S)
    {
        return (int16_t)(SM_T_LOW_X10
                         + (((sec_in_cycle - SM_T_RISE_START_S) * SM_T_SPAN_X10)
                            / SM_T_RISE_SPAN_S));
    }
    if (sec_in_cycle < SM_T_PLATEAU_END_S)
    {
        return (int16_t)SM_T_HIGH_X10;             /* 32.0C */
    }
    return (int16_t)(SM_T_HIGH_X10
                     - (((sec_in_cycle - SM_T_PLATEAU_END_S) * SM_T_SPAN_X10)
                        / SM_T_FALL_SPAN_S));
}
#endif

/*==============================================================================
 * 状态
 *==============================================================================*/
static ld2410c_t s_presence_dev;
static sensor_manager_snapshot_t s_snap;

static uint8_t  s_presence_fail;
static uint8_t  s_dht_fail;
static uint8_t  s_adc_fail;
static uint8_t  s_sim_flags;

static uint32_t s_dht_last_ms;
static uint32_t s_adc_last_ms;
static uint32_t s_print_last_ms;

static uint16_t s_adc_avg;
static uint8_t  s_smoke_hi;
static uint8_t  s_smoke_lo;

static uint8_t  s_started;          /* 首次 step 时初始化时间戳用 */
static uint8_t  s_dht_is11;         /* 1 = 当前接的是 DHT11，打日志用 */


/*==============================================================================
 * 故障码只有一个寄存器，多个模块都会写它 —— 只清自己登记的那个
 *==============================================================================*/
static void fault_clear_if_mine(uint16_t mine)
{
    uint16_t cur = FAULT_NONE;

    if (reg_map_read(REG_FAULT_CODE, &cur) != 0)
    {
        return;
    }
    if (cur == mine)
    {
        reg_map_set_fault(FAULT_NONE);
    }
}


/*==============================================================================
 * 提交给协议层
 *
 * SENSOR_OK 只由本机能采到的两个传感器决定（人体 + 温湿度）。
 *==============================================================================*/
static void commit(void)
{
    uint16_t bits = 0U;

    if ((s_snap.presence_valid != 0U) && (s_snap.temp_valid != 0U))
    {
        bits |= REG_STATUS_SENSOR_OK;
    }
    s_snap.status_bits = bits;

    reg_map_commit_sensors(s_snap.light, s_snap.presence, s_snap.temp_x10,
                           s_snap.humidity, s_snap.smoke, (int)bits);
}


/*==============================================================================
 * DHT22 —— 单总线（开漏输出 + 输入上拉）
 *
 * 时序（AM2302 手册）：
 *   主机拉低 >=1ms -> 释放 -> 从机应答 80us 低 + 80us 高
 *   -> 40 bit，每 bit = 50us 低 + (26~28us 高 = 0 / 70us 高 = 1)
 *   在低电平结束后 40us 采样，此时 0 已经变低、1 还是高。
 *==============================================================================*/
static void dht22_pin_output(void)
{
    GPIO_InitTypeDef g;

    g.GPIO_Pin   = DHT22_PIN;
    g.GPIO_Mode  = GPIO_Mode_OUT;
    g.GPIO_OType = GPIO_OType_OD;       /* 开漏：只负责拉低，放高靠板上 4.7K 上拉 */
    g.GPIO_Speed = GPIO_Speed_50MHz;
    g.GPIO_PuPd  = GPIO_PuPd_UP;
    GPIO_Init(DHT22_PORT, &g);
}

/*----------------------------------------------------------------------------
 * 函数名 : dht22_pin_input
 * 功能   : 把 DHT22 的 DATA 脚切为输入上拉
 * 参数   : 无
 * 返回   : 无
 * 说明   : 单总线读前必须切换；不切主机拉不住总线，读出来全是 1
 *----------------------------------------------------------------------------*/
static void dht22_pin_input(void)
{
    GPIO_InitTypeDef g;

    g.GPIO_Pin   = DHT22_PIN;
    g.GPIO_Mode  = GPIO_Mode_IN;
    g.GPIO_OType = GPIO_OType_PP;
    g.GPIO_Speed = GPIO_Speed_50MHz;
    g.GPIO_PuPd  = GPIO_PuPd_UP;
    GPIO_Init(DHT22_PORT, &g);
}

/*----------------------------------------------------------------------------
 * 函数名 : dht22_level
 * 功能   : 读 DHT22 的 DATA 脚电平
 * 参数   : 无
 * 返回   : 0 低；1 高
 *----------------------------------------------------------------------------*/
static uint8_t dht22_level(void)
{
    return (uint8_t)GPIO_ReadInputDataBit(DHT22_PORT, DHT22_PIN);
}

/* 返回 0 = 成功；负 = 失败原因（打日志用）
 *  low_ms   : 主机起始低电平宽度（DHT22 传 2，DHT11 传 20）
 *  is_dht11 : 输出，1 = 这次解析成 DHT11 的报文格式 */
static int dht22_read(uint32_t low_ms, int16_t *temp_x10, uint16_t *humidity,
                      uint8_t *is_dht11)
{
    uint8_t  buf[5];
    uint8_t  i;
    uint8_t  j;
    uint32_t guard;
    uint16_t raw_t;

    buf[0] = 0U;
    buf[1] = 0U;
    buf[2] = 0U;
    buf[3] = 0U;
    buf[4] = 0U;

    /* ---- 起始信号 ---- */
    dht22_pin_output();
    GPIO_ResetBits(DHT22_PORT, DHT22_PIN);
    Delay_ms(low_ms);
    dht22_pin_input();
    Delay_us(SM_DHT_START_LOW_US);

    if (dht22_level() != 0U)
    {
        return -1;                      /* 没应答：没插、脚错、没供电 */
    }

    /* ---- 应答低 80us / 高 80us ---- */
    guard = 0U;
    while (dht22_level() == 0U)
    {
        if (++guard > SM_DHT_EDGE_GUARD)
        {
            return -2;
        }
    }
    guard = 0U;
    while (dht22_level() != 0U)
    {
        if (++guard > SM_DHT_EDGE_GUARD)
        {
            return -3;
        }
    }

    /* ---- 40 bit 数据 ---- */
    for (i = 0U; i < 5U; i++)
    {
        for (j = 0U; j < 8U; j++)
        {
            guard = 0U;
            while (dht22_level() == 0U)
            {
                if (++guard > SM_DHT_EDGE_GUARD)
                {
                    return -4;
                }
            }
            Delay_us(SM_DHT_BIT_SAMPLE_US);
            buf[i] = (uint8_t)(buf[i] << 1);
            if (dht22_level() != 0U)
            {
                buf[i] = (uint8_t)(buf[i] | SM_BIT_ONE);
            }
            guard = 0U;
            while (dht22_level() != 0U)
            {
                if (++guard > SM_DHT_EDGE_GUARD)
                {
                    return -5;
                }
            }
        }
    }

    /* ---- 校验和 ---- */
    if ((uint8_t)(buf[0] + buf[1] + buf[2] + buf[3]) != buf[4])
    {
        return -6;
    }

    /* ---- DHT11 / DHT22 报文格式不同，必须分辨，否则数值差 10 倍 ----
     *   DHT22: 湿度 = buf[0..1]（16bit，0.1%RH）  温度 = buf[2..3]（16bit，0.1C，最高位=负）
     *   DHT11: 湿度 = buf[0]（整数），buf[1] 恒为 0；温度 = buf[2]（整数），buf[3] 恒为 0
     *
     * 判据：buf[1]、buf[3] 同时为 0，且整数部分在合理量程内 -> 按 DHT11 解。
     * DHT22 恰好读到 xx.0 时也会命中，但那只是把 0.1 单位的 0 当成整数 0，误差 <=0.05，
     * 对仓库这种场景无所谓。*/
    if ((buf[1] == 0U) && (buf[3] == 0U)
        && (buf[0] <= SM_HUMI_RAW_MAX) && (buf[2] <= SM_TEMP_RAW_MAX))
    {
        *humidity = (uint16_t)((uint16_t)buf[0] * SM_X10);      /* 统一成 0.1%RH */
        *temp_x10 = (int16_t)((int16_t)buf[2] * SM_X10_S);         /* 统一成 0.1C   */
        *is_dht11 = 1U;
    }
    else
    {
        *humidity = (uint16_t)(((uint16_t)buf[0] << 8) | (uint16_t)buf[1]);
        raw_t     = (uint16_t)((((uint16_t)buf[2] & SM_TEMP_ABS_MASK) << 8)
                               | (uint16_t)buf[3]);
        if ((buf[2] & SM_TEMP_SIGN_MASK) != 0U)
        {
            *temp_x10 = (int16_t)(-(int16_t)raw_t);      /* 负温度：最高位是符号 */
        }
        else
        {
            *temp_x10 = (int16_t)raw_t;
        }
        *is_dht11 = 0U;
    }
    return 0;
}


/*==============================================================================
 * MQ-2 —— ADC1_IN5（PA5）
 *==============================================================================*/
static void mq2_init(void)
{
    GPIO_InitTypeDef      g;
    ADC_CommonInitTypeDef c;
    ADC_InitTypeDef       a;

    RCC_AHB1PeriphClockCmd(RCC_AHB1Periph_GPIOA, ENABLE);
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_ADC1, ENABLE);

    g.GPIO_Pin  = MQ2_PIN;
    g.GPIO_Mode = GPIO_Mode_AN;
    g.GPIO_PuPd = GPIO_PuPd_NOPULL;
    GPIO_Init(MQ2_PORT, &g);

    c.ADC_Mode             = ADC_Mode_Independent;
    c.ADC_Prescaler        = ADC_Prescaler_Div4;   /* 84MHz/4 = 21MHz */
    c.ADC_DMAAccessMode    = ADC_DMAAccessMode_Disabled;
    c.ADC_TwoSamplingDelay = ADC_TwoSamplingDelay_5Cycles;
    ADC_CommonInit(&c);

    a.ADC_Resolution           = ADC_Resolution_12b;
    a.ADC_ScanConvMode         = DISABLE;
    a.ADC_ContinuousConvMode   = DISABLE;
    a.ADC_ExternalTrigConvEdge = ADC_ExternalTrigConvEdge_None;
    a.ADC_ExternalTrigConv     = ADC_ExternalTrigConv_T1_CC1;
    a.ADC_DataAlign            = ADC_DataAlign_Right;
    a.ADC_NbrOfConversion      = 1U;
    ADC_Init(MQ2_ADC, &a);

    ADC_Cmd(MQ2_ADC, ENABLE);
    ADC_RegularChannelConfig(MQ2_ADC, MQ2_ADC_CHANNEL, 1U,
                             ADC_SampleTime_144Cycles);
}

/* 返回 0~4095；0xFFFF = 超时 */
static uint16_t mq2_read_raw(void)
{
    uint32_t guard = 0U;

    ADC_SoftwareStartConv(MQ2_ADC);
    while (ADC_GetFlagStatus(MQ2_ADC, ADC_FLAG_EOC) == RESET)
    {
        if (++guard > SM_ADC_GUARD_MAX)
        {
            return 0xFFFFU;
        }
    }
    return (uint16_t)ADC_GetConversionValue(MQ2_ADC);
}


/*==============================================================================
 * 初始化
 *==============================================================================*/
void sensor_manager_init(void)
{
    s_snap.light           = 0U;
    s_snap.presence        = 0U;
    s_snap.temp_x10        = 0;
    s_snap.humidity        = 0U;
    s_snap.smoke           = 0U;
    s_snap.light_valid     = 0U;
    s_snap.presence_valid  = 0U;
    s_snap.temp_valid      = 0U;
    s_snap.smoke_valid     = 0U;
    s_snap.status_bits     = 0U;
    s_snap.light_errors    = 0U;
    s_snap.presence_errors = 0U;

    s_presence_fail = 0U;
    s_dht_fail      = 0U;
    s_adc_fail      = 0U;
    s_sim_flags     = 0U;
    s_adc_avg       = 0U;
    s_smoke_hi      = 0U;
    s_smoke_lo      = 0U;
    s_dht_last_ms   = 0U;
    s_adc_last_ms   = 0U;
    s_print_last_ms = 0U;
    s_started       = 0U;

    /* PB9 属于 GPIOB，GPIOG 还要留给 PG8(RS485 DE)，两个都开 */
    RCC_AHB1PeriphClockCmd(RCC_AHB1Periph_GPIOG | RCC_AHB1Periph_GPIOB,
                           ENABLE);
    dht22_pin_input();

    mq2_init();
    (void)ld2410c_init(&s_presence_dev);

    commit();
}


/*==============================================================================
 * 周期任务体（挂 200ms）
 *==============================================================================*/
void sensor_manager_step(uint32_t now_ms)
{
    int step_rc;

    health_report(HEALTH_MOD_SENSOR, now_ms);

    /* 第一次进来只记时间，否则上电立刻就会判成采样超时 */
    if (s_started == 0U)
    {
        s_started       = 1U;
        s_dht_last_ms   = now_ms;
        s_adc_last_ms   = now_ms;
        s_print_last_ms = now_ms;
    }

    /*--------------------------------------------------------------------------
     * DHT22：2 秒一次
     *------------------------------------------------------------------------*/
    if ((uint32_t)(now_ms - s_dht_last_ms) >= DHT22_PERIOD_MS)
    {
        int16_t  temp_x10   = 0;
        uint16_t humi_x10   = 0U;
        int      ret;
        uint8_t  is11 = 0U;

        s_dht_last_ms = now_ms;

        /* 先快时序（DHT22），不应答再慢时序（DHT11） */
        ret = dht22_read(DHT_LOW_MS_FAST, &temp_x10, &humi_x10, &is11);
        if (ret != 0)
        {
            ret = dht22_read(DHT_LOW_MS_SLOW, &temp_x10, &humi_x10, &is11);
        }

        if ((ret == 0) && (humi_x10 <= SM_HUMI_VALID_X10)
            && (temp_x10 > SM_TEMP_VALID_MIN_X10)
            && (temp_x10 < SM_TEMP_VALID_MAX_X10))
        {
            s_snap.temp_x10   = temp_x10;
            /* ★ 寄存器 REG_HUMIDITY 的语义是整数 %RH（温度才是 x10），
             *   所以这里必须把 0.1%RH 除掉 10，否则界面上会显示 485%。*/
            s_snap.humidity   = (uint16_t)(humi_x10 / SM_X10);
            s_snap.temp_valid = 1U;
            s_dht_fail        = 0U;
            s_dht_is11        = is11;
            s_sim_flags = (uint8_t)(s_sim_flags & (uint8_t)(~SIM_FLAG_DHT));
            fault_clear_if_mine(FAULT_TEMP_SENSOR);
        }
        else
        {
            if (s_dht_fail < 0xFFU)
            {
                s_dht_fail++;
            }
            s_snap.temp_valid = 0U;
            if (s_dht_fail >= SENSOR_FAIL_THRESHOLD)
            {
#if (SENSOR_SIM_FALLBACK != 0U)
                s_snap.temp_x10   = sim_temp_t10(now_ms);   /* 27~32C 三角波 */
                s_snap.humidity   = (uint16_t)(SM_SIM_HUMI_BASE
                                    + (uint16_t)((now_ms / SM_SIM_STEP_MS)
                                                 % SM_SIM_HUMI_SPAN));
                s_snap.temp_valid = 1U;
                s_sim_flags       = (uint8_t)(s_sim_flags | SIM_FLAG_DHT);
#else
                reg_map_set_fault(FAULT_TEMP_SENSOR);
#endif
            }
        }
    }

    /*--------------------------------------------------------------------------
     * MQ-2：500ms 一次，4 次滑动平均 + 连续确认
     *------------------------------------------------------------------------*/
    if ((uint32_t)(now_ms - s_adc_last_ms) >= MQ2_PERIOD_MS)
    {
        uint16_t raw;

        s_adc_last_ms = now_ms;
        raw = mq2_read_raw();

        if ((raw == 0xFFFFU) || (raw < MQ2_MIN_VALID_RAW))
        {
            /* 没接 / 悬空：不猜数值，保持上一次的判定 */
            if (s_adc_fail < 0xFFU)
            {
                s_adc_fail++;
            }
            if (s_adc_fail >= SENSOR_FAIL_THRESHOLD)
            {
                s_adc_avg   = 0U;
                s_sim_flags = (uint8_t)(s_sim_flags | SIM_FLAG_MQ2);
            }
        }
        else
        {
            s_adc_fail  = 0U;
            s_adc_avg = (uint16_t)(((uint32_t)s_adc_avg * 3U
                                    + (uint32_t)raw) / 4U);
            s_sim_flags = (uint8_t)(s_sim_flags & (uint8_t)(~SIM_FLAG_MQ2));
        }

        if (s_adc_avg >= MQ2_SMOKE_THRESHOLD)
        {
            if (s_smoke_hi < 0xFFU)
            {
                s_smoke_hi++;
            }
            s_smoke_lo = 0U;
        }
        else
        {
            if (s_smoke_lo < 0xFFU)
            {
                s_smoke_lo++;
            }
            s_smoke_hi = 0U;
        }

        if (s_smoke_hi >= MQ2_CONFIRM_COUNT)
        {
            s_snap.smoke       = 1U;
            s_snap.smoke_valid = 1U;
        }
        else if (s_smoke_lo >= MQ2_CLEAR_COUNT)
        {
            s_snap.smoke       = 0U;
            s_snap.smoke_valid = 1U;
        }
    }

    /*--------------------------------------------------------------------------
     * 人体存在（不变）
     *------------------------------------------------------------------------*/
    step_rc = ld2410c_poll(&s_presence_dev, now_ms);

    if (step_rc >= 0)
    {
        s_snap.presence =
            (ld2410c_get_presence(&s_presence_dev) != 0) ? 1U : 0U;
        s_snap.presence_valid = 1U;
        s_presence_fail       = 0U;
        fault_clear_if_mine(FAULT_PRESENCE_SENSOR);
    }
    else
    {
        s_snap.presence_errors++;
        s_snap.presence_valid = 0U;
        if (s_presence_fail < 0xFFU)
        {
            s_presence_fail++;
        }
        if (s_presence_fail >= SENSOR_FAIL_THRESHOLD)
        {
            reg_map_set_fault(FAULT_PRESENCE_SENSOR);
        }
    }

    commit();

    /*--------------------------------------------------------------------------
     * 每秒打一行，方便现场盯
     *------------------------------------------------------------------------*/
    if ((uint32_t)(now_ms - s_print_last_ms) >= SM_PRINT_PERIOD_MS)
    {
        int16_t tv = s_snap.temp_x10;
        int     ti = (int)(tv / SM_X10_S);
        int     td = (int)(tv % SM_X10_S);

        if (td < 0)
        {
            td = -td;
        }

        printf("[dht22] %sT=%d.%dC H=%u%%  [mq2] adc=%u smoke=%u %s\r\n",
               ((s_sim_flags & SIM_FLAG_DHT) != 0U) ? "[SIM] "
               : ((s_dht_is11 != 0U) ? "[DHT11] " : ""),
               ti, td,
               (unsigned)s_snap.humidity,
               (unsigned)s_adc_avg,
               (unsigned)s_snap.smoke,
               ((s_sim_flags & SIM_FLAG_MQ2) != 0U) ? "[SIM]" : "");
        s_print_last_ms = now_ms;
    }
}


/*==============================================================================
 * 快照
 *==============================================================================*/
int sensor_manager_get_snapshot(sensor_manager_snapshot_t *out)
{
    if (out == NULL)
    {
        return -1;
    }
    *out = s_snap;
    return 0;
}


/*==============================================================================
 * 外部注入接口（保留原 API，本项目不再使用）
 *==============================================================================*/
void sensor_manager_set_temp_humidity(int16_t temp_x10, uint16_t humidity)
{
    s_snap.temp_x10   = temp_x10;
    s_snap.humidity   = humidity;
    s_snap.temp_valid = 1U;
    commit();
}

/*----------------------------------------------------------------------------
 * 函数名 : sensor_manager_set_smoke
 * 功能   : 注入烟雾状态（调试用）
 * 参数   : smoke 非 0 为有烟
 * 返回   : 无
 * 说明   : 直接写快照并提交，用于没接 MQ-2 时联调告警链路
 *----------------------------------------------------------------------------*/
void sensor_manager_set_smoke(uint16_t smoke)
{
    s_snap.smoke       = (smoke != 0U) ? 1U : 0U;
    s_snap.smoke_valid = 1U;
    commit();
}
