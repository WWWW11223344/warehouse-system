<#
.SYNOPSIS
    在 PC 上验证 OTA 的"镜像验收逻辑"（fw_verify）—— Windows PowerShell 版

.DESCRIPTION
    为什么需要它：
        fw_verify() 是 OTA 的守门人 —— App 用它在置升级标志前把关，
        Bootloader 用它在擦 A 区前把关。它跑在板子上，出错只能靠串口日志猜。
        这个脚本把它搬到 PC 上，用真固件 + 各种被篡改的固件喂进去，看它认不认。

    被测的是【真实的那份 fw_image.c】，一行不改：
        fw_image.c 只通过 bsp_flash_read() 访问 Flash，
        这里提供一个"内存映射 Flash"的替身，把 [0x08000000, +len) 映射到内存。

.PARAMETER Firmware
    App 的 .bin 路径。用 fromelf 从 .axf 转出来：
        & "C:\Keil_v5\ARM\ARMCC\bin\fromelf.exe" --bin `
            firmware\build\rtos\obj\freertos_app.axf --output app_v4.bin

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\scripts\run_ota_host_test.ps1 C:\Users\we\Desktop\app_v4.bin
#>

param(
    [Parameter(Mandatory = $true, Position = 0)]
    [string]$Firmware
)

$ErrorActionPreference = 'Stop'

# ---------------------------------------------------------------- 找 gcc
$gcc = (Get-Command gcc -ErrorAction SilentlyContinue).Source
if (-not $gcc) {
    foreach ($c in @("D:\MSYS2\ucrt64\bin\gcc.exe", "C:\msys64\ucrt64\bin\gcc.exe", "C:\MinGW\bin\gcc.exe")) {
        if (Test-Path $c) { $gcc = $c; break }
    }
}
if (-not $gcc) {
    Write-Host "找不到 gcc。请装 MSYS2(ucrt64) 或 MinGW，并确保 gcc 在 PATH 里。" -ForegroundColor Red
    exit 2
}

# ---------------------------------------------------------------- 路径
$Root = Resolve-Path (Join-Path $PSScriptRoot '..\..')
$Firmware = (Resolve-Path $Firmware).Path
$Build = Join-Path $Root 'build\ota_host'
if (-not (Test-Path $Build)) { New-Item -ItemType Directory -Force -Path $Build | Out-Null }

Write-Host "========================================" -ForegroundColor Cyan
Write-Host " OTA 镜像验收逻辑（PC 上跑真实 fw_verify）"
Write-Host " 编译器: $gcc"
Write-Host " 固件  : $Firmware"
Write-Host " 仓库  : $Root"
Write-Host "========================================" -ForegroundColor Cyan

# ---------------------------------------------------------------- 替身头
# 绕开 stm32f4xx_flash.h，只给 fw_image.c 需要的宏与声明
$shim = @'
#ifndef __BSP_FLASH_H__
#define __BSP_FLASH_H__
#include <stdint.h>
#define ADDR_BOOT          0x08000000UL
#define ADDR_PARAM         0x08010000UL
#define ADDR_APP_A         0x08020000UL
#define ADDR_APP_B         0x08060000UL
#define SIZE_BOOT          0x00010000UL
#define SIZE_PARAM         0x00010000UL
#define SIZE_APP_SLOT      0x00040000UL
void bsp_flash_read(uint32_t addr, void *buf, uint32_t len);
#endif
'@
$shimPath = Join-Path $Build 'bsp_flash.h'
[System.IO.File]::WriteAllText($shimPath, $shim, (New-Object System.Text.UTF8Encoding($false)))

# ---------------------------------------------------------------- 编译
# 源文件是 GBK（firmware/ 的约定），必须告诉 gcc 输入编码，
# 否则 fw_status_str() 里的中文在 PC 上会变成乱码。
$CFLAGS = @('-std=c99', '-Wall', '-Wextra', '-O1',
            '-finput-charset=GBK', '-fexec-charset=GBK')
# 源文件是 GBK，输出也必须是 GBK —— Windows 控制台默认 936 代码页，
# 如果生成 UTF-8 字符串，中文会变成 "闀滃儚" 这种乱码。
$INC = @("-I$Build",
         "-I$(Join-Path $Root 'protocol\include')",
         "-I$(Join-Path $Root 'firmware\src\protocol')")

$units = @(
    @{ src = "$Root\firmware\tests\test_fw_ota_host.c"; obj = "$Build\test.o" },
    @{ src = "$Root\firmware\src\protocol\fw_image.c";  obj = "$Build\fw.o"   },
    @{ src = "$Root\protocol\src\crc32.c";              obj = "$Build\crc.o"  }
)

foreach ($u in $units) {
    $name = Split-Path $u.src -Leaf
    $log = & $gcc @CFLAGS @INC -c $u.src -o $u.obj 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host "编译失败: $name" -ForegroundColor Red
        $log | Select-Object -First 15 | ForEach-Object { Write-Host "    $_" }
        exit 1
    }
    Write-Host ("  编译 {0,-24} OK" -f $name) -ForegroundColor DarkGray
}

$exe = Join-Path $Build 'test_fw_ota_host.exe'
if (Test-Path $exe) { Remove-Item $exe -Force }
$log = & $gcc -o $exe "$Build\test.o" "$Build\fw.o" "$Build\crc.o" 2>&1
if ($LASTEXITCODE -ne 0) {
    Write-Host "链接失败" -ForegroundColor Red
    $log | Select-Object -First 15 | ForEach-Object { Write-Host "    $_" }
    exit 1
}

# ---------------------------------------------------------------- 运行
Write-Host ""
& $exe $Firmware
$rc = $LASTEXITCODE
Write-Host ""
if ($rc -eq 0) {
    Write-Host "结果: 全部通过" -ForegroundColor Green
} else {
    Write-Host "结果: 有用例失败（上面标 [FAIL] 的那几行）" -ForegroundColor Red
}
exit $rc
