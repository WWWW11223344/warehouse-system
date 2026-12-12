# deploy/ · 部署

> 把网关部署到 GEC6818 并配开机自启

---

## 文件说明

| 文件 | 作用 |
|---|---|
| `S90warehouse-gateway` | SysV init 启动脚本（放 `/etc/init.d/`）|
| `install.sh` | 一键部署：拷程序 + 拷配置 + 装启动脚本 + 自检 |
| `gec6818_check.sh` | 上板环境自检 |
| `cross-toolchain.cmake` | 交叉编译工具链文件 |

---

## 部署步骤

### 1. 本机编译

```bash
cd gateway
mkdir -p build && cd build
cmake ..
make
```

### 2. 交叉编译到板子

```bash
cd gateway
mkdir -p build-arm && cd build-arm
cmake -DCMAKE_TOOLCHAIN_FILE=../../deploy/cross-toolchain.cmake ..
make
```

⚠️ **先确认交叉编译器前缀**。GEC6818 常见的有 `aarch64-linux-gnu-`、
`aarch64-none-linux-gnu-`、`arm-linux-gnueabihf-` 三种。
用 `ls /opt/*/bin/*gcc` 看你 SDK 里是什么，改 `cross-toolchain.cmake` 里的 `TRIPLE`。

### 3. 一键部署

```bash
cd deploy
./install.sh 192.168.137.2        # 参数是板子 IP
```

脚本会依次做：停旧版本 → 拷程序 → 拷配置 → 装启动脚本 → 上板自检 → 启动服务。

### 4. 看日志

```bash
ssh root@192.168.137.2 'tail -f /var/log/warehouse/gateway.log'
```

---

## 上板自检

**网关启动失败时，先跑自检，不要在"代码 bug"上浪费时间。**

```bash
scp gec6818_check.sh root@192.168.137.2:/tmp/
ssh root@192.168.137.2 'sh /tmp/gec6818_check.sh'
```

检查 6 项：

| # | 检查 | 失败时的排查方向 |
|---:|---|---|
| 1 | `/dev/ttyUSB*` 存在 | `dmesg \| tail` 看驱动有没有加载 |
| 2 | 串口没被别的进程占用 | `fuser /dev/ttyUSB0` |
| 3 | 能 ping 通 broker | 是否同一网段？防火墙？ |
| 4 | 1884 端口开放 | PC 上 Mosquitto 在跑吗？`allow_anonymous`？ |
| 5 | sqlite3 可用 | 静态链接的话没有命令也没关系 |
| 6 | 数据目录可写 + 空间够 | `df -h /data` |

---

## 开机自启

```bash
# 安装
cp S90warehouse-gateway /etc/init.d/
chmod +x /etc/init.d/S90warehouse-gateway

# 手动控制
/etc/init.d/S90warehouse-gateway start
/etc/init.d/S90warehouse-gateway stop
/etc/init.d/S90warehouse-gateway restart
/etc/init.d/S90warehouse-gateway status
```

**命名规则**：`S` 开头表示启动，数字决定顺序。用 `90` 是为了在网络服务之后启动。

**启动脚本里有两个保护**：

1. **等 USB 设备枚举**（重试 5 次 × 1 秒）—— USB 转 RS485 枚举可能比脚本慢；
2. **找不到 `/dev/ttyUSB0` 就不启动** —— 免得起来之后一直报错刷日志。

---

## 常见问题

| 现象 | 原因 | 解决 |
|---|---|---|
| `text file busy` | 旧进程还在跑 | 脚本已处理（先 stop 再 scp）|
| 启动后立刻退出 | 配置读不到 / 数据库打不开 | 看 `gateway.log` |
| 找不到 `/dev/ttyUSB0` | 驱动没加载或设备号不同 | `dmesg`；确认是不是 `ttyUSB1` |
| 端口被占用 | 之前异常退出的残留 | `fuser -k /dev/ttyUSB0` |