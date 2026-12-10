#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""
华为规范 2-4 函数头注释补全（本工程专用，逐函数人工撰写后固化）
------------------------------------------------------------
每个条目：（功能, 参数, 返回, 说明或空串）
插入格式：
    /*----------------------------------------------------------------------------
     * 函数名 : xxx
     * 功能   : ...
     * 参数   : ...
     * 返回   : ...
     * 说明   : ...
     *----------------------------------------------------------------------------*/

用法： python add_func_headers.py --dry | --apply
"""

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fix_file_header as F

FW = (r"G:/仓储环境监测与AI分析系统/别人的   云边数智仓储系统_warehouse-system"
      r"/云边数智仓储系统_warehouse-system/02_软件代码/firmware")

# (相对路径, 函数名) -> (功能, 参数, 返回, 说明)
H = {
 ("src/bsp/bsp_uart.c", "irqn_of"):
   ("端口枚举转 NVIC 中断号", "port 端口枚举", "中断号；非法端口返回 0xFFU",
    "端口与 USART 实例的对应关系集中在此，改线只改这里"),
 ("src/bsp/bsp_uart.c", "default_baud_of"):
   ("取端口的默认波特率", "port 端口枚举", "波特率 bps",
    "取值来自 bsp_uart.h 里的 BSP_UART_BAUD_xxx"),
 ("src/bsp/bsp_uart.c", "clock_enable"):
   ("使能端口对应的 USART 与外设时钟", "port 端口枚举", "无",
    "USART1 挂 APB2，USART2/3 挂 APB1，开错总线表现为完全不工作"),
 ("src/bsp/bsp_uart.c", "gpio_config"):
   ("把端口的 TX/RX 引脚配成复用推挽", "port 端口枚举", "无",
    "RX 开内部上拉，线没接时不会收悬空噪声"),
 ("src/bsp/bsp_uart.c", "dwt_budget"):
   ("把等待毫秒数换算成 DWT 计数预算", "timeout_ms 等待毫秒", "计数上限（已夹紧）",
    "168MHz 下 CYCCNT 约 25s 回绕，超时值必须先钳位"),
 ("src/bsp/bsp_uart.c", "bsp_uart_init"):
   ("按默认波特率初始化全部串口", "无", "0 成功；负数为错误码",
    "逐个调 bsp_uart_port_init()，任一失败立即返回"),
 ("src/bsp/bsp_uart.c", "bsp_uart_get"):
   ("取端口控制块指针", "port 端口枚举", "控制块指针；越界返回 NULL", ""),
 ("src/bsp/bsp_uart.c", "bsp_uart_is_ready"):
   ("判断端口是否已初始化", "port 端口枚举", "1 已就绪；0 未就绪", ""),
 ("src/bsp/bsp_uart.c", "bsp_uart_wait_tx_complete"):
   ("等待发送完成（TC 置位）", "port 端口枚举；timeout_ms 超时毫秒",
    "0 成功；负数为错误码",
    "RS485 释放 DE 之前必须先等 TC，否则最后一个字节会被截断"),
 ("src/bsp/bsp_uart.c", "bsp_uart_read_byte"):
   ("从接收环形缓冲取一个字节", "port 端口枚举；byte 输出字节指针",
    "0 成功；缓冲空返回 BSP_UART_ERR_STATE",
    "非阻塞，不等待"),
 ("src/bsp/bsp_uart.c", "bsp_uart_available"):
   ("取接收缓冲中已存字节数", "port 端口枚举", "字节数", ""),
 ("src/bsp/bsp_uart.c", "bsp_uart_flush_rx"):
   ("清空接收环形缓冲", "port 端口枚举", "无", ""),
 ("src/bsp/bsp_uart.c", "bsp_uart_rx_pause"):
   ("暂停接收中断", "port 端口枚举", "无",
    "只关 RXNE 中断；发送期间收到的回显或抢发都不该进缓冲"),
 ("src/bsp/bsp_uart.c", "bsp_uart_rx_resume"):
   ("恢复接收中断", "port 端口枚举", "无",
    "恢复前先清掉发送期间可能置起的 ORE / RXNE"),
 ("src/bsp/bsp_uart.c", "bsp_uart_get_overrun"):
   ("取接收溢出累计次数", "port 端口枚举", "溢出计数", ""),
 ("src/bsp/bsp_uart.c", "bsp_uart_get_rx_ring"):
   ("取接收环形缓冲指针", "port 端口枚举", "环形缓冲指针；越界返回 NULL", ""),
 ("src/bsp/bsp_uart.c", "USART1_IRQHandler"):
   ("调试串口中断入口", "无", "无", "直接转 uart_isr() 处理，不在此写逻辑"),
 ("src/bsp/bsp_uart.c", "USART2_IRQHandler"):
   ("RS485 总线串口中断入口", "无", "无", "USART2 现用于 RS485 总线"),

 ("src/bsp/bsp_i2c.c", "scl_read"):
   ("读 SCL 引脚电平", "无", "0 低；1 高", ""),
 ("src/bsp/bsp_i2c.c", "sda_read"):
   ("读 SDA 引脚电平", "无", "0 低；1 高", ""),
 ("src/bsp/bsp_i2c.c", "i2c_delay"):
   ("软件 I2C 的半周期延时", "无", "无",
    "用 volatile 计数加 NOP，防止被编译器优化掉"),
 ("src/bsp/bsp_i2c.c", "i2c_stop"):
   ("产生 STOP 时序", "无", "无", "SCL 高电平期间 SDA 由低变高即为 STOP"),
 ("src/bsp/bsp_i2c.c", "i2c_stat"):
   ("登记一次传输的结果", "rc 本次结果码", "无",
    "维护成功计数、连续错误计数与 valid 标志，供上层判健康"),
 ("src/bsp/bsp_i2c.c", "bsp_i2c_get"):
   ("取 I2C 控制块指针", "无", "控制块指针", ""),
 ("src/bsp/bsp_i2c.c", "bsp_i2c_is_ready"):
   ("判断 I2C 是否已初始化", "无", "1 已就绪；0 未就绪", ""),
 ("src/bsp/bsp_i2c.c", "bsp_i2c_write_reg"):
   ("向从机的单个寄存器写一个字节", "dev_addr 从机地址；reg 寄存器；value 待写值",
    "0 成功；负数为错误码", ""),
 ("src/bsp/bsp_i2c.c", "bsp_i2c_read_regs"):
   ("从指定寄存器起连续读多个字节", "dev_addr 从机地址；reg 起始寄存器；"
    "buf 输出缓冲；len 读取长度", "0 成功；负数为错误码", ""),
 ("src/bsp/bsp_i2c.c", "bsp_i2c_read_direct"):
   ("不发寄存器地址，直接读", "dev_addr 从机地址；buf 输出缓冲；len 读取长度",
    "0 成功；负数为错误码", "适用于按流方式返回数据的器件"),
 ("src/bsp/bsp_i2c.c", "bsp_i2c_scan"):
   ("扫描总线上的从机地址", "found 输出地址数组；max_count 数组容量；"
    "out_count 输出实际个数", "0 成功；负数为错误码", "调试接线时用来确认器件在线"),

 ("src/bsp/bsp_pwm.c", "bsp_pwm_get"):
   ("取 PWM 控制块指针", "无", "控制块指针", ""),
 ("src/bsp/bsp_pwm.c", "bsp_pwm_is_ready"):
   ("判断 PWM 是否已初始化", "无", "1 已就绪；0 未就绪", ""),
 ("src/bsp/bsp_pwm.c", "bsp_pwm_set_raw"):
   ("直接写比较寄存器 CCR", "ccr 比较值（0~ARR）", "0 成功；负数为错误码",
    "超过 ARR 返回 BSP_PWM_ERR_RANGE"),
 ("src/bsp/bsp_pwm.c", "bsp_pwm_get_duty"):
   ("取当前占空比", "无", "占空比百分比 0~100", ""),
 ("src/bsp/bsp_pwm.c", "bsp_pwm_is_enabled"):
   ("取定时器是否在输出", "无", "1 已启动；0 已停止", ""),
 ("src/bsp/bsp_pwm.c", "bsp_pwm_get_freq_hz"):
   ("取当前 PWM 频率", "无", "频率 Hz", ""),
 ("src/bsp/bsp_pwm.c", "bsp_pwm_start"):
   ("启动定时器输出", "无", "0 成功；负数为错误码", ""),
 ("src/bsp/bsp_pwm.c", "bsp_pwm_stop"):
   ("停止定时器输出", "无", "0 成功；负数为错误码",
    "必须先清 CCR 再停计数器；直接停会让输出卡在开启态，风扇关不掉"),

 ("src/bsp/bsp_gpio.c", "write_level"):
   ("按逻辑电平写引脚", "port 端口；pin 引脚；level 非 0 为高", "无", ""),
 ("src/bsp/bsp_gpio.c", "bsp_gpio_is_ready"):
   ("判断引脚初始化是否完成", "无", "1 已完成；0 未完成", ""),
 ("src/bsp/bsp_gpio.c", "bsp_gpio_pwr_out_level"):
   ("读电源输出脚的实际电平", "无", "0 低；1 高",
    "读 IDR 而不是 ODR：AF 模式下 ODR 与引脚实际电平无关"),
 ("src/bsp/bsp_gpio.c", "bsp_gpio_buzzer_get"):
   ("取蜂鸣器的逻辑状态", "无", "1 响；0 静音", ""),
 ("src/bsp/bsp_gpio.c", "bsp_gpio_rs485_de_get"):
   ("取 RS485 方向的逻辑状态", "无", "1 发送；0 接收", ""),
 ("src/bsp/bsp_gpio.c", "bsp_gpio_rs485_de_level"):
   ("读 DE 引脚的实际电平", "无", "0 低；1 高", ""),

 ("src/bsp/bsp_rs485.c", "dir_setup_delay"):
   ("方向切换后的建立延时", "无", "无",
    "从改 DE 到收发器真正翻转之间的空转等待"),
 ("src/bsp/bsp_rs485.c", "bsp_rs485_get_direction"):
   ("取当前收发方向", "无", "1 发送；0 接收", ""),
 ("src/bsp/bsp_rs485.c", "bsp_rs485_get"):
   ("取 RS485 控制块指针", "无", "控制块指针", ""),
 ("src/bsp/bsp_rs485.c", "bsp_rs485_is_ready"):
   ("判断 RS485 是否已初始化", "无", "1 已就绪；0 未就绪", ""),
 ("src/bsp/bsp_rs485.c", "bsp_rs485_available"):
   ("取接收缓冲可用字节数", "无", "字节数", "实际读取的是 USART2 的接收缓冲"),
 ("src/bsp/bsp_rs485.c", "bsp_rs485_flush_rx"):
   ("清空 RS485 接收缓冲", "无", "无", ""),

 ("src/bsp/bsp_flash.c", "bsp_flash_erase_sector"):
   ("擦除一个 Flash 扇区", "sector 扇区号", "0 成功；负数为错误码",
    "擦除是整扇区操作，调用前需确认该扇区不存别的数据"),
 ("src/bsp/bsp_flash.c", "bsp_flash_erase_sectors"):
   ("连续擦除多个扇区", "first_sector 起始扇区；count 数量",
    "0 成功；-1 中途失败", ""),
 ("src/bsp/bsp_flash.c", "bsp_flash_write"):
   ("按字向 Flash 写入数据", "addr 目标地址；buf 源数据；len 字节数",
    "0 成功；负数为错误码", "写入前必须保证目标区域已擦除"),
 ("src/bsp/bsp_flash.c", "bsp_flash_read"):
   ("从 Flash 读出数据", "addr 源地址；buf 输出缓冲；len 字节数", "无",
    "Flash 是内存映射的，直接 memcpy 即可"),
 ("src/bsp/bsp_flash.c", "param_save"):
   ("把参数写入参数区", "in 待保存参数指针", "0 成功；-1 参数为空或写入失败",
    "写入后按 CRC 回读校验，保证断电不丢"),

 ("src/bsp/watchdog.c", "watchdog_get"):
   ("取看门狗控制块指针", "无", "控制块指针", ""),
 ("src/bsp/watchdog.c", "watchdog_is_ready"):
   ("判断看门狗是否已启动", "无", "1 已启动；0 未启动", ""),
 ("src/bsp/watchdog.c", "watchdog_feed"):
   ("喂狗并记录时间", "now_ms 当前毫秒", "0 成功；负数为错误码",
    "记录 last_feed_ms 供剩余时间与饿死判断使用"),
 ("src/bsp/watchdog.c", "watchdog_get_remaining_ms"):
   ("取距超时还剩多少毫秒", "now_ms 当前毫秒", "剩余毫秒；未启动返回 0", ""),
 ("src/bsp/watchdog.c", "watchdog_was_reset_by_iwdg"):
   ("判断上次复位是否由看门狗引起", "无", "1 是；0 否",
    "不能直接读 RCC_CSR，时钟初始化时已清标志，这里读缓存的原因"),

 ("apps/bootloader/jump.c", "jump_check"):
   ("校验 App 区镜像是否可跳转", "app_addr App 起始地址", "jump_status_t 状态",
    "检查初始 MSP 是否落在 SRAM、Reset 向量是否落在 Flash；空白 Flash 会被拦住"),
 ("apps/bootloader/jump.c", "jump_to_app"):
   ("跳转到 App 区执行", "app_addr App 起始地址", "jump_status_t 状态",
    "顺序固定：先校验、再关中断、改 MSP/VTOR、开中断、跳；跳错比不跳危险"),

 ("apps/bootloader/ota.c", "ota_str"):
   ("把 OTA 状态码转成可读文字", "st OTA 状态码", "指向静态字符串的指针", ""),
 ("apps/bootloader/ota.c", "ota_apply"):
   ("把 B 区镜像搬运到 A 区", "p 参数区指针", "ota_status_t 状态",
    "逐块搬运并累加 CRC；校验不通过时 A 区保持原样"),

 ("apps/freertos/ipc.c", "ipc_init"):
   ("创建任务间通信对象", "无", "pdPASS 成功；pdFAIL 任一对象创建失败",
    "三个队列加两个互斥量，缺一个就整体失败"),

 ("apps/freertos/stm32f4xx_it.c", "fault_report"):
   ("打印异常现场的关键寄存器", "name 异常名；f 入栈帧指针", "无",
    "按 Cortex-M 自动入栈顺序 R0 R1 R2 R3 R12 LR PC xPSR 输出，便于定位死机点"),
 ("apps/freertos/stm32f4xx_it.c", "NMI_Handler"):
   ("不可屏蔽中断入口", "无", "无", "转 fault_report 打印现场"),
 ("apps/freertos/stm32f4xx_it.c", "HardFault_Handler"):
   ("硬件错误异常入口", "无", "无", "转 fault_report 打印现场后死循环"),
 ("apps/freertos/stm32f4xx_it.c", "MemManage_Handler"):
   ("存储器管理异常入口", "无", "无", "转 fault_report 打印现场"),
 ("apps/freertos/stm32f4xx_it.c", "BusFault_Handler"):
   ("总线错误异常入口", "无", "无", "转 fault_report 打印现场"),
 ("apps/freertos/stm32f4xx_it.c", "UsageFault_Handler"):
   ("用法错误异常入口", "无", "无", "转 fault_report 打印现场"),
 ("apps/freertos/stm32f4xx_it.c", "DebugMon_Handler"):
   ("调试监控异常入口", "无", "无", ""),

 ("src/app/actuator_manager.c", "actuator_manager_request_buzzer"):
   ("请求切换蜂鸣器状态", "src 请求来源；on 非 0 为响", "无",
    "告警锁定期间，非告警来源关不掉蜂鸣器"),
 ("src/app/actuator_manager.c", "actuator_manager_get_fan_actual"):
   ("取风扇的实际状态", "无", "1 转；0 停", "实际态可能滞后于目标态"),
 ("src/app/actuator_manager.c", "actuator_manager_get_buzzer_actual"):
   ("取蜂鸣器的实际状态", "无", "1 响；0 静音", ""),

 ("src/app/app_control.c", "app_control_is_alarm"):
   ("判断当前是否处于告警态", "无", "1 告警；0 正常", ""),
 ("src/app/app_control.c", "app_control_get_alarm_count"):
   ("取累计告警次数", "无", "告警计数", ""),

 ("src/app/health.c", "health_get_timeout_count"):
   ("取任务超时累计次数", "无", "超时计数", ""),
 ("src/app/health.c", "health_last_boot_was_watchdog"):
   ("判断上次复位是否由看门狗引起", "无", "1 是；0 否",
    "用于上电后上报异常重启，区分掉电与跑飞"),

 ("src/app/sensor_manager.c", "dht22_pin_input"):
   ("把 DHT22 的 DATA 脚切为输入上拉", "无", "无",
    "单总线读前必须切换；不切主机拉不住总线，读出来全是 1"),
 ("src/app/sensor_manager.c", "dht22_level"):
   ("读 DHT22 的 DATA 脚电平", "无", "0 低；1 高", ""),
 ("src/app/sensor_manager.c", "sensor_manager_set_smoke"):
   ("注入烟雾状态（调试用）", "smoke 非 0 为有烟", "无",
    "直接写快照并提交，用于没接 MQ-2 时联调告警链路"),

 ("apps/bootloader/main.c", "main"):
   ("引导程序入口", "无", "不返回",
    "上电后读参数区、有升级标志就先搬运、再校验 A 区、最后跳进 App"),
}


def make_block(name, item, indent):
    func, params, ret, note = item
    w = ' ' * indent
    out = [w + '/*' + '-' * 76]
    out.append(w + ' * 函数名 : ' + name)
    out.append(w + ' * 功能   : ' + func)
    out.append(w + ' * 参数   : ' + params)
    out.append(w + ' * 返回   : ' + ret)
    if note:
        out.append(w + ' * 说明   : ' + note)
    out.append(w + ' *' + '-' * 76 + '*/')
    return out


def process(rel, dry):
    path = os.path.join(FW, rel)
    text, enc, eol = F.read_text(path)
    body = text.replace('\r\n', '\n')
    lines = body.split('\n')
    todo = [(k[1], v) for k, v in H.items() if k[0] == rel]
    insert_at = []
    for fname, item in todo:
        pat = fname + '('
        for i, l in enumerate(lines):
            s = l.strip()
            if pat not in s:
                continue
            if s.endswith(';') or s.startswith('*') or s.startswith('/*'):
                continue
            # 【必须排除调用点】if (led_is_on(id) != 0U) 也叫 led_is_on(...
            # 定义行的行首一定不是这些关键字
            if re.match(r'(if|for|while|switch|else|do|return|case)\b', s):
                continue
            # 必须是定义：本行以 ')' 结尾（或行尾就是函数签名），下一行是 {
            j = i + 1
            while j < len(lines) and not lines[j].strip():
                j += 1
            nxt = lines[j].strip() if j < len(lines) else ''
            if not (s.endswith(')') or s.endswith('{')) or '{' not in nxt:
                continue
            if fname == 'main' and not s.startswith('int main('):
                continue
            # 已有函数头注释就跳过
            prev = ' '.join(lines[max(0, i - 4):i])
            if '函数名 :' in prev or '功能   :' in prev:
                break
            insert_at.append((i, fname, item, len(l) - len(l.lstrip(' '))))
            break
    if not insert_at:
        return 0
    insert_at.sort(reverse=True)
    for i, fname, item, ind in insert_at:
        lines[i:i] = make_block(fname, item, ind)
    new = '\n'.join(lines)
    if not new.endswith('\n'):
        new += '\n'
    if not dry:
        F.write_text(path, new, enc, eol)
    return len(insert_at)


def main():
    dry = '--apply' not in sys.argv
    total = 0
    for rel in sorted(set(k[0] for k in H)):
        n = process(rel, dry)
        total += n
        print('%-34s %2d  %s' % (os.path.basename(rel), n, 'dry' if dry else '已写'))
    print('\n合计 %d 个函数头，模式=%s' % (total, 'DRY' if dry else 'APPLY'))


if __name__ == '__main__':
    main()
