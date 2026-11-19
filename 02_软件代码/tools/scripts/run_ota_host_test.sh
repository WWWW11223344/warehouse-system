#!/bin/sh
# 在 PC 上验证 OTA 的"镜像验收逻辑"（fw_verify）
#
# 为什么需要它：
#   fw_verify() 是 OTA 的守门人 —— App 用它在置升级标志前把关，
#   Bootloader 用它在擦 A 区前把关。它跑在板子上，出错只能靠串口日志猜。
#   这个脚本把它搬到 PC 上，用真固件 + 各种被篡改的固件喂进去，看它认不认。
#
# 用法：
#     sh tools/scripts/run_ota_host_test.sh build/obj/freertos_app.bin
#
#   没有 bin 的话，先 Keil 编译一次 App 工程，产物在
#   firmware/apps/freertos/build/obj/freertos_app.bin（或 fromelf 从 .axf 转）
#
# 说明：
#   · fw_image.c 只通过 bsp_flash_read() 访问 Flash，
#     测试里用一个"内存映射 Flash"的替身，被测代码一行不改。
#   · 源文件是 GBK（firmware/ 约定），所以编译时要 -finput-charset=GBK，
#     否则串口字符串会变乱码。

set -u

CC=${CC:-gcc}
BIN="${1:-}"

if [ -z "$BIN" ]; then
    echo "用法: sh tools/scripts/run_ota_host_test.sh <app.bin>"
    echo "提示: 先编译 App 工程，再用 fromelf --bin 把 .axf 转成 .bin"
    exit 2
fi
if [ ! -f "$BIN" ]; then
    echo "找不到固件: $BIN"
    exit 2
fi

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$SCRIPT_DIR/../.." && pwd)
cd "$ROOT" || exit 1

BUILD="build/ota_host"
mkdir -p "$BUILD" || exit 1

# 替身头：绕开 stm32f4xx_flash.h，只给 fw_image.c 需要的宏与声明
cat > "$BUILD/bsp_flash.h" <<'EOF'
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
EOF

CFLAGS="-std=c99 -Wall -Wextra -O1 -finput-charset=GBK -fexec-charset=UTF-8"
INC="-I$BUILD -Iprotocol/include -Ifirmware/src/protocol"

echo "========================================"
echo " OTA 镜像验收逻辑（PC 上跑真实 fw_verify）"
echo " 固件: $BIN"
echo "========================================"

# 分别编译再链接：firmware/ 是 GBK，charset 只在编译期生效
$CC $CFLAGS $INC -c firmware/tests/test_fw_ota_host.c -o "$BUILD/test.o" || exit 1
$CC $CFLAGS $INC -c firmware/src/protocol/fw_image.c  -o "$BUILD/fw.o"   || exit 1
$CC $CFLAGS $INC -c protocol/src/crc32.c              -o "$BUILD/crc.o"  || exit 1
$CC -o "$BUILD/test_fw_ota_host" "$BUILD/test.o" "$BUILD/fw.o" "$BUILD/crc.o" || exit 1

"$BUILD/test_fw_ota_host" "$BIN"
