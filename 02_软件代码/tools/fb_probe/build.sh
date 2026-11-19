#!/bin/bash
# =============================================================================
# fb_probe 交叉编译脚本（GEC6818 · 32位 ARM · 软浮点 · 静态）
#
# 用法（在 Ubuntu 上）：
#     cd <仓库根>
#     bash tools/fb_probe/build.sh
#
# 产物：
#     tools/fb_probe/fb_probe        （拷到板子执行）
#
# 【这个程序干什么】
#   在 framebuffer 上画四个彩色角标 + 边框，用来确定【横屏该怎么旋转】。
#   板子的 fb 报告是 800x1440（竖屏），实物屏幕横着装，
#   直接写 fb 画出来的东西大概率是歪的 —— 必须先测出正确旋转角。
# =============================================================================

set -e

CROSS="${CROSS:-arm-linux-gnueabi-}"
CC="${CROSS}gcc"
STRIP="${CROSS}strip"

HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$HERE/fb_probe"

echo "=============================================================="
echo " fb_probe 交叉编译（GEC6818 · ARM 32位 · 软浮点 · 静态）"
echo "=============================================================="
echo "  编译器 : $CC"
echo "  输出   : $OUT"
echo

command -v "$CC" >/dev/null 2>&1 || {
    echo "★ 找不到 $CC"
    echo "  安装：sudo apt install -y gcc-arm-linux-gnueabi"
    exit 1
}

# 和网关用同一套编译选项，保证 ABI 一致
CFLAGS="-O2 -Wall -Wextra -std=gnu99"
CFLAGS="$CFLAGS -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=soft"
CFLAGS="$CFLAGS -D_GNU_SOURCE"

set -x
$CC $CFLAGS -static -o "$OUT" "$HERE/fb_probe.c"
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
echo " 下一步：拷到 TFTP 目录，板子上 tftp 下载"
echo "   cp $OUT /mnt/hgfs/warehouse-system/deploy/"
echo
