# src/protocol/ · 协议封装

> 把顶层 `protocol/`（平台无关的算法）接到 STM32 的外设上。**薄封装，不重写算法。**

---

## 与顶层 protocol/ 的区别

| | 顶层 `protocol/` | 本目录 `firmware/src/protocol/` |
|---|---|---|
| 内容 | CRC、编解码、分帧、环缓冲 | 寄存器镜像、从站状态机 |
| 平台 | **平台无关**（纯 C99）| **STM32 专用** |
| 谁用 | 固件 + 网关 + PC 模拟器 | 只有固件 |
| 能不能碰硬件 | ❌ 不能 include 任何平台头 | ✅ 可以 |

**调用关系**：本目录 `#include "modbus_codec.h"`（顶层），反过来不行。

---

## 包含什么

| 文件 | 作用 | 关键点 |
|---|---|---|
| `reg_map.c/h` | 寄存器镜像 + 命令标志 | **写回调只置标志，不干活** |
| `modbus_slave.c/h` | Modbus RTU 从站状态机 | 地址不符静默；CRC 错静默；异常码 `\|0x80` |

---

## 从站处理流程

```mermaid
flowchart TB
    A["收到一帧（已过 CRC）"]
    B{"地址是我的?"}
    S["静默丢弃"]
    C{"功能码?"}
    D["0x03/0x04 读寄存器"]
    E["0x06 写单寄存器"]
    F["0x10 写多寄存器"]
    G["其他 → 异常 0x01"]
    H["访问 reg_map"]
    I["组响应帧 → 调用方发送"]

    A --> B
    B -->|否| S
    B -->|是| C
    C --> D --> H
    C --> E --> H
    C --> F --> H
    C --> G --> I
    H --> I
```

---

## ★ 写回调只置标志

```c
case REG_FAN_CMD:
    s_fan_cmd_value = (uint8_t)value;
    s_fan_cmd_flag  = 1U;      /* 只置标志，立刻返回 */
    break;
```

**为什么不在回调里直接操作 GPIO**：

1. **Modbus 响应有时间要求**（主站超时通常 500ms）。
   在回调里等 PWM 稳定会拖长响应，主站可能判离线重试；
2. **业务判断属于 app 层**。"风扇最小保持 5 秒"、"告警时云端不能关蜂鸣器"
   这些规则不该混进协议层；
3. **防重复执行**。`take` 之后清标志，同一条命令不会被执行两次。

**app 层的用法**：

```c
uint8_t cmd;
if (reg_map_take_fan_cmd(&cmd)) {          /* 取走并清标志 */
    actuator_manager_request_fan(ACT_SRC_CLOUD, cmd);   /* 真正去执行 */
}
```

---

## 寄存器表在哪

**定义在 `reg_map.h`**，完整表格见 `docs/03_寄存器映射.md`。

改寄存器表时要同步改三处：

| 位置 | 用途 |
|---|---|
| `firmware/src/protocol/reg_map.h` | 从站地址定义 |
| `firmware/src/protocol/reg_map.c` | 读写实现与边界 |
| `tools/modbus_simulator/sim_types.h` | 模拟器的 `SIM_REG_*` |
| `docs/03_寄存器映射.md` | 文档 |

⚠️ **不改模拟器会出现"模拟器测试全过、真板子数据全错"**，而且数值看着像那么回事，很难发现。