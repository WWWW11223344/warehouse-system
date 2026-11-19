# protocol/ · 协议层（唯一真源）

> **全项目协议代码只有这一份。** 固件、网关、PC 模拟器三处都链接它编译，不各写一份。

---

## 为什么只有一份

```mermaid
flowchart LR
    P["protocol/src/*.c"]
    F["STM32 固件"]
    G["GEC6818 网关"]
    S["PC 双从站模拟器"]
    P --> F
    P --> G
    P --> S
```

**如果各写一份会怎样**：出现"模拟器能通、真设备不通"，而且**极难查** ——
因为两端都"自己看着对"，你没法判断是哪一边的实现有问题。

**一份源码**就保证三端行为完全一致。

---

## 必须遵守的 6 条约束

写在 `README` 里是为了防止有人加一个 `#include "stm32f4xx.h"` 就把整个模块毁了。

| # | 约束 | 原因 |
|---:|---|---|
| 1 | **纯 C99** | Keil(ARMCC) 和 GCC 都要能编 |
| 2 | **不用动态内存** | 嵌入式没有 malloc；用调用方提供的缓冲 |
| 3 | **不用浮点** | 部分 MCU 无 FPU；用整数运算（`raw * 5 / 6`）|
| 4 | **不 include 平台头** | 只能在 `#include <stdint.h>` / `<stddef.h>` 里选 |
| 5 | **缓冲由调用方提供** | 不假设任何全局数组 |
| 6 | **函数可重入** | 不用 `static` 局部状态（状态都在传入的结构体里）|

**违反任一条的后果**：这个模块就无法被三端共用，"唯一真源"直接失效。

---

## 目录内容

| 文件 | 作用 | 关键点 |
|---|---|---|
| `include/crc16.h` + `src/crc16.c` | CRC16-Modbus | 多项式 `0xA001`、初值 `0xFFFF`、低字节先发 |
| `include/modbus.h` | 协议常量 | 功能码、异常码、长度上限 |
| `include/modbus_codec.h` + `src/modbus_codec.c` | 组帧/解帧 | 寄存器值**大端**、CRC **小端**、温度 `int16` |
| `include/frame_parser.h` + `src/frame_parser.c` | 流式分帧 | 长度预测 + CRC 重同步 |
| `include/ring_buffer.h` + `src/ring_buffer.c` | 环形缓冲 | 容量 2 的幂；溢出丢新不丢旧 |
| `tests/` | 5 个单元测试 | **327 项断言**，PC 上可跑 |

---

## 怎么编译

### 编成静态库（网关用）

```bash
cd protocol
gcc -std=c99 -Wall -Wextra -I include -c src/*.c
ar rcs libprotocol.a *.o
```

### 直接编进固件

在 Keil 里把这 4 个 `.c` 加进 `PROTOCOL_SHARED` 组，IncludePath 加 `..\..\..\protocol\include`。

---

## 怎么跑测试

```bash
cd warehouse-system

# 一次跑全部（5 个）
bash tools/scripts/run_tests.sh

# 或单独跑某一个
gcc -std=c99 -Wall -Wextra -I protocol/include \
    protocol/src/crc16.c protocol/src/modbus_codec.c protocol/src/frame_parser.c \
    protocol/tests/test_frame_parser.c \
    -o build/test_frame_parser.exe && ./build/test_frame_parser.exe
```

**当前状态：327 项断言全部通过。**

---

## 测试基准来自设备手册

**不要用"自己算出来的期望值"做测试** —— 实现错了会连带测试一起错，等于没测。

本项目用的是：

| 来源 | 内容 |
|---|---|
| 国际标准 | `crc16("123456789") == 0x4B37` |
| **WS231 产品手册** | 4 组真实报文字节（读数据/读配置/改地址/读响应）|

**这 4 组帧足够验证 CRC、字节序、大端/小端、功能码处理全部正确。**

---

## 最容易踩的坑（都在测试里固化了）

| 坑 | 表现 |
|---|---|
| CRC 字节序搞反 | 算出来对，用 `& 0xFF` 取错高低字节 |
| 温度当 uint16 | 负温度显示成 6 万多度 |
| 寄存器值当小端 | 地址解析出来完全不对 |
| 异常响应没先判断 | 把异常帧当数据解析，得到垃圾值 |
| CRC 错丢整帧 | 帧头错位后永远同步不回来 |