#!/bin/sh
#
# 一键部署到 GEC6818
#
# 用法：在 PC 上执行
#   ./install.sh <板子IP>
#
# 前提：板子已开 ssh，且能免密登录（或手动输密码）

set -e

BOARD_IP="${1:-192.168.137.2}"
BOARD_USER="root"
BUILD_DIR="../gateway/build"
BIN="warehouse-gateway"
CONF="../gateway/config/gateway.conf"

echo "=== 部署 warehouse-gateway 到 $BOARD_USER@$BOARD_IP ==="

# 0. 检查本地产物
if [ ! -f "$BUILD_DIR/$BIN" ]; then
    echo "错误：找不到 $BUILD_DIR/$BIN，请先在 gateway/ 下执行 make"
    exit 1
fi

# 1. 停掉正在运行的旧版本（避免 "text file busy"）
echo "[1/5] 停止旧版本"
ssh "$BOARD_USER@$BOARD_IP" "/etc/init.d/S90warehouse-gateway stop || true"

# 2. 拷程序
echo "[2/5] 拷贝程序"
scp "$BUILD_DIR/$BIN" "$BOARD_USER@$BOARD_IP:/usr/bin/$BIN"
ssh "$BOARD_USER@$BOARD_IP" "chmod +x /usr/bin/$BIN"

# 3. 拷配置（如果板子上已有配置，先备份）
echo "[3/5] 拷贝配置"
ssh "$BOARD_USER@$BOARD_IP" "mkdir -p /etc/warehouse /var/log/warehouse"
ssh "$BOARD_USER@$BOARD_IP" "[ -f /etc/warehouse/gateway.conf ] && cp /etc/warehouse/gateway.conf /etc/warehouse/gateway.conf.bak || true"
if [ -f "$CONF" ]; then
    scp "$CONF" "$BOARD_USER@$BOARD_IP:/etc/warehouse/gateway.conf"
else
    echo "  提示：本地 $CONF 不存在（可能还没跑 gen_config.py），沿用板子上已有的配置"
fi

# 4. 拷启动脚本
echo "[4/5] 安装启动脚本"
scp S90warehouse-gateway "$BOARD_USER@$BOARD_IP:/etc/init.d/S90warehouse-gateway"
ssh "$BOARD_USER@$BOARD_IP" "chmod +x /etc/init.d/S90warehouse-gateway"

# 5. 上板自检 + 启动
echo "[5/5] 上板自检"
scp gec6818_check.sh "$BOARD_USER@$BOARD_IP:/tmp/gec6818_check.sh"
ssh "$BOARD_USER@$BOARD_IP" "sh /tmp/gec6818_check.sh"

echo ""
echo "=== 启动服务 ==="
ssh "$BOARD_USER@$BOARD_IP" "/etc/init.d/S90warehouse-gateway start"
ssh "$BOARD_USER@$BOARD_IP" "/etc/init.d/S90warehouse-gateway status"

echo ""
echo "部署完成。看日志："
echo "  ssh $BOARD_USER@$BOARD_IP 'tail -f /var/log/warehouse/gateway.log'"