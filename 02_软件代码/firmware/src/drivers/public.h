/*==============================================================================
 * public.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 公共头文件汇总（只 include，不定义任何东西）
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/drivers/
 * 作用：公共头文件汇总（只 include，不定义任何东西）
 *
 * 【为什么不要在这里堆所有头文件】
 *   汇总头会让每个 .c 都间接包含几十个头文件，编译变慢、
 *   依赖关系看不清、"改了 A 却要重编 B"。
 *   所以这里只放最常用的几个。
 *   具体模块请直接 include 自己的头（比如 sensor_manager.c 直接 include "bh1750.h"）。
 *==============================================================================*/

#ifndef __PUBLIC_H
#define __PUBLIC_H

#include "stm32f4xx.h"      /* 芯片寄存器定义 */
#include "bsp_clock.h"      /* 时钟 */
#include "bsp_gpio.h"       /* 引脚与语义化 IO */
#include "bsp_uart.h"       /* 串口 + printf 重定向 */
#include "mcu_tick.h"       /* Delay_us / Delay_ms */

#endif /* __PUBLIC_H */
