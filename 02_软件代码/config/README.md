# config/ · 参数唯一真源

> **所有可调参数的唯一出处。** 改完 `params.csv` 后必须重跑生成脚本。

---

## 为什么要有这个目录

一个"采集周期 1000ms"如果写在三个地方（STM32 代码、网关配置、模拟器参数），
改一个忘另两个，调试时数据对不上，而且**很难想到是配置不一致**。

所以：**参数只写在 `params.csv` 一处，其余全是生成物。**

```mermaid
flowchart LR
    CSV["config/params.csv<br/>唯一真源"]
    GEN["tools/scripts/gen_config.py"]
    H["firmware/src/config/config_gen.h<br/>C 宏，给 STM32"]
    CONF["gateway/config/gateway.conf<br/>key=value，给网关"]

    CSV --> GEN
    GEN --> H
    GEN --> CONF
```

---

## params.csv 的列

| 列 | 含义 |
|---|---|
| `key` | 参数名。生成 C 宏时转成大写、点变下划线（`ctrl.temp.on` → `CTRL_TEMP_ON`）|
| `value` | 值 |
| `unit` | 单位（仅注释用途，不参与生成）|
| `used_by` | 谁用：`fw` / `gw` / `fw+gw` / `sim` |
| `note` | 说明 |

**以 `#` 开头的是注释行，生成时跳过。**

---

## 怎么用

```bash
cd warehouse-system

# 改完 params.csv 后跑这个
python tools/scripts/gen_config.py

# 会生成两个文件：
#   firmware/src/config/config_gen.h
#   gateway/config/gateway.conf
```

**建议**：把这个脚本加到编译前的钩子里，或者每次改配置后手动跑一次。

---

## 生成物不要手改

`config_gen.h` 和 `gateway.conf` 都在 `.gitignore` 里 —— 因为它们是**生成物**，
手改会在下次生成时被覆盖，而且别人拉代码后不知道你改过。

**要改配置就改 `params.csv`。**

---

## 参数分组

| 前缀 | 归属 | 例子 |
|---|---|---|
| `sensor.*` | 固件 | 采集周期、消抖次数、失败阈值 |
| `ctrl.*` | 固件 | 温控阈值、保持时间 |
| `poll.*` | 网关 | 轮询周期、超时、重试、离线判据 |
| `modbus.*` | 固件 + 网关 + 模拟器 | 波特率、从站地址 |
| `mqtt.*` | 网关 | broker 地址、端口、客户端 ID |
| `storage.*` | 网关 | 数据库路径、攒批大小、保留天数 |
| `upload.*` | 网关 | 上传周期 |