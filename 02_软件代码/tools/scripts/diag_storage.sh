#!/bin/bash
# =============================================================================
# SQLite 落库失败诊断
#
# 现象：[ERROR] main: 事件落库失败(): 遥测提交失败 (err=-110)
#       err=-110 = GW_ERR_DB = SQLite 打开/执行失败
#
# 这个脚本逐条验证落库链路的每一环，找出到底断在哪。
# 用法：bash tools/scripts/diag_storage.sh
# =============================================================================

DB="${1:-/tmp/wh-test/warehouse.db}"
DIR="$(dirname "$DB")"

echo "=============================================================="
echo " SQLite 落库诊断"
echo "   数据库 : $DB"
echo "   目录   : $DIR"
echo "=============================================================="
echo

# ---- 1) 目录是否存在 / 可写 ----
echo "[1/8] 目录状态"
if [ -d "$DIR" ]; then
    ls -ld "$DIR"
    if [ -w "$DIR" ]; then
        echo "      OK：目录可写"
    else
        echo "      ★ 目录【不可写】—— 这会导致 WAL 文件创建失败"
    fi
else
    echo "      ★ 目录不存在（mkdir -p $DIR）"
fi
echo

# ---- 2) 是否在共享文件夹上（不支持 WAL 锁）----
echo "[2/8] 文件系统类型（★ 共享文件夹不支持 SQLite WAL 锁）"
df -T "$DIR" 2>/dev/null | tail -1
FS=$(df -T "$DIR" 2>/dev/null | tail -1 | awk '{print $2}')
case "$FS" in
    ext4|ext3|xfs|btrfs) echo "      OK：$FS 支持 WAL" ;;
    *) echo "      ★ 警告：$FS 可能不支持 WAL/文件锁" ;;
esac
echo

# ---- 3) 磁盘空间 ----
echo "[3/8] 磁盘空间"
df -h "$DIR" | tail -1
echo

# ---- 4) 数据库文件是否存在 / 大小 ----
echo "[4/8] 数据库文件"
if [ -f "$DB" ]; then
    ls -l "$DB"
else
    echo "      （文件不存在，网关应该会创建它）"
fi
echo "      同目录的 WAL/SHM 文件："
ls -l "$DIR"/*.db-wal "$DIR"/*.db-shm 2>/dev/null || echo "      （无 -wal / -shm 文件）"
echo

# ---- 5) sqlite3 能否打开并写入 ----
echo "[5/8] 直接用 sqlite3 试写"
if command -v sqlite3 >/dev/null 2>&1; then
    sqlite3 "$DB" "CREATE TABLE IF NOT EXISTS _diag(x INTEGER);" 2>&1
    sqlite3 "$DB" "INSERT INTO _diag VALUES(1);" 2>&1
    sqlite3 "$DB" "SELECT count(*) FROM _diag;" 2>&1
    sqlite3 "$DB" "DROP TABLE _diag;" 2>&1
    echo "      （上面没有错误就说明 sqlite3 本身能写）"
else
    echo "      ★ 没装 sqlite3：sudo apt install -y sqlite3"
fi
echo

# ---- 6) 是否启用 WAL ----
echo "[6/8] 当前 journal_mode"
if command -v sqlite3 >/dev/null 2>&1; then
    echo "      $(sqlite3 "$DB" 'PRAGMA journal_mode;' 2>&1)"
    echo "      （期望 wal；如果是 delete 说明 WAL 没设上）"
fi
echo

# ---- 7) 表结构 ----
echo "[7/8] 表清单"
if command -v sqlite3 >/dev/null 2>&1; then
    sqlite3 "$DB" ".tables" 2>&1
fi
echo

# ---- 8) 有没有别的进程占着 ----
echo "[8/8] 是否有进程占用该数据库"
if command -v fuser >/dev/null 2>&1; then
    fuser "$DB" 2>&1 || echo "      （无进程占用）"
else
    echo "      （没装 fuser，跳过）"
fi
echo

echo "=============================================================="
echo " 结论提示"
echo "=============================================================="
cat <<'EOT'
如果 [5/8] 报 "unable to open database file"：
    → 目录权限问题，或父目录不存在
    → 解决：mkdir -p <目录> && chmod 777 <目录>

如果 [5/8] 正常但网关照旧报 -110：
    → 网关切到 WAL 模式失败（共享文件夹 / 不支持锁的文件系统）
    → 解决：把 storage.db_path 改到本地目录（如 /tmp 或 ~/），不要放在 /mnt/hgfs/ 上

如果 [2/8] 显示 vboxsf / vmhgfs / fuse：
    → ★ 这就是根因：VMware/VirtualBox 共享文件夹不支持 SQLite 的 WAL 与文件锁
    → 解决：数据库路径必须用 Ubuntu 本地路径（/tmp/wh-test/warehouse.db 就是本地的）
EOT
