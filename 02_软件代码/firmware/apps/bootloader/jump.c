/*==============================================================================
 * jump.c
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 跳转到 App 的实现
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/apps/bootloader/
 * 作用：跳转到 App 的实现
 *
 * 【向量表的结构：App 镜像最前面 8 个字节就是跳转所需的一切】
 *   +0  __initial_sp      初始栈顶（硬件复位时自动装进 MSP）
 *   +4  Reset_Handler    复位入口（硬件复位时自动装进 PC）
 *
 *   所以"跳转" = 手工做一遍硬件复位时做的事：
 *             MSP <- [app+0]
 *             PC  <- [app+4]
 *   但 PC 不能直接写，所以用"调用函数指针"的方式间接跳过去。
 *==============================================================================*/

#include "jump.h"
#include "stm32f4xx.h"
#include "bsp_flash.h"


/* SRAM 范围（F407ZGT6: 128KB @ 0x20000000，另加 64KB CCM @ 0x10000000） */
#define SRAM_BASE_ADDR    0x20000000UL
#define SRAM_END_ADDR     0x20020000UL


typedef void (*app_entry_t)(void);


jump_status_t jump_check(uint32_t app_addr)
{
    uint32_t sp;
    uint32_t pc;

    /* 直接读内存：Flash 是内存映射的 */
    sp = *(volatile uint32_t *)(app_addr);
    pc = *(volatile uint32_t *)(app_addr + 4U);

    /* ① 初始 MSP 必须落在 SRAM 里。
     *    空白 Flash 读出来是 0xFFFFFFFF，这一步就会拦住 */
    if ((sp < SRAM_BASE_ADDR) || (sp > SRAM_END_ADDR))
    {
        return JUMP_ERR_SP;
    }

    /* ② Reset_Handler 必须落在 App 槽范围内。
     *    ★ 注意 pc 带 Thumb 位（最低位=1），所以判断时要把它掩掉 */
    if ((pc < app_addr) || (pc >= (app_addr + SIZE_APP_SLOT)))
    {
        return JUMP_ERR_PC;
    }

    /* ③ Cortex-M 只能执行 Thumb 指令，入口地址最低位必须是 1。
     *    如果是 0，说明这不是合法入口（或数据被写坏了） */
    if ((pc & 1U) == 0U)
    {
        return JUMP_ERR_THUMB;
    }

    return JUMP_OK;
}


jump_status_t jump_to_app(uint32_t app_addr)
{
    uint32_t    sp;
    uint32_t    pc;
    uint32_t    i;
    app_entry_t entry;
    jump_status_t st;

    /*==========================================================================
     * 0. 先检查，不合法就别跳（跳错比不跳危险得多）
     *========================================================================*/
    st = jump_check(app_addr);
    if (st != JUMP_OK)
    {
        return st;
    }

    sp    = *(volatile uint32_t *)(app_addr);
    pc    = *(volatile uint32_t *)(app_addr + 4U);
    entry = (app_entry_t)pc;

    /*==========================================================================
     * 1. 关全局中断
     *    ★ 必须在改 VTOR / MSP 之前做，否则中间来一个中断就用到旧的向量表
     *========================================================================*/
    __disable_irq();

    /*==========================================================================
     * 2. 关掉 NVIC 里所有使能位和悬起位
     *    Bootloader 初始化串口时可能使能了 USART 中断，不清的话
     *    App 一开全局中断就会立刻跳进 Bootloader 的中断函数（已被搬走）→ 死机
     *========================================================================*/
    for (i = 0U; i < 8U; i++)
    {
        NVIC->ICER[i] = 0xFFFFFFFFUL;   /* 清使能 */
        NVIC->ICPR[i] = 0xFFFFFFFFUL;   /* 清悬起 */
    }

    /*==========================================================================
     * 3. 关 SysTick
     *    Bootloader 用 Delay_ms 时会用 DWT 或 SysTick；把 SysTick 彻底停掉，
     *    让 App 的 SystemInit / 调度器自己重新配置
     *========================================================================*/
    SysTick->CTRL = 0UL;
    SysTick->LOAD = 0UL;
    SysTick->VAL  = 0UL;

    /*==========================================================================
     * 4. 重设向量表基址
     *    ★ 这一条是"跳转后中断能正常工作"的关键。
     *      不设的话，App 里的中断会去 Bootloader 的向量表找入口，
     *      而 Bootloader 的代码在 0x08000000，App 的代码在 0x08020000，
     *      结果就是跳到完全无关的地方 → HardFault。
     *========================================================================*/
    SCB->VTOR = app_addr;

    /*==========================================================================
     * 5. 重设主栈指针
     *    ★ 必须在跳转前最后一个动作（之后本函数就不能再用自己的栈了）
     *========================================================================*/
    __set_MSP(sp);

    /*==========================================================================
     * 6. 跳
     *========================================================================*/
    /* 【修复 2026-12-09】开全局中断
     * __disable_irq() 只是把 PRIMASK 置 1，跳转 / 改 MSP / 改 VTOR 都不会
     * 自动把它清零。不在这里打开的话，App 里的 SysTick 永远进不来：
     * 调度器一个任务都不跑 -> 看门狗 2 秒复位 -> 现象是"打印到 6 个任务
     * 已注册 就没了，然后不停重启"。 */
    __enable_irq();

    entry();

    /* 正常不会返回到这里；万一 App 的 Reset_Handler 返回了，就死循环 */
    for (;;)
    {
        __NOP();
    }
}
