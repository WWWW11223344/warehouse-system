# tools/serial_bridge/ · 虚拟串口对

> 在 PC 上造一对**互相连通**的虚拟串口，让"模拟器"和"网关"能通过串口对话，
> **不需要任何硬件**。

---

## 为什么需要

网关要连串口，模拟器也要连串口。真接硬件的话要两根 USB 转 RS485 对接，
而且不方便调试。用虚拟串口对，一端给模拟器、另一端给网关，数据互相直通。

```mermaid
flowchart LR
    SIM["modbus_sim<br/>连 COM10"]
    PAIR{{"虚拟串口对<br/>COM10 ⇄ COM11"}}
    GW["gateway<br/>连 COM11"]
    SIM --> PAIR --> GW
```

---

## Windows：用 com0com

1. 下载安装 [com0com](https://sourceforge.net/projects/com0com/)
2. 安装时会问"是否安装驱动签名"→ 选**是**
3. 打开 `Setup`（开始菜单里的 com0com → Setup）
4. 默认会创建一对 `CNCA0` ⇄ `CNCB0`，**改名成 COM10 和 COM11**：

```text
在 Setup 界面里双击那一行，把
    CNCA0  改成  COM10
    CNCB0  改成  COM11
点 Apply。
```

5. 验证：设备管理器 → 端口，应该看到 `COM10` 和 `COM11`

**然后**：

```powershell
# 终端 1：模拟器连 COM10
.\modbus_sim.exe --port COM10 --baud 9600 --report-ms 0

# 终端 2：网关连 COM11
.\warehouse-gateway.exe -c gateway.conf
# 或者用 mbpoll 手动测
mbpoll -m rtu -a 1 -b 9600 -P none COM11 -t 4 -r 1 -c 6
```

> ⚠️ 端口号大于 9 时，有些程序要写成 `\\.\COM10`。本项目的模拟器已处理这种情况。

---

## Linux / WSL：用 socat

```bash
# 造一对互相连通的 pty
socat -d -d pty,raw,echo=0 pty,raw,echo=0
```

输出类似：

```text
2024/01/01 12:00:00 socat[12345] N PTY is /dev/pts/3
2024/01/01 12:00:00 socat[12345] N PTY is /dev/pts/4
```

**记下这两个 `/dev/pts/N`**，然后：

```bash
# 终端 1：模拟器连 /dev/pts/3
./modbus_sim --port /dev/pts/3 --baud 9600 --report-ms 0

# 终端 2：用 mbpoll 连 /dev/pts/4
mbpoll -m rtu -a 1 -b 9600 -P none /dev/pts/4 -t 4 -r 1 -c 6
```

### 装 socat

```bash
# Debian / Ubuntu / WSL
sudo apt install socat

# 权限问题（如果打不开 pty）
sudo usermod -aG dialout $USER
# 然后重新登录
```

---

## 验证虚拟串口对是通的

**最省事的验证**：用模拟器 + mbpoll。

```bash
# 终端 1
./modbus_sim --port /dev/pts/3 --verbose

# 终端 2
mbpoll -m rtu -a 1 -b 9600 -P none /dev/pts/4 -t 4 -r 1 -c 6
```

**期望**：mbpoll 打印出 6 个寄存器的值，模拟器那边打印"收到一帧"。

如果**完全没有反应**：

| 检查 | 说明 |
|---|---|
| 两个程序是不是连了**不同的**那一端？ | 连同一端是不通的 |
| 波特率一致吗？ | 双方都要 `-b 9600` |
| socat 进程还在吗？ | `ps aux \| grep socat` |
| 有没有权限？ | `ls -l /dev/pts/3` |

---

## 为什么模拟器也要走虚拟串口（不能直接内存对接）

因为要验证**真实的串口链路**，包括：

- termios 的参数设置（**尤其是 `ICRNL` 这类会把 `0x0D` 改写的标志**）
- 分帧器处理"半包"的能力（虚拟串口和真串口一样会分片）
- 波特率、超时、缓冲

**直接内存对接会跳过这些，测不出"串口配置错了导致 CRC 全错"这类问题。**