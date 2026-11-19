# src/app/ · 应用层

> 业务逻辑。**禁止直接操作 GPIO/USART 寄存器**（要走 drivers 层）。

---

## 包含什么

| 文件 | 作用 | 关键点 |
|---|---|---|
| `sensor_manager.c/h` | 采集管理、故障判定、快照 | **连续 3 次失败才判故障**；保留上次有效值 |
| `actuator_manager.c/h` | 执行器状态机 | **最小保持时间 5 秒**；目标态/实际态分离 |
| `app_control.c/h` | 本地规则引擎 | 滞回 30/28°C；**消防 > 温控 > 云端** |
| `health.c/h` | 心跳汇总 + 喂狗决策 | 全部新鲜才喂狗 |

---

## 三个必须的设计点

### ① 全部写成非阻塞

```c
/* ✅ 只做一次检查就返回 */
void app_control_step(uint32_t now_ms);

/* ❌ 不要这样 */
void app_control_bad(void) {
    Delay_ms(3000);         /* 把 CPU 占死 3 秒 */
    turn_on_fan();
}
```

**需要"等 3 秒"时的正确做法**：记住进入高温的时刻，每次进来检查差值。

```c
if (temp >= APP_TEMP_ON_X10) {
    if (high_start_ms == 0U) {
        high_start_ms = now_ms;        /* 首次检测到，记时刻 */
    } else if ((now_ms - high_start_ms) >= APP_TEMP_ON_HOLD_MS) {
        actuator_manager_request_fan(ACT_SRC_LOCAL, 1U);   /* 时间到，动作 */
    }
} else {
    high_start_ms = 0U;                /* 温度回落，取消计时 */
}
```

**收益**：这套代码从裸机迁到 FreeRTOS 时**一行不改**。

### ② 故障判定是业务策略，放在这里

**驱动只报告失败，不判断是不是故障。**

```c
/* driver 做：累加计数 */
dev->consecutive_errors++;

/* app 层做：判断策略 */
if (dev->consecutive_errors >= SENSOR_FAIL_THRESHOLD) {
    reg_map_set_fault(FAULT_LIGHT_SENSOR);
}
```

**为什么要分开**：不同器件的容忍度不同（温度可能 5 次，光照 3 次），
而且"连续 3 次"这个数字应该可配置，不该写死在驱动里。

### ③ 优先级：消防 > 温控 > 云端

```c
typedef enum {
    ACT_SRC_CLOUD = 0,      /* 最低 */
    ACT_SRC_LOCAL = 1,      /* 温控 */
    ACT_SRC_ALARM = 2       /* 最高 */
} actuator_src_t;
```

**告警期间锁住蜂鸣器**：云端命令不能关掉正在响的消防告警。
需要人工复位（写 `REG_ALARM_RESET`）才解除。

---

## 分层自查

```bash
# 下面这条命令应该没有输出（app 层不该直接碰寄存器）
grep -rniE 'GPIO_|USART_|I2C_|TIM_' firmware/src/app/
```

app 层要通过 `drivers/` 和 `protocol/` 的接口干活：

```
app_control  →  actuator_manager  →  mosfet / buzzer      （drivers）
sensor_manager → bh1750 / ld2410c                          （drivers）
sensor_manager → reg_map                                   （protocol）
```