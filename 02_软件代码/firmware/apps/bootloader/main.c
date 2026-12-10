/*==============================================================================
 * main.c  ——  Bootloader（Step 5：校验 B 区 → 搬运到 A 区 → 跳转）
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 上电 → 读参数区 → 有升级标志就先搬运 → 检查 A 区 → 跳进 App
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/bootloader/ · 独立工程，链接在 0x08000000，大小 ≤ 64KB
 * 作用：上电 → 读参数区 → 有升级标志就先搬运 → 检查 A 区 → 跳进 App
 *
 * 【和 App 工程的关系】
 *   完全独立的两个 Keil 工程，各自有 main()：
 *     bootloader.uvprojx  → 链接 0x08000000，产出 bootloader.axf
 *     FreeRTOS.uvprojx    → 链接 0x08020000，产出 app.bin（+ FreeRTOS.axf）
 *   共用源码：bsp_flash.c / crc32.c / fw_image.c / bsp_clock.c / bsp_uart.c …
 *
 * 【为什么不开看门狗】
 *   Step 5 搬运固件时要"擦 A 区两个 128KB 扇区 ≈ 2.2 秒"，
 *   而擦除期间 CPU 从 Flash 取指被硬件停顿 → 喂不了狗 → 2 秒超时复位。
 *   本 Bootloader 生命周期只有几十毫秒（跳转前），卡死了上电复位即可恢复，
 *   不需要看门狗兜底。★ App 里的看门狗保持原样。
 *
 * 【Step 5 的验收】
 *   ① 正常上电：Bootloader 打印 → 紧接着 App 打印（跳转成功）
 *   ② 升级：App 收完固件置 UPDATE → 复位 → Bootloader 打印"开始搬运"
 *      → 擦 S5/S6（各约 1.1s）→ 搬运 → CRC 一致 → 跳新 App
 *   ③ 失败：B 区校验不过则【一个字节都不动 A 区】，直接跳旧 App
 *==============================================================================*/

#include "bsp_clock.h"
#include "bsp_gpio.h"
#include "bsp_uart.h"
#include "mcu_tick.h"
#include "bsp_flash.h"
#include "fw_image.h"
#include "crc32.h"
#include "jump.h"
#include "ota.h"

#include <stdio.h>
#include <string.h>

/*============================================================================
 * 本文件常量（规范 4-2：有物理含义的数字必须命名，不许直接写裸数字）
 *============================================================================*/
#define BOOT_BEEP_SETTLE_MS      80U         /* 上电提示音之间的间隔，让两声能听出来 */
#define BOOT_FAIL_HOLD_MS        3000U       /* 校验失败时停留 3 秒再重试，便于观察 */
#define BOOT_TX_WAIT_MS          50U         /* 打印完等串口发完的超时 */
#define BOOT_LOOP_DELAY_MS       1000U       /* 主循环兜底延时 */


#define BTL_VERSION     "1.0-step5"


/* 把 jump_status_t 转成可读字符串 */
static const char *jump_str(jump_status_t st)
{
    switch (st)
    {
        case JUMP_OK:        return "OK";
        case JUMP_ERR_SP:    return "初始 MSP 不在 SRAM 范围（A 区没固件？）";
        case JUMP_ERR_PC:    return "Reset_Handler 不在 App 区范围";
        case JUMP_ERR_THUMB: return "Reset_Handler 最低位不是 1（非 Thumb）";
        default:             return "?";
    }
}


/*----------------------------------------------------------------------------
 * 函数名 : main
 * 功能   : 引导程序入口
 * 参数   : 无
 * 返回   : 不返回
 * 说明   : 上电后读参数区、有升级标志就先搬运、再校验 A 区、最后跳进 App
 *----------------------------------------------------------------------------*/
int main(void)
{
    param_t       p;
    int           ret;
    jump_status_t jst;
    uint32_t      sp;
    uint32_t      pc;
    uint32_t      i;

    /*==========================================================================
     * 1. 最小时钟 + 串口（顺序同 App：时钟 → 安全IO → 延时 → 串口）
     *========================================================================*/
    (void)bsp_clock_init();
    (void)bsp_gpio_init();
    (void)Delay_Init();
    (void)bsp_uart_init();

    /* 先把风扇/蜂鸣器关掉（防止上电乱转乱响），再闪两下灯。
     * ★ 黑屏或串口没反应时，靠这两下灯判断是"Bootloader 没跑"还是"跳转失败" */
    (void)bsp_gpio_pwr_out_set(0U);
    (void)bsp_gpio_buzzer_set(0U);
    (void)bsp_gpio_led_set(BSP_LED_FAULT, 0U);
    for (i = 0U; i < 2U; i++)
    {
        (void)bsp_gpio_led_set(BSP_LED_RUN, 1U);
        Delay_ms(BOOT_BEEP_SETTLE_MS);
        (void)bsp_gpio_led_set(BSP_LED_RUN, 0U);
        Delay_ms(BOOT_BEEP_SETTLE_MS);
    }

    printf("\r\n\r\n");
    printf("######################################################\r\n");
    printf("#  Bootloader %s  (Step 5: 搬运+跳转)\r\n", BTL_VERSION);
    printf("#  Build: %s %s\r\n", __DATE__, __TIME__);
    printf("#  SYSCLK = %lu Hz\r\n", (unsigned long)SystemCoreClock);
    printf("#  本程序            @ 0x%08lX（S0-S3, 64KB）\r\n",
           (unsigned long)ADDR_BOOT);
    printf("#  App 运行区 A       @ 0x%08lX（S5-S6, 256KB）\r\n",
           (unsigned long)ADDR_APP_A);
    printf("#  App 暂存区 B       @ 0x%08lX（S7-S8, 256KB）\r\n",
           (unsigned long)ADDR_APP_B);
    printf("######################################################\r\n");

    /*==========================================================================
     * 2. 读参数区
     *========================================================================*/
    ret = param_load(&p);
    if (ret == 0)
    {
        printf("[param] 有效  flag=0x%08X ver=0x%08X len=%lu\r\n",
               (unsigned)p.boot_flag, (unsigned)p.fw_version,
               (unsigned long)p.fw_len);
    }
    else
    {
        printf("[param] 无效（空白或 CRC 错）→ 写入默认值\r\n");
        param_defaults(&p);
        if (param_save(&p) != 0)
        {
            printf("[param] ★ 初始化失败（擦写异常），仍然继续尝试跳转\r\n");
        }
        else
        {
            printf("[param] 已初始化为默认值（flag=NORMAL）\r\n");
        }
    }

    /*==========================================================================
     * 3. 升级标志
     *    Step 4 还没实现搬运，所以这里【只清标志】，不执行升级。
     *    ★ 为什么必须清：否则每次上电都停在这个分支，永远进不了 App。
     *========================================================================*/
    if (p.boot_flag == BOOT_FLAG_UPDATE)
    {
        ota_status_t orc;

        printf("[upgrade] ★ 检测到 boot_flag = UPDATE，开始搬运\r\n");

        orc = ota_apply(&p);
        if (orc == OTA_OK)
        {
            printf("[upgrade] ★ 搬运成功，已切到新固件 ver=0x%08X len=%lu\r\n",
                   (unsigned)p.fw_version, (unsigned long)p.fw_len);
            p.boot_flag = BOOT_FLAG_NORMAL;
            p.retry_cnt = 0U;
            (void)param_save(&p);
        }
        else
        {
            printf("[upgrade] ★ 搬运失败: %s\r\n", ota_str(orc));

            p.retry_cnt++;
            if (p.retry_cnt >= 3U)
            {
                printf("[upgrade] 已重试 %lu 次仍失败 → 放弃本次升级，清标志\r\n",
                       (unsigned long)p.retry_cnt);
                p.boot_flag = BOOT_FLAG_NORMAL;
                p.retry_cnt = 0U;
            }
            else
            {
                printf("[upgrade] 保留 UPDATE 标志，下次上电重试（已试 %lu 次）\r\n",
                       (unsigned long)p.retry_cnt);
            }
            (void)param_save(&p);
        }
    }
    else
    {
        printf("[upgrade] boot_flag = NORMAL，无需升级\r\n");
    }

    /*==========================================================================
     * 4. 检查 A 区有没有"看起来合法"的向量表
     *    ★ 这里【不做 CRC 校验】—— 因为 A 区是裸镜像，没有固件头。
     *      固件头只存在于 B 区（传输中的镜像）。
     *      A 区只能做"向量表合理性"检查：
     *        MSP 是否在 SRAM 范围、Reset_Handler 是否在 App 区、是否 Thumb
     *========================================================================*/
    sp = *(volatile uint32_t *)(ADDR_APP_A);
    pc = *(volatile uint32_t *)(ADDR_APP_A + 4U);

    printf("[A区] 向量表: MSP=0x%08lX  PC=0x%08lX\r\n",
           (unsigned long)sp, (unsigned long)pc);

    jst = jump_check(ADDR_APP_A);
    if (jst != JUMP_OK)
    {
        printf("[A区] ★ 检查失败: %s\r\n", jump_str(jst));
        printf("[A区] 说明 0x%08lX 处没有可运行的 App。\r\n",
               (unsigned long)ADDR_APP_A);
        printf("      请先用 Keil 把 App 下载到 0x%08lX。\r\n",
               (unsigned long)ADDR_APP_A);
        printf("\r\n[halt] 停在 Bootloader，每 3 秒重试一次……\r\n\r\n");

        for (;;)
        {
            Delay_ms(BOOT_FAIL_HOLD_MS);
            jst = jump_check(ADDR_APP_A);
            printf("[halt] 重试: %s\r\n", jump_str(jst));
            if (jst == JUMP_OK)
            {
                printf("[halt] A 区出现了合法固件 → 继续启动\r\n");
                break;
            }
        }
    }
    else
    {
        printf("[A区] 检查通过（MSP 在 SRAM、PC 在 App 区、Thumb 位正确）\r\n");
    }

    /*==========================================================================
     * 5. 可选：用固件头校验一次 A 区（预期失败，仅用于演示"头只存在于 B 区"）
     *    这一步不是必需的，只是让日志更有信息量。Step 5 会把它换成 B 区校验。
     *========================================================================*/
    {
        fw_header_t  hdr;
        fw_status_t  fst = fw_verify(ADDR_APP_A, SIZE_APP_SLOT,
                                     ADDR_APP_A, &hdr);
        printf("[A区] fw_verify = %s（预期不是 OK，因为 A 区没有 32 字节头）\r\n",
               fw_status_str(fst));
    }

    /*==========================================================================
     * 6. 跳转
     *========================================================================*/
    printf("------------------------------------------------------\r\n");
    printf("[jump] 关中断 → 清 NVIC → 关 SysTick → VTOR=0x%08lX → MSP=0x%08lX\r\n",
           (unsigned long)ADDR_APP_A, (unsigned long)sp);
    printf("[jump] 跳转！下面应该是 App 的输出\r\n");
    printf("######################################################\r\n");

    /* ★ 跳转前最后一步：确保 UART 把上面的日志都发完了。
     *   跳转后 App 会重新初始化串口，没发完的字节会丢。 */
    (void)bsp_uart_wait_tx_complete(BSP_UART_DEBUG, BOOT_TX_WAIT_MS);

    (void)jump_to_app(ADDR_APP_A);

    /* 只有跳转失败才会到这里（上面已打印原因） */
    for (;;)
    {
        Delay_ms(BOOT_LOOP_DELAY_MS);
        printf("[halt] 跳转失败，停在 Bootloader\r\n");
    }
}
