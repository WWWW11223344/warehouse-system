#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""
华为规范 2-4 函数头补齐（第二批：drivers / protocol / apps 里此前漏掉的 52 个）

每条按实际实现写：功能、参数、返回、说明。
说明只写「看代码看不出来的那件事」（时序陷阱、为什么这么判、调用约束），
不写「本函数用于……」这种废话。
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import add_func_headers as A

A.H.clear()
H = A.H


def add(rel, name, func, params, ret, note=''):
    H[(rel, name)] = (func, params, ret, note)


# ---------------------------------------------------------------- apps/baremetal
add('apps/baremetal/main.c', 'main',
    '裸机版入口：按 DIAG_MODE 分派到对应诊断程序，否则进入正式调度主循环',
    '无',
    '诊断模式下返回诊断程序的退出码；正式模式不返回',
    '上电先清 NVIC 悬起中断再分组优先级，否则一使能中断就可能直接进 ISR')

add('apps/baremetal/scheduler.c', 'dwt_us',
    'DWT 周期数换算成微秒',
    'cycles DWT 周期计数',
    '微秒数；SystemCoreClock 为 0 时返回 0',
    '先除后乘，避免 cycles*1000000 溢出')
add('apps/baremetal/scheduler.c', 'sched_get_missed',
    '取某任务累计「到点没来得及跑」的次数',
    'h 任务句柄',
    '错过的轮次数；句柄非法返回 0',
    '这个数持续增长说明该任务被压得太狠，要拆周期')
add('apps/baremetal/scheduler.c', 'sched_get_last_run_us',
    '取上一轮 sched_run() 的总耗时',
    '无',
    '微秒数',
    '和调度周期相减就是剩余余量，判断会不会超时靠它')

# ---------------------------------------------------------------- drivers/bh1750
add('src/drivers/bh1750.c', 'bh1750_trigger',
    '手动触发一次测量：重新下发上电/复位/连续高分辨率三条命令',
    'dev 设备指针；now_ms 当前毫秒',
    'BH1750_OK 成功；BH1750_ERR_PARAM/STATE/I2C 为错误码',
    '只下命令不等结果，结果由 bh1750_poll() 在 120ms 后取')
add('src/drivers/bh1750.c', 'bh1750_get_lux',
    '取最近一次转换成功的光照值',
    'dev 设备指针',
    '光照值 lx；指针为空返回 0',
    '不做有效性判断，要判有效性请用 bh1750_is_valid() 或 bh1750_is_healthy()')

# ---------------------------------------------------------------- drivers/buzzer
add('src/drivers/buzzer.c', 'buzzer_init_dev',
    '初始化蜂鸣器实例',
    'dev 设备指针',
    'BUZZER_OK 成功；BUZZER_ERR_PARAM/STATE 为错误码',
    '上电立即静音，并把响铃时序参数恢复成头文件里的默认值')
add('src/drivers/buzzer.c', 'buzzer_beep_dev',
    '请求响 times 声',
    'dev 设备指针；times 次数；on_ms 每声响多久；off_ms 每声间隔多久',
    'BUZZER_OK 成功；错误码见 buzzer.h',
    '只登记次数，实际节奏交给 buzzer_poll_dev()；times 为 0 等价于常停')
add('src/drivers/buzzer.c', 'buzzer_poll_dev',
    '推进响铃状态机，到点就切换输出电平',
    'dev 设备指针；now_ms 当前毫秒',
    '1 本次改变了输出电平；0 无变化；负数为错误码',
    '非阻塞，全靠 now_ms 差分计时，响几声是在这里记账的')
add('src/drivers/buzzer.c', 'buzzer_is_on_dev',
    '查询蜂鸣器当前是否在响',
    'dev 设备指针',
    '1 正在响；0 静音或指针为空',
    '反映的是引脚实际电平，不是「还想不想响」')
add('src/drivers/buzzer.c', 'buzzer_set',
    '单例接口：常响或常停',
    'on 非 0 常响，0 常停',
    'BUZZER_OK 成功；未初始化返回 BUZZER_ERR_STATE',
    '会清掉待响次数，所以优先于 beep 的响铃队列')
add('src/drivers/buzzer.c', 'buzzer_beep',
    '单例接口：响指定次数',
    'times 次数；on_ms 单声时长；off_ms 间隔时长',
    'BUZZER_OK 成功；未初始化返回 BUZZER_ERR_STATE',
    '时长传 0 时用头文件里的默认值')
add('src/drivers/buzzer.c', 'buzzer_poll',
    '单例接口：推进响铃状态机',
    'now_ms 当前毫秒',
    '1 输出有变化；0 无变化；未初始化返回负错误码',
    '必须被周期调用，否则只登记了次数却一声都不会响')
add('src/drivers/buzzer.c', 'buzzer_is_on',
    '单例接口：查询是否在响',
    '无',
    '1 正在响；0 静音',
    '单例未初始化时返回 0')

# ---------------------------------------------------------------- drivers/ld2410c
add('src/drivers/ld2410c.c', 'ld2410c_init',
    '初始化毫米波人体存在模块',
    'dev 设备指针',
    'LD2410C_OK 成功；LD2410C_ERR_PARAM/STATE 为错误码',
    '按引脚实际电平定初值，避免开机先报无人再跳有人（上层会看到一次假跳变）')
add('src/drivers/ld2410c.c', 'ld2410c_set_timing',
    '设置消抖时间与无人保持时间',
    'dev 设备指针；debounce_ms 消抖毫秒；hold_ms 无人保持毫秒',
    'LD2410C_OK 成功；LD2410C_ERR_PARAM 指针为空',
    '传 0 表示该参数用默认值')
add('src/drivers/ld2410c.c', 'ld2410c_get_raw_level',
    '取最近一次采样到的引脚原始电平',
    'dev 设备指针',
    '0 或 1；指针为空返回 0',
    '未经消抖，只用于排查抖动')
add('src/drivers/ld2410c.c', 'ld2410c_get_presence_ms',
    '取本次「有人」已经持续多久',
    'dev 设备指针；now_ms 当前毫秒',
    '持续毫秒数；当前无人返回 0',
    '可以直接当作停留时长统计用')
add('src/drivers/ld2410c.c', 'ld2410c_uart_poll',
    '把模块串口缓冲里的数据抽干',
    'dev 设备指针；now_ms 当前毫秒（本版未使用）',
    'LD2410C_OK',
    '第一版不解析协议，只保证缓冲不被灌满——环满了会被上层误报成传感器故障')

# ---------------------------------------------------------------- drivers/led
add('src/drivers/led.c', 'led_init',
    '初始化板载 LED',
    '无',
    'LED_OK 成功；LED_ERR_STATE 表示 bsp_gpio 还没初始化',
    '上电默认全灭，故障灯亮着会让人以为真出了事')
add('src/drivers/led.c', 'LED_Init',
    '兼容旧代码的初始化入口',
    '无',
    '无',
    '内部转调 led_init()，返回值丢弃')
add('src/drivers/led.c', 'led_set',
    '设置指定 LED 的开或关',
    'id LED 编号；on 非 0 点亮，0 熄灭',
    'LED_OK 成功；LED_ERR_PARAM 编号非法',
    '同时更新 on_mask，led_is_on() 查的就是它')
add('src/drivers/led.c', 'led_on',
    '点亮指定 LED',
    'id LED 编号',
    '同 led_set()',
    '等价于 led_set(id, 1U)')
add('src/drivers/led.c', 'led_off',
    '熄灭指定 LED',
    'id LED 编号',
    '同 led_set()',
    '等价于 led_set(id, 0U)')
add('src/drivers/led.c', 'led_toggle',
    '翻转指定 LED',
    'id LED 编号',
    'LED_OK 成功；LED_ERR_PARAM 编号非法',
    '编号非法时故意转调 led_set()，让它走统一的参数检查与错误计数')
add('src/drivers/led.c', 'led_is_on',
    '查询指定 LED 是否点亮',
    'id LED 编号',
    '1 亮；0 灭或编号非法',
    '读的是软件记账的 on_mask，不是回读引脚电平')
add('src/drivers/led.c', 'led_get_status',
    '取 LED 层状态块',
    '无',
    '状态块只读指针',
    '含点亮掩码、翻转次数、错误计数，供上层诊断用')

# ---------------------------------------------------------------- drivers/mosfet
add('src/drivers/mosfet.c', 'mosfet_init_dev',
    '初始化风扇功率输出实例',
    'dev 设备指针',
    'MOSFET_OK 成功；MOSFET_ERR_PARAM/STATE 为错误码',
    '先把占空比压到 0，上电就让风扇转起来是安全隐患')
add('src/drivers/mosfet.c', 'mosfet_set_duty_dev',
    '设置风扇占空比',
    'dev 设备指针；duty_percent 0~100',
    'MOSFET_OK 成功；MOSFET_ERR_RANGE/STATE 为错误码',
    '0 判为关断、非 0 判为开启，并分别累计开关次数')
add('src/drivers/mosfet.c', 'mosfet_set_dev',
    '开关风扇（全速或停转）',
    'dev 设备指针；on 非 0 全速，0 停转',
    '同 mosfet_set_duty_dev()',
    '内部换算成占空比 100 与 0 再走调速那一条路')
add('src/drivers/mosfet.c', 'mosfet_is_on_dev',
    '查询风扇是否在转',
    'dev 设备指针',
    '1 在转；0 停转或指针为空',
    '判据是占空比非 0，不是回读引脚')
add('src/drivers/mosfet.c', 'mosfet_get_duty_dev',
    '取风扇当前占空比',
    'dev 设备指针',
    '0~100；指针为空返回 0',
    '')
add('src/drivers/mosfet.c', 'mosfet_set',
    '单例接口：开关风扇',
    'on 非 0 全速，0 停转',
    'MOSFET_OK 成功；未初始化返回 MOSFET_ERR_STATE',
    '')
add('src/drivers/mosfet.c', 'mosfet_set_duty',
    '单例接口：设置风扇占空比',
    'duty_percent 0~100',
    'MOSFET_OK 成功；未初始化返回 MOSFET_ERR_STATE',
    '')
add('src/drivers/mosfet.c', 'mosfet_poll',
    '单例接口：输出自检',
    'now_ms 当前毫秒',
    '0 正常；非 0 表示本次查出异常（已记账）',
    '只有占空比为 0 时才回读引脚电平——PWM 在跑时引脚是方波，读一次没有意义')
add('src/drivers/mosfet.c', 'mosfet_is_on',
    '单例接口：查询风扇是否在转',
    '无',
    '1 在转；0 停转',
    '')
add('src/drivers/mosfet.c', 'mosfet_get_duty',
    '单例接口：取当前占空比',
    '无',
    '0~100',
    '')

# ---------------------------------------------------------------- drivers/status_led
add('src/drivers/status_led.c', 'status_led_init_dev',
    '初始化状态灯实例',
    'dev 设备指针',
    'STATUS_LED_OK 成功；STATUS_LED_ERR_PARAM/STATE 为错误码',
    '清零心跳与闪码记账，两只灯先全灭')
add('src/drivers/status_led.c', 'status_led_poll_dev',
    '推进心跳与闪码两个状态机',
    'dev 设备指针；now_ms 当前毫秒',
    '1 本周期输出有变化；0 无变化；负数为错误码',
    '全部用 now_ms 计时，驱动里不 Delay——Delay 会拖长整个调度周期')
add('src/drivers/status_led.c', 'status_led_set_heartbeat',
    '设置心跳周期',
    'dev 设备指针；heartbeat_ms 心跳毫秒',
    'STATUS_LED_OK 成功；STATUS_LED_ERR_PARAM 指针为空',
    '非 0 时下限压到 50ms（再小会把调度周期压得没余量）；传 0 表示关掉心跳')
add('src/drivers/status_led.c', 'status_led_hold_run',
    '让运行灯常亮或常灭（接管心跳）',
    'dev 设备指针；on 非 0 常亮，0 常灭',
    'LED_OK 成功；负数为错误码',
    '会先关掉心跳，否则两处抢同一个灯会变成乱闪')
add('src/drivers/status_led.c', 'status_led_set_blink_code',
    '设置故障灯闪几下',
    'dev 设备指针；code 次数',
    'STATUS_LED_OK 成功；STATUS_LED_ERR_PARAM 指针为空',
    '换次数立即从头闪，否则用户看到的是半截次数没法数；code 为 0 表示常灭')
add('src/drivers/status_led.c', 'status_led_get_beat_level',
    '取心跳当前电平',
    'dev 设备指针',
    '0 或 1；指针为空返回 0',
    '')
add('src/drivers/status_led.c', 'status_led_get_blink_code',
    '取当前闪码次数',
    'dev 设备指针',
    '次数；指针为空返回 0',
    '')
add('src/drivers/status_led.c', 'status_led_init',
    '单例接口：初始化状态灯',
    '无',
    'STATUS_LED_OK 成功；STATUS_LED_ERR_STATE 引脚未就绪',
    '')
add('src/drivers/status_led.c', 'status_led_poll',
    '单例接口：推进状态机',
    'now_ms 当前毫秒',
    '1 有变化；0 无变化；未初始化返回负错误码',
    '没人调过 init 时会自动补一次，心跳是「程序还活着」的唯一肉眼指示')
add('src/drivers/status_led.c', 'status_led_set_alarm',
    '单例接口：设置告警状态',
    'on 非 0 告警，0 解除',
    'STATUS_LED_OK 成功；未初始化返回负错误码',
    '告警时故障灯闪 3 下，解除时常灭')

# ---------------------------------------------------------------- protocol
add('src/protocol/modbus_slave.c', 'ota_be32_put',
    '把 32 位整数按大端写入目标缓冲',
    'p 目标缓冲首地址；v 待写入的值',
    '无',
    'Modbus 与 OTA 帧都是大端；这里不判 p 是否为空，由调用方保证')
add('src/protocol/ota_client.c', 'ota_client_get',
    '取 OTA 会话状态与进度',
    'state 输出状态；total_len 输出总长；written 输出已写字节',
    '无',
    '三个指针都可以传 NULL，只取需要的那一个')
add('src/protocol/ota_client.c', 'ota_client_end',
    '结束 OTA 会话：整包校验，校验通过就置升级标志',
    'actual_crc32 输出实测 CRC32（失败时也有值，方便网关对照）',
    'OTA_CLI_OK 成功；OTA_CLI_ERR_STATE/LEN/CRC/FLASH 为错误码',
    '校验直接调 Bootloader 用的同一个 fw_verify()，不会出现 App 说 OK 而 Bootloader 说不行')
add('src/protocol/ota_client.c', 'ota_client_take_reset',
    '取「该复位了」标志，读走即清',
    '无',
    '1 需要复位；0 不需要',
    '只返回一次，避免调用方在循环里反复触发复位')
add('src/protocol/reg_map.c', 'reg_map_get_seq',
    '取寄存器区的变化序号',
    '无',
    '序号（每次写寄存器自增）',
    '上位机可用它判断数据是否更新过，省掉重复轮询')


def main():
    dry = '--apply' not in sys.argv
    total = 0
    for rel in sorted(set(k[0] for k in H)):
        n = A.process(rel, dry)
        total += n
        print('%-28s %2d  %s' % (os.path.basename(rel), n,
                                 'dry' if dry else '已写'))
    print('\n合计 %d 个函数头，模式=%s' % (total, 'DRY' if dry else 'APPLY'))


if __name__ == '__main__':
    main()
