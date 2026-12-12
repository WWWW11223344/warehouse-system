# bsp/ · 板级支持

> 外设本身的封装。**严禁出现业务词。**

---

## 包含什么

| 文件 | 作用 | 关键点 |
|---|---|---|
| `bsp_clock.c/h` | 系统时钟 168MHz | APB1 除 4；Flash 5 等待周期；VOS 要等就绪 |
| `bsp_gpio.c/h` | 引脚集中定义 + 上电安全 + 语义化接口 | **先写电平再配模式** |
| `bsp_uart.c/h` | USART1/2/3 + 环形缓冲 + 三个 ISR | ISR 只搬字节；必须处理 ORE |
| `bsp_i2c.c/h` | 软件模拟 I2C 主机 | 开漏；每个等待点带超时；9 脉冲恢复 |
| `bsp_pwm.c/h` | TIM3_CH3 PWM | CCR 先设 0 再使能 |
| `bsp_rs485.c/h` | RS485 半双工收发 | **等 TC 不等 TXE** |
| `watchdog.c/h` | IWDG 看门狗 | 只有健康汇总通过才喂 |
| `mcu_tick.c/h` | DWT 微秒/毫秒延时 | 用 DWT 不用 SysTick（避免和调度器冲突）|
| `cmsis/` | ARM 内核 + 芯片定义 | 🔒 厂商代码，不要改 |
| `stm32_stdperiph/` | ST 标准外设库 | 🔒 厂商代码，不要改 |

---

## 分层的铁律

**`bsp/` 里不允许出现业务词。**

```bash
# 自查：下面这条命令应该没有输出
grep -rniE 'dht22|mq2|ld2410c|buzzer|modbus' firmware/src/bsp/
```

**为什么**：`bsp_uart.c` 不应该知道"这次传的是 Modbus 帧"。
它只知道"发一串字节"。业务知识属于上层。

**破了分层会怎样**：想换个传感器或改协议时，要动 `bsp/`，
而 `bsp/` 是和硬件绑定的，动它就要重新验证硬件 —— 成本高得多。

---

## 与 drivers/ 的区别

| | `bsp/` | `drivers/` |
|---|---|---|
| 关注点 | **外设本身**（USART、I2C、TIM、GPIO）| **挂在总线上的器件**（DHT22、LD2410C）|
| 例子 | `bsp_i2c_send_byte()` | `bh1750_read_lux()` |
| 出现"器件名" | ❌ 不允许 | ✅ 必须 |

关系：`drivers/` **调用** `bsp/`，反过来不行。

---

## 待实测项（都在这里定义）

| 宏 | 定义位置 | 状态 |
|---|---|---|
| `BSP_RS485_DE_PORT/PIN` | `bsp_gpio.h` | ⚠️ **待实测**（当前值 PB12；原 PD7）|
| `BSP_BUZZER_PORT/PIN` | `bsp_gpio.h` | ⚠️ **待实测**（当前值 PB8）|
| `BSP_LD_OUT_PORT/PIN` | `bsp_gpio.h` | ⚠️ **待实测**（当前值 PB1）|
| `BSP_PWR_OUT_ACTIVE_HIGH` | `bsp_gpio.h` | ⚠️ 待实测（当前 0 = 低电平导通）|

**DE 引脚候选优先级**：PB12 > PD7 > PA1 > PD4 > PC8。
自测第 9 项逐个轮询，用万用表盯 U4 的 DE 脚即可定位。

**改这里就能改引脚** —— 这是把引脚集中在 `bsp_gpio.h` 的价值。