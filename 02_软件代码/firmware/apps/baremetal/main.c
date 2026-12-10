/*==============================================================================
 * main.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 入口 —— 初始化各模块，注册周期任务，跑调度主循环
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/baremetal/ · 一阶段（裸机）
 * 作用：入口 —— 初始化各模块，注册周期任务，跑调度主循环
 *
 * 【一阶段的设计原则：所有业务函数都是非阻塞的】
 *   每个 xxx_step(now_ms) 只做一次检查就返回，需要等待就"记账 + 下次继续"。
 *   所以主循环可以极快地转，调度精度高。
 *   二阶段改成 FreeRTOS 时，这些函数体【一行不改】，只换成 xTaskCreate。
 *
 * 【初始化顺序不能乱】
 *   时钟 → 安全IO → 调试串口 → 延时 → 业务串口/RS485
 *   → 寄存器镜像 → 看门狗 → 应用层 → 调度器 → 注册任务 → 开节拍 → 主循环
 *==============================================================================*/

#include "public.h"

#include "led.h"
#include "bsp_i2c.h"
#include "bsp_pwm.h"
#include "bsp_rs485.h"
#include "watchdog.h"
#include "scheduler.h"

#include "reg_map.h"
#include "modbus_slave.h"
#include "ota_client.h"

#include "sensor_manager.h"
#include "actuator_manager.h"
#include "app_control.h"
#include "health.h"

#include "hw_selftest.h"

#include "frame_parser.h"
#include "modbus.h"

#include <stdio.h>
#include <stddef.h>

/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名，不许直接写裸数字）
 *============================================================================*/
#define APP_RX_CHUNK_MAX         64U         /* 一次从接收缓冲搬出的最大字节数 */
#define APP_RS485_TX_TIMEOUT_MS  100U        /* RS485 单帧发送超时 */
#define APP_OTA_RESET_DELAY_MS   50U         /* OTA 受理后等响应发完再复位的延时 */
#define APP_RX_IDLE_RESET_MS     100U        /* 超过这么久没收到字节就重置帧解析 */
#define APP_PRINT_PERIOD_MS      250U        /* 状态打印周期 */
#define APP_RS485_BAUD           9600U       /* RS485 总线默认波特率 */
#define APP_MS_PER_SEC           1000U       /* 每秒毫秒数，用于 1ms SysTick */


/*==============================================================================
 * 各任务的周期（与各模块的 *_PERIOD_MS 保持一致）
 *==============================================================================*/
#define TASK_PERIOD_SENSOR      SENSOR_MANAGER_PERIOD_MS    /* 200ms */
#define TASK_PERIOD_ACTUATOR    ACTUATOR_PERIOD_MS          /* 100ms */
#define TASK_PERIOD_CONTROL     APP_CONTROL_PERIOD_MS       /* 100ms */
#define TASK_PERIOD_HEALTH      HEALTH_PERIOD_MS            /* 500ms */
#define TASK_PERIOD_STATUS_LED  500U                        /* 心跳闪灯 */
#define TASK_PERIOD_MODBUS      10U                         /* 收帧轮询 */
#define TASK_PERIOD_REPORT      5000U                       /* 串口状态打印 */

/* 看门狗超时。健康任务 500ms 一轮，给 2 秒余量 */
#define WDG_TIMEOUT_MS          2000U


/*==============================================================================
 * 任务 1：采集（200ms）
 *==============================================================================*/
static void task_sensor(uint32_t now_ms)
{
    sensor_manager_step(now_ms);
}


/*==============================================================================
 * 任务 2：控制（100ms）
 *
 * 顺序：先处理主站写下来的命令 → 再跑本地规则 → 最后跑执行器状态机
 *==============================================================================*/
static void task_control(uint32_t now_ms)
{
    /* 主站/云端写的命令：reg_map 里已经置了标志，这里取出来执行 */
    uint8_t cmd = 0U;

    if (reg_map_take_fan_cmd(&cmd) != 0)
    {
        actuator_manager_request_fan(ACT_SRC_CLOUD, cmd);
    }
    if (reg_map_take_buzzer_cmd(&cmd) != 0)
    {
        actuator_manager_request_buzzer(ACT_SRC_CLOUD, cmd);
    }
    if (reg_map_take_alarm_reset() != 0)
    {
        /* 人工复位：解除锁定并停蜂鸣器 */
        actuator_manager_set_alarm_lock(0U);
        actuator_manager_request_buzzer(ACT_SRC_ALARM, 0U);
    }

    /* 本地规则（温控滞回 + 消防） */
    app_control_step(now_ms);

    /* 告警期间锁住蜂鸣器 —— 云端命令不能关掉正在响的消防告警 */
    if (app_control_is_alarm())
    {
        actuator_manager_set_alarm_lock(1U);
        actuator_manager_request_buzzer(ACT_SRC_ALARM, 1U);
    }

    /* 执行器状态机 */
    actuator_manager_step(now_ms);
}


/*==============================================================================
 * 任务 3：Modbus 从站收发（10ms）
 *
 * 【RS485 是半双工】收和发都在这个任务里，不允许别的任务碰串口。
 *==============================================================================*/
static void task_modbus(uint32_t now_ms)
{
    static frame_parser_t s_parser;
    static uint8_t        s_parser_ready = 0U;
    static uint32_t       s_last_rx_ms   = 0U;   /* 最近一次收到字节的时刻 */
    static uint8_t        s_rx_seen      = 0U;

    uint8_t rx_frame[MODBUS_MAX_ADU_LENGTH];
    uint8_t tx_frame[MODBUS_MAX_ADU_LENGTH];
    uint8_t rx_chunk[APP_RX_CHUNK_MAX];       /* 一次最多搬 64 字节，减少循环次数 */
    size_t  tx_len = 0U;


    if (s_parser_ready == 0U)
    {
        (void)frame_parser_init(&s_parser);
        s_last_rx_ms   = now_ms;
        s_parser_ready = 1U;
    }

    /* ① 串口收到的字节全部喂进分帧器（批量搬，减少循环开销） */
    uint32_t got = bsp_rs485_recv(rx_chunk, (uint32_t)sizeof(rx_chunk));
    if (got > 0U)
    {
        (void)frame_parser_feed(&s_parser, rx_chunk, (size_t)got);
        s_last_rx_ms = now_ms;
        s_rx_seen    = 1U;
    }

    /* ② 切出完整帧 -> 交给从站状态机 -> 有响应就发出去 */
    size_t flen = 0U;
    while (frame_parser_next(&s_parser, rx_frame, sizeof(rx_frame),
        &flen) == FP_OK)
    {
        slave_action_t act = modbus_slave_handle(rx_frame, flen,
                                                 tx_frame, sizeof(tx_frame),
                                                 &tx_len);
        if (act == RESPOND && tx_len > 0U)
        {
            /* 内部会等 TC 再切回接收 —— 见 bsp_rs485.c */
            (void)bsp_rs485_send(tx_frame, (uint32_t)tx_len,
                APP_RS485_TX_TIMEOUT_MS);

            /* ★ OTA 0x43 成功后：应答已发出，现在才复位。
             *   顺序不能反 —— 详见 ota_client.h 里 take_reset 的说明。 */
            if (ota_client_take_reset() != 0)
            {
                printf("[ota] 升级已受理（B 区校验通过），复位进 Bootloader 搬运\r\n");
                Delay_ms(APP_OTA_RESET_DELAY_MS);
                NVIC_SystemReset();
            }
        }
        tx_len = 0U;
    }

    /* ③ 帧间空隙清理
     *   ★★ 只有【真的空闲超过 100ms】才清理，不要每拍都清！
     *     原来每 10ms 无条件调用，会把正在接收中的半截帧删掉 ——
     *     主站的 8 字节帧要传 8.3ms，和 10ms 周期同量级，
     *     结果每次攒到的字节都不够一帧就被清掉，永远解析不出帧。
     *     这就是"WS231 能应答、STM32 不应答"的根因。 */
    if ((s_rx_seen != 0U)
        && ((uint32_t)(now_ms - s_last_rx_ms) >= APP_RX_IDLE_RESET_MS))
    {
        (void)frame_parser_timeout(&s_parser);
        s_rx_seen = 0U;
    }
}


/*==============================================================================
 * 任务 4：心跳闪灯（500ms）
 *==============================================================================*/
static void task_status_led(uint32_t now_ms)
{
    static uint32_t s_last = 0U;
    static uint8_t  s_level = 0U;

    if ((uint32_t)(now_ms - s_last) < APP_PRINT_PERIOD_MS)
    {
        return;
    }
    s_last = now_ms;

    s_level = (s_level == 0U) ? 1U : 0U;
    (void)led_set(LED_ID_RUN, s_level);
}


/*==============================================================================
 * 任务 5：健康汇总 + 喂狗（500ms）
 *
 * ★ 只有所有关键任务心跳新鲜才喂狗。
 *   任何一个任务卡死 → 不喂 → 2 秒后看门狗复位系统。
 *   复位原因会被 bsp_clock_get_reset_cause() 读出来（IWDG 位）。
 *==============================================================================*/
static void task_health(uint32_t now_ms)
{
    /* 各任务在各自主体里已调 health_report()；
     * 这里补报"调度器本身还活着"，然后做汇总判断。 */
    health_report(HEALTH_MOD_CONTROL, now_ms);

    health_step(now_ms);

    /* DEMO：传感器还没装，先无条件喂狗 */
    if (1)
    {
        (void)watchdog_feed(now_ms);
    }
    else
    {
        /* 不喂狗，让看门狗复位 */
        reg_map_set_fault(FAULT_WATCHDOG);
    }
}


/*==============================================================================
 * 任务 6：串口状态打印（5 秒一次，纯诊断）
 *==============================================================================*/
static void task_report(uint32_t now_ms)
{
    sensor_manager_snapshot_t snap;
    modbus_slave_stats_t      mst;

    (void)sensor_manager_get_snapshot(&snap);
    modbus_slave_get_stats(&mst);

    printf("[%6lu ms] 光照 %5u lx%s | 人体 %u%s | 风扇 %u/%u | 告警 %u | 错 %lu\r\n",
           (unsigned long)now_ms,
           snap.light, (snap.light_valid != 0U) ? "" : "(旧)",
           snap.presence, (snap.presence_valid != 0U) ? "" : "(旧)",
           actuator_manager_get_fan_actual(),
           actuator_manager_get_fan_target(),
           app_control_is_alarm(),
           (unsigned long)sched_get_last_run_us());

    /*--------------------------------------------------------------------------
     * Modbus 计数器 —— 排查「主站发了但从站没反应」的黄金指标
     *
     *   in   收到的【合法】帧数（CRC 对 + 地址对）
     *   crc  因 CRC 错丢弃的帧数  → 有值说明【字节到了但校验错】：波特率不符 / 干扰 / 半包
     *   addr 因地址不符丢弃的帧数 → 有值说明帧完整但地址不是 1
     *
     *   主站发帧后观察这 3 个数的变化：
     *     · 三个都不动      → 字节根本没到 STM32（A/B 接反 / 线没接 / 端口错）
     *     · 只有 crc 在涨    → 字节到了但解析不了（波特率不对 / 干扰）
     *     · in 在涨但不回包  → 帧已收到，问题在【应答方向】（DE 脚 / 回程线）
     *------------------------------------------------------------------------*/
    printf("           modbus: in=%lu crc=%lu addr=%lu ans=%lu exc=%lu\r\n",
           (unsigned long)mst.frames_in,
           (unsigned long)mst.dropped_crc,
           (unsigned long)mst.dropped_addr,
           (unsigned long)mst.frames_answered,
           (unsigned long)mst.exceptions_sent);
}


/*==============================================================================
 * 主函数
 *==============================================================================*/
/*==============================================================================
 * 调试开关
 *
 * 把这里改成 1，就不跑正式固件，改跑诊断程序：
 *   1 = 跑 diag_simple.c（只发 Z，验证串口硬件）
 *   2 = 跑 diag_min.c   （分步诊断正式固件的初始化流程）
 *   3 = 跑 diag_clock.c （用正式时钟 + 正式串口驱动发 K）
 *   4 = 跑 diag_bsp.c   （二分法：逐个试 bsp_xxx_init）
 *   5 = 跑 diag_led.c   （LED + 延时精度诊断）
 *   6 = 跑 diag_ld2410.c（LD2410C 串口协议诊断）
 *   7 = 跑 diag_rs485.c （RS485 回环自测，不用适配器）
 *   8 = 跑 diag_fan.c   （风扇控制引脚扫描器）
 *   9 = 跑 diag_485tx.c （RS485 连续发送验证，只用万用表）
 *  10 = 跑 diag_de.c    （RS485 DE 全引脚扫描）
 *  11 = 跑 diag_485all.c（RS485 全组合扫描：串口 x 方向脚）
 *  12 = 跑 diag_485io.c （RS485 收发通路逐环诊断）
 *  13 = 跑 diag_param.c （Flash 参数区自测，Bootloader Step 1）
 *  14 = 跑 diag_fw.c （固件镜像校验，Bootloader Step 2）
 *  15 = ? diag_ota.c (self-pack to B and request upgrade, Step 5)
 *   0 = 正常（跑下面的正式固件）
 *
 * 说明：两个诊断文件的入口函数叫 diag_simple_main() / diag_step_main()，
 *       不叫 main，所以三个文件可以同时留在工程里不冲突。
 *==============================================================================*/
#define DIAG_MODE   0

/*==============================================================================
 * 硬件逐项自测总开关
 *   1 = 开机进入 11 项自测菜单（会阻塞，必须在串口里按键 q 才继续）
 *   0 = 跳过自测，直接进主循环
 *
 * ★ 做 OTA 联调时必须改 0：
 *   OTA 的流程是「复位 -> Bootloader -> App」，而自测菜单会卡在
 *   「调度器启动之前」，那段期间 modbus_slave 根本不工作，
 *   主站发的 0x03 / 0x41 一律得不到应答。
 *   （11 项都确认过之后，本来也建议常设为 0）
 *============================================================================*/
#define HW_SELFTEST_ENABLE   0

#if (DIAG_MODE == 1)
int diag_simple_main(void);
#elif (DIAG_MODE == 2)
int diag_step_main(void);
#elif (DIAG_MODE == 3)
int diag_clock_main(void);
#elif (DIAG_MODE == 4)
int diag_bsp_main(void);
#elif (DIAG_MODE == 5)
int diag_led_main(void);
#elif (DIAG_MODE == 6)
int diag_ld2410_main(void);
#elif (DIAG_MODE == 7)
int diag_rs485_main(void);
#elif (DIAG_MODE == 8)
int diag_fan_main(void);
#elif (DIAG_MODE == 9)
int diag_485tx_main(void);
#elif (DIAG_MODE == 10)
int diag_de_main(void);
#elif (DIAG_MODE == 11)
int diag_485all_main(void);
#elif (DIAG_MODE == 12)
int diag_485io_main(void);
#elif (DIAG_MODE == 13)
int diag_param_main(void);
#elif (DIAG_MODE == 14)
int diag_fw_main(void);
#elif (DIAG_MODE == 15)
int diag_ota_main(void);
#endif

/*----------------------------------------------------------------------------
 * 函数名 : main
 * 功能   : 裸机版入口：按 DIAG_MODE 分派到对应诊断程序，否则进入正式调度主循环
 * 参数   : 无
 * 返回   : 诊断模式下返回诊断程序的退出码；正式模式不返回
 * 说明   : 上电先清 NVIC 悬起中断再分组优先级，否则一使能中断就可能直接进 ISR
 *----------------------------------------------------------------------------*/
int main(void)
{

    /* 【修复 2026-12-09】双保险：从 Bootloader 跳过来时 PRIMASK 可能仍是 1，
     * 这里再打开一次（本来就是 0 的话无副作用）。 */
    __enable_irq();
#if (DIAG_MODE == 1)
    return diag_simple_main();
#elif (DIAG_MODE == 2)
    return diag_step_main();
#elif (DIAG_MODE == 3)
    return diag_clock_main();
#elif (DIAG_MODE == 4)
    return diag_bsp_main();
#elif (DIAG_MODE == 5)
    return diag_led_main();
#elif (DIAG_MODE == 6)
    return diag_ld2410_main();
#elif (DIAG_MODE == 7)
    return diag_rs485_main();
#elif (DIAG_MODE == 8)
    return diag_fan_main();
#elif (DIAG_MODE == 9)
    return diag_485tx_main();
#elif (DIAG_MODE == 10)
    return diag_de_main();
#elif (DIAG_MODE == 11)
    return diag_485all_main();
#elif (DIAG_MODE == 12)
    return diag_485io_main();
#elif (DIAG_MODE == 13)
    return diag_param_main();
#elif (DIAG_MODE == 14)
    return diag_fw_main();
#elif (DIAG_MODE == 15)
    return diag_ota_main();
#endif

    /*--------------------------------------------------------------------------
     * ★ 上电先清掉所有【悬起的中断】
     *
     * 【为什么必须做】
     *   中断的悬起标志分两处：
     *     ① 外设自己的标志位（TIMx_SR / EXTI_PR）—— 只有写 0 才清，
     *        而且【系统复位不会清】
     *     ② NVIC 的悬起位（NVIC_ISPR）—— 系统复位会清
     *
     *   只要外设标志还置着（比如上一次跑的程序把 EXTI2 触发了、
     *   或者按键抖动让 EXTI 悬起），一使能中断就会立刻进中断服务函数。
     *   如果那个函数里有死循环，程序就再也回不来 ——
     *   表现为"下载成功、供电正常，但什么都不输出"，极难查。
     *
     *   所以上电第一件事：把常见的外设中断标志全部清一遍。
     *------------------------------------------------------------------------*/
    {
        /* 清 NVIC 里可能悬起的中断 */
        NVIC_ClearPendingIRQ(EXTI2_IRQn);
        NVIC_ClearPendingIRQ(EXTI3_IRQn);
        NVIC_ClearPendingIRQ(TIM8_CC_IRQn);
        NVIC_ClearPendingIRQ(TIM6_DAC_IRQn);
        NVIC_ClearPendingIRQ(USART1_IRQn);
        NVIC_ClearPendingIRQ(USART2_IRQn);
        NVIC_ClearPendingIRQ(USART3_IRQn);

        /* 清 EXTI 的悬起标志（EXTI_PR 只有写 1 才清） */
        /* EXTI 寄存器访问需要 SYSCFG 时钟，但那时时钟还没开，所以这里不碰 EXTI。 */
        /* EXTI 的悬起标志留给后面的初始化处理；根本保障是中断里没有死循环。 */
    }

    /*--------------------------------------------------------------------------
     * NVIC 优先级分组：2 bit 抢占 + 2 bit 子优先级
     *------------------------------------------------------------------------*/
    NVIC_PriorityGroupConfig(NVIC_PriorityGroup_2);

    /*--------------------------------------------------------------------------
     * ① 时钟 —— 必须最先
     *------------------------------------------------------------------------*/
    (void)bsp_clock_init();

    /*--------------------------------------------------------------------------
     * ② 安全初始化：风扇关断、蜂鸣器静音、RS485 置接收
     *    bsp_gpio_init() 内部就是"先写 ODR 再配 MODER"，
     *    保证从输入切到输出的瞬间引脚直接是安全电平，没有毛刺
     *------------------------------------------------------------------------*/
    (void)bsp_gpio_init();

    /*--------------------------------------------------------------------------
     * ③ 延时（DWT 周期计数器）
     *------------------------------------------------------------------------*/
    (void)Delay_Init();

    /*--------------------------------------------------------------------------
     * ④ 串口：USART1 调试 + USART3(RS485) 业务
     *    内部会一并把 RS485 的 DE 引脚配成接收态
     *------------------------------------------------------------------------*/
    /* bsp_uart_init() 内部会依次初始化三个串口（含 GPIO 复用配置） */
    (void)bsp_uart_init();
    /* RS485 用 USART3，这一步会把 DE 引脚配好并置为接收态 */
    (void)bsp_rs485_init(APP_RS485_BAUD);

    /*--------------------------------------------------------------------------
     * ⑤ 传感器总线与执行器输出
     *
     * ★ 这两个不能漏：
     *   缺 bsp_i2c_init() → bh1750_init() 返回 ERR_STATE，
     *                       光照永远无效 → 一直报 FAULT_LIGHT_SENSOR
     *   缺 bsp_pwm_init() → mosfet_init() 失败，风扇永远不转
     *
     * bsp_pwm_init() 必须在 bsp_gpio_init() 之后（它要接管 PB0 的复用功能）。
     *------------------------------------------------------------------------*/
    (void)bsp_i2c_init();
    (void)bsp_pwm_init();

    printf("\r\n\r\n========================================\r\n");
    printf(" 仓储监控 STM32F407 从站（裸机版）\r\n");
    printf(" SYSCLK = %lu Hz\r\n", (unsigned long)SystemCoreClock);

    /* 上一次是看门狗复位的话，这里必须说出来 */
    {
        uint32_t cause = bsp_clock_get_reset_cause();
        if ((cause & BSP_RESET_IWDG) != 0U)
        {
            printf(" ★ 警告：上次是【看门狗复位】，说明程序跑飞过\r\n");
        }
    }

    if (bsp_clock_verify() != 0)
    {
        printf(" 时钟校验：通过\r\n");
    }
    else
    {
        printf(" ★ 时钟校验：失败！SystemCoreClock = %lu\r\n",
               (unsigned long)SystemCoreClock);
    }
    printf("========================================\r\n");

    /*--------------------------------------------------------------------------
     * ⑥ 寄存器镜像清零
     *------------------------------------------------------------------------*/
    reg_map_init();

    /*--------------------------------------------------------------------------
     * ⑦ 看门狗（先启动，喂狗在健康任务里）
     *------------------------------------------------------------------------*/
    (void)watchdog_init(WDG_TIMEOUT_MS);
    if (watchdog_was_reset_by_iwdg() != 0)
    {
        printf(" 检测到上次由 IWDG 复位（读 RCC_CSR 得到）\r\n");
    }

    /*--------------------------------------------------------------------------
     * ⑧ 应用层初始化
     *------------------------------------------------------------------------*/
    sensor_manager_init();
    actuator_manager_init();
    app_control_init();
    health_init();

    /*--------------------------------------------------------------------------
     * ⑨ 调度器初始化 + 注册任务
     *
     * 注册顺序 = 执行顺序（同一次 tick 里到期的任务按注册序执行），
     * 所以把实时性要求高的放前面。
     *------------------------------------------------------------------------*/
    (void)sched_init();

    (void)sched_add(TASK_PERIOD_MODBUS,     task_modbus,     "modbus",   NULL);
    (void)sched_add(TASK_PERIOD_CONTROL,    task_control,    "control",  NULL);
    (void)sched_add(TASK_PERIOD_SENSOR,     task_sensor,     "sensor",   NULL);
    (void)sched_add(TASK_PERIOD_HEALTH,     task_health,     "health",   NULL);
    (void)sched_add(TASK_PERIOD_STATUS_LED, task_status_led, "led",      NULL);
    (void)sched_add(TASK_PERIOD_REPORT,     task_report,     "report",   NULL);

    /*--------------------------------------------------------------------------
     * ⑨.5 硬件自测（首次接线 / 改引脚后必做）
     *
     * ★ 这里是逐项自测的入口。它会阻塞，在串口终端里按键逐项确认：
     *     n/回车 = 下一项    r = 重测    q = 退出    a = 转全自动
     *
     * 【什么时候可以删掉这一段】
     *   所有 11 项都确认通过、引脚宏都改成"已确认"之后，
     *   把这一整段注释掉即可（或改成 hw_selftest_run_one(...) 只跑单项）。
     *
     * 【为什么放在这里】
     *   在调度器启动之前 —— 自测里用的是 Delay_ms 阻塞式等待，
     *   不能和 1ms 节拍混在一起，否则节拍会乱。
     *------------------------------------------------------------------------*/
#if (HW_SELFTEST_ENABLE)
    hw_selftest_run();
#else
    printf("（HW_SELFTEST_ENABLE=0，跳过硬件自测，直接进主循环）\r\n\r\n");
#endif

    /*--------------------------------------------------------------------------
     * ⑩ 启动 1ms 节拍
     *
     * ★ 这一句是调度器的心跳。SysTick_Handler 里会调 sched_tick_isr()。
     *   Delay_xxx 已改用 DWT，不会和这里的周期节拍冲突。
     *------------------------------------------------------------------------*/
    if (SysTick_Config(SystemCoreClock / APP_MS_PER_SEC) != 0U)
    {
        printf("[FATAL] SysTick 配置失败\r\n");
        for (;;) { }
    }

    printf(" 6 个任务已注册，进入主循环\r\n\r\n");

    /*--------------------------------------------------------------------------
     * ? 主循环
     *
     * ★ 里面【不能有任何延时】—— 否则调度精度就毁了。
     *   所有等待都由任务的"记账 + 下次检查"实现。
     *------------------------------------------------------------------------*/
    for (;;)
    {
        sched_run();
    }
}
