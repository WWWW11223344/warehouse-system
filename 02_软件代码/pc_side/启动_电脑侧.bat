@echo off
setlocal
cd /d "%~dp0"
title 仓储监控 - 电脑侧（MQTT + 看板 + AI）

echo ============================================================
echo   仓储监控 - 电脑侧一键启动
echo   作用：1) 起 MQTT 服务器(1884)  2) 起浏览器看板(8899)  3) 起阿里云百炼 AI 分析
echo   前提：板子已开好并跑起网关（板子上：sh /root/warehouse/start.sh）
echo ============================================================
echo.

echo [1/3] 启动 MQTT 服务器（监听 0.0.0.0:1884）...
start "mosquitto-1884" /min "C:\Program Files\mosquitto\mosquitto.exe" -c "%~dp0mosq-demo.conf" -v
timeout /t 3 >nul

echo [2/3] 启动浏览器看板（http://127.0.0.1:8899）...
start "warehouse-dashboard" /min python "%~dp0web_dashboard.py"
timeout /t 2 >nul
start "" http://127.0.0.1:8899
timeout /t 1 >nul

echo [3/3] 启动 AI 分析（每 30 秒分析一次，Ctrl+C 退出）
echo.
set "PATH=%PATH%;C:\Program Files\mosquitto"
python "%~dp0ai_analysis.py" --provider bailian --broker 192.168.137.1 --port 1884

echo.
echo AI 分析已退出。
echo 如果提示找不到 mosquitto_sub，说明 mosquitto 没装到 C:\Program Files\mosquitto
pause
