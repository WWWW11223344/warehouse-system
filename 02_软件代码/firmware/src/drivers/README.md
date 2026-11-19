# drivers/ · 器件驱动

> 单个器件的时序与命令封装。**不做阈值判断，不做告警联动。**

---

## 包含什么

| 文件 | 器件 | 关键点 |
|---|---|---|
| `led.c/h` | 板载 LED | PF9 / PF10 |
| `status_led.c/h` | 状态指示 + 心跳闪灯 | 500ms 翻转，证明程序没死 |
| `buzzer.c/h` | 板载蜂鸣器（有源）| 上电默认静音 |
| `bh1750.c/h` | 光照传感器 | I2C 0x23；**等 ≥120ms**；`lux = raw / 1.2` |
| `ld2410c.c/h` | 人体存在雷达 | 第一版只读 OUT 引脚；**别用 PC13** |
| `mosfet.c/h` | 风扇功率输出 | **必装续流二极管**；有效电平可配 |
| `public.h` | 公共头文件汇总 | 只 include 不定义 |

---

## 与 bsp/ 的分工

| 层 | 职责 | 例子 |
|---|---|---|
| `bsp_i2c.c` | 起停、发字节、收字节、ACK | `bsp_i2c_read_regs(addr, reg, buf, n)` |
| `bh1750.c` | **BH1750 的命令和换算** | `bh1750_init()` / `bh1750_poll()` |

**`drivers/` 调用 `bsp/`，不直接碰寄存器。**

---

## 所有驱动都是"非阻塞 + 状态结构体"

**这是为了让裸机和 RTOS 共用同一份代码。**

```c
typedef struct {
    uint8_t  present;            /* 器件在不在 */
    uint8_t  valid;              /* 本次数据可信 */
    uint16_t lux;                /* 最近一次有效值 */
    uint32_t read_count;
    uint32_t error_count;
    uint8_t  consecutive_errors; /* 连续失败次数，上层用它判故障 */
} bh1750_t;

int bh1750_poll(bh1750_t *dev, uint32_t now_ms);   /* 不阻塞！ */
```

`poll()` 里**没有 `Delay`**。需要等的时候（比如 BH1750 要等 180ms 测量），
它只是"记下开始时刻 + 返回 NOT_READY"，下次调度进来再检查。

**代价**：调用方要周期调用它。
**收益**：从裸机迁到 FreeRTOS 时，函数体一行不改。

---

## 故障处理约定

**驱动只报告，不判断。**

| 驱动做 | 驱动不做 |
|---|---|
| 累加 `error_count` / `consecutive_errors` | ❌ 判断"连续 3 次算故障" |
| 保留上次有效值，置 `valid = 0` | ❌ 决定"要不要报警" |
| 返回负错误码 | ❌ 置故障寄存器 |

"连续 3 次失败才算故障"是 `sensor_manager` 的职责 —— 因为那是**业务策略**，
不同场景要求不同（温度传感器可能 5 次，光照 3 次）。