# 云边数智仓储系统 · 项目资料包

> **一句话定位**：基于 STM32 + Linux 边缘网关的仓储环境与安全监控系统，打通「传感器 → 现场总线 → 边缘网关 → 云端 → 本地触摸屏」完整链路。
>
> **整理日期**：2026-06（**2026-11 更新到 v2**：加入 FreeRTOS + Bootloader/OTA）
> **原始工程目录**：`C:\Users\we\Desktop\warehouse-system`（本包是它的重新整理版）
>
> **当前版本：v2** —— 在 v1（裸机跑通）之上增加了 **FreeRTOS 任务化** 与 **Bootloader + A/B 双区 OTA**。

---

## 一、这个包有什么用

把散落在工程各处的东西，按**"看硬件"和"看代码"**两条线重新组织：

| 目录 | 内容 | 给谁看 |
|---|---|---|
| **`00_项目书\`** | **一份完整的项目书**：系统架构图（mermaid）、模块与技术对应表、逐模块详细接线、通信协议、控制策略、测试验证（**含云端数据截图**） | 立项 / 验收 / 答辩 / 交接 |
| **`01_硬件资料\`** | 每个硬件模块一份独立文档：型号、引脚、参数、接线、驱动要点、踩过的坑、验证方法 | 要接线 / 要排查硬件 / 要答辩讲硬件的人 |
| **`02_软件代码\`** | 完整源码（已剔除编译产物），含 v1 裸机版与 v2 RTOS+OTA 版 | 要读代码 / 要改代码的人 |

---

## 二、v2 更新了什么（相对 v1）

| 能力 | v1 | **v2（当前）** |
|---|---|---|
| 调度 | 裸机时间片 + 主循环 | **FreeRTOS，5 个任务**（modbus / control / sensor / health / report） |
| 固件升级 | 只能接 J-Link 刷 | **Bootloader + A/B 双区 OTA**，9600 bps 下 37 秒，支持断电恢复 |
| 异常保护 | 无 | CRC 最短帧修正 / 分帧方向开关 / 485 发送期间关接收 |
| 自动化验证 | 手工跑 | **461 项单元测试 + 15 项镜像验收 + 6 项故障注入** |
| 相关文档 | 01~08 | 新增 **09_OTA原理与实现** / **10_异常处理策略** / **11_分帧设计说明** |

```text
v2 新增的代码位置（都在 02_软件代码\ 下）：
  firmware/apps/bootloader/     Bootloader（校验 + 搬运 + 跳转）
  firmware/apps/freertos/       RTOS 版主程序（5 任务 + IPC）
  firmware/third_party/FreeRTOS/ 内核源码
  firmware/src/bsp/bsp_flash.*  Flash 读/擦/写
  firmware/src/protocol/fw_image.* / ota_client.*   固件校验 + OTA 客户端
  protocol/src/crc32.c + include/fw_header.h        CRC32 与固件头
  tools/ota_test.py / ota_fault_test.py             PC 侧升级与故障注入工具

★ Flash 布局变了：v1 是"整片给 App"，v2 是
  0x08000000 Bootloader(64K) / 0x08010000 参数区(64K) /
  0x08020000 A区(256K) / 0x08060000 B区(256K)
  → 所以 v2 必须【先刷 Bootloader 再刷 App】，详见 02_软件代码\README.md 第三节
```

---

## 三、目录结构

```text
云边数智仓储系统_warehouse-system\
│
├── README.md                                  ← 本文件（总入口）
│
├── 00_项目书\
│   ├── 云边数智仓储系统_项目书.md              ★ 立项/验收/答辩用：架构图 + 模块技术表 + 详细接线
│   └── 02_云端MQTT看板.png                    云端数据实收截图（Markdown 直接引用）
│
├── 01_硬件资料\
│   ├── 00_硬件总览与接线总表.md                ★ 先看这个：模块清单 + 引脚表 + 接线表 + 供电
│   ├── 01_主控STM32F407最小系统.md              时钟树 / 启动流程 / 复位 / SWD
│   ├── 02_电源与供电.md                        供电拓扑 / 独立供电 / 去耦 / 上电安全
│   ├── 03_RS485总线与SP3485.md                 差分原理 / DE 方向控制 / 终端匹配 / 12 个坑
│   ├── 04_第三方探测器_WS231.md                 寄存器表 / 改址流程 / 主动上报
│   ├── 05_光照传感器_BH1750.md                 I²C 原理 / 开漏上拉 / 非阻塞状态机
│   ├── 06_毫米波雷达_LD2410C.md                OUT 引脚 / UART 帧格式 / 消抖与保持
│   ├── 07_执行器_风扇蜂鸣器LED.md              MOSFET 驱动 / 续流二极管 / PWM 计算
│   └── 08_边缘网关与触摸屏_GEC6818.md          framebuffer / 触摸屏 / 开机自启 / 部署
│
├── 02_软件代码\
    ├── protocol\       协议层（三端共用：CRC / Modbus 编解码 / 分帧 / 环形缓冲）
    ├── firmware\       固件（BSP / 驱动 / 应用 / 诊断程序 / FreeRTOS 二阶段）
    ├── gateway\        Linux 网关（事件循环 / Modbus 主站 / 规则引擎 / SQLite / MQTT）
    ├── tools\          工具（触摸屏 UI / Modbus 模拟器 / 串口桥 / 探测工具）
    ├── deploy\         部署（交叉编译脚本 / 开机自启 S99 / 配置 / 测试脚本）
    ├── config\         参数表
    ├── docs\           工程文档（架构 / 接线 / 寄存器 / 踩坑 / 测试报告）
    ├── third_party\    第三方库
    ├── README.md       ← 原工程的说明
    ├── CHANGELOG.md
    └── PROGRESS.md
```

---

## 四、硬件采购清单

| # | 模块 | 淘宝口令 | 链接 |
|---|---|---|---|
| 1 | MOSFET 驱动模块 | `CZ321` | [点击打开](https://e.tb.cn/h.j2de6M56K4VY97v?tk=K3lRTuvggS2) |
| 2 | RS485 烟雾传感器 | `HU591` | [点击打开](https://e.tb.cn/h.jcGCjzs6BPPmBKu?tk=CdeOTuF5EjE) |
| 3 | 毫米波雷达 LD2410C | `CZ007` | [点击打开](https://e.tb.cn/h.jcGsoxcVm8Bg5np?tk=IaKNTuFtGiN) |
| ~~4~~ | ~~光照传感器 GY-302~~ **不采购** | ~~`MF168`~~ | 驱动已写完并编进固件，**实物未装**，`light` 恒为 0 |
| 5 | 12V 散热风扇 | `CA381` | [点击打开](https://e.tb.cn/h.j1IXVZHNCXvFOmb?tk=10A8TuF5EQc) |
| 6 | USB 转 RS485 模块 | `CA381` | [点击打开](https://e.tb.cn/h.jcGsoCp9Vt2VHGv?tk=3vgjTuF5EQ8) |

> 完整商品名称与说明见 [项目书 3.3 节](00_项目书/云边数智仓储系统_项目书.md#33-硬件采购清单含购买链接)。

---

## 五、系统架构

```mermaid
flowchart LR
    subgraph P["感知层"]
        direction TB
        STM32["STM32F407（从站 1）<br/>光照 / 人体 / 风扇<br/>蜂鸣器 / 故障码"]
        WS231["WS231（从站 2）<br/>温度 / 湿度 / 烟雾<br/>水浸 / 门磁"]
    end

    subgraph E["边缘层"]
        direction TB
        GW["GEC6818（ARM Linux）<br/>warehouse-gateway<br/>轮询 · 规则 · 落库<br/>上云 · 命令下发"]
        UI["warehouse_ui<br/>触摸屏 480×800"]
        RULE["规则引擎"]
        UI <-->|"Unix socket"| RULE
        RULE -.->|"规则/命令"| GW
        GW -.->|"数据/状态"| RULE
    end

    subgraph C["云端"]
        direction TB
        BROKER["broker"]
        PUB["公网 broker"]
        DASH["浏览器看板"]
        BROKER --> PUB --> DASH
    end

    STM32 -- "RS485" --> GW
    WS231 -- "Modbus RTU 9600 8N1 半双工" --> GW
    GW -- "MQTT QoS0/1 + LWT" --> BROKER
```

---

## 六、硬件清单速览

| 模块 | 型号 | 接口 | 关键参数 |
|---|---|---|---|
| 主控 MCU | STM32F407ZGT6 | — | 168 MHz，Cortex-M4F，LQFP144 |
| 边缘网关 | GEC6818 | 网口 / USB | ARMv7 8 核，Linux 3.4.39，软浮点，glibc 2.23 |
| RS485 收发器 | SP3485（U4） | USART2 | 9600 8N1 半双工，DE = PG8 |
| 光电感烟探测器 | WS231 | RS485 / Modbus | 12V，从站地址 2 |
| 光照传感器 | ~~BH1750（GY-302）~~ **不采购** | I²C（预留 PB6/PB7） | 地址 0x23，0~54612 lx；**本版未装 → `light` 恒 0** |
| 毫米波雷达 | LD2410C | UART / OUT | 5V，24GHz，UART 256000 |
| 风扇 | 直流风扇 + N-MOS | PWM（TIM3_CH3） | 12V，PB0 高电平导通 |
| 蜂鸣器 | 有源蜂鸣器 + S8050 | GPIO | PF8，高电平响 |
| 触摸屏 | gslX680 电容屏 | /dev/input/event0 | 480×800 横屏 |

**完整引脚表见** → [`01_硬件资料\00_硬件总览与接线总表.md`](01_硬件资料/00_硬件总览与接线总表.md)

---

## 七、怎么用这个包

### 场景 A：要接线

```text
① 读 01_硬件资料\00_硬件总览与接线总表.md 的「三、接线总表」
② 按模块查对应的详细文档（03~07）
③ 接完跑硬件自测（00 文档的「八、硬件自测清单」）
```

### 场景 B：要排查故障

```text
① 先看 00 文档的「六、最容易搞错的 8 个点」—— 80% 的问题在这
② 再查对应模块文档的「常见坑」章节（每条都是 现象 → 根因 → 怎么定位 → 怎么修）
③ 每份模块文档末尾都有「排错决策树」和「【待实测】清单」
```

### 场景 C：要读/改代码

```text
① 02_软件代码\README.md 看工程说明
② protocol\      ← 先看，这是三端共用的协议实现，理解帧格式
③ firmware\      ← MCU 侧（注意：这些文件是 GBK 编码 + 混合换行，别改编码！）
④ gateway\       ← Linux 侧（UTF-8 + LF）
⑤ deploy\build_arm.sh ← 交叉编译脚本
```

### 场景 D：要答辩

```text
① 本 README 的「三、系统架构」+「四、硬件清单」—— 开场用
② 01_硬件资料\00 文档的「六、最容易搞错的 8 个点」—— 体现深度
③ 各模块文档的「常见坑」—— 体现工程能力
```

---

## 八、⚠️ 改代码前必须知道的编码规则

> **v2 新增三条，踩过的都写在这里：**
>
> ```text
> ① 三个 Keil 工程的 IROM 必须不同：
>      Bootloader 0x08000000 / 0x10000
>      App        0x08020000 / 0x40000
>      （改错会互相覆盖；改完要在 Options → Target 里亲眼确认）
> ② App 工程必须有 VECT_TAB_OFFSET=0x20000
>      （否则 SystemInit 把 VTOR 冲回 0 → 一进中断就 HardFault）
> ③ 三个工程都要有 FRAME_PARSER_SLAVE_SIDE=1
>      （否则 OTA 的 0x41~0x44 长度预测错 → 升级必失败）
> ```



**这个工程里不同目录的编码不一样，改错会导致编译失败或文件损坏：**

| 目录 | 编码 | 换行 | 说明 |
|---|---|---|---|
| `firmware\**` | **GBK** | 混合（部分 LF、部分 CRLF） | Keil/ARMCC 工程，**不要点"统一编码/统一换行"** |
| `protocol\**` | **GBK** | 混合 | 三端共用，同样是 GBK |
| `gateway\**`、`tools\**`、`deploy\**`、`docs\**` | **UTF-8 无 BOM** | LF | Linux 侧 |

**踩过的坑**：曾用 GBK 往返 + 换行替换处理 `main.c`，结果每行尾被插入 `0x3F` 字节，产生 **86 个编译错误**。

**安全做法**：用十六进制编辑器或 `[System.IO.File]::ReadAllBytes` / `WriteAllBytes` 做字节级操作，不要用文本编辑器"另存为"。

---

## 九、已知问题与未验证项（诚实清单）

| # | 问题 | 状态 |
|---|---|---|
| 1 | MQTT 无认证无加密（公共 broker 允许匿名） | ⚠️ 演示可用，生产不可 |
| 2 | 复位告警可远程触发（应改为仅本地触摸屏） | ⚠️ 未改 |
| 3 | 雷达 OUT 引脚 PB1 **暂定，未实测确认** | ⚠️ 待实测 |
| 4 | RS485 偏置电压验算 41.6mV 与实测 2V 差 50 倍 | ⚠️ **未查清** |
| 5 | 触摸屏全屏刷新 83ms（超一帧扫描 16.7ms） | ⚠️ 靠脏检查规避，理论有撕裂风险 |
| 6 | `ld2410c_poll()` 恒返回 0/1，抖动报警传不到应用层 | ⚠️ 未修 |
| 7 | `BORRSTF` 未处理（欠压复位读不到） | ⚠️ 未修 |
| 8 | 5 处源码注释滞后（USART2/3 注释写反等） | ⚠️ 未修 |
| 9 | `storage.db_path` 配置与 UI 默认路径不一致 | ⚠️ 需统一 |
| 10 | 24 小时连续稳定性测试 | ❌ 未做 |
| 11 | MCU Flash / RAM 占用测量 | ❌ 未做 |
| 12 | Modbus 响应时间精确测量 | ❌ 未做 |
| 13 | FreeRTOS 迁移 | ⚠️ 只做了代码预埋 |

---

## 十、关键参数速查

| 项 | 值 |
|---|---|
| 系统时钟 | 168 MHz（HSE 8MHz × PLL M=8/N=336/P=2） |
| APB1 / APB2 | 42 MHz / 84 MHz |
| 定时器时钟（TIM3 挂 APB1） | **84 MHz**（APB 分频 ≠ 1 时 ×2） |
| RS485 波特率 | 9600 8N1 半双工 |
| 雷达波特率 | **256000** 8N1 |
| 调试口 | USART1，115200 |
| I²C 器件地址 | BH1750 = **0x23**（预留，本版未装） |
| Modbus 从站地址 | STM32 = **1**，WS231 = **2** |
| 网关 IP | **192.168.137.2/24** |
| PC broker | 192.168.137.1:1884 → bridge → broker.emqx.io:1883 |
| MQTT 主题 | `warehouse/telemetry` / `event` / `status` / `cmd` |
| PWM 频率公式 | `f = 84MHz / ((PSC+1)(ARR+1))` |
| 网关二进制 | 约 1,544,616 字节，静态链接 |

---

## 十一、一分钟启动（板子已部署好时）

```sh
# 板子上（SecureCRT COM3 / 115200）
/etc/init.d/S99warehouse-gateway start      # 全部启动
/etc/init.d/S99warehouse-gateway status     # 看状态
tail -f /root/gw.log                        # 看日志
```

**启动成功的三个标志**：
```text
① 日志：在线 2/2
② 日志：已连接 broker 192.168.137.1:1884
③ 屏幕上数字在跳动
```

**PC 上看云端数据（两种方式）**：

```powershell
# 方式 A：命令行（本机 broker 在 1884，必须带 -p，否则默认走 1883 会连不上）
& "C:\Program Files\mosquitto\mosquitto_sub.exe" -h 192.168.137.1 -p 1884 -t "warehouse/#" -v
```

```text
方式 B：浏览器（推荐演示用）
  ① https://mqttx.app/web-client          ← 本项目截图用的就是这个
     或 http://www.emqx.io/online-mqtt-client
  ② Host = broker.emqx.io   Port = 8083（WebSocket，不是 1883）
  ③ Topic = warehouse/#     → Connect → Subscribe
```

> **端口配对规则**：`ws://` 配 **8083**、`wss://` 配 **8084**。填错组合连不上，且报错不明显。
> 详见 [项目书 8.4 节](00_项目书/云边数智仓储系统_项目书.md#84-云端可视化平台怎么看数据)。

---

## 十二、文档索引

| 想知道什么 | 看哪里 |
|---|---|
| 系统整体怎么设计的 | 本 README「三、系统架构」+ `02_软件代码\docs\00_架构说明.md` |
| 引脚怎么接 | `01_硬件资料\00_硬件总览与接线总表.md` |
| 某个硬件怎么用 | `01_硬件资料\01~08` 对应文档 |
| 踩过哪些坑 | `02_软件代码\docs\07_踩坑记录.md`（26 条）+ 各模块文档的「常见坑」 |
| 寄存器怎么映射 | `02_软件代码\docs\03_寄存器映射.md` |
| 测试结果 | `02_软件代码\docs\06_测试报告.md` |
| 代码怎么编 | `02_软件代码\deploy\build_arm.sh` |
| 怎么部署到板子 | `01_硬件资料\08_边缘网关与触摸屏_GEC6818.md` |
