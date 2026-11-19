#!/bin/sh
# 一次编译并运行 protocol/ 和 gateway/ 的全部单元测试
#
# 用法：
#     sh tools/scripts/run_tests.sh          # 全部
#     sh tools/scripts/run_tests.sh crc      # 只跑名字里含 crc 的
#
# 约定：
#   源文件不存在 / 没有 main()  → 跳过（不算失败，方便边写边跑）
#   编译失败 / 运行返回非 0     → 失败，最终 exit 1
#
# 注：gateway/ 的代码是给 GEC6818（Linux）写的，用了 localtime_r 这类 POSIX 接口。
#     在 Windows(MinGW) 上编译必须加 -D_POSIX_C_SOURCE=200809L，
#     否则 -std=c99 会把 POSIX 声明藏起来，报 implicit declaration。

set -u

CC=${CC:-gcc}
CFLAGS="-std=c99 -Wall -Wextra -O1 -g"
INC="-Iprotocol/include"

# exe 后缀：MSYS2/MinGW 下 gcc 会自动产 .exe，脚本得对上名字
EXE=""
case "$(uname -s 2>/dev/null)" in
    MINGW*|MSYS*|CYGWIN*) EXE=".exe" ;;
esac

# 定位仓库根（本脚本在 tools/scripts/ 下 → 根是上两级）
SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$SCRIPT_DIR/../.." && pwd)
cd "$ROOT" || exit 1

BUILD="build/tests"
mkdir -p "$BUILD" || exit 1

FILTER="${1:-}"

pass=0
fail=0
skip=0

# ---------------------------------------------------------------------------
# 测试表：名称|测试源文件|一起编译的依赖|额外 -I|额外 -D
#   ★ 每行的依赖必须写全，否则会报 undefined reference
# ---------------------------------------------------------------------------
run_one() {
    name=$1
    src=$2
    deps=$3
    extra_inc=$4
    extra_def=$5

    if [ -n "$FILTER" ]; then
        case "$name" in
            *"$FILTER"*) ;;
            *) return 0 ;;
        esac
    fi

    if [ ! -f "$src" ]; then
        printf '跳过  %-24s （%s 不存在）\n' "$name" "$src"
        skip=$((skip + 1))
        return 0
    fi
    if ! grep -q 'int main' "$src"; then
        printf '跳过  %-24s （%s 还没实现 main）\n' "$name" "$src"
        skip=$((skip + 1))
        return 0
    fi

    bin="$BUILD/$name$EXE"
    if ! $CC $CFLAGS $extra_def $INC $extra_inc -o "$bin" "$src" $deps 2>"$BUILD/$name.build.log"; then
        printf '失败  %-24s 编译不过（日志：%s）\n' "$name" "$BUILD/$name.build.log"
        sed 's/^/        /' "$BUILD/$name.build.log" | head -20
        fail=$((fail + 1))
        return 0
    fi

    if "$bin" >"$BUILD/$name.run.log" 2>&1; then
        # 抓测试自己打印的"结果：通过 N 项"那行，让摘要一眼能看懂
        sum=$(grep -E '通过.*失败|PASS|passed' "$BUILD/$name.run.log" | tail -1)
        printf '通过  %-24s %s\n' "$name" "$sum"
        pass=$((pass + 1))
    else
        printf '失败  %-24s 有用例没过（日志：%s）\n' "$name" "$BUILD/$name.run.log"
        grep -E '\[失败\]|\[FAIL\]|❌' "$BUILD/$name.run.log" | head -20 | sed 's/^/        /'
        fail=$((fail + 1))
    fi
}

echo "========================================"
echo " 单元测试总入口"
echo " 仓库根: $ROOT"
echo " 编译器: $($CC --version 2>/dev/null | head -1)"
echo "========================================"

run_one test_crc16              protocol/tests/test_crc16.c \
        "protocol/src/crc16.c" "" ""
run_one test_modbus_codec       protocol/tests/test_modbus_codec.c \
        "protocol/src/crc16.c protocol/src/modbus_codec.c" "" ""
run_one test_ring_buffer        protocol/tests/test_ring_buffer.c \
        "protocol/src/ring_buffer.c" "" ""
run_one test_frame_parser       protocol/tests/test_frame_parser.c \
        "protocol/src/crc16.c protocol/src/modbus_codec.c protocol/src/frame_parser.c" "" "-DFRAME_PARSER_SLAVE_SIDE=1"
run_one test_modbus_slave_logic protocol/tests/test_modbus_slave_logic.c \
        "protocol/src/crc16.c protocol/src/modbus_codec.c firmware/src/protocol/modbus_slave.c firmware/src/protocol/reg_map.c protocol/tests/stub_ota_client.c" \
        "-Ifirmware/src/protocol" ""
run_one test_device_manager     gateway/tests/test_device_manager.c \
        "gateway/src/device_manager.c gateway/src/logger.c" \
        "-Igateway/include -Igateway/src -Ifirmware/src/protocol" "-D_POSIX_C_SOURCE=200809L"
run_one test_rule_engine        gateway/tests/test_rule_engine.c \
        "gateway/src/rule_engine.c gateway/src/logger.c" \
        "-Igateway/include -Igateway/src" "-D_POSIX_C_SOURCE=200809L"

# ---------------------------------------------------------------------------
# 提醒：有测试文件但没登记进上表 —— 否则会"漏测还不知道"
# ---------------------------------------------------------------------------
for f in protocol/tests/test_*.c gateway/tests/test_*.c; do
    [ -f "$f" ] || continue
    base=$(basename "$f" .c)
    case "$base" in
        test_crc16|test_modbus_codec|test_ring_buffer|test_frame_parser|\
        test_modbus_slave_logic|test_device_manager|test_rule_engine) ;;
        *) echo "提醒  $f 还没登记到 run_tests.sh 的测试表里，不会被运行" ;;
    esac
done

echo "========================================"
printf ' 汇总：通过 %d 项，失败 %d 项，跳过 %d 项\n' "$pass" "$fail" "$skip"
echo "========================================"

if [ "$fail" -gt 0 ]; then
    echo "❌ 有失败项 —— 修完再提交"
    exit 1
fi
if [ "$skip" -gt 0 ]; then
    echo "✅ 已跑的测试全部通过（有 $skip 项还没实现，被跳过）"
    exit 0
fi
echo "✅ 全部通过"
exit 0
