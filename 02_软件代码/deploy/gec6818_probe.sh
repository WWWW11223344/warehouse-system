#!/bin/sh
# =============================================================================
# GEC6818 上板环境探测
#
# 用途：在决定"怎么交叉编译"之前，先摸清板子上有什么。
#       这个脚本只读不写，跑完把输出整段贴回来。
#
# 用法（在板子的 shell 里）：
#     sh gec6818_probe.sh
#     或者先传到板子：scp gec6818_probe.sh root@<板子IP>:/tmp/
# =============================================================================

echo "=============================================================="
echo " GEC6818 上板环境探测"
echo " 时间: $(date 2>/dev/null)"
echo "=============================================================="
echo

# ---- 1) 内核与架构 ----
echo "===== [1] 内核与架构 ====="
uname -a 2>/dev/null
echo "--- CPU ---"
if [ -f /proc/cpuinfo ]; then
    grep -E "Processor|model name|CPU implementer|CPU part|Features|BogoMIPS" /proc/cpuinfo 2>/dev/null | head -10
    echo "  核心数: $(grep -c ^processor /proc/cpuinfo 2>/dev/null)"
fi
echo "--- 位宽（★ 决定用 aarch64 还是 arm 工具链）---"
getconf LONG_BIT 2>/dev/null || echo "  (getconf 不可用)"
echo

# ---- 2) glibc 版本（★ 决定工具链能不能用）----
echo "===== [2] C 库版本（★ 关键）====="
ls -l /lib/libc.so* /lib/libc-*.so /lib/aarch64-linux-gnu/libc.so* 2>/dev/null
if command -v ldd >/dev/null 2>&1; then
    ldd --version 2>&1 | head -2
fi
echo "--- 动态链接器 ---"
ls -l /lib/ld-*.so* /lib/ld-linux*.so* /lib/aarch64-linux-gnu/ld-* 2>/dev/null
echo

# ---- 3) SQLite ----
echo "===== [3] SQLite ====="
echo "--- 库 ---"
ls -l /usr/lib/libsqlite3* /lib/libsqlite3* /usr/lib/aarch64-linux-gnu/libsqlite3* 2>/dev/null || echo "  未找到 libsqlite3"
echo "--- 头文件 ---"
ls -l /usr/include/sqlite3.h /usr/include/sqlite3ext.h 2>/dev/null || echo "  未找到 sqlite3.h"
echo "--- 可执行 ---"
command -v sqlite3 2>/dev/null && sqlite3 --version 2>/dev/null || echo "  没有 sqlite3 命令"
echo "--- pkg-config ---"
pkg-config --modversion sqlite3 2>/dev/null || echo "  pkg-config 查不到"
echo

# ---- 4) Mosquitto ----
echo "===== [4] Mosquitto ====="
echo "--- 库 ---"
ls -l /usr/lib/libmosquitto* /lib/libmosquitto* /usr/lib/aarch64-linux-gnu/libmosquitto* 2>/dev/null || echo "  未找到 libmosquitto"
echo "--- 头文件 ---"
ls -l /usr/include/mosquitto.h 2>/dev/null || echo "  未找到 mosquitto.h"
echo "--- 可执行 ---"
command -v mosquitto mosquitto_pub mosquitto_sub 2>/dev/null || echo "  没有 mosquitto 命令"
echo

# ---- 5) 其它可能的依赖 ----
echo "===== [5] 其它库 ====="
for lib in libpthread libm libdl librt libssl libcrypto libcares libuuid; do
    found=$(ls /usr/lib/${lib}* /lib/${lib}* /usr/lib/aarch64-linux-gnu/${lib}* 2>/dev/null | head -1)
    if [ -n "$found" ]; then
        echo "  $lib : $found"
    else
        echo "  $lib : （无）"
    fi
done
echo

# ---- 6) 串口设备 ----
echo "===== [6] 串口设备（★ 关键）====="
echo "--- /dev/ttyUSB* ---"
ls -l /dev/ttyUSB* 2>/dev/null || echo "  没有 /dev/ttyUSB*（USB转RS485 插了吗？）"
echo "--- /dev/ttySAC* / ttyS* ---"
ls -l /dev/ttySAC* /dev/ttyS[0-9]* 2>/dev/null | head -10
echo "--- USB 设备列表 ---"
lsusb 2>/dev/null || echo "  没有 lsusb"
echo "--- 串口驱动 ---"
ls /lib/modules/$(uname -r)/kernel/drivers/usb/serial/ 2>/dev/null | head -20 || echo "  查不到驱动目录"
echo "--- 已加载的串口模块 ---"
lsmod 2>/dev/null | grep -E "ch341|ftdi|usbserial|pl2303" || echo "  没加载（或没有 lsmod）"
echo

# ---- 7) 编译器 / 开发工具 ----
echo "===== [7] 板子自带编译工具 ====="
for t in gcc cc make python python3; do
    p=$(command -v $t 2>/dev/null)
    if [ -n "$p" ]; then
        echo "  $t : $p ($($t --version 2>&1 | head -1))"
    else
        echo "  $t : （无）"
    fi
done
echo

# ---- 8) 网络 ----
echo "===== [8] 网络 ====="
if command -v ip >/dev/null 2>&1; then
    ip addr show 2>/dev/null | grep -E "inet |^[0-9]+:" | head -20
elif command -v ifconfig >/dev/null 2>&1; then
    ifconfig 2>/dev/null | grep -E "inet addr|Link encap" | head -20
fi
echo "--- 默认网关 ---"
ip route 2>/dev/null | head -5 || route -n 2>/dev/null | head -5
echo

# ---- 9) 文件系统与空间 ----
echo "===== [9] 文件系统与空间 ====="
df -h 2>/dev/null | head -15
echo "--- /tmp 是否可写 ---"
touch /tmp/_probe_test 2>/dev/null && echo "  OK: /tmp 可写" && rm -f /tmp/_probe_test || echo "  ★ /tmp 不可写"
echo "--- /data 是否存在 ---"
ls -ld /data /opt /root 2>/dev/null
echo

# ---- 10) 已装的仓库包 ----
echo "===== [10] 包管理器 ====="
command -v opkg 2>/dev/null && opkg list-installed 2>/dev/null | head -20 || echo "  没有 opkg"
command -v apt 2>/dev/null && echo "  有 apt" || echo "  没有 apt"
echo

echo "=============================================================="
echo " 探测结束 —— 把以上全部内容贴回来"
echo "=============================================================="
