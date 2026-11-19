# CHANGELOG

> 记录**功能在哪一阶段加入**。日常开发进度见 `PROGRESS.md`。

---

## 阶段划分

| 阶段 | 主题 | 状态 |
|---|---|---|
| **一阶段** | 裸机跑通（不用 FreeRTOS / WiFi） | 🚧 进行中 |
| **二阶段** | 引入 FreeRTOS | ⬜ 未开始 |
| **三阶段** | 技术扩充（无线 / 多节点 / 界面 / 安全 / OTA） | ⬜ 未开始 |

---

## 已有基础（重组前的原始工程）

| 项 | 说明 | 阶段 |
|---|---|---|
| STM32F407 标准外设库 | `firmware/src/bsp/stm32_stdperiph/` | 基础 |
| CMSIS 内核支持 | `firmware/src/bsp/cmsis/` | 基础 |
| FreeRTOS 内核（V10 系） | `third_party/FreeRTOS/` | 基础 |
| FreeRTOS 移植层 | `third_party/FreeRTOS/portable/RVDS/ARM_CM4F/` | 基础 |
| heap_4 内存管理 | `third_party/FreeRTOS/portable/MemMang/heap_4.c` | 基础 |
| LED 驱动（PF9 / PF10） | `firmware/src/drivers/led.c` | 基础 |
| SysTick 毫秒节拍 | `firmware/src/bsp/mcu_tick.c` | 基础 |
| Keil 工程 | `firmware/apps/baremetal/FreeRTOS.uvprojx` | 基础 |

> ⚠️ **FreeRTOS 已移植但未启用**：`apps/baremetal/main.c` 目前是 LED 初始化 + 空 `while(1)`，
> 没有创建任务、也没有调用 `vTaskStartScheduler()`。一阶段按规划**保持裸机**。

---

## 一阶段 · 裸机跑通

### 批次 1 —— 零硬件协议层

| 模块 | 目标文件 | 状态 |
|---|---|---|
| M12 crc16 | `protocol/src/crc16.c` | ⬜ |
| M20 modbus_codec | `protocol/src/modbus_codec.c` | ⬜ |
| M21 frame_parser | `protocol/src/frame_parser.c` | ⬜ |
| — ring_buffer | `protocol/src/ring_buffer.c` | ⬜ |
| T01 双从站模拟器 | `tools/modbus_simulator/` | ⬜ |

### 批次 2 —— STM32 打底

| 模块 | 目标文件 | 状态 |
|---|---|---|
| M01 bsp_clock | `firmware/src/bsp/bsp_clock.c` | ⬜ |
| M02 bsp_gpio | `firmware/src/bsp/bsp_gpio.c` | ⬜ |
| M03 bsp_uart | `firmware/src/bsp/bsp_uart.c` | ⬜ |
| M11 board_io | `firmware/src/drivers/`（led 已有） | 🚧 部分 |
| M15 scheduler（裸机版） | `firmware/apps/baremetal/scheduler.c` | ⬜ |

### 批次 3 —— 采集与执行

| 模块 | 目标文件 | 状态 |
|---|---|---|
| M04 bsp_i2c | `firmware/src/bsp/bsp_i2c.c` | ⬜ |
| M08 bh1750 | `firmware/src/drivers/bh1750.c` | ⬜ |
| M09 ld2410c | `firmware/src/drivers/ld2410c.c` | ⬜ |
| M05 bsp_pwm | `firmware/src/bsp/bsp_pwm.c` | ⬜ |
| M10 mosfet | `firmware/src/drivers/mosfet.c` | ⬜ |
| M16 sensor_manager | `firmware/src/app/sensor_manager.c` | ⬜ |
| M14 reg_map | `firmware/src/protocol/reg_map.c` | ⬜ |
| M17 actuator_manager | `firmware/src/app/actuator_manager.c` | ⬜ |
| M18 app_control | `firmware/src/app/app_control.c` | ⬜ |

### 批次 4 —— 通信主线 ★

| 模块 | 目标文件 | 状态 |
|---|---|---|
| M06 bsp_rs485 | `firmware/src/bsp/bsp_rs485.c` | ⬜ |
| M13 modbus_slave | `firmware/src/protocol/modbus_slave.c` | ⬜ |
| M07 watchdog | `firmware/src/bsp/watchdog.c` | ⬜ |

### 批次 5 —— 网关与上云

| 模块 | 目标文件 | 状态 |
|---|---|---|
| M19 serial_port | `gateway/src/serial_port.c` | ⬜ |
| M22 modbus_master | `gateway/src/modbus_master.c` | ⬜ |
| M23 device_manager | `gateway/src/device_manager.c` | ⬜ |
| M24 rule_engine | `gateway/src/rule_engine.c` | ⬜ |
| M25 storage_sqlite | `gateway/src/storage_sqlite.c` | ⬜ |
| M26 mqtt_client | `gateway/src/mqtt_client.c` | ⬜ |
| T04 看板 | `tools/dashboard/` | ⬜ |
| 部署 | `deploy/` | ⬜ |

---

## 二阶段 · 引入 FreeRTOS

| 内容 | 目标位置 | 状态 |
|---|---|---|
| 任务化入口 | `firmware/apps/freertos/main.c` | ⬜ |
| 四个任务 | `firmware/apps/freertos/app_tasks.c` | ⬜ |
| 队列 / 互斥 / 通知 | `firmware/apps/freertos/ipc.c` | ⬜ |
| 内核钩子 | `firmware/apps/freertos/freertos_hooks.c` | ⬜ |
| 网关多线程 | `gateway/src/threads.c` | ⬜ |

> `firmware/src/` 下的 bsp / drivers / protocol / app **一行不改**，两个 app 共用。

---

## 三阶段 · 技术扩充

| 内容 | 目标位置 | 状态 |
|---|---|---|
| 断网缓存补发 | 改 `gateway/src/mqtt_client.c` + `storage_sqlite.c` | ⬜ |
| 本地网页看板 | `gateway/src/http_api.c` | ⬜ |
| LD2410C UART 距离 | 改 `firmware/src/drivers/ld2410c.c` | ⬜ |
| 第二块 STM32 节点 | 加一行设备表 | ⬜ |
| ESP32 / ESP-01S 无线 | `firmware/src/app/net_task.c` + `gateway/src/tcp_device.c` | ⬜ |
| CAN / SocketCAN | `gateway/src/can_device.c` | ⬜ |
| TLS + 设备认证 | 改 `gateway/src/mqtt_client.c` | ⬜ |
| OTA 升级 | `firmware/apps/bootloader/` | ✅ 代码完成，待上板验证 |

---

## 变更记录

| 日期 | 变更 |
|---|---|
| 重组日 | 按《项目文件结构设计》完成目录重组：`CORE/FWLIB/HARDWARE/USER/OBJ/FreeRTOS` → `firmware/src/...` + `third_party/FreeRTOS`；根目录更名为 `warehouse-system`；Keil 工程路径与组名同步更新；清理陈旧编译产物 |
| 2026-11-02 | **OTA Step 5 落地 + 工程检查修复**（详见下） |
| 2026-11-02 | `firmware/apps/freertos/tasks.c` → **`app_tasks.c`**：与内核 `third_party/FreeRTOS/tasks.c` 同名，两者都编成 `tasks.o` 会互相覆盖 |
| 2026-11-02 | FreeRTOS App 链接地址 `0x08000000` → **`0x08020000`**（IROM/OCR_RVCT4/TextAddressRange），并新增 Define **`VECT_TAB_OFFSET=0x20000`**；否则 `SystemInit()` 会把 `SCB->VTOR` 冲回 `0x08000000` |
| 2026-11-02 | Bootloader IROM 收窄为 `0x08000000` / `0x10000`（64KB，S0–S3） |
| 2026-11-02 | `ota_client` 新增 `ota_client_take_reset()`：0x43 校验通过后**先把应答发出去、等 TC、停 50 ms**，再由 `task_modbus` 调 `NVIC_SystemReset()` |
| 2026-11-02 | **自检全套跑通**：两个 Keil 工程用 armcc 逐文件编译 + armlink 链接成功；Bootloader 17,624 B / 64 KB（27%），App 43,812 B / 256 KB（17%） |
| 2026-11-02 | 7 个单元测试全部通过（441 项断言）：新增 `protocol/tests/stub_ota_client.c` 补上 `modbus_slave.c` 对 OTA 符号的依赖 |
| 2026-11-02 | 修 `gateway/tests/test_device_manager.c` 两处**过时断言**：WS231 的 smoke 下标 3→5、温度用例写 `regs[0]`→`regs[ti]`（表在 2026-10-10 已整体后移一位，测试没跟着改） |
| 2026-11-02 | 新增 `firmware/tests/test_fw_ota_host.c` + `tools/scripts/run_ota_host_test.sh`：在 PC 上跑**真实 fw_verify**，用真固件验证 15 项（合法/坏 magic/CRC 不符/改 1 bit/length=0/超容量/app_base 错/B→A 搬运） |
| 2026-11-02 | **★ 修 frame_parser 致命 bug：私有功能码（0x41~0x44）永远收不到**。`frame_expected_len()` 对未知功能码返回 0，兜底"扫描找 CRC"分支在帧还没收完时就扫不到，于是把缓冲清到只剩 1 字节。9600 下 16 字节要 16.7ms，而 `task_modbus` 每 10ms 调一次 → 0x41 每帧都被丢。真机现象：`modbus: in=0 crc=0 ans=0`，OTA 永远超时。改为"扫不到就等"，只有缓冲堆到 ADU 上限 256 才丢 1 字节重同步 |
| 2026-11-02 | `test_frame_parser.c`：修正 2 条把该 bug 当规范的断言（`垃圾被计入 bytes_dropped` / `垃圾触发了重新同步`），并新增用例 8 回归测试（0x41 分 3 段 / 逐字节到达都必须拼出整帧）。107 → 119 项 |
| 2026-11-02 | **★ 修 485 半双工致命 bug：发完 flush_rx 会吃掉下一帧开头**。`bsp_rs485_send()` 发完应答后调 `bsp_uart_flush_rx()` 清回显，但主站此时已开始发下一帧，开头字节被一起清掉。真机现象：OTA 传到一半随机丢 1 字节，137 字节的 0x42 数据帧被切成 136，从站回异常码 0x03。改为**发送期间 `bsp_uart_rx_pause()` 关接收中断、`rx_resume()` 恢复**（新增两个 bsp_uart 接口），删除事后 flush |
| 2026-11-02 | **★ 修 frame_parser 第二处：私有功能码改为按已知候选长度精确切帧**（0x41:16/9、0x42:9+len/9、0x43:9/4、0x44:13/4），不再从 4 起逐个长度试 CRC（137 字节要试 130 多次，且任何前缀假匹配都会切出半截帧）。新增 137 字节分 14 批到达的回归用例。122 项 |
| 2026-11-02 | **★ 修 modbus_check_crc 长度下限：5 → 4（0x43 / 0x44 从来不可能工作）**。最短合法 RTU 帧是 4 字节（地址+功能码+CRC2），但校验函数写的是 `frame_len < 5U` 就判错。而 `OTA_END_REQ_LEN` / `OTA_QUERY_REQ_LEN` 都是 4 → 这两个功能码被永久拒绝。真机现象：`0x41`/`0x42` 全部正常、**212 片数据 100% 传完**，最后发 `0x43` 从站一声不响、主站超时；设备端 `drop+4 resync+1`（4 字节被当垃圾丢）。这也与 `FP_MIN_FRAME_LEN = 4` 自相矛盾 |
| 2026-11-02 | `frame_parser` 增加 `FRAME_PARSER_SLAVE_SIDE` 编译期方向开关：从站侧 0x41=16 / 0x42=9+len[6] / 0x43=4 / 0x44=4 直接算出长度，不再靠"试 CRC 猜长度"（数据帧里装的是固件二进制，猜法必然出错）。三个 Keil 工程已加该 Define |
| 2026-11-02 | 新增回归用例：0x41 分 3 段/逐字节、137 字节 0x42 分 14 批、**4 字节 0x43/0x44 必须能切出**。frame_parser 107 → 127 项，全套 461 项 |
| 2026-11-02 | **OTA 端到端打通（真机验证）**：`0x41` 擦 B 区 2.25s → `0x42` 212 片 100% → `0x43` 校验通过 0.61s、实测 CRC32 与固件一致 → 自动复位 → Bootloader 擦 S5/S6、搬运 27076 B、A 区 CRC 复核一致 → 跳转新固件运行。9600 下全程 36.7 秒 |
| 2026-11-02 | 删除 `app_tasks.c` 里为排查 OTA 加的 5 处临时诊断（`rs485dbg` 系列），代码回到干净状态；干净版链接 44,116 字节 |
| 2026-11-02 | **异常保护真机故障注入 6/6 全过**（`tools/ota_fault_test.py`）：CRC 错/地址不符静默丢弃、未 BEGIN 就 DATA → status=1、offset 跳号 → 2、未传完 → 3、整包 CRC 不符 → 5。每个用例后都探活 0x03 通过、全程无复位。另：Keil 保存曾把 `freertos_app.uvprojx` 的 IROM 改回 0x08000000，已改回 0x08020000 |
| 2026-11-02 | **OTA 完整闭环**：用 app_v4.bin（27320 B, CRC32=0x7A1B8FC6，含全部修复）再走一次升级，214/214 片成功、0x43 校验通过、Bootloader 擦 S5/S6 后搬运、A 区 CRC 复核一致，之后异常保护测试仍 **6/6** —— 证明修复版自己也能被升级，且升级后保护依然在 |
