#!/bin/sh
# 停掉两个程序（板子重启也行，这个更快）
killall warehouse-gateway 2>/dev/null && echo "网关已停" || echo "网关没在跑"
killall warehouse_ui 2>/dev/null && echo "界面已停" || echo "界面没在跑"
