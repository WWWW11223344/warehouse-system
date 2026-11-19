# warehouse-system · 软件代码

> 基于 **STM32F407ZGT6（FreeRTOS 从站）** 与 **GEC6818（ARM Linux 网关）** 的云边数智仓储监控系统。
>
> **当前版本：第二版（v2）** —— 在 v1 裸机版本之上加入了 FreeRTOS 任务化、Bootloader + A/B 双区 OTA、异常保护与自动化测试。

---

## 一、两版代码的关系

| | v1（一阶段） | v2（二阶段，当前） |
|---|---|---|
| 调度 | 裸机时间片 + 主循环 | **FreeRTOS，5 个任务** |
| 从站 | 裸机 Modbus RTU 从站 | 同左，但跑在独立任务里，带互斥量保护 |
| 升级 | **无**（只能接 J-Link 刷） | **Bootloader + A/B 双区 OTA**，支持断电恢复 |
| 测试 | 手工跑 | **461 项单元测试 + 15 项镜像验收 + 6 项故障注入** |
| 代码位置 | `firmware/apps/baremetal/`（保留，现主要作诊断用） | `firmware/apps/freertos/` + `firmware/apps/bootloader/` |

```text
v1 不是"废弃代码"，它有两个作用：
  ① 对照学习：同一套业务逻辑的裸机版与 RTOS 版
  ② 诊断工具：baremetal 目录下有 15 个 diag_*.c，用于分模块验证硬件
```

---

## 二、Flash 布局（v2 才有）

```text
0x08000000 ┌──────────────┐  64KB   Bootloader（S0~S3）    ← IROM 0x08000000 / 0x10000
0x08010000 ├──────────────┤  64KB   参数区（S4）            boot_flag / fw_len / crc32
0x08020000 ├──────────────┤ 256KB   A 区 · 运行区（S5~S6） ← IROM 0x08020000 / 0x40000
0x08060000 ├──────────────┤ 256KB   B 区 · 暂存区（S7~S8）  新固件先收这里，从不运行
0x080A0000 ├──────────────┤ 384KB   未使用（S9~S11）
0x08100000 └──────────────┘
```

⚠️ **三个 Keil 工程的 IROM 必须各不相同，改错会互相覆盖**：

| 工程 | 路径 | IROM1 | 用途 |
|---|---|---|---|
| **Bootloader** | `firmware/apps/bootloader/bootloader.uvprojx` | `0x08000000 / 0x10000` | **必须先刷** |
| **FreeRTOS App** | `firmware/apps/freertos/freertos_app.uvprojx` | `0x08020000 / 0x40000` | 主程序 |
| Baremetal（诊断） | `firmware/apps/baremetal/FreeRTOS.uvprojx` | `0x08020000 / 0x40000` | 只用于诊断 |

```text
★ 刷写顺序：先 Bootloader，后 App。
  顺序反了（只刷 App 不刷 Bootloader）→ 0x08000000 是空白 → 板子完全没反应。
```

---

## 三、编译

### 3.1 必看：编译宏（漏一个都跑不起来）

| 宏 | 加在哪个工程 | 漏了会怎样 |
|---|---|---|
| `STM32F40_41xxx, USE_STDPERIPH_DRIVER` | 三个都要 | 编译报错 |
| **`VECT_TAB_OFFSET=0x20000`** | **只在 FreeRTOS App（和 baremetal）** | 链接地址对，但 `SystemInit` 把 VTOR 冲回 0 → **一进中断就 HardFault** |
| `FRAME_PARSER_SLAVE_SIDE=1` | 三个都要 | 私有功能码（OTA 0x41~0x44）长度预测错 → OTA 必失败 |

### 3.2 Keil（推荐，也是实际产物）

```text
Project → Build Target     （编译）
Flash   → Download         （下载，J-Link / SWD）
```

### 3.3 命令行验证（可选，用于快速自检）

```bash
# 网关（Linux 本机）
make -C gateway

# 单元测试（PC 上跑，不碰硬件）
bash tools/scripts/run_tests.sh

# OTA 镜像验收（PC 上跑真实的 fw_verify）
powershell -ExecutionPolicy Bypass -File tools/scripts/run_ota_host_test.ps1 app.bin
```

### 3.4 实测体积（供参考）

| | Keil + MicroLIB（**发布用**） | 手动 armlink（无 MicroLIB） |
|---|---|---|
| Bootloader | **10,880 B** / 64 KB = 16.6% | 17,692 B |
| App | **27,320 B** / 256 KB = 10.4% | 44,116 B |

> ⚠️ 差 38%，差别全在 C 库（MicroLIB 砍掉了浮点格式化、malloc、文件缓冲等）。
> 被问「固件多大」时，**要说明是哪种编译方式**。

---

## 四、固件任务划分（v2）

| 任务 | 优先级 | 栈（字） | 周期 | 职责 |
|---|---|---|---|---|
| `modbus` | **4** | 640 | 10 ms | 轮询串口 + 从站状态机 + 485 收发 |
| `control` | 3 | 384 | 100 ms | 等快照队列（带 100 ms 兜底），业务判断与执行器 |
| `sensor` | 2 | 384 | 200 ms | I²C / 串口读传感器，提交快照 |
| `health` | 1 | 320 | 500 ms | 心跳汇总 + **心跳全新鲜才喂狗** |
| `report` | 1 | 384 | 5000 ms | 打印状态（5 秒一次，避免刷屏） |

**同步对象**（`apps/freertos/ipc.c`）：

```text
3 个队列：g_q_snapshot（采集→控制）/ g_q_command（命令）/ g_q_event（事件）
2 个互斥量：g_regmap_mutex（寄存器表）/ g_rs485_mutex（总线）
```

---

## 五、OTA 怎么用（v2 新增）

### 5.1 端到端

```bash
# ① 从 Keil 产物生成 bin
fromelf --bin freertos_app.axf --output app_v2.bin

# ② 上传（PC → 板子，走 485）
python tools/ota_test.py --port COM7 --firmware app_v2.bin

# ③ 设备自动复位 → Bootloader 校验 B 区 → 擦 A 区 → 搬运 → 复核 → 跳转新 App
```

### 5.2 只做链路检查（升级前必做）

```bash
python tools/ota_test.py --probe --port COM7 --probe-count 5
```

### 5.3 异常保护测试（6 个故意发错的用例）

```bash
python tools/ota_fault_test.py --port COM7 --firmware app_v2.bin
```

```text
6 个用例：
  CRC 错 / 地址不符       → 期望【静默丢弃】
  没 BEGIN 就 DATA        → 期望 status=1
  offset 跳号             → 期望 status=2
  没传完就 END            → 期望 status=3
  整包 CRC 不符           → 期望 status=5

★ 每个用例后都会再探活一次 0x03 ——
  因为「异常保护」的判据不是「报了个错」，而是「失败了但系统还活着」。
```

### 5.4 实测数据

```text
27,320 字节 → 214 片 × 128 字节 → 9600 bps 下 37.0 秒，平均 0.7 KB/s
```

---

## 六、目录结构

```text
02_软件代码/
├── docs/                文档（00 架构 · 01 硬件确认 · 03 寄存器 · 06 测试报告
│                        · 07 踩坑记录 · 09 OTA原理 · 10 异常处理 · 11 分帧设计）
├── protocol/            ★ 协议层唯一真源（CRC16 / CRC32 / 编解码 / 分帧 / 环缓冲 / 固件头）
│                        —— STM32 与网关两端共用同一份
├── firmware/
│   ├── src/
│   │   ├── bsp/         外设封装（uart / rs485 / i2c / pwm / flash / clock / watchdog）
│   │   ├── drivers/     器件驱动
│   │   ├── protocol/    reg_map / modbus_slave / fw_image / ota_client
│   │   ├── app/         业务逻辑（sensor_manager / actuator_manager / rule_engine）
│   │   └── config/      由 params.csv 自动生成
│   ├── apps/
│   │   ├── bootloader/  ★ v2：校验 + 搬运 + 跳转
│   │   ├── freertos/    ★ v2：5 个任务 + IPC + FreeRTOSConfig
│   │   └── baremetal/   v1：裸机主循环 + 15 个 diag_*.c 诊断固件
│   ├── third_party/FreeRTOS/   内核（tasks / queue / timers / heap_4 / ARM_CM4F port）
│   └── tests/           主机端测试（test_fw_ota_host.c 等）
├── gateway/             GEC6818 网关（Linux）
├── tools/               PC 侧工具：ota_test / ota_fault_test / modbus 模拟器 / 看板 / UI
├── config/              params.csv（参数唯一真源）
├── deploy/              systemd 服务、交叉编译脚本、GEC6818 探测脚本
└── third_party/         第三方库
```

---

## 七、踩过的坑（按「最贵的」排）

| 排名 | 坑 | 一句话 |
|---|---|---|
| 🥇 | `modbus_check_crc` 要求 ≥5 字节 | 最短合法 RTU 帧是 4 字节 → **0x43/0x44 从来不可能工作** |
| 🥈 | 分帧器「扫不到 CRC 就丢数据」 | 帧还没收完就被当垃圾清掉 → 16 字节的 0x41 永远进不来 |
| 🥉 | 私有功能码靠「试 CRC 猜长度」 | 数据帧里装的是固件二进制 → 第 17 片必断 |
| 4 | 方向切换等 `TXE` 而非 `TC` | 削掉最后一个字节 → 数据看着对但 CRC 恒错 |
| 5 | `VECT_TAB_OFFSET` 未定义 | `SystemInit` 把 VTOR 冲回 0 → 一进中断就 HardFault |
| 6 | 两个 `tasks.c` 同名 | 编译成同名 `.o` 互相覆盖 → 链接器只看到一份 |
| 7 | 擦两个扇区 2.4 s > 看门狗 2 s | 擦除期间 CPU 停指，喂不了狗 |

> 完整 58 条见 `docs/07_踩坑记录.md`，异常处理策略见 `docs/10_异常处理策略.md`。

---

## 八、相关文档

| 文档 | 位置 |
|---|---|
| 项目书（架构 / 接线 / 控制策略 / 测试） | `..\00_项目书\云边数智仓储系统_项目书.md` |
| 硬件资料（每个模块一份） | `..\01_硬件资料\` |
| **OTA 原理与实现** | `docs/09_OTA原理与实现.md` |
| **异常处理策略总纲** | `docs/10_异常处理策略.md` |
| **分帧设计说明** | `docs/11_分帧设计说明.md` |
| 测试报告 | `docs/06_测试报告.md` |
| 踩坑记录（58 条） | `docs/07_踩坑记录.md` |

---

## 九、版本

```text
v1  裸机跑通（协议层 + Modbus 从站 + 网关 + 上云）
v2  + FreeRTOS 任务化
    + Bootloader + A/B 双区 OTA（含断电恢复）
    + 异常保护（CRC 最短帧 / 分帧方向开关 / 485 关接收）
    + 自动化验证（461 断言 / 15 项验收 / 6 项故障注入）
```

变更历史见 `CHANGELOG.md`。
