/*==============================================================================
 * bsp_gpio.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 全项目引脚分配表 + 上电安全初始化 + 输出语义接口
 * History  : 2026-12-10  V1.0  按华为《软件编程规范总则》整理首版
 *
 * 所属：firmware/src/bsp/ · 板级支持（严禁出现业务词）
 * 作用：全项目引脚分配表 + 上电安全初始化 + 输出语义接口
 *==============================================================================*/

#ifndef __BSP_GPIO_H__
#define __BSP_GPIO_H__

#include <stdint.h>
#include <stddef.h>
#include "stm32f4xx.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
 * 引脚分配表 —— 全项目唯一真源
 *
 *   ? 已确认    ?? 待实测
 *   ?? 的引脚量之前不要相信它。这个项目最大的风险不是代码，是"以为脚接对了"。
 *==============================================================================*/

/* ---- 板载指示灯 ---------------------------------------------------------- */
/* 2026-12-11 实测确认（原理图 + J-Link 读 ODR + 肉眼对照）：
 *   低电平点亮（BSP_LED_ACTIVE_HIGH = 0）
 *   DS0 红灯 = PF9  -> 告警指示（原 RUN 位）
 *   DS1 绿灯 = PF10 -> 在场指示（原 FAULT 位）
 * 两个宏的【物理引脚按颜色对调】了，上层 LED_ID_RUN / LED_ID_FAULT
 * 的含义不变：RUN=在场绿灯，FAULT=告警红灯。 */
#define BSP_LED_RUN_PORT        GPIOF           /* DS1 绿灯 */
#define BSP_LED_RUN_PIN         GPIO_Pin_10
#define BSP_LED_FAULT_PORT      GPIOF           /* DS0 红灯 */
#define BSP_LED_FAULT_PIN       GPIO_Pin_9
/* ?? PF9/PF10 复位后默认挂在 TIM14/FSMC 上：当普通 GPIO 用没问题，但别同时开 FSMC */

/* ---- USART1 调试（APB2，84MHz）------------------------------------------ */
#define BSP_UART1_PORT          GPIOA           /* ? PA9(TX) / PA10(RX)，AF7 */
#define BSP_UART1_TX_PIN        GPIO_Pin_9
#define BSP_UART1_RX_PIN        GPIO_Pin_10

/* ---- USART2 人体传感器（APB1，42MHz）------------------------------------ */
#define BSP_UART2_PORT          GPIOA           /* ? PA2(TX) / PA3(RX)，AF7 */
#define BSP_UART2_TX_PIN        GPIO_Pin_2
#define BSP_UART2_RX_PIN        GPIO_Pin_3

/* ---- USART3 业务口，接板载 SP3485（APB1，42MHz）------------------------- */
#define BSP_UART3_PORT          GPIOB           /* ? PB10(TX) / PB11(RX)，AF7 */
#define BSP_UART3_TX_PIN        GPIO_Pin_10
#define BSP_UART3_RX_PIN        GPIO_Pin_11

/* ---- 软件 I2C（PB6/PB7）------------------------------------------------- */
#define BSP_I2C_SCL_PORT        GPIOB           /* ? PB6 */
#define BSP_I2C_SCL_PIN         GPIO_Pin_6
#define BSP_I2C_SDA_PORT        GPIOB           /* ? PB7 */
#define BSP_I2C_SDA_PIN         GPIO_Pin_7
/* ★ 这两根线必须开漏输出（GPIO_OType_OD）：推挽会直接短路 */

/* ---- 功率输出（PB0 / TIM3_CH3，AF2）------------------------------------ */
#define BSP_PWR_OUT_PORT        GPIOB           /* ? PB0 */
#define BSP_PWR_OUT_PIN         GPIO_Pin_0

/* ---- 蜂鸣器 ------------------------------------------------------------- */
#define BSP_BUZZER_PORT         GPIOF           /* ? PF8 —— 已从原理图确认：PF8 = BEEP */
#define BSP_BUZZER_PIN          GPIO_Pin_8      /* ? 经 Q2(S8050) 驱动，高电平导通 */

/* ---- RS485 方向 DE/RE --------------------------------------------------- */
#define BSP_RS485_DE_PORT         GPIOG           /* ★ PG8 —— 参考例程 16_RS485 原注释：
                                                         //PA3--》RX；PA2--》TX；PG8--》读写使能RE */
#define BSP_RS485_DE_PIN          GPIO_Pin_8      /* 高 = 发送，低 = 接收（默认低）★ 实测确认 */

/* ---- 人体存在传感器 OUT（有人 = 高）------------------------------------ */
#define BSP_LD_OUT_PORT         GPIOB           /* ?? 引脚表未给，暂定 PB1，待实测 */
#define BSP_LD_OUT_PIN          GPIO_Pin_1

/* 待实测引脚清单：上电打出来，提醒先量再信 */
#define BSP_PIN_TBD_LIST        "PB12(RS485 DE?) PB1(LD2410C OUT?)"

/*==============================================================================
 * 有效电平（"开"到底是写 1 还是写 0）
 *
 * 全部待实测：实测方法 —— 万用表量引脚，给高/低各一次，看 MOS 通不通、蜂鸣器响不响。
 * bsp_pwm / drivers 的极性宏都引用这里，改一处就够。
 *==============================================================================*/
#define BSP_LED_ACTIVE_HIGH         0U      /* 板载 LED 低电平点亮 */
#define BSP_PWR_OUT_ACTIVE_HIGH     1U      /* ? 实测：1 = 高电平导通（PB0 高 -> MOS 通 -> 风扇转）*/
#define BSP_BUZZER_ACTIVE_HIGH      1U      /* ? 高电平 → Q2 导通 → 蜂鸣器响（原理图确认） */
#define BSP_RS485_DE_ACTIVE_HIGH    1U      /* DE=1 发送，DE=0 接收（SP3485 定死） */

/*==============================================================================
 * 错误码
 *==============================================================================*/
#define BSP_GPIO_OK             0
#define BSP_GPIO_ERR_PARAM    (-1)      /* 参数错（灯编号越界…） */
#define BSP_GPIO_ERR_STATE    (-2)      /* 未初始化 / 该引脚已交给别的外设 */

/*==============================================================================
 * 指示灯编号
 *==============================================================================*/
typedef enum {
    BSP_LED_RUN   = 0,      /* PF9  运行灯（心跳） */
    BSP_LED_FAULT = 1,      /* PF10 故障灯 */
    BSP_LED_COUNT = 2
} bsp_led_id_t;

/*==============================================================================
 * 接口
 *==============================================================================*/

/* 上电安全初始化：先定安全电平，再配方向。返回 0 / BSP_GPIO_ERR_* */
int bsp_gpio_init(void);

/* 是否已初始化 */
uint8_t bsp_gpio_is_ready(void);

/* ---- 指示灯 ---- */
void bsp_gpio_led_set(bsp_led_id_t id, uint8_t on);
void bsp_gpio_led_toggle(bsp_led_id_t id);
uint8_t bsp_gpio_led_get(bsp_led_id_t id);

/* 翻转运行灯：给 App 的致命错误钩子用的简写（死循环里快闪） */
void bsp_led_toggle(void);

/* ---- 功率输出（PB0）----
 * ?? bsp_pwm_init() 会把 PB0 切成 AF2，之后改 ODR 不再起作用，
 *    运行期的开关/调速请用 bsp_pwm_set_duty()。这里只用于 PWM 之前的安全电平。 */
int bsp_gpio_pwr_out_set(uint8_t on);
uint8_t bsp_gpio_pwr_out_level(void);      /* 读引脚真实电平（给驱动做回读自检） */
void bsp_gpio_pwr_out_claim_af(void);      /* 由 bsp_pwm_init 调用：声明 PB0 归 AF 管 */

/* ---- 蜂鸣器 ---- */
void bsp_gpio_buzzer_set(uint8_t on);
uint8_t bsp_gpio_buzzer_get(void);

/* ---- RS485 方向：1 = 发送（DE=1），0 = 接收 ---- */
void bsp_gpio_rs485_de_set(uint8_t enable);
uint8_t bsp_gpio_rs485_de_get(void);       /* 逻辑状态（影子） */
uint8_t bsp_gpio_rs485_de_level(void);     /* 引脚真实电平（回读自检用） */

/* ---- 人体存在传感器 OUT 电平（原样读出，不做任何消抖/判断）---- */
uint8_t bsp_gpio_ld_out_read(void);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_GPIO_H__ */
