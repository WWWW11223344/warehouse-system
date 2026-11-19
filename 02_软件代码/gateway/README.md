# gateway/ · GEC6818 网关

> Linux 网关：Modbus 主站 + 设备管理 + 本地规则 + SQLite + MQTT

---

## 它在系统里的位置

```mermaid
flowchart LR
    PC["PC<br/>MQTT Broker + 看板"]
    GW["GEC6818 网关<br/>★ 本目录"]
    BUS{{"RS485 总线"}}
    N1["STM32<br/>地址 1"]
    N2["WS231<br/>地址 2"]

    GW <-->|MQTT| PC
    GW <-->|USB 转 RS485| BUS
    BUS <--> N1
    BUS <--> N2
```

**它是总线上唯一的主站。**

---

## 目录结构

```
gateway/
├── include/            公共头
│   ├── transport.h         传输层抽象（串口/TCP/CAN 统一接口）
│   ├── gateway_types.h     错误码、设备快照、命令、事件
│   └── gateway_config.h    运行配置结构
├── src/
│   ├── main.c              入口 + 信号 + 优雅退出
│   ├── config.c            读 gateway.conf
│   ├── logger.c            分级日志
│   ├── reactor.c           ★ 单线程事件循环（epoll + timerfd）
│   ├── serial_port.c       ★ termios 串口
│   ├── modbus_master.c     ★ 主站轮询状态机
│   ├── device_manager.c    设备表 + 描述表翻译
│   ├── rule_engine.c       规则引擎
│   ├── storage_sqlite.c    SQLite 存储
│   ├── mqtt_client.c       MQTT 客户端
│   ├── health_monitor.c    健康监控
│   └── threads.c / tcp_device.c / can_device.c / http_api.c   ⬜ 二三阶段
├── config/             运行配置（生成物）
└── tests/              单元测试
```

---

## 编译

### 本机编译（调试用）

```bash
cd gateway
mkdir -p build && cd build
cmake ..
make
```

**依赖**：`libsqlite3-dev`、`libmosquitto-dev`、`pthread`

```bash
sudo apt install libsqlite3-dev libmosquitto-dev
```

### 交叉编译到 GEC6818

```bash
cd gateway
mkdir -p build-arm && cd build-arm
cmake -DCMAKE_TOOLCHAIN_FILE=../../deploy/cross-toolchain.cmake ..
make
```

---

## 运行

```bash
./warehouse-gateway -c /etc/warehouse/gateway.conf
```

**配置项来自 `config/params.csv`**（通过 `tools/scripts/gen_config.py` 生成）。
模板见 `config/gateway.conf.example`，直接拷成 `gateway.conf` 改即可。

**缺项一律用内置默认值**（`gateway_config_defaults`），认不出的键只打 WARN，
所以老配置在新固件上仍然能跑。数值非法（周期为 0、迟滞阈值反了等）会被
`gateway_config_sanitize` 修正并告警，不会带着 0 启动变成忙等。

网关默认依次搜索：`./gateway.conf` → `./config/gateway.conf` → `/etc/warehouse-gateway.conf`

| 配置 | 默认 | 说明 |
|---|---|---|
| `serial.device` | `/dev/ttySAC1` | USB 转 RS485 设备节点 |
| `serial.baudrate` | `9600` | WS231 出厂波特率 |
| `poll.period.stm32` / `poll.period.ws231` | 1000 / 2000 ms | 轮询周期（WS231 放宽，避免和主动上报撞车）|
| `poll.timeout` | `500` ms | 响应超时 |
| `poll.retry` | `2` | 每次请求最多重试几次 |
| `poll.offline_threshold` | `3` | ★ 连续失败几次判离线 |
| `rule.temp_on_x10` / `rule.temp_off_x10` | `300` / `280` | 0.1°C 为单位的迟滞阈值 |
| `rule.temp_linger_ms` | `5000` | 超阈值要持续这么久才动作 |
| `rule.cmd_queue_depth` | `16` | 命令队列深度（有界）|
| `storage.db_path` | `/data/warehouse.db` | SQLite 路径 |
| `storage.batch_rows` / `storage.flush_ms` | `20` / `1000` | 遥测攒批提交条件 |
| `mqtt.broker` / `mqtt.port` | `192.168.137.1` / `1883` | Broker 地址 |
| `mqtt.backoff_min_ms` / `mqtt.backoff_max_ms` | `1000` / `15000` | 指数退避 1s→2s→4s→8s→15s |
| `log.level` | `2` | 0=ERROR 1=WARN 2=INFO 3=DEBUG |
| `modbus.baudrate` | `9600` | 同 `serial.baudrate`（CSV 里的名字）|

---

## 阶段状态

| 文件 | 阶段 |
|---|---|
| `src/threads.c` / `tcp_device.c` / `http_api.c` | ⬜ 二阶段（空壳，**不参与编译**）|
| `src/can_device.c` | 🔷 三阶段（空壳，**不参与编译**）|

把它们排除在编译之外是有意的：空实现链进来会产生"符号存在但什么也不做"的假象。
`tcp_device` 属于二阶段（`serial_port` + WiFi 两条链路），`can_device` 才是三阶段。

---

## 五个关键设计（都是踩过坑才这么写的）

### ① termios 必须清掉这几个标志 ★

```c
tty.c_iflag &= ~(ICRNL | INLCR | IGNCR | IXON | IXOFF);
tty.c_lflag &= ~(ICANON | ECHO | ISIG);
tty.c_oflag &= ~OPOST;
```

**不清 `ICRNL` 的后果**：Linux 终端驱动会把 `0x0D`(CR) 改写成 `0x0A`(LF)，
帧内容被系统改过 → **CRC 全错**。

**为什么难查**：**示波器看线上波形完全正常**，所以会怀疑从站的 CRC 算错了。

### ② 同一时刻只允许 1 条在途请求

RS485 是半双工，多条请求同时在途会撞车。
主站状态机保证 `IDLE` 时才发下一条。

### ③ 双路径接收（因为 WS231 会主动上报）

```text
收到 CRC 正确的帧 → 按地址查设备表 →
    ├─ 有在途请求 且 地址匹配 → 【轮询响应】
    └─ 没有在途请求            → 【主动上报】→ 走事件通道立即联动
```

**任何合法帧都要刷新 `last_seen`**，否则会出现"设备活着却被判离线"。

**超时重试 2 次，连续 3 次失败才判离线** —— 单次失败可能是干扰或和上报撞车。

### ④ 断线时告警先落库

MQTT 断了不能只打日志。**告警必须先写 SQLite**，重连后补发。

### ⑤ 遥测攒批，告警立即提交

| 类型 | 策略 |
|---|---|
| 遥测 | 攒 20 条或 1 秒提交一次事务（减少磁盘 IO）|
| **告警 / 命令** | **立即提交**（不能因为攒批丢了告警）|

---

## 测试

```bash
# 用 CMake（推荐，同时跑两个用例）
cmake -S gateway -B build && cmake --build build
ctest --test-dir build --output-on-failure

# 或者单独编译（不依赖 CMake）
cd gateway/tests
gcc -std=c99 -I ../src -I ../include -I ../../protocol/include \
    test_device_manager.c ../src/device_manager.c ../src/logger.c \
    -o t_device_manager -lm && ./t_device_manager
gcc -std=c99 -I ../src -I ../include -I ../../protocol/include \
    test_rule_engine.c ../src/rule_engine.c ../src/logger.c \
    -o t_rule_engine -lm && ./t_rule_engine
```

| 用例 | 断言数 | 覆盖 |
|---|---|---|
| `test_device_manager.c` | 47 | 按地址查表、字段名取下标、**int16 正/负/零温度**、uint16 缩放、位域不缩放、短帧不越界且 `valid=0`、`last_seen`、失败阈值上升沿、成功后清零 |
| `test_rule_engine.c` | 62 | 滞回（含死区）、持续时间**中断清零**（防累计误触发）、烟雾立即告警且只报上升沿、离线冻结、**优先级 消防>温控>云端**、同级 FIFO、`command_id` 幂等、队列有界且丢弃计数、坏帧范围保护、reset 语义 |

`test_device_manager.c` 还 `#include` 了 `firmware/src/protocol/reg_map.h`，
用它交叉校验"网关字段偏移"和"从站实际寄存器布局"是否一致 —— 抄错一位现场查不出来。

**注意**：`test_device_manager.c` 里【不要】调 `device_manager_store_init()`。
初始化已把从站预置为在线；手动清空会把 `online` 打回 0，"离线上升沿"就永远不出现了。

---

## 部署

见 `../deploy/README.md`。

**上板第一件事是跑自检**：

```bash
sh /tmp/gec6818_check.sh
```

它会检查：USB 转串口设备节点、串口占用、网络、MQTT 端口、SQLite、写权限与空间。