#!/bin/bash
# =============================================================================
# 网关交叉编译脚本（GEC6818 · 32位 ARM · 软浮点 · 全静态链接）
#
# 用法：
#     cd <仓库根>
#     bash deploy/build_arm.sh
#
# 【为什么不用 CMake 的交叉编译】
#   gateway/CMakeLists.txt 里用 find_library 找 sqlite3 / mosquitto，
#   交叉编译时找到的是【宿主 x86_64 的库】，链出来的东西跑不了。
#   而给 arm 准备 sysroot 又太麻烦。
#   → 直接用 arm-linux-gnueabi-gcc 一条命令编所有 .c，显式指定 arm 的
#     静态库路径，最直接也最可控。
#
# 【目标环境（实测）】
#   GEC6818: Linux 3.4.39-gcc, armv7l, 8 核
#   glibc 2.23, /lib/ld-linux.so.3
#   ELF flags = 0x00050002 → ★ 软浮点（soft-float）
#   → 必须用 arm-linux-gnueabi-*（不带 h）
#
# 【依赖的两个静态库（先用 build_arm_deps.sh 编好）】
#   ~/cross-build/sqlite-amalgamation-*/libsqlite3.a
#   ~/cross-build/mosquitto-2.0.18/build-arm/libmosquitto.a
# =============================================================================

set -e

# ---------------------------------------------------------------------------
# 配置
# ---------------------------------------------------------------------------
CROSS="${CROSS:-arm-linux-gnueabi-}"
CC="${CROSS}gcc"
STRIP="${CROSS}strip"

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CROSS_BUILD="$HOME/cross-build"

# ★ 静态库路径（自动找）
SQLITE_A="$(ls -1 $CROSS_BUILD/sqlite-amalgamation-*/libsqlite3.a 2>/dev/null | head -1)"
MOSQ_A="$(ls -1 $CROSS_BUILD/mosquitto-*/build-arm/libmosquitto.a 2>/dev/null | head -1)"
SQLITE_INC="$(dirname "${SQLITE_A:-/nonexistent/x}")"
MOSQ_INC="$CROSS_BUILD/mosquitto-2.0.18/lib"          # mosquitto.h 在这里
MOSQ_INC2="$CROSS_BUILD/mosquitto-2.0.18/include"

OUT="$ROOT/gateway/build-arm/warehouse-gateway"

echo "=============================================================="
echo " 网关交叉编译（GEC6818 · ARM 32位 · 软浮点 · 静态）"
echo "=============================================================="
echo "  交叉编译器 : $CC"
echo "  仓库根     : $ROOT"
echo "  sqlite3 库 : ${SQLITE_A:-★ 没找到}"
echo "  mosquitto  : ${MOSQ_A:-★ 没找到}"
echo "  输出       : $OUT"
echo

# ---------------------------------------------------------------------------
# 前置检查
# ---------------------------------------------------------------------------
command -v "$CC" >/dev/null 2>&1 || {
    echo "★ 找不到 $CC"
    echo "  安装：sudo apt install -y gcc-arm-linux-gnueabi g++-arm-linux-gnueabi"
    exit 1
}

if [ -z "$SQLITE_A" ] || [ ! -f "$SQLITE_A" ]; then
    echo "★ 找不到 libsqlite3.a"
    echo "  先编：见 deploy/build_arm_deps.sh 或手工编译 sqlite3 amalgamation"
    exit 1
fi

if [ -z "$MOSQ_A" ] || [ ! -f "$MOSQ_A" ]; then
    echo "★ 找不到 libmosquitto.a"
    echo "  先编：cd ~/cross-build/mosquitto-2.0.18/build-arm && make"
    echo "       然后从 .o 打包成 .a（见文档）"
    exit 1
fi

mkdir -p "$(dirname "$OUT")"

# ---------------------------------------------------------------------------
# 源文件
# ---------------------------------------------------------------------------
GW_SRCS="
$ROOT/gateway/src/main.c
$ROOT/gateway/src/config.c
$ROOT/gateway/src/logger.c
$ROOT/gateway/src/reactor.c
$ROOT/gateway/src/transport.c
$ROOT/gateway/src/serial_port.c
$ROOT/gateway/src/tcp_device.c
$ROOT/gateway/src/can_device.c
$ROOT/gateway/src/threads.c
$ROOT/gateway/src/modbus_master.c
$ROOT/gateway/src/device_manager.c
$ROOT/gateway/src/rule_engine.c
$ROOT/gateway/src/storage_sqlite.c
$ROOT/gateway/src/mqtt_client.c
$ROOT/gateway/src/health_monitor.c
$ROOT/gateway/src/http_api.c
$ROOT/gateway/src/cmd_socket.c
"

PROTO_SRCS="
$ROOT/protocol/src/crc16.c
$ROOT/protocol/src/modbus_codec.c
$ROOT/protocol/src/frame_parser.c
$ROOT/protocol/src/ring_buffer.c
"

# ---------------------------------------------------------------------------
# 头文件路径
# ---------------------------------------------------------------------------
INCS="
-I$ROOT/gateway/include
-I$ROOT/gateway/src
-I$ROOT/protocol/include
-I$ROOT/firmware/src/protocol
"

# ★ sqlite3.h / mosquitto.h 的位置（自动探测）
for d in "$CROSS_BUILD/sqlite-amalgamation-3460100" \
         "$CROSS_BUILD/mosquitto-2.0.18/lib" \
         "$CROSS_BUILD/mosquitto-2.0.18/include"; do
    [ -d "$d" ] && INCS="$INCS -I$d"
done

# ---------------------------------------------------------------------------
# 编译选项
#
#   -static            全静态（板子上没库）
#   -march=armv7-a     板子是 Cortex-A53，兼容 armv7-a
#   -mfpu=vfpv3-d16    匹配 CPU features 里的 vfpv3
#   -mfloat-abi=soft   ★ 板子是软浮点
#   -D_GNU_SOURCE      需要 timerfd/eventfd/localtime_r
#   -DWITH_TLS=0       我们编的 mosquitto 没带 TLS
# ---------------------------------------------------------------------------
CFLAGS="-O2 -Wall -Wextra -Wno-unused-parameter -std=gnu99"
CFLAGS="$CFLAGS -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=soft"
CFLAGS="$CFLAGS -D_GNU_SOURCE -D_POSIX_C_SOURCE=200809L"
CFLAGS="$CFLAGS -DWITH_TLS=0 -DWITH_THREADING=0"

# ---------------------------------------------------------------------------
# ★★ 全静态链接 ★★
#
#   为什么必须加 -static：
#     不加的话，libc/libpthread/libm 会【动态链接】，
#     产出的 ELF 会写成：
#         dynamically linked, interpreter /lib/ld-linux.so.3
#     而我们的交叉工具链是 glibc 2.31，板子是 glibc 2.23 —— 
#     运行时会报 "GLIBC_2.28 not found" 之类的版本错误。
#
#     加上 -static 之后 libc 也编进可执行文件，
#     板子上 glibc 是 2.23 还是 2.31 都无所谓。
#
#   注意：-static 要放在链接命令里（下面 $STATIC_FLAG 的位置），
#         只写 CFLAGS 里对部分 gcc 不生效。
#   ---------------------------------------------------------------------------
STATIC_FLAG="-static"

LIBS="-lpthread -lm -ldl -lrt"
STATIC_LIBS="$MOSQ_A $SQLITE_A"

# ---------------------------------------------------------------------------
# 检查源文件都在
# ---------------------------------------------------------------------------
MISSING=""
for f in $GW_SRCS $PROTO_SRCS; do
    [ -f "$f" ] || MISSING="$MISSING $f"
done
if [ -n "$MISSING" ]; then
    echo "★ 缺少源文件："
    for f in $MISSING; do echo "    $f"; done
    exit 1
fi

# ---------------------------------------------------------------------------
# 编译
# ---------------------------------------------------------------------------
echo "[1/3] 编译..."
set -x
$CC $CFLAGS $STATIC_FLAG $INCS \
    $GW_SRCS $PROTO_SRCS \
    $STATIC_LIBS \
    $LIBS \
    -o "$OUT"
set +x

echo
echo "[2/3] strip..."
"$STRIP" "$OUT" 2>/dev/null || echo "    (strip 跳过)"

echo
echo "[3/3] 结果"
ls -lh "$OUT"
file "$OUT"

# ★ 硬校验：必须是 statically linked
if file "$OUT" | grep -q "statically linked"; then
    echo
    echo "  ✅ 静态链接校验通过"
else
    echo
    echo "  ★★ 警告：不是静态链接！板子上可能因为 glibc 版本不同而跑不起来"
    echo "     检查：grep STATIC_FLAG $0"
fi

echo
echo "=============================================================="
echo " ★ 编译完成"
echo "=============================================================="
echo
echo " 检查要点："
echo "   □ file 显示 'ELF 32-bit LSB executable, ARM'"
echo "   □ 'statically linked'"
echo
echo " 下一步（传到板子）："
echo "   1) cp $OUT /mnt/hgfs/warehouse-system/deploy/"
echo "   2) 从 Windows 用 rz 传到板子 /tmp/"
echo "   3) 板子上：chmod +x /tmp/warehouse-gateway"
echo
