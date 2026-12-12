@echo off
chcp 936 >nul
cd /d "%~dp0"
echo ==================================================
echo   仓储监测系统 - 状态自检
echo ==================================================
echo.
echo [1] Python 进程（正常是 3 个：看板 / 桥接 / AI）
tasklist /FI "IMAGENAME eq python.exe" /FO TABLE
echo.
echo [2] MQTT 进程（系统服务 1883 + 演示总线 1884）
tasklist /FI "IMAGENAME eq mosquitto.exe" /FO TABLE
echo.
echo [3] 关键端口  1884 数据总线 / 8899 看板 / 47531 桥接锁
netstat -ano | findstr LISTENING | findstr ":1884 :8899 :47531"
echo.
echo [4] 桥接日志最后 3 行（时间在涨就是在传数据）
python -c "import os,io;print(''.join(io.open('bridge.log',encoding='utf-8',errors='replace').readlines()[-3:]) if os.path.exists('bridge.log') else 'no bridge.log')"
echo.
echo [5] 自启记录最后 4 行
python -c "import os,io;print(''.join(io.open('autostart.log',encoding='utf-8',errors='replace').readlines()[-4:]) if os.path.exists('autostart.log') else 'no autostart.log')"
echo.
echo 看板地址: http://127.0.0.1:8899
echo.
pause
