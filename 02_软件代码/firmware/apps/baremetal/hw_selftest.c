/*==============================================================================
 * hw_selftest.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 硬件逐模块自测（交互式，靠串口打印引导人工判读）
 * Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/baremetal/
 * 作用：硬件逐模块自测（交互式，靠串口打印引导人工判读）
 *
 * 【为什么需要它】
 *   编译链接通过 != 硬件能工作。引脚接错、器件没接、有效电平反了 ——
 *   这些都不会报编译错误，只表现为"功能不动"，而且现象和"接线错"完全一样。
 *   所以上电第一步就逐项自测，把问题范围一层层缩小。
 *
 * 【怎么用】
 *   main() 里在调度器启动之前调 hw_selftest_run()，会阻塞等按键。
 *
 *   串口终端（115200 8N1）里按键：
 *       n / 回车 = 下一项
 *       r        = 重测当前项
 *       1~9, 0   = 跳到指定项（0 = 第 10 项）
 *       a        = 从当前项开始全自动跑完
 *       q        = 退出自测，进主循环
 *
 * 【设计原则】
 *   1) 需要人看的项，只打印"你应该看到什么"，不自作主张替你判
 *   2) 能自动判的（时钟 / I2C 扫描 / PWM）就自动判，给明确 PASS/FAIL
 *   3) 猜的引脚给"候选列表 + 轮询试法"，一次烧录就能试出来
 *   4) 看门狗那项会真的复位，提前警告
 *==============================================================================*/

#include "hw_selftest.h"

#include "bsp_clock.h"
#include "bsp_gpio.h"
#include "bsp_i2c.h"
#include "bsp_pwm.h"
#include "bsp_rs485.h"
#include "bsp_uart.h"
#include "watchdog.h"
#include "mcu_tick.h"

#include "bh1750.h"
#include "buzzer.h"
#include "ld2410c.h"
#include "led.h"

#include "stm32f4xx.h"

#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>


/*==============================================================================
 * 配置
 *==============================================================================*/
#define ST_IDLE_MS      20U     /* 单项测试里的轮询间隔 */


/*==============================================================================
 * 统计
 *==============================================================================*/
static uint16_t s_pass;     /* 自动 PASS */
static uint16_t s_fail;     /* 自动 FAIL */
static uint16_t s_manual;   /* 需人工判读 */


/*==============================================================================
 * 内部辅助
 *==============================================================================*/

static void st_line(void)
{
    printf("----------------------------------------\r\n");
}

static void st_begin(const char *title, const char *how)
{
    printf("\r\n");
    st_line();
    printf(" %s\r\n", title);
    st_line();
    if (how != NULL)
    {
        printf(" %s\r\n", how);
    }
}

static void st_auto(int ok, const char *what)
{
    if (ok != 0)
    {
        s_pass++;
        printf("  [PASS] %s\r\n", what);
    }
    else
    {
        s_fail++;
        printf("  [FAIL] %s\r\n", what);
    }
}

static void st_human(const char *what)
{
    s_manual++;
    printf("  [人工判读] %s\r\n", what);
}

static void st_prompt_next(void)
{
    printf("\r\n  >>> 按 n + 回车 继续，r 重测，q 退出\r\n");
}

/*------------------------------------------------------------------------------
 * 等按键（同时闪运行灯，表示"程序没死，在等你"）
 * timeout_ms = 0 表示不限时
 *------------------------------------------------------------------------------*/
/*==============================================================================
 * ★ st_idle()：延时 + 自动喂狗
 *
 * 【为什么必须有这个函数】
 *   自测是在【看门狗已经启动、但调度器还没跑】的时候执行的，
 *   所以没有任何后台任务在喂狗。
 *
 *   自测里到处是 500ms / 1000ms / 2500ms 的延时，
 *   只要累计超过看门狗超时（2000ms），板子就会 IWDG 复位 ——
 *   表现为"测到一半突然从头开始，还提示上次是看门狗复位"。
 *
 * 【用法】
 *   自测代码里【不要直接调 Delay_ms()】，一律用 st_idle()：
 *       st_idle(1000U);      // 延时 1 秒，同时喂狗
 *
 *   这样就不会漏。今天的第 8 项（PWM 占空比扫描，每档 1 秒 × 5 档）
 *   和第 3 项（风扇，单次 2500ms）都是踩了这个坑。
 *==============================================================================*/
/* ★ 喂狗的最大间隔。
 *
 * 【为什么需要"切块"】
 *   IWDG 用的是内部 LSI（标称 32kHz，实际范围 17~47kHz）。
 *   watchdog_init(2000) 是按 32kHz 算重装值的，
 *   LSI 偏快时实际超时会【明显变短】：
 *       设定 2000ms  →  LSI 约 47kHz 时实际只有约 1362ms
 *
 *   所以"喂一次狗然后延时 1500ms"是危险的 ——
 *   延时还没结束，看门狗就到点了（第 4 项风扇就是这样被咬复位的）。
 *
 *   正确做法：把长延时【切成小块】，每块之间喂一次狗。
 *   下面取 500ms 一块，即使实际超时约 1362ms，间隔也绰绰有余。 */
#define ST_IDLE_CHUNK_MS    500U

static void st_idle(uint32_t ms)
{
    while (ms > ST_IDLE_CHUNK_MS)
    {
        watchdog_kick();
        Delay_ms(ST_IDLE_CHUNK_MS);
        ms -= ST_IDLE_CHUNK_MS;
    }
    watchdog_kick();
    if (ms > 0U)
    {
        Delay_ms(ms);
    }
}


static uint8_t st_wait_key(uint32_t timeout_ms)
{
    uint8_t  ch = 0U;
    uint32_t waited = 0U;
    uint8_t  blink = 0U;

    for (;;)
    {
        /* ★ 注意返回值语义：bsp_uart_read_byte() 成功时返回 BSP_UART_OK（= 0），
         *   不是 1！原写法 `== 1` 永远不成立，导致收到的按键全被丢弃，
         *   表现为"按 n 没反应、自测一项都进不去"。 */
        if (bsp_uart_read_byte(BSP_UART_DEBUG, &ch) == BSP_UART_OK)
        {
            return ch;
        }
        if (timeout_ms > 0U && waited >= timeout_ms)
        {
            return 0U;
        }
        /* ★ 自测是【阻塞等待按键】的。而看门狗在自测之前就已经启动了
         *   （main.c 的 watchdog_init(2000)），此刻调度器还没跑、
         *   health 任务还没机会喂狗 —— 不在这里喂，2 秒就 IWDG 复位，
         *   表现为"板子每 2 秒重启一次，自测永远做不完"。
         *
         *   kick 放"每次空闲等待"里，既不影响自测逻辑，也保证
         *   只要自测还在跑，就不会被看门狗打断。 */
        st_idle(ST_IDLE_MS);        /* = 喂狗 + 延时，见函数上方说明 */
        waited += ST_IDLE_MS;

        if ((waited % 500U) == 0U)
        {
            blink = (blink == 0U) ? 1U : 0U;
            (void)led_set(LED_ID_RUN, blink);
        }
    }
}


/*==============================================================================
 * 第 1 项：系统时钟 + 复位原因
 *==============================================================================*/
static void test_clock(void)
{
    uint32_t cause;

    st_begin("第 1 项 系统时钟与复位原因", "全自动判定");

    printf("  SystemCoreClock = %lu Hz\r\n", (unsigned long)SystemCoreClock);
    printf("  期望            = %lu Hz\r\n", (unsigned long)BSP_TARGET_SYSCLK_HZ);

    st_auto(SystemCoreClock == BSP_TARGET_SYSCLK_HZ, "主频是 168MHz");
    st_auto(bsp_clock_verify() != 0, "时钟校验通过（APB1 分频 >= 4）");

    cause = bsp_clock_get_reset_cause();
    printf("\r\n  复位原因 = 0x%02lX  ", (unsigned long)cause);
    if ((cause & BSP_RESET_POWER_ON) != 0U)
    {
        printf("上电复位 ");
    }
    if ((cause & BSP_RESET_PIN)      != 0U)
    {
        printf("复位引脚 ");
    }
    if ((cause & BSP_RESET_SOFTWARE) != 0U)
    {
        printf("软件复位 ");
    }
    if ((cause & BSP_RESET_IWDG)     != 0U)
    {
        printf("【看门狗复位】 ");
    }
    if ((cause & BSP_RESET_WWDG)     != 0U)
    {
        printf("窗口看门狗 ");
    }
    printf("\r\n");

    if ((cause & BSP_RESET_IWDG) != 0U)
    {
        printf("  上次是被看门狗救回来的 —— 说明程序跑飞过。\r\n");
        printf("  如果反复出现，先查有没有死循环、有没有任务被卡住。\r\n");
    }
    else
    {
        printf("  没有看门狗复位记录，上电是干净的。\r\n");
    }

    printf("\r\n  【结论】时钟不对的话串口波特率会偏差，后面全都不可信。\r\n");
    printf("          这一项 FAIL 就先别往下测。\r\n");
}


/*==============================================================================
 * 第 2 项：板载 LED
 *==============================================================================*/
static void test_led(void)
{
    st_begin("第 2 项 板载 LED（PF9 / PF10）", "会依次点亮，请用眼睛看");

    printf("  PF9  运行灯：点亮 1 秒\r\n");
    (void)led_on(LED_ID_RUN);
    st_idle(1000);
    (void)led_off(LED_ID_RUN);
    st_idle(300);

    printf("  PF10 故障灯：点亮 1 秒\r\n");
    (void)led_on(LED_ID_FAULT);
    st_idle(1000);
    (void)led_off(LED_ID_FAULT);
    st_idle(300);

    printf("  两颗一起闪 5 次\r\n");
    for (uint8_t i = 0U; i < 5U; i++)
    {
        (void)led_on(LED_ID_RUN);
        (void)led_on(LED_ID_FAULT);
        st_idle(200);
        (void)led_off(LED_ID_RUN);
        (void)led_off(LED_ID_FAULT);
        st_idle(200);
    }

    printf("\r\n  现在读引脚真实电平（灯都灭）：\r\n");
    printf("    PF9  = %u    PF10 = %u\r\n",
           (unsigned)bsp_gpio_led_get(BSP_LED_RUN),
           (unsigned)bsp_gpio_led_get(BSP_LED_FAULT));

    st_human("两颗灯都闪了吗？");

    printf("\r\n  【不亮怎么办】\r\n");
    printf("    1) 万用表量 PF9 对 GND：\r\n");
    printf("       让灯亮时量到 0V   -> 极性正确(BSP_LED_ACTIVE_HIGH=0)，是灯或焊接问题\r\n");
    printf("       让灯亮时量到 3.3V -> 极性反了，把 BSP_LED_ACTIVE_HIGH 改成 1\r\n");
    printf("    2) 量不到电平变化 -> 引脚不是 PF9/PF10，或 GPIO 没配好\r\n");
}


/*==============================================================================
 * 第 3 项：蜂鸣器（引脚待实测）
 *==============================================================================*/
static void test_buzzer(void)
{
    st_begin("第 3 项 蜂鸣器（PF8，原理图已确认）", "会响 3 声，请用耳朵听");

    printf("  当前配置：PF8（经 Q2 S8050 驱动），有效电平 = %u\r\n",
           (unsigned)BSP_BUZZER_ACTIVE_HIGH);

    for (uint8_t i = 0U; i < 3U; i++)
    {
        printf("  第 %u 声...\r\n", (unsigned)(i + 1U));
        (void)buzzer_set(1U);
        st_idle(300);
        (void)buzzer_set(0U);
        st_idle(500);
    }

    printf("\r\n  引脚回读（现在应该是静音态）：PF8 逻辑 = %u\r\n",
           (unsigned)bsp_gpio_buzzer_get());

    st_human("蜂鸣器响了吗？");

    printf("\r\n  【不响怎么办 —— 按顺序排除】\r\n");
    printf("    1) 先确认 GPIO 真的在动：让蜂鸣器响时量 PF8 对 GND\r\n");
    printf("         量到 3.3V -> GPIO 正常，问题在\"引脚不是 PB8\"或蜂鸣器坏\r\n");
    printf("         量到 0V   -> GPIO 没配好\r\n");
    printf("    2) GPIO 正常但不响 -> 换候选引脚（改 bsp_gpio.h 那两行，重编重烧）：\r\n");
    printf("         （原理图已确认是 PF8，一般不用再试别的）\r\n");
    printf("    3) 也可能有效电平反了：BSP_BUZZER_ACTIVE_HIGH 从 1 改成 0\r\n");
}


/*==============================================================================
 * 第 4 项：风扇 MOS（有效电平待实测，注意安全）
 *==============================================================================*/
/*------------------------------------------------------------------------------
 * 第 4 项 风扇 MOS
 *
 * ★ 慢速版：每档停 4 秒，换档前响一声蜂鸣器当"提示音"
 *   这样一边看串口一边看风扇，不会错过。
 *
 * ★ 前置条件（很重要）：
 *   电池电压必须够。12V 风扇在 7.4V 锂电（7.9V）上可能启动困难。
 *   如果直接接电池都转不起来 —— 那是【电源问题】，不是代码问题。
 *------------------------------------------------------------------------------*/
static void test_fan(void)
{
    static const uint8_t steps[6] = { 0U, 100U, 50U, 25U, 75U, 0U };
    static const char   *expect[6] = {
        "静止（全关）",
        "全速转（最大）",
        "明显变慢（约一半）",
        "更慢（约四分之一）",
        "较快（约四分之三）",
        "停止（全关）"
    };

    printf("\r\n");
    st_line();
    printf(" 第 4 项 风扇 MOS（PB0 / TIM3_CH3，慢速版）\r\n");
    st_line();
    printf(" ★ 前置条件（先确认）：\r\n");
    printf("   1) MOS 的 IO/GATE 接 PB0\r\n");
    printf("   2) 电池电压够（12V 风扇建议 >= 12V；7.4V 锂电可能启动困难）\r\n");
    printf("   3) 续流二极管已装（1N5819，负极/环朝电源正极）\r\n\r\n");
    printf(" 当前配置：BSP_PWR_OUT_ACTIVE_HIGH = %u\r\n",
           (unsigned)BSP_PWR_OUT_ACTIVE_HIGH);
    printf(" PWM 频率 = %lu Hz\r\n\r\n", (unsigned long)bsp_pwm_get_freq_hz());

    printf(" ★ 每档停 4 秒，换档时会【嘀一声】提示\r\n");
    printf(" ★ 请盯住风扇，把每档的现象记下来\r\n\r\n");

    for (uint8_t i = 0U; i < 6U; i++)
    {
        printf(" ----------------------------------------\r\n");
        printf(" 【第 %u 档】设 %u%%，应该是：%s\r\n",
               (unsigned)(i + 1U), (unsigned)steps[i], expect[i]);

        (void)bsp_pwm_set_duty(steps[i]);

        /* 换档提示音：短促一声 */
        (void)buzzer_set(1U);
        st_idle(80);
        (void)buzzer_set(0U);

        printf("          回读占空比 = %u%%\r\n", (unsigned)bsp_pwm_get_duty());
        printf("          观察中（4 秒）...\r\n");
        st_idle(4000);
    }

    printf("\r\n  最终回读：占空比 = %u%%，频率 = %lu Hz\r\n",
           (unsigned)bsp_pwm_get_duty(), (unsigned long)bsp_pwm_get_freq_hz());

    st_human("风扇的表现和上面对得上吗？(0%静止 ->100%全速 ->50%变慢 ->25%更慢 ->75%较快 ->0%停)");

    printf("\r\n  【怎么判读】\r\n");
    printf("    符合预期 -> 通过\r\n");
    printf("    0%% 就在转、100%% 反而停 -> 极性反了\r\n");
    printf("        把 bsp_gpio.h 的 BSP_PWR_OUT_ACTIVE_HIGH 从 0 改成 1\r\n");
    printf("    转速完全不随占空比变 -> 信号没到 MOS（检查 IO 线）\r\n");
    printf("    怎么都停不下来 -> 【立刻断电】MOS 可能击穿\r\n");
    printf("    转一下就停 -> 电源带不动（电池电压/内阻问题）\r\n");
    printf("        先做这个测试：风扇【直接】接电池，看能不能持续转\r\n");
}


/*==============================================================================
 * 第 5 项：I2C 总线扫描
 *==============================================================================*/
static void test_i2c_scan(void)
{
    uint8_t  found[16];
    uint32_t count = 0U;
    int      rc;

    st_begin("第 5 项 I2C 总线扫描",
             "全自动判定（BH1750：SCL=PB6 SDA=PB7）");

    printf("  接线：BH1750 VCC->3.3V或5V, GND->GND, SCL->PB6, SDA->PB7, ADDR悬空\r\n\r\n");

    rc = bsp_i2c_scan(found, 16U, &count);
    if (rc != 0)
    {
        st_auto(0, "I2C 扫描本身失败");
        return;
    }

    printf("  扫描结果：找到 %lu 个器件\r\n", (unsigned long)count);
    for (uint32_t i = 0U; i < count && i < 16U; i++)
    {
        printf("    地址 0x%02X", (unsigned)found[i]);
        if (found[i] == 0x23U)
        {
            printf("   <- BH1750（ADDR 悬空/接地）");
        }
        if (found[i] == 0x5CU)
        {
            printf("   <- BH1750（ADDR 接高）");
        }
        printf("\r\n");
    }

    if (count == 0U)
    {
        st_auto(0, "总线上没扫到任何器件");
        printf("\r\n  【排查顺序】\r\n");
        printf("    1) 量 BH1750 的 VCC 对 GND 有没有电压\r\n");
        printf("    2) 量 SCL/SDA 对 VCC 的电压 —— 正常接近 VCC（被上拉）\r\n");
        printf("       如果是 0V，说明线接反了或短路\r\n");
        printf("    3) 确认 SCL->PB6、SDA->PB7 没搞反\r\n");
        printf("       最省事的办法：SCL 和 SDA 直接对调试一次\r\n");
        printf("    4) 换一个模块试（排除器件本身坏）\r\n");
    }
    else
    {
        int has_23 = 0;
        int has_5c = 0;
        for (uint32_t i = 0U; i < count; i++)
        {
            if (found[i] == 0x23U)
            {
                has_23 = 1;
            }
            if (found[i] == 0x5CU)
            {
                has_5c = 1;
            }
        }
        st_auto(has_23 || has_5c, "扫到了 BH1750");

        if (has_5c && !has_23)
        {
            printf("\r\n  器件在 0x5C，不是 0x23。\r\n");
            printf("  把 bh1750.h 里 BH1750_I2C_ADDR 从 0x23 改成 0x5C\r\n");
        }
        else if (has_23)
        {
            printf("\r\n  地址 0x23 正确，不用改\r\n");
        }
    }
}


/*==============================================================================
 * 第 6 项：BH1750 光照读数
 *==============================================================================*/
static void test_bh1750(void)
{
    static bh1750_t dev;
    int      rc;
    uint16_t lux = 0U;
    uint16_t lo = 0xFFFFU;
    uint16_t hi = 0U;

    st_begin("第 6 项 BH1750 光照读数",
             "每 1 秒打印一次，请用手遮住再用手电照");

    rc = bh1750_init(&dev);
    if (rc != 0)
    {
        st_auto(0, "BH1750 初始化失败");
        printf("    错误码 = %d\r\n", rc);
        printf("    先回第 5 项确认 I2C 上能不能扫到器件。\r\n");
        return;
    }

    st_auto(1, "BH1750 初始化成功");
    printf("    使用地址 0x%02X\r\n", (unsigned)dev.addr);

    printf("\r\n  连续读 8 次，每次间隔约 1 秒：\r\n");
    printf("  （BH1750 高分辨率模式要 180ms 测量时间，驱动内部已等待）\r\n\r\n");
    /* ★★ 这里必须【周期调用 bh1750_poll()】来推进驱动状态机！
     *
     *   驱动的设计是非阻塞状态机：
     *       SETTLING --(等够 180ms)--> READY --(到间隔)--> read_now() --> valid=1
     *   而 bh1750_read() 只是"查询最近的有效值"：
     *       if (dev->valid == 0U) return BH1750_ERR_STATE;   // -3
     *
     *   原写法只调了 init + read、【从不调 poll】，
     *   状态永远停在 SETTLING、valid 永远是 0，所以 8 次全是 -3。
     *
     *   ★ poll 需要一个"毫秒时间"。自测这时 SysTick 还没启动，
     *     所以照 LD2410C 那一项的做法：【自己数时间】。 */
    /* ★ 循环之前先"预热一轮"：让状态机从 SETTLING 走到 READY 并真正读一次。
     *   否则第 1 次必然是 -3（驱动还没产出有效值）。 */
    {
        uint32_t warm;

        for (warm = 0U; warm <= (BH1750_MEASURE_WAIT_MS + 120U); warm += 20U)
        {
            (void)bh1750_poll(&dev, warm);
            watchdog_kick();          /* ★ 等待期间必须喂狗 */
            st_idle(20U);
        }
        (void)bh1750_poll(&dev, warm);
        watchdog_kick();
    }

    for (uint8_t i = 0U; i < 8U; i++)
    {
        uint32_t step;
        uint32_t now;

        /* ① 等一个测量周期，期间持续 poll（poll 自己不阻塞）
         *
         *    ★ watchdog_kick() 不能漏：
         *      这里一停就是 200ms 以上，8 次累计超过 2 秒
         *      就会触发 IWDG 复位（表现为"测到一半板子重启"）。 */
        for (step = 0U; step <= (BH1750_MEASURE_WAIT_MS + 40U); step += 20U)
        {
            now = (uint32_t)(i * 300U) + step;
            (void)bh1750_poll(&dev, now);
            watchdog_kick();
            st_idle(20U);
        }

        /* ② 再 poll 两次，确保状态机走到 READY 并真的读一次 */
        now = (uint32_t)(i * 300U) + BH1750_MEASURE_WAIT_MS + 60U;
        (void)bh1750_poll(&dev, now);
        watchdog_kick();
        st_idle(20U);
        now += 20U;
        (void)bh1750_poll(&dev, now);
        watchdog_kick();

        /* ③ 查询最近的有效值 */
        rc = bh1750_read(&dev, &lux);
        if (rc == 0)
        {
            if (lux < lo)
            {
                lo = lux;
            }
            if (lux > hi)
            {
                hi = lux;
            }
            printf("  第 %u 次: %5u lx   (raw=%u, valid=%u, ok=%lu)\r\n",
                   (unsigned)(i + 1U), (unsigned)lux,
                   (unsigned)dev.raw, (unsigned)bh1750_is_valid(&dev),
                   (unsigned long)dev.ok_count);
        }
        else
        {
            printf("  第 %u 次: 读取失败, 错误码 = %d   (state=%u valid=%u errs=%lu)\r\n",
                   (unsigned)(i + 1U), rc,
                   (unsigned)dev.state, (unsigned)dev.valid,
                   (unsigned long)dev.error_count);
        }
    }

    printf("\r\n  本次范围：最小 %u lx，最大 %u lx\r\n", (unsigned)lo, (unsigned)hi);

    st_auto(hi > 0U, "读到了非零光照值");
    if (hi != lo)
    {
        st_auto(1, "数值有变化（说明真的在测量）");
    }
    else
    {
        printf("  8 次数值完全一样（%u）—— 如果你中途遮过又照过，就不正常\r\n",
               (unsigned)lo);
    }

    st_human("遮住时明显变小、照亮时明显变大？");

    printf("\r\n  【数值不对怎么办】\r\n");
    printf("    一直是 0    -> 看第 5 项扫描结果\r\n");
    printf("    一直不变    -> 测量时间不够，或数据没刷新\r\n");
    printf("    乱跳的大数  -> 可能读到错误数据，看 valid 标志\r\n");
}


/*==============================================================================
 * 第 7 项：LD2410C 人体存在（引脚待实测）
 *==============================================================================*/
static void test_ld2410c(void)
{
    static ld2410c_t dev;
    int      rc;
    uint8_t  saw_high = 0U;
    uint8_t  saw_low  = 0U;

    st_begin("第 7 项 LD2410C 人体存在（OUT 引脚 PB1 是猜的；串口已确认可用）",
             "走到模块前停 5 秒，然后走开等 10 秒");

    printf("  接线：VCC->5V(注意是5V), GND->GND, OUT->PB1\r\n");
    printf("  OUT 千万不要接 PC13/PC14/PC15（备份域引脚）\r\n\r\n");

    rc = ld2410c_init(&dev);
    if (rc != 0)
    {
        st_auto(0, "LD2410C 初始化失败");
        printf("    错误码 = %d\r\n", rc);
        return;
    }
    st_auto(1, "LD2410C 初始化成功");

    printf("\r\n  连续采样 20 秒（每 500ms 一次）：\r\n");
    printf("  格式：原始电平 | 有人=1 | 已持续\r\n\r\n");

    for (uint8_t i = 0U; i < 40U; i++)
    {
        uint32_t now = (uint32_t)i * 500U;
        uint8_t  raw;

        (void)ld2410c_poll(&dev, now);
        raw = ld2410c_get_raw_level(&dev);
        if (raw != 0U) { saw_high = 1U; } else { saw_low = 1U; }

        printf("  t=%2us  原始=%u  有人=%u  持续=%lu ms\r\n",
               (unsigned)((i + 1U) / 2U),
               (unsigned)raw,
               (unsigned)ld2410c_get_presence(&dev),
               (unsigned long)ld2410c_get_presence_ms(&dev, now));

        st_idle(500);
    }

    printf("\r\n  20 秒内：");
    if (saw_high != 0U && saw_low != 0U)
    {
        printf("电平【有变化】\r\n");
        st_auto(1, "OUT 引脚电平会随人走动变化");
    }
    else if (saw_high != 0U)
    {
        printf("电平【一直是高】\r\n");
        printf("  要么你一直站在模块前面，要么引脚接错了\r\n");
    }
    else
    {
        printf("电平【一直是低】\r\n");
        st_auto(0, "OUT 引脚电平一直没变");
    }

    st_human("走近变\"有人=1\"，走开后几秒变\"有人=0\"？");

    printf("\r\n  【引脚不对怎么找】\r\n");
    printf("    1) 先量【模块的 OUT 脚】：人走动时电压应该变（0V <-> 3.3V）\r\n");
    printf("         OUT 脚本身不变 -> 模块问题或没供电（VCC 必须 5V）\r\n");
    printf("         OUT 脚会变、STM32 读不到 -> STM32 侧引脚接错了\r\n");
    printf("    2) 逐个试候选（改 bsp_gpio.h 的 BSP_LD_OUT_PORT/PIN）：\r\n");
    printf("         PB1 -> PB2 -> PC4 -> PC5 -> PA0 -> PE0\r\n");
    printf("    3) 方向反了（走近变 0）-> 改 ld2410c.h 的 LD2410C_OUT_ACTIVE_HIGH\r\n");
    printf("    4) 重要：先量 OUT 的高电平是不是 3.3V。\r\n");
    printf("       如果是 5V，不要直接接 PB1，要加分压或电平转换！\r\n");
}


/*==============================================================================
 * 第 8 项：PWM 频率与占空比
 *==============================================================================*/
static void test_pwm(void)
{
    static const uint8_t duties[6] = { 0U, 25U, 50U, 75U, 100U, 0U };

    st_begin("第 8 项 PWM（PB0 / TIM3_CH3）",
             "有示波器就量 PB0；没有就看风扇转速");

    printf("  配置频率 = %lu Hz（期望 %lu）\r\n",
           (unsigned long)bsp_pwm_get_freq_hz(),
           (unsigned long)BSP_PWM_FREQ_HZ);
    st_auto(bsp_pwm_get_freq_hz() == BSP_PWM_FREQ_HZ, "PWM 频率配置正确（1kHz）");

    printf("\r\n  占空比扫描（每档 1 秒）：\r\n");
    for (uint8_t i = 0U; i < 6U; i++)
    {
        int rc = bsp_pwm_set_duty(duties[i]);
        uint8_t back = bsp_pwm_get_duty();

        printf("    设 %3u%%  ->  回读 %3u%%  (rc=%d)%s\r\n",
               (unsigned)duties[i], (unsigned)back, rc,
               (back == duties[i]) ? "" : "   <- 不一致！");
        st_idle(1000);
    }

    st_auto(bsp_pwm_get_duty() == 0U, "最后能回到 0%（关断）");

    printf("\r\n  【示波器判读】\r\n");
    printf("    量 PB0：应看到 1kHz 方波（周期 1ms）\r\n");
    printf("    极性是 Low（低电平导通），所以看的是【反向】占空比：\r\n");
    printf("       设 100%% -> 波形几乎全低\r\n");
    printf("       设 0%%   -> 波形全高\r\n");

    st_human("有示波器的话，看到 1kHz 方波了吗？");
}


/*==============================================================================
 * DE 引脚候选项
 *
 * 【为什么做成轮询】
 *   DE 引脚是猜的。猜错了的表现和"接线错"完全一样，没法区分。
 *   与其改一次代码烧一次板试一个脚，不如一次把候选全试一遍 ——
 *   你只用万用表盯住 U4 的 DE 脚，看哪个候选项能让它跟着动。
 *==============================================================================*/
typedef struct {
    GPIO_TypeDef *port;
    uint16_t      pin;
    uint32_t      rcc;
    const char   *name;
} de_cand_t;

static const de_cand_t s_de_cand[] = {
    { GPIOB, GPIO_Pin_12, RCC_AHB1Periph_GPIOB, "PB12" },  /* 首选：与 USART3 同侧 */
    { GPIOD, GPIO_Pin_7,  RCC_AHB1Periph_GPIOD, "PD7"  },  /* 次选：多数 F4 板常见 */
    { GPIOA, GPIO_Pin_1,  RCC_AHB1Periph_GPIOA, "PA1"  },
    { GPIOD, GPIO_Pin_4,  RCC_AHB1Periph_GPIOD, "PD4"  },
    { GPIOC, GPIO_Pin_8,  RCC_AHB1Periph_GPIOC, "PC8"  },
};
#define DE_CAND_COUNT (sizeof(s_de_cand) / sizeof(s_de_cand[0]))

static void de_cand_setup(const de_cand_t *c)
{
    GPIO_InitTypeDef gi;

    RCC_AHB1PeriphClockCmd(c->rcc, ENABLE);

    gi.GPIO_Pin   = c->pin;
    gi.GPIO_Mode  = GPIO_Mode_OUT;
    gi.GPIO_OType = GPIO_OType_PP;
    gi.GPIO_Speed = GPIO_Speed_2MHz;
    gi.GPIO_PuPd  = GPIO_PuPd_NOPULL;
    GPIO_Init(c->port, &gi);

    GPIO_ResetBits(c->port, c->pin);    /* 先置接收态（安全） */
}

static void de_cand_toggle(const de_cand_t *c, uint32_t rounds)
{
    for (uint32_t i = 0U; i < rounds; i++)
    {
        GPIO_SetBits(c->port, c->pin);
        st_idle(500);
        GPIO_ResetBits(c->port, c->pin);
        st_idle(500);
    }
}


/*==============================================================================
 * 第 9 项：RS485 方向 DE（全项目最大风险项）
 *
 * 这一项不接总线，只用万用表。
 * 程序逐个翻转候选引脚，哪个能让 U4 的 DE 脚跟着动，哪个就是真 DE 引脚。
 *==============================================================================*/
static void test_rs485_dir(void)
{
    st_begin("第 9 项 RS485 方向 DE（候选引脚轮询，一次烧录试完）",
             "需要万用表；不要接总线");

    printf("  DE 引脚是猜的。猜错的表现和\"接线错\"一模一样，没法区分，\r\n");
    printf("  所以这里一次性把 %u 个候选全试一遍。\r\n\r\n", (unsigned)DE_CAND_COUNT);

    /* ---------- 第 1 步：代码配置的引脚 GPIO 层面活着吗 ---------- */
    printf(" 【第 1 步】确认代码里配置的 DE 引脚（PB12）GPIO 层面是活的\r\n");

    bsp_rs485_set_direction(0U);
    st_idle(200);
    {
        uint8_t rx_logic = bsp_rs485_get_direction();
        uint8_t rx_level = bsp_gpio_rs485_de_level();

        bsp_rs485_set_direction(1U);
        st_idle(200);
        {
            uint8_t tx_logic = bsp_rs485_get_direction();
            uint8_t tx_level = bsp_gpio_rs485_de_level();

            printf("    设接收 -> 逻辑=%u  引脚真实电平=%u\r\n",
                   (unsigned)rx_logic, (unsigned)rx_level);
            printf("    设发送 -> 逻辑=%u  引脚真实电平=%u\r\n",
                   (unsigned)tx_logic, (unsigned)tx_level);

            st_auto(rx_level != tx_level, "配置的 DE 引脚电平会随收/发变化");
        }
    }
    bsp_rs485_set_direction(0U);

    /* ---------- 第 2 步：万用表怎么接 ---------- */
    printf("\r\n 【第 2 步】万用表（关键）\r\n");
    printf("    黑表笔 -> GND\r\n");
    printf("    红表笔 -> U4（板上那个 8 脚小芯片 SP3485）的第 3 脚 DE\r\n");
    printf("    找不到 U4 也可以先量候选引脚本身，\r\n");
    printf("    看哪个会动，再用通断档追线确认它通到 U4 的 DE。\r\n\r\n");

    st_prompt_next();
    (void)st_wait_key(0U);

    /* ---------- 第 3 步：逐个候选翻转 ---------- */
    printf("\r\n 【第 3 步】逐个候选翻转，每个 8 秒（4 秒高 / 4 秒低）\r\n");
    printf("    盯着万用表：哪个能让 DE 脚跟着动，那个就是真 DE 引脚\r\n\r\n");

    for (uint8_t i = 0U; i < (uint8_t)DE_CAND_COUNT; i++)
    {
        const de_cand_t *c = &s_de_cand[i];

        printf("    == 候选 %u/%u : %s ==\r\n",
               (unsigned)(i + 1U), (unsigned)DE_CAND_COUNT, c->name);
        printf("       翻转 8 秒...\r\n");

        de_cand_setup(c);
        de_cand_toggle(c, 8U);
        GPIO_ResetBits(c->port, c->pin);
        printf("       %s 试完，已置回低电平\r\n\r\n", c->name);
    }

    printf("  五个候选都试完了。哪个让 U4 的 DE 脚跟着动，它就是真 DE 引脚。\r\n\r\n");
    printf("  优先级说明：\r\n");
    printf("    PB12  与 USART3(PB10/PB11) 同侧、P3 跳线附近，最合理\r\n");
    printf("    PD7   多数 F4 开发板的常见做法，但和 USART3 不同侧\r\n");
    printf("    PA1 / PD4 / PC8   少数实现的补充候选\r\n\r\n");

    st_human("哪个候选引脚让 U4 的 DE 脚跟着动了？");

    /* ---------- 第 4 步：确认后改哪里 ---------- */
    printf("\r\n 【第 4 步】确认后改这里，然后重编重烧\r\n");
    printf("    firmware/src/bsp/bsp_gpio.h：\r\n");
    printf("      #define BSP_RS485_DE_PORT   GPIOx\r\n");
    printf("      #define BSP_RS485_DE_PIN    GPIO_Pin_n\r\n");
    printf("    顺带确认 bsp_gpio.c 里 bsp_gpio_init() 的时钟使能包含该端口\r\n");
    printf("    （现在是 GPIOB | GPIOD | GPIOF）\r\n\r\n");

    printf(" 【第 5 步】第二重确认（先别接总线）\r\n");
    printf("    1) 量 U4 第 2 脚(RE#) 和第 3 脚(DE) —— 通常短接，应同步变化\r\n");
    printf("    2) A/B 端子悬空，量 A-B 差分电压：\r\n");
    printf("         发送态 -> 约 +2V\r\n");
    printf("         接收态 -> 接近 0V\r\n");
    printf("    3) 这两条都过了，才接 RS485 总线做第 10 项\r\n\r\n");

    printf(" 【为什么不能提前接总线】\r\n");
    printf("    候选脚猜错时，它在以推挽方式乱驱动；\r\n");
    printf("    而真正的 DE 脚浮空导致 SP3485 方向不定，\r\n");
    printf("    会和总线上的其他设备电气冲突。必须先量、后接。\r\n");
}


/*==============================================================================
 * 第 10 项：RS485 收发（需要 PC 配合）
 *==============================================================================*/
static void test_rs485_loop(void)
{
    uint32_t got_total = 0U;

    st_begin("第 10 项 RS485 收发测试", "需要 PC + USB转RS485 配合");

    printf("  请先确认第 9 项（DE 引脚）已经过了。\r\n");
    printf("  否则失败了你也不知道是 DE 的问题还是接线的问题。\r\n\r\n");

    printf("  接线：\r\n");
    printf("    USB转RS485 的 A   ->  STM32 板载 485 端子的 A\r\n");
    printf("    USB转RS485 的 B   ->  STM32 板载 485 端子的 B\r\n");
    printf("    USB转RS485 的 GND ->  STM32 的 GND\r\n");
    printf("    确认 P3 跳线在\"接 485\"的位置（不是接 TTL 排针）\r\n\r\n");

    printf("  本项做两件事：\r\n");
    printf("    1) 被动接收：STM32 只收，把收到的字节按十六进制打印\r\n");
    printf("    2) 主动发送：STM32 发一帧，你用 PC 串口助手看\r\n\r\n");

    st_prompt_next();
    (void)st_wait_key(0U);

    printf("\r\n 【1 被动接收】现在用 PC 端串口助手发任意内容（比如 AAAA）\r\n");
    printf("    参数 9600 8N1。监听 15 秒...\r\n\r\n");

    bsp_rs485_flush_rx();

    for (uint8_t sec = 0U; sec < 15U; sec++)
    {
        uint8_t  buf[64];
        uint32_t n = bsp_rs485_recv(buf, sizeof(buf));

        if (n > 0U)
        {
            printf("    收到 %lu 字节: ", (unsigned long)n);
            for (uint32_t i = 0U; i < n; i++)
            {
                printf("%02X ", (unsigned)buf[i]);
            }
            printf("\r\n");
            got_total += n;
        }
        st_idle(1000);
    }

    if (got_total > 0U)
    {
        st_auto(1, "能收到 PC 发来的数据");
    }
    else
    {
        st_auto(0, "15 秒内一个字节都没收到");
        printf("\r\n  【排查顺序】\r\n");
        printf("    1) A/B 接反了？直接对调试一次（不会损坏）\r\n");
        printf("    2) P3 跳线位置对不对\r\n");
        printf("    3) 第 9 项的 DE 引脚真的对吗\r\n");
        printf("    4) PC 端波特率是 9600 吗\r\n");
        printf("    5) PC 端串口选对了吗\r\n");
    }

    printf("\r\n 【2 主动发送】STM32 发 8 个字节，请用 PC 串口助手看\r\n");
    printf("    将发送：01 03 00 00 00 06 C5 C8\r\n\r\n");

    {
        const uint8_t frame[8] = {
            0x01U, 0x03U, 0x00U, 0x00U, 0x00U, 0x06U, 0xC5U, 0xC8U
        };
        int rc = bsp_rs485_send(frame, sizeof(frame), 100U);

        /* ★ 注意返回值语义：bsp_rs485_send() 成功时返回 BSP_RS485_OK（= 0），
         *   不是"发送的字节数"。原写法 `rc == 8` 永远不成立，
         *   导致这一项永远报 FAIL。
         *   （和第 7 项那个 bsp_uart_read_byte() == 1 是同一类错误。） */
        printf("    bsp_rs485_send 返回 %d（期望 %d = BSP_RS485_OK）\r\n",
               rc, (int)BSP_RS485_OK);
        st_auto(rc == BSP_RS485_OK, "发送函数返回成功（0）");
    }

    st_human("PC 串口助手收到 8 个字节吗？");

    printf("\r\n  如果收到的字节数【少 1~2 个】（比如只收到 C5 没收到 C8）：\r\n");
    printf("    这是最典型的\"等 TXE 不等 TC\"症状 ——\r\n");
    printf("    最后一个字节还在移位寄存器里往外发，DE 就被拉低了，\r\n");
    printf("    收发器停止驱动总线，最后一两个字节被截断。\r\n");
    printf("    检查 bsp_rs485.c 的发送函数是不是等 TC。\r\n");
}


/*==============================================================================
 * 第 11 项：看门狗（会真的复位！）
 *==============================================================================*/
static void test_watchdog(void)
{
    /* ★★ 注意：这一项【故意不喂狗】！
     *    所以下面必须用 Delay_ms()，【不能】用 st_idle()。
     *    用了 st_idle 就会喂狗 → 看门狗永远不复位 → 这一项永远测不出来。 */
    st_begin("第 11 项 看门狗（这一项会真的复位，做好心理准备）",
             "验证\"程序卡死时能被救回来\"");

    printf("  超时设定 2000 ms，已初始化 = %s\r\n",
           (watchdog_is_ready() != 0) ? "是" : "否");
    printf("  剩余时间 = %lu ms\r\n",
           (unsigned long)watchdog_get_remaining_ms(0U));

    printf("\r\n  接下来【故意不喂狗】10 秒（超过 2 秒超时），板子应该自己复位。\r\n");
    printf("  复位后重新上电，第 1 项会打印\"看门狗复位\"。\r\n\r\n");
    printf("  3 秒后开始...\r\n");
    Delay_ms(3000);

    printf("  现在停止喂狗，等看门狗复位系统...\r\n");
    printf("  （如果 10 秒后下面的计数还在涨，说明看门狗没生效）\r\n\r\n");

    for (uint8_t i = 0U; i < 100U; i++)
    {
        Delay_ms(100);
        printf("    等待中... %u.%u 秒\r\n", (unsigned)(i / 10U), (unsigned)(i % 10U));
    }

    st_auto(0, "看门狗没有复位系统（等了 10 秒仍在运行）");
    printf("\r\n  【排查】\r\n");
    printf("    1) watchdog_init() 真的被调用了吗（看上面的\"已初始化\"）\r\n");
    printf("    2) 是不是哪里还在偷偷喂狗（health 任务、watchdog_poll）\r\n");
    printf("    3) IWDG 用 LSI（17~47kHz），2 秒的设定不精确\r\n");
    printf("       LSI 偏快实际可能只有 1.5 秒，偏慢则更长\r\n");
}


/*==============================================================================
 * 测试表
 *==============================================================================*/
typedef struct {
    const char *name;
    void      (*fn)(void);
} st_item_t;

static const st_item_t s_items[HW_TEST_COUNT] = {
    { "系统时钟与复位原因",         test_clock        },
    { "板载 LED",                   test_led          },
    { "蜂鸣器（PF8，已确认）",      test_buzzer       },
    { "风扇 MOS（PB0，极性待实测）", test_fan        },
    { "I2C 总线扫描",               test_i2c_scan     },
    { "BH1750 光照读数",            test_bh1750       },
    { "LD2410C 人体（已确认）",     test_ld2410c      },
    { "PWM 频率与占空比",           test_pwm          },
    { "RS485 方向 DE（硬件自动）",  test_rs485_dir    },
    { "RS485 收发",                 test_rs485_loop   },
    { "看门狗（会复位）",           test_watchdog     },
};


/*==============================================================================
 * 总览
 *==============================================================================*/
static void st_print_header(void)
{
    printf("\r\n\r\n");
    printf("################################################\r\n");
    printf("#  硬件逐模块自测                              #\r\n");
    printf("#  共 11 项，按顺序做，一项一项确认            #\r\n");
    printf("################################################\r\n\r\n");
    printf("操作说明（串口终端里按键，115200 8N1）：\r\n");
    printf("   n 或回车  = 下一项\r\n");
    printf("   r         = 重测当前项\r\n");
    printf("   1 2 3 ... = 跳到第 N 项（1~9，0 = 第 10 项）\r\n");
    printf("   a         = 从当前项开始全自动跑完\r\n");
    printf("   q         = 退出自测，进入正常工作\r\n\r\n");

    printf("测试项清单：\r\n");
    for (uint8_t i = 0U; i < (uint8_t)HW_TEST_COUNT; i++)
    {
        printf("   %2u. %s\r\n", (unsigned)(i + 1U), s_items[i].name);
    }

    printf("\r\n安全提示：\r\n");
    printf("   第 4 项（风扇）之前必须确认续流二极管已装\r\n");
    printf("   第 9 项（RS485 DE）之前【不要】接总线\r\n");
    printf("   第 11 项（看门狗）会真的复位板子\r\n");
}


/*==============================================================================
 * 对外接口
 *==============================================================================*/

void hw_selftest_run_one(hw_test_id_t id)
{
    if ((uint8_t)id >= (uint8_t)HW_TEST_COUNT)
    {
        return;
    }
    s_items[id].fn();
}


void hw_selftest_run_auto(void)
{
    s_pass = 0U; s_fail = 0U; s_manual = 0U;

    st_print_header();
    printf("\r\n===== 全自动模式：从头跑一遍 =====\r\n");

    for (uint8_t i = 0U; i < (uint8_t)HW_TEST_COUNT; i++)
    {
        s_items[i].fn();
        st_idle(300);
    }

    printf("\r\n\r\n################################################\r\n");
    printf(" 自测结束：自动 PASS %u，自动 FAIL %u，需人工判读 %u\r\n",
           (unsigned)s_pass, (unsigned)s_fail, (unsigned)s_manual);
    printf("################################################\r\n");
    printf(" 请把每项的\"人工判读\"结论记下来，\r\n");
    printf(" 然后按输出里的提示改 bsp_gpio.h / bh1750.h / ld2410c.h 的引脚宏。\r\n\r\n");
}


void hw_selftest_run(void)
{
    uint8_t idx = 0U;

    s_pass = 0U; s_fail = 0U; s_manual = 0U;

    st_print_header();

    printf("\r\n按 n/回车=开始第1项  数字=直接跳到第N项  a=全自动  q=退出\r\n");

    /* ★ 这里必须【按按键语义分派】，不能简单地把按键丢掉。
     *   原写法 `(void)st_wait_key(0U);` 把用户按的第一个键读走后丢弃，
     *   idx 仍是 0 → 不管按什么（哪怕是 5）都进第 1 项。
     *   用户会以为"跳转功能坏了"。 */
    {
        uint8_t first = st_wait_key(0U);

        if (first == 'q' || first == 'Q')
        {
            printf("\r\n===== 直接退出自测 =====\r\n\r\n");
            return;
        }
        if (first >= '1' && first <= '9')
        {
            idx = (uint8_t)(first - '1');
            printf("\r\n===== 直接从第 %u 项开始 =====\r\n", (unsigned)(idx + 1U));
        }
        else if (first == '0')
        {
            idx = 9U;
            printf("\r\n===== 直接从第 10 项开始 =====\r\n");
        }
        else if (first == 'a' || first == 'A')
        {
            printf("\r\n===== 全自动模式，从第 1 项开始 =====\r\n");
            for (uint8_t i = 0U; i < (uint8_t)HW_TEST_COUNT; i++)
            {
                printf("\r\n\r\n========== [%u/%u] ==========\r\n",
                       (unsigned)(i + 1U), (unsigned)HW_TEST_COUNT);
                s_items[i].fn();
                watchdog_kick();
                st_idle(300);
            }
            printf("\r\n===== 全自动跑完 =====\r\n");
            printf(" 累计：自动 PASS %u，自动 FAIL %u，需人工判读 %u\r\n",
                   (unsigned)s_pass, (unsigned)s_fail, (unsigned)s_manual);
            return;
        }
        /* 其他键（n/回车/无效键）→ 从第 1 项开始 */
    }

    for (;;)
    {
        printf("\r\n\r\n========== [%u/%u] ==========\r\n",
               (unsigned)(idx + 1U), (unsigned)HW_TEST_COUNT);
        s_items[idx].fn();

        printf("\r\n  >>> 按 n=下一项  r=重测  q=退出  数字=跳转\r\n");

        for (;;)
        {
            uint8_t ch = st_wait_key(0U);

            if (ch == 0U)
            {
                continue;
            }

            if (ch >= 32U && ch < 127U)
            {
                printf("  [收到键: %c]\r\n", ch);
            }

            if (ch == 'q' || ch == 'Q')
            {
                printf("\r\n===== 退出自测 =====\r\n");
                printf(" 累计：自动 PASS %u，自动 FAIL %u，需人工判读 %u\r\n",
                       (unsigned)s_pass, (unsigned)s_fail, (unsigned)s_manual);
                printf(" 进入正常工作主循环。\r\n\r\n");
                return;
            }

            if (ch == 'a' || ch == 'A')
            {
                printf("\r\n===== 转全自动，从第 %u 项继续 =====\r\n",
                       (unsigned)(idx + 2U));
                for (uint8_t i = (uint8_t)(idx + 1U);
                     i < (uint8_t)HW_TEST_COUNT; i++) {
                    s_items[i].fn();
                    st_idle(300);
                }
                printf("\r\n===== 全自动部分结束 =====\r\n");
                printf(" 累计：自动 PASS %u，自动 FAIL %u，需人工判读 %u\r\n",
                       (unsigned)s_pass, (unsigned)s_fail, (unsigned)s_manual);
                return;
            }

            if (ch == 'r' || ch == 'R')
            {
                printf("\r\n===== 重测第 %u 项 =====\r\n", (unsigned)(idx + 1U));
                break;
            }

            if (ch == 'n' || ch == 'N' || ch == '\r' || ch == '\n')
            {
                if ((idx + 1U) < (uint8_t)HW_TEST_COUNT)
                {
                    idx++;
                }
                else
                {
                    printf("\r\n===== 已经是最后一项 =====\r\n");
                }
                break;
            }

            if (ch >= '1' && ch <= '9')
            {
                idx = (uint8_t)(ch - '1');
                printf("\r\n===== 跳到第 %u 项 =====\r\n", (unsigned)(idx + 1U));
                break;
            }
            if (ch == '0')
            {
                idx = 9U;
                printf("\r\n===== 跳到第 10 项 =====\r\n");
                break;
            }

            printf("  （无效键，用 n/r/q 或 1~9/0）\r\n");
        }
    }
}
