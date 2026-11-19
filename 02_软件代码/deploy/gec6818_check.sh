#!/bin/sh
#
# GEC6818 上板自检
# 用法：sh gec6818_check.sh
#
# 为什么需要它：网关启动失败时，先从这几项排除环境问题，
# 不要在"代码 bug"上浪费时间。

FAIL=0

echo "================================"
echo " GEC6818 网关环境自检"
echo "================================"

# ---------------- 1. USB 转 RS485 ----------------
echo ""
echo "[1/6] USB 转 RS485 设备节点"
if [ -e /dev/ttyUSB0 ]; then
    ls -l /dev/ttyUSB0
    echo "  OK"
else
    echo "  失败：找不到 /dev/ttyUSB0"
    echo "  排查："
    echo "    dmesg | tail -20        # 看有没有识别到 USB 串口"
    echo "    ls /dev/ttyUSB*         # 确认编号（可能是 ttyUSB1）"
    echo "  注意：FT232RL 需要 ftdi_sio 驱动；CH340 需要 ch341"
    FAIL=1
fi

# ---------------- 2. 串口占用 ----------------
echo ""
echo "[2/6] 串口是否被别的进程占用"
if command -v fuser >/dev/null 2>&1; then
    if fuser /dev/ttyUSB0 2>/dev/null; then
        echo "  警告：有进程正在使用 /dev/ttyUSB0"
        FAIL=1
    else
        echo "  OK（没有进程占用）"
    fi
else
    echo "  跳过（没有 fuser 命令）"
fi

# ---------------- 3. 网口 ----------------
echo ""
echo "[3/6] 网络"
if command -v ip >/dev/null 2>&1; then
    ip addr show 2>/dev/null | grep -E "inet |^[0-9]" | head -20
elif command -v ifconfig >/dev/null 2>&1; then
    ifconfig 2>/dev/null | grep -E "inet addr|Link encap" | head -20
else
    echo "  跳过（没有 ip / ifconfig）"
fi

# 这里要能 ping 通 MQTT broker（通常是 PC 的 IP）
BROKER_IP="${1:-192.168.137.1}"
echo "  ping MQTT broker ($BROKER_IP) ..."
if ping -c 2 -W 2 "$BROKER_IP" >/dev/null 2>&1; then
    echo "  OK（能连通）"
else
    echo "  失败：ping 不通 $BROKER_IP"
    echo "  排查：网关的 IP 和 PC 是否在同一网段？PC 的防火墙是否拦了 1883？"
    FAIL=1
fi

# ---------------- 4. MQTT 端口 ----------------
echo ""
echo "[4/6] MQTT broker 端口 1883"
if command -v nc >/dev/null 2>&1; then
    if nc -z -w 3 "$BROKER_IP" 1883 2>/dev/null; then
        echo "  OK（1883 端口开放）"
    else
        echo "  失败：1883 连不上"
        echo "  排查：PC 上 Mosquitto 是否在跑？配置里有没有 allow_anonymous true？"
        FAIL=1
    fi
else
    echo "  跳过（没有 nc 命令）"
fi

# ---------------- 5. SQLite ----------------
echo ""
echo "[5/6] SQLite"
if command -v sqlite3 >/dev/null 2>&1; then
    echo "  sqlite3 版本：$(sqlite3 --version)"
else
    echo "  没有 sqlite3 命令（如果网关是静态链接的 libsqlite3 就没关系）"
fi

# ---------------- 6. 写权限和空间 ----------------
echo ""
echo "[6/6] 数据目录写权限与剩余空间"
DATA_DIR="/data/warehouse"
if mkdir -p "$DATA_DIR" 2>/dev/null && touch "$DATA_DIR/.wtest" 2>/dev/null; then
    rm -f "$DATA_DIR/.wtest"
    echo "  $DATA_DIR 可写 OK"
else
    echo "  失败：$DATA_DIR 不可写"
    FAIL=1
fi

echo "  磁盘剩余空间："
df -h /data 2>/dev/null || df -h /

echo ""
echo "================================"
if [ "$FAIL" -eq 0 ]; then
    echo " 自检全部通过，可以启动网关"
else
    echo " 自检有失败项，请先解决再启动"
fi
echo "================================"

exit $FAIL