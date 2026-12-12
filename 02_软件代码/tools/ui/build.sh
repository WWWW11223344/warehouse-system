#!/bin/bash
# =============================================================================
# warehouse_ui 交叉编译（GEC6818 · ARM 32位 · 软浮点 · 静态）
#
# 用法：
#     cd /mnt/hgfs/2_linux/warehouse_ui_build
#     bash build.sh
#
# 依赖（Ubuntu 上一次性装）：
#     sudo apt update
#     sudo apt install -y gcc-arm-linux-gnueabi
#
# sqlite3 从哪来：
#     优先用本目录的 libsqlite3.a
#     没有就用本目录的 sqlite3.c 现场编（交叉编译器编，30 秒）
# =============================================================================
set -e
cd "$(dirname "$0")"

CROSS="${CROSS:-arm-linux-gnueabi-}"
CC="${CROSS}gcc"
STRIP="${CROSS}strip"

echo "=============================================================="
echo " warehouse_ui 交叉编译"
echo "=============================================================="
echo "  编译器 : $CC"
echo "  目录   : $(pwd)"
echo

if ! command -v "$CC" >/dev/null 2>&1; then
    echo "★ 找不到 $CC"
    echo "  先执行：sudo apt install -y gcc-arm-linux-gnueabi"
    exit 1
fi

if [ ! -f warehouse_ui.c ]; then
    echo "★ 缺 warehouse_ui.c"
    exit 1
fi

# ---- sqlite3 ----
if [ ! -f libsqlite3.a ]; then
    if [ -f sqlite3.c ]; then
        echo "[1/3] 编 sqlite3 静态库（交叉编译，约 30 秒）..."
        $CC -O2 -c sqlite3.c -o sqlite3.o \
            -DSQLITE_THREADSAFE=0 \
            -DSQLITE_OMIT_LOAD_EXTENSION \
            -DSQLITE_OMIT_DEPRECATED
        ar rcs libsqlite3.a sqlite3.o
        echo "      -> libsqlite3.a 生成完毕"
    else
        echo "★ 既没有 libsqlite3.a 也没有 sqlite3.c"
        echo "  把 sqlite-amalgamation 里的 sqlite3.c 拷到本目录即可"
        exit 1
    fi
else
    echo "[1/3] 使用现成的 libsqlite3.a"
fi

# ---- 编译 UI ----
# ★ 中文字库要一起编：font.c（封装）+ truetype.c（stb_truetype 本体）
#   text 里的中文全靠这两个文件渲染，漏了就链接不过。
#
# ★★ 下面两个 .o 必须带和主程序【一模一样】的 -march/-mfpu/-mfloat-abi。
#    stb_truetype 大量用 float/double 做缩放，软浮点和硬件浮点（softfp/hard）
#    的参数传递方式完全不同；混编出来的程序不一定报错，
#    但字会画到错误的位置、甚至整屏花掉 —— 这种问题极难查。
ARCH="-march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=soft"

echo "[2/3] 编字库（font.c + truetype.c）..."
$CC -O2 $ARCH -c font.c     -o font.o     -I. -D_GNU_SOURCE
$CC -O2 $ARCH -c truetype.c -o truetype.o -I. -D_GNU_SOURCE

echo "[3/3] 编 warehouse_ui ..."
$CC -O2 -Wall -Wextra -Wno-unused-parameter -std=gnu99 \
    $ARCH \
    -D_GNU_SOURCE -D_POSIX_C_SOURCE=200809L \
    -I. -static -o warehouse_ui warehouse_ui.c font.o truetype.o libsqlite3.a \
    -lpthread -lm -ldl

$STRIP warehouse_ui 2>/dev/null || true

echo
echo "=============================================================="
echo " ★ 编译完成"
echo "=============================================================="
ls -lh warehouse_ui
file warehouse_ui
echo
echo " 应该是：ELF 32-bit LSB executable, ARM, statically linked"
echo
echo " 板上部署（两条命令，字体只要拷一次）："
echo "   wget -O /root/warehouse/warehouse_ui http://192.168.137.1:8000/warehouse_ui_build/warehouse_ui"
echo "   wget -O /root/warehouse/simfang.ttf  http://192.168.137.1:8000/warehouse_ui_build/simfang.ttf"
echo "   chmod +x /root/warehouse/warehouse_ui"
echo "   killall warehouse_ui; cd /root/warehouse && ./warehouse_ui --db /tmp/warehouse.db --pw 800 --ph 480 --rot 0 &"
echo
