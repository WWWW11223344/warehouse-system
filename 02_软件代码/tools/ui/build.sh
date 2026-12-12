#!/bin/bash
# =============================================================================
# warehouse_ui 交叉编译脚本（GEC6818 · 32位 ARM · 软浮点 · 静态）
#
# 用法（在 Ubuntu 上）：
#     cd <仓库根>
#     bash tools/ui/build.sh
#
# 产物：
#     tools/ui/warehouse_ui      （拷到板子 /root/ 执行）
#
# 【依赖】
#   · libsqlite3.a（和网关用同一个，见 deploy/build_arm.sh 的说明）
#   · gateway/src/cmd_socket.h（取 GW_CMD_SOCK_PATH 宏）
#
# 【为什么 UI 不是网关的一部分】
#   两个独立进程，通过 Unix socket 通信：
#     · UI 崩了 → 网关照常（云端控制不受影响）
#     · 网关重启 → UI 照常显示（只是数据不刷新）
#   这是嵌入式系统常见的"显示与控制解耦"做法。
# =============================================================================

set -e

CROSS="${CROSS:-arm-linux-gnueabi-}"
CC="${CROSS}gcc"
STRIP="${CROSS}strip"

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
HERE="$(dirname "$0")"
OUT="$HERE/warehouse_ui"
CROSS_BUILD="$HOME/cross-build"

# sqlite3 静态库（和网关共用）
SQLITE_A="$(ls -1 $CROSS_BUILD/sqlite-amalgamation-*/libsqlite3.a 2>/dev/null | head -1)"
SQLITE_INC="$(dirname "${SQLITE_A:-/nonexistent/x}")"

echo "=============================================================="
echo " warehouse_ui 交叉编译（GEC6818 · ARM 32位 · 软浮点 · 静态）"
echo "=============================================================="
echo "  编译器    : $CC"
echo "  sqlite3   : ${SQLITE_A:-★ 没找到}"
echo "  输出      : $OUT"
echo

command -v "$CC" >/dev/null 2>&1 || {
    echo "★ 找不到 $CC"
    echo "  安装：sudo apt install -y gcc-arm-linux-gnueabi"
    exit 1
}

if [ -z "$SQLITE_A" ] || [ ! -f "$SQLITE_A" ]; then
    echo "★ 找不到 libsqlite3.a"
    echo "  先参考 deploy/build_arm.sh 的说明编 sqlite3 amalgamation"
    exit 1
fi

CFLAGS="-O2 -Wall -Wextra -Wno-unused-parameter -std=gnu99"
CFLAGS="$CFLAGS -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=soft"
CFLAGS="$CFLAGS -D_GNU_SOURCE -D_POSIX_C_SOURCE=200809L"

INCS="-I$ROOT/gateway/src -I$ROOT/gateway/include -I$SQLITE_INC"

set -x
$CC $CFLAGS $INCS -static -o "$OUT" "$HERE/warehouse_ui.c" "$SQLITE_A" \
    -lpthread -lm -ldl
set +x

"$STRIP" "$OUT" 2>/dev/null || true

echo
echo "=============================================================="
echo " ★ 编译完成"
echo "=============================================================="
ls -lh "$OUT"
file "$OUT"
echo
echo " 检查："
echo "   □ ELF 32-bit LSB executable, ARM"
echo "   □ statically linked"
echo
echo " 下一步："
echo "   cp $OUT /mnt/hgfs/warehouse-system/deploy/"
echo "   板子上：tftp -g -r warehouse_ui 192.168.137.1"
echo "           chmod +x warehouse_ui && ./warehouse_ui"
echo
