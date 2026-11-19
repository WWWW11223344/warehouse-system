# firmware/ · STM32F407 固件

## 目录结构

```
firmware/
├── src/                    与 app 无关的库代码（裸机和 RTOS 共用）
│   ├── bsp/                外设封装（严禁出现业务词）
│   │   ├── stm32_stdperiph/  ST 标准外设库（厂商代码，不要改）
│   │   └── cmsis/            ARM 内核与芯片定义（厂商代码，不要改）
│   ├── drivers/            器件驱动（只管时序，不做判断）
│   ├── protocol/           把顶层 protocol/ 接到本机外设
│   ├── app/                业务逻辑（与 RTOS 无关，纯回调式）
│   └── config/             自动生成（config_gen.h）
├── apps/
│   ├── baremetal/          一阶段：裸机主循环 + Keil 工程
│   └── freertos/           二阶段：任务化版本
├── startup/                启动文件
└── build/                  编译产物
```

**分层铁律**：

| 目录 | 允许 | 禁止 |
|---|---|---|
| `bsp/` | 外设寄存器操作 | 出现 `bh1750`/`modbus`/`风扇`/`阈值` 这类业务词 |
| `drivers/` | 器件时序、命令 | 阈值判断、告警联动 |
| `protocol/` | 协议状态机 | 直接碰寄存器（要走 drivers） |
| `app/` | 业务逻辑、状态机 | 直接操作 GPIO/USART 寄存器 |

自查方法：在 `bsp/` 里 grep 业务词，出现就是分层破了。

---

## 编译

### Keil（一阶段）

用 Keil uVision 打开 **`firmware/apps/baremetal/FreeRTOS.uvprojx`**，按 F7 编译。

```
输出：firmware/build/obj/FreeRTOS.axf / .hex
列表：firmware/build/listings/
```

**目标芯片**：STM32F407ZGT6（IROM 1MB / IRAM 128KB + CCM 64KB）
**编译宏**：`STM32F40_41xxx, USE_STDPERIPH_DRIVER`
**语言标准**：**必须选 c99**（`Options for Target` → `C/C++` → `Language C`）

**IncludePath 必须是这 7 条**：

```
..\..\src\bsp\cmsis
..\..\src\bsp\stm32_stdperiph\inc
..\..\src\bsp
..\..\src\drivers
..\..\src\protocol
..\..\src\app
..\..\..\protocol\include          ← 三层，顶层 protocol/ 是兄弟目录
```

### 下载

用 **J-Link**（SWD 接口）。板子还带 CH340C 调试口，也可以用它看串口。

---

## 引脚分配

| 功能 | 引脚 | 状态 |
|---|---|---|
| 板载 LED | **PF9 / PF10** | ✅ 已确认（原工程） |
| 调试串口 USART1 | PA9 / PA10 | ✅ 已确认 |
| 业务串口 USART3（接板载 SP3485） | PB10 / PB11 | ✅ 已确认 |
| 人体传感器 USART2 | PA2 / PA3 | ✅ 已确认 |
| I2C1（BH1750 光照） | PB6 / PB7 | ✅ 已确认，地址 0x23 |
| 风扇 MOS | PB0 | ✅ 引脚确认，⚠️ 有效电平待实测 |
| 蜂鸣器 | PB8 | ⚠️ **待实测** |
| **RS485 方向 DE** | **PB12** | ⚠️ **待实测！全项目最大风险**（原 PD7）|

**RS485 DE 引脚必须实测确认** —— 搞错了总线方向永远不对，一个字都收不到，而且现象和"接线错"完全一样。

**候选优先级**：PB12（与 USART3 同侧、P3 跳线附近）> PD7（多数 F4 板常见）> PA1 / PD4 / PC8。
自测第 9 项会**逐个轮询这 5 个候选**，你只用万用表盯 U4 的 DE 脚，一次烧录就能试出来。

实测方法见 `docs/01_硬件确认清单.md`。

---

## 时钟

| 时钟 | 频率 |
|---|---|
| SYSCLK | **168 MHz** |
| AHB | 168 MHz |
| **APB1** | **42 MHz**（USART2/3、I2C1、TIM3 都在这条总线上） |
| APB2 | 84 MHz（USART1） |

⚠️ **APB1 除频必须 ≥ 4**。写成除 2 会让 APB1 跑 84MHz（超规格），表现为串口数据全是乱码。

---

## 一阶段里程碑

| 里程碑 | 标志 |
|---|---|
| 🟢 协议层 | 4 个单元测试在 PC 上全过（不需要硬件） |
| 🟡 STM32 独立运行 | 串口能打印，LED 心跳闪，光照值能读 |
| ⭐ **Modbus 从站** | **PC 用 mbpoll 能读写 STM32 的寄存器** |
| 🔵 闭环 | 网关轮询 + 规则联动 + 上云 |

---

## 相关文档

| 文档 | 说明 |
|---|---|
| `../docs/01_硬件确认清单.md` | 待实测项勾选表 |
| `../docs/03_寄存器映射.md` | Modbus 寄存器表 |
| `../docs/_编码规范.md` | 注释和代码风格 |
| 桌面《易踩坑总结》 | 按现象查原因 |