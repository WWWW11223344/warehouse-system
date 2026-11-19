#!/bin/bash
# sock_probe 交叉编译
set -e
CROSS="${CROSS:-arm-linux-gnueabi-}"
HERE="$(cd "$(dirname "$0")" && pwd)"
"${CROSS}gcc" -O2 -Wall -static -o "$HERE/sock_probe" "$HERE/sock_probe.c"
"${CROSS}strip" "$HERE/sock_probe" 2>/dev/null || true
ls -lh "$HERE/sock_probe"
file "$HERE/sock_probe"
