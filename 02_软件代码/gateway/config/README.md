# gateway/config/ · 运行配置

> `gateway.conf` 由 `config/params.csv` 生成，**已在 `.gitignore` 里。**

---

## 生成方式

```bash
cd warehouse-system
python tools/scripts/gen_config.py
```

会同时生成：

```text
gateway/config/gateway.conf            ← 本目录（运行期文本）
firmware/src/config/config_gen.h       ← 给 STM32（编译期宏）
```

---

## gateway.conf 长什么样

```text
# 由 config/params.csv 自动生成，不要手改
poll.period.stm32=1000
poll.period.ws231=2000
poll.timeout=500
poll.retry=2
poll.offline_threshold=3
modbus.baudrate=9600
modbus.ws231_addr=2
mqtt.broker=192.168.137.1
mqtt.port=1884
mqtt.client_id=gec6818-gateway
mqtt.keepalive=30
storage.db_path=/data/warehouse/warehouse.db
storage.batch_size=20
storage.batch_ms=1000
upload.telemetry_ms=2000
```

---

## 为什么网关用"运行期文本"而固件用"编译期宏"

| | STM32 固件 | 网关 |
|---|---|---|
| 配置形态 | C 宏（编译期常量）| key=value 文本 |
| 改配置要重编吗 | 要 | **不用** |
| 为什么 | Flash 小、RAM 小，编译期常量不占空间 | 要能现场调参；改了重启进程即可 |

**同一个 `params.csv` 喂给两个生成器** —— 这就是"唯一真源"的价值。

---

## 放在哪

| 环境 | 路径 |
|---|---|
| 板上 | `/etc/warehouse/gateway.conf` |
| 开发机 | `gateway/config/gateway.conf` |

启动时用 `-c` 指定：

```bash
./warehouse-gateway -c /etc/warehouse/gateway.conf
```