#!/bin/sh
# ============================================================
# 仓储监控 · 6818 侧一键启动
#   用法：  sh /root/warehouse/start.sh
#   停止：  sh /root/warehouse/stop.sh
#
# 为什么需要这个脚本：板子重启后 eth0 会退回 192.168.1.2，
# 而 /tmp 是内存盘，数据库和日志都没了。跑一遍这个脚本就全恢复。
# ============================================================

cd /root/warehouse || exit 1

echo "== 1/4 配网卡 =="
ifconfig eth0 192.168.137.2 netmask 255.255.255.0 up
ifconfig eth0 | head -2

echo "== 2/4 等 USB 转 485 枚举 =="
i=0
while [ ! -e /dev/ttyUSB0 ] && [ $i -lt 10 ]; do
    sleep 1
    i=$((i+1))
done
if [ -e /dev/ttyUSB0 ]; then
    echo "   /dev/ttyUSB0 就绪"
else
    echo "   !! 没找到 /dev/ttyUSB0"
    echo "   !! 检查 USB 转 485 是否插在板子的 USB-A 口（音频孔旁边那两个）"
    echo "   !! 插好后重新跑一次本脚本"
    exit 1
fi

echo "== 3/4 启动网关 =="
killall warehouse-gateway 2>/dev/null
sleep 1
rm -f /tmp/gw.log
./warehouse-gateway -c gateway-arm.conf > /tmp/gw.log 2>&1 &
sleep 3

echo "== 4/4 启动触摸屏 =="
killall warehouse_ui 2>/dev/null
sleep 1
./warehouse_ui --db /tmp/warehouse.db --pw 800 --ph 480 --rot 0 > /tmp/ui.log 2>&1 &
sleep 2

echo ""
echo "---- 网关日志（最后 8 行）----"
tail -8 /tmp/gw.log
echo ""
echo "运行中的进程："
ps | grep warehouse | grep -v grep
echo ""
echo "看实时日志： tail -f /tmp/gw.log"
