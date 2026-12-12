# 05 · MQTT 主题设计

> Topic 结构、QoS 选择、retained 与 LWT、命令与 ACK 格式

---

## 一、Topic 命名规范

```text
warehouse/<类别>/<设备>/<子项>
```

| 层级 | 取值 | 说明 |
|---|---|---|
| `warehouse` | 固定 | 项目前缀，避免和其他设备混在一起 |
| `<类别>` | `telemetry` / `event` / `command` / `ack` / `status` | 五类 |
| `<设备>` | `stm32` / `ws231` / `gateway` / `all` | 设备标识 |
| `<子项>` | 可选，如 `temp` / `smoke` | 细分字段 |

---

## 二、Topic 列表

### 2.1 遥测（网关 → 云端）

| Topic | 内容 | QoS | Retained |
|---|---|---:|---|
| `warehouse/telemetry/stm32` | STM32 全部字段（JSON） | 0 | ✅ |
| `warehouse/telemetry/ws231` | WS231 温湿度烟雾（JSON） | 0 | ✅ |

**QoS 0 的理由**：遥测每 2 秒一帧，丢一帧无所谓（下一帧就补上了）。用 QoS 1 会带来大量重复和确认开销。

**retained 的理由**：新连上的看板能立刻看到当前值，不用等下一个周期。

**JSON 示例**：

```json
{
  "ts": 1712345678901,
  "addr": 1,
  "light": 512,
  "presence": 1,
  "temp_x10": 309,
  "humidity": 40,
  "smoke": 0,
  "fan": 1,
  "status": 3,
  "fault": 0,
  "online": 1
}
```

> `ts` 是网关的**单调毫秒**（从启动算起），不是墙上时间。看板要显示绝对时间可自行加偏移。

### 2.2 事件（网关 → 云端）

| Topic | 内容 | QoS | Retained |
|---|---|---:|---|
| `warehouse/event/<设备>` | 单条告警/事件（JSON） | **1** | ❌ |

**QoS 1 的理由**：**告警绝不能丢**。重复收到比丢掉好。

**不 retained 的理由**：事件是时序点，不是状态。新连上的看板不该看到一条三天前的告警当成当前告警。

**JSON 示例**：

```json
{
  "ts": 1712345678901,
  "level": 2,
  "addr": 2,
  "code": 3,
  "code_name": "SMOKE_ALARM",
  "msg": "WS231 检测到烟雾"
}
```

**事件码表**（与 `gateway_types.h` 的 `GW_EVT_*` 一致）：

| code | 名称 | 级别 |
|---:|---|---|
| `0x0001` | TEMP_HIGH | WARN |
| `0x0002` | TEMP_RECOVER | INFO |
| `0x0003` | **SMOKE_ALARM** | **ERROR** |
| `0x0004` | SMOKE_CLEAR | INFO |
| `0x0010` | DEV_OFFLINE | WARN |
| `0x0011` | DEV_ONLINE | INFO |
| `0x0020` | CMD_FAILED | WARN |
| `0x0030` | QUEUE_FULL | WARN |
| `0x0040` | DB_ERROR | ERROR |
| `0x0041` | DISK_FULL | **ERROR** |
| `0x0050` | MQTT_DOWN | WARN |
| `0x0051` | MQTT_UP | INFO |
| `0x0060` | HEALTH | WARN |
| `0x0070` | **RAW_UPLINK** | INFO |

### 2.3 命令（云端 → 网关）

| Topic | 内容 | QoS | Retained |
|---|---|---:|---|
| `warehouse/command/stm32` | 对 STM32 的命令 | **1** | ❌ |
| `warehouse/command/all` | 广播命令（预留） | 1 | ❌ |

**QoS 1 的理由**：命令不能丢。

**命令必须带 `command_id`**（幂等键）。网关用它去重，重复收到同 id 不重复执行。

**JSON 示例**：

```json
{
  "command_id": 1024,
  "target": 1,
  "reg": 8,
  "value": 1,
  "reason": "看板手动开风扇"
}
```

### 2.4 命令确认（网关 → 云端）

| Topic | 内容 | QoS | Retained |
|---|---|---:|---|
| `warehouse/ack/stm32` | 命令执行结果 | **1** | ❌ |

**JSON 示例**：

```json
{
  "command_id": 1024,
  "state": "DONE",
  "ts": 1712345678901
}
```

`state` 取值：`PENDING` / `SENT` / `DONE` / `FAILED` / `DUP`

### 2.5 状态（网关 → 云端）

| Topic | 内容 | QoS | Retained |
|---|---|---:|---|
| `warehouse/status/gateway` | 网关自身状态（JSON） | 0 | ✅ |

**JSON 示例**：

```json
{
  "ts": 1712345678901,
  "uptime_s": 3600,
  "mqtt_connected": 1,
  "devices_online": 2,
  "cmd_queue_depth": 0,
  "db_size_kb": 512
}
```

---

## 三、LWT（Last Will and Testament）★ 必须配

**不配的后果**：网关死机后，看板还显示"在线"，数据一直不更新，而你不知道是网关了还是设备停了。

**配置**：

```c
/* 连接时设置遗嘱 */
const char *will_topic   = "warehouse/status/gateway";
const char *will_payload = "{\"online\":0,\"reason\":\"unexpected_disconnect\"}";
int will_qos    = 1;
bool will_retain = true;

mosquitto_will_set(mosq, will_topic, strlen(will_payload),
                   will_payload, will_qos, will_retain);
```

**工作原理**：broker 检测到客户端**异常断开**（没发 DISCONNECT）时，自动代发这条消息。

| 断开方式 | broker 会不会发 LWT |
|---|---|
| 正常 `mosquitto_disconnect()` | ❌ 不发 |
| 网线拔了 / 进程崩了 / 掉电 | ✅ 发 |

**所以正常退出时不要发 "online:0"**，让 LWT 只表示"异常"。正常退出时主动发一条 `{"online":0,"reason":"shutdown"}`。

---

## 四、QoS 选择总结

| 数据 | QoS | 理由 |
|---|---:|---|
| 遥测 | **0** | 周期短，丢一帧无所谓 |
| 状态 | **0** | 同上 |
| **事件/告警** | **1** | **不能丢**，重复可接受 |
| **命令** | **1** | 不能丢 |
| **ACK** | **1** | 不能丢，否则看板不知道命令结果 |

**为什么不用 QoS 2**：QoS 2 需要四次握手，延迟高、开销大。本项目"至少一次 + 幂等（command_id）"就够，不需要"恰好一次"。

---

## 五、命令幂等设计

```mermaid
flowchart TB
    A["云端发命令<br/>command_id=1024"]
    B{"网关检查<br/>command_id 是否已处理?"}
    C["已处理 → 直接回 ACK(state=DUP)<br/>不再执行"]
    D["未处理 → 执行<br/>写入历史 → 下发 Modbus → 回 ACK"]

    A --> B
    B -->|是| C
    B -->|否| D
```

**为什么需要**：
- MQTT QoS 1 是"**至少一次**"，重复投递是正常的；
- 如果不做幂等，一次"开风扇"命令可能被下发好几次。

**实现要点**：
- `command_id` 由**发送方**（看板/云端）自增生成；
- 网关维护一个"最近 N 个已处理的 command_id"环形缓冲；
- 命中就直接回 `ACK(state=DUP)`，**不重复执行**。

---

## 六、断线期间的告警处理

```mermaid
flowchart TB
    A["产生告警"]
    B{"MQTT 连上了吗?"}
    C["直接发布 QoS1"]
    D["★ 先写 SQLite events 表"]
    E["重连成功后<br/>按 ts 顺序补发"]

    A --> B
    B -->|是| C
    B -->|否| D
    D --> E
```

**关键**：断线时**必须落库**。如果只打日志，这个告警就永久丢了。

**补发注意**：补发时要带 `retained=false` 且**按原始 ts 顺序**，让看板能正确排序。

---

## 七、重连策略

**指数退避**：1s → 2s → 4s → 8s → 15s 封顶

```c
/* 不要用固定 1 秒死循环重连 —— 网络断了会疯狂重试，耗尽 CPU 和电量 */
static const uint32_t backoff_ms[] = { 1000, 2000, 4000, 8000, 15000 };

/* 连接成功后把退避索引重置为 0 */
```

**重连成功后要做的三件事**：

```text
① 重新订阅所有 command 主题（broker 不保存订阅）
② 发布一条 status 恢复消息（GQoS0 retained）
③ 补发断线期间攒下的告警
```

---

## 八、看板订阅示例

```javascript
// 用 MQTT over WebSocket（Mosquitto 需要配 listener 9001）
const client = mqtt.connect('ws://192.168.137.1:9001');

client.on('connect', () => {
    client.subscribe('warehouse/telemetry/#');   // 全部遥测
    client.subscribe('warehouse/event/#');       // 全部事件
    client.subscribe('warehouse/status/gateway'); // 网关状态
});

client.on('message', (topic, payload) => {
    const data = JSON.parse(payload.toString());
    // 按 topic 分发到不同面板
});
```

**Mosquitto 要开的 WebSocket 监听**（`mosquitto.conf`）：

```conf
listener 1883
protocol mqtt

listener 9001
protocol websockets

allow_anonymous true
```

---

## 九、测试命令

```bash
# 订阅所有（调试用）
mosquitto_sub -h 192.168.137.1 -p 1884 -t 'warehouse/#' -v

# 只订阅告警
mosquitto_sub -h 192.168.137.1 -p 1884 -t 'warehouse/event/#' -v -q 1

# 手动发一条开风扇命令（注意 JSON 里的 command_id 要自增）
mosquitto_pub -h 192.168.137.1 -p 1884 -t 'warehouse/command/stm32' -q 1 \
  -m '{"command_id":1,"target":1,"reg":8,"value":1,"reason":"manual_test"}'
```