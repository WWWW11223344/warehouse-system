@echo off
chcp 936 >nul
title OneNET Bridge
cd /d "%~dp0"

echo ============================================================
echo  OneNET Bridge  -  local MQTT 1884  --^>  onenet 1883
echo ============================================================
echo.

python -u onenet_bridge.py
if errorlevel 1 (
    echo.
    echo [ERR] python exited with error. Check onenet_conf.txt
)
echo.
pause
