@echo off
chcp 936 >nul
set "DIR=%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup"
set "NEW=%DIR%\WarehouseSystem.lnk"
set "OLD=%DIR%\OneNET-Bridge.lnk"

if exist "%NEW%" del /f /q "%NEW%"
if exist "%OLD%" del /f /q "%OLD%"

if exist "%NEW%" (
    echo [X] Remove failed, delete it manually:
    echo     %NEW%
) else (
    echo [OK] Auto-start removed. Nothing will run at next boot.
    echo      Running programs keep running until you close them.
)

echo.
pause
