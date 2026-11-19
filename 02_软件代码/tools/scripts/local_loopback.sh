#!/bin/bash
# =============================================================================
# 本机联调一键启动：socat 虚拟串口 + modbus_sim 模拟器
#
# 用法：
#     ./tools/scripts/local_loopback.sh            # 默认 30 秒后自动退出
#     ./tools/scripts/local_loopback.sh 300        # 跑 300 秒
#     ./tools/scripts/local_loopback.sh 0          # 一直跑，Ctrl+C 退出
#
#     ★ 透传参数给模拟器（用 -- 分隔）：
#     ./tools/scripts/local_loopback.sh 0 -- --no-drift --temp 350
#         → 模拟器固定报 35.0°C，用来验证"高温 → 规则引擎自动开风扇"
#     ./tools/scripts/local_loopback.sh 0 -- --no-drift --smoke 1
#         → 模拟器报烟雾，用来验证"烟雾 → 消防告警 + 开蜂鸣器"
#     ./tools/scripts/local_loopback.sh 0 -- --drop 5
#         → 每 5 次丢 1 次响应，验证网关的重试与离线判定
#
# 它做什么：
#     1) 造一对虚拟串口（socat）
#     2) 自动读出两个 pts 编号
#     3) 自动把 gateway/config/gateway-test.conf 的 serial.device 改成第二个 pts
#     4) 在第一个 pts 上启动双从站模拟器
#     5) 打印下一步该干什么
#
# ★ 为什么需要这个脚本：
#     socat 每次重启给的 /dev/pts/N 编号都可能变，
#     手动"看编号 → 改配置 → 起模拟器"三步很容易搞错（顺序错了就白跑）。
# =============================================================================

set -u

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SIM_DIR="$ROOT/tools/modbus_simulator"
CONF="$ROOT/gateway/config/gateway-test.conf"
RUN_SEC="${1:-30}"

# ---- ★ 解析透传给模拟器的额外参数（-- 之后的部分）----
SIM_EXTRA=()
shift 2>/dev/null || true          # 丢掉第一个参数（运行时长）
if [ "${1:-}" = "--" ]; then
    shift                          # 丢掉分隔符 --
    SIM_EXTRA=("$@")               # 其余全部透传给模拟器
fi

echo "=============================================================================="
echo " 本机闭环联调启动"
echo "   仓库根  : $ROOT"
echo "   时长    : $([ "$RUN_SEC" = "0" ] && echo '一直跑（Ctrl+C 退出）' || echo "${RUN_SEC} 秒后自动退出")"
if [ ${#SIM_EXTRA[@]} -gt 0 ]; then
    echo "   模拟器额外参数 : ${SIM_EXTRA[*]}"
fi
echo "=============================================================================="
echo

# ---------------------------------------------------------------------------
# 前置检查
# ---------------------------------------------------------------------------
command -v socat >/dev/null 2>&1 || { echo "★ 缺少 socat：sudo apt install -y socat"; exit 1; }

if [ ! -x "$SIM_DIR/modbus_sim" ]; then
    echo "★ 模拟器还没编译，先执行："
    echo "    cd $SIM_DIR && make"
    exit 1
fi

if [ ! -f "$CONF" ]; then
    echo "★ 找不到测试配置：$CONF"
    exit 1
fi

# ---------------------------------------------------------------------------
# 1) 起 socat，抓两个 pts 编号
# ---------------------------------------------------------------------------
SOCAT_LOG="$(mktemp /tmp/socat.XXXXXX.log)"
echo "[1/4] 启动 socat（虚拟串口对）..."
socat -d -d pty,raw,echo=0 pty,raw,echo=0 >"$SOCAT_LOG" 2>&1 &
SOCAT_PID=$!

# 等它打印出两个 PTY
PTS_A=""
PTS_B=""
for _ in $(seq 1 50); do
    sleep 0.1
    PTS_A="$(grep -oE 'PTY is /dev/pts/[0-9]+' "$SOCAT_LOG" 2>/dev/null | sed -n '1s/.*\(\/dev\/pts\/[0-9]*\)/\1/p')"
    PTS_B="$(grep -oE 'PTY is /dev/pts/[0-9]+' "$SOCAT_LOG" 2>/dev/null | sed -n '2s/.*\(\/dev\/pts\/[0-9]*\)/\1/p')"
    [ -n "$PTS_A" ] && [ -n "$PTS_B" ] && break
done

if [ -z "$PTS_A" ] || [ -z "$PTS_B" ]; then
    echo "★ socat 没给出 pts 编号，日志："
    cat "$SOCAT_LOG"
    kill "$SOCAT_PID" 2>/dev/null
    rm -f "$SOCAT_LOG"
    exit 1
fi

echo "      socat PID = $SOCAT_PID"
echo "      模拟器用  = $PTS_A"
echo "      网关用    = $PTS_B"

cleanup() {
    echo
    echo "[清理] 停掉 socat (PID $SOCAT_PID) 和模拟器..."
    kill "$SIM_PID"  2>/dev/null
    kill "$SOCAT_PID" 2>/dev/null
    wait "$SIM_PID" 2>/dev/null
    wait "$SOCAT_PID" 2>/dev/null
    rm -f "$SOCAT_LOG"
    echo "[清理] 完成"
}
trap cleanup EXIT INT TERM

# ---------------------------------------------------------------------------
# 2) 自动改配置里的 serial.device
# ---------------------------------------------------------------------------
echo
echo "[2/4] 把 gateway-test.conf 的 serial.device 改成 $PTS_B ..."
sed -i "s|^serial\.device.*|serial.device       = $PTS_B|" "$CONF"
grep -E '^serial\.' "$CONF" | sed 's/^/      /'

# 把编号记下来，方便下次手动启动
echo "$PTS_A" > /tmp/wh-sim-pts.txt
echo "$PTS_B" > /tmp/wh-gw-pts.txt

# ---------------------------------------------------------------------------
# 3) 启动模拟器
# ---------------------------------------------------------------------------
echo
echo "[3/4] 启动双从站模拟器（$PTS_A @ 9600）..."
if [ ${#SIM_EXTRA[@]} -gt 0 ]; then
    echo "      额外参数：${SIM_EXTRA[*]}"
    "$SIM_DIR/modbus_sim" --port "$PTS_A" --baud 9600 --report-ms 0 --verbose \
        "${SIM_EXTRA[@]}" &
else
    "$SIM_DIR/modbus_sim" --port "$PTS_A" --baud 9600 --report-ms 0 --verbose &
fi
SIM_PID=$!
sleep 0.5

if ! kill -0 "$SIM_PID" 2>/dev/null; then
    echo "★ 模拟器启动失败"
    exit 1
fi
echo "      模拟器 PID = $SIM_PID"

# ---------------------------------------------------------------------------
# 4) 提示下一步
# ---------------------------------------------------------------------------
echo
echo "[4/4] 就绪。现在【另开一个终端】启动网关："
echo
echo "      cd $ROOT/gateway"
echo "      ./build/warehouse-gateway -c config/gateway-test.conf"
echo
echo "  再看 MQTT（再开一个终端）："
echo "      mosquitto_sub -h 127.0.0.1 -t 'warehouse/#' -v"
echo
echo "  查数据库："
echo "      sqlite3 /tmp/wh-test/warehouse.db 'select * from telemetry limit 10;'"
echo
echo "=============================================================================="
echo " 模拟器日志（本终端），$([ "$RUN_SEC" = "0" ] && echo 'Ctrl+C 退出' || echo "${RUN_SEC} 秒后自动退出")"
echo "=============================================================================="
echo

if [ "$RUN_SEC" = "0" ]; then
    wait "$SIM_PID"
else
    sleep "$RUN_SEC"
    echo
    echo "[到时] $RUN_SEC 秒到，脚本退出（socat 和模拟器会被清理）"
fi
