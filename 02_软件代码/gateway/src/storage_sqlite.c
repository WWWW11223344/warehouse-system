/*==============================================================================
 * storage_sqlite.c
 *
 * 所属：gateway/src/ · GEC6818 Linux 网关
 * 作用：M25 SQLite 存储实现（遥测攒批 / 告警命令立即提交 / 磁盘满处理）
 *==============================================================================*/

#include "storage_sqlite.h"
#include "logger.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>   /* mkdir：自动创建数据库父目录 */
#include <errno.h>
#include <errno.h>
#include <sqlite3.h>

#define STORAGE_MOD "storage"

/* 建表语句。IF NOT EXISTS：升级时先跑再迁移，不会因为表已存在而失败。 */
static const char *const SCHEMA_SQL =
    "PRAGMA journal_mode=WAL;"              /* WAL：读写不互斥，掉电也不易损坏 */
    "PRAGMA synchronous=NORMAL;"            /* NORMAL 而不是 FULL：emmc 寿命与性能 */
    "PRAGMA temp_store=MEMORY;"
    /*--------------------------------------------------------------------------
     * ★★ 体积保护（GEC6818 专用）★★
     *
     * 板子 / 分区只有 393MB（可用不到 20MB），
     * 而遥测是每秒写几条的，不管的话必然把磁盘写满，
     * 然后 SQLite 报 "disk I/O error"，网关就不落库了。
     *
     * journal_size_limit：WAL 文件最大 1MB（默认会涨到几 MB）
     * page_size         ：1KB 页，小页更省空间（嵌入式场景）
     * auto_vacuum       ：增量回收，删了旧数据后文件会真变小
     *------------------------------------------------------------------------*/
    "PRAGMA journal_size_limit=1048576;"
    "PRAGMA page_size=1024;"
    "PRAGMA auto_vacuum=INCREMENTAL;"
    "CREATE TABLE IF NOT EXISTS telemetry("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  ts INTEGER NOT NULL,"
    "  device_addr INTEGER NOT NULL,"
    "  field TEXT NOT NULL,"
    "  value INTEGER NOT NULL);"
    "CREATE INDEX IF NOT EXISTS idx_tel_ts ON telemetry(ts);"
    "CREATE TABLE IF NOT EXISTS events("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  ts INTEGER NOT NULL,"
    "  level INTEGER NOT NULL,"
    "  device_addr INTEGER NOT NULL,"
    "  code INTEGER NOT NULL,"
    "  msg TEXT,"
    "  sent INTEGER NOT NULL DEFAULT 0);"   /* 0 = 还没发到 broker */
    "CREATE INDEX IF NOT EXISTS idx_evt_sent ON events(sent);"
    "CREATE TABLE IF NOT EXISTS commands("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  ts INTEGER NOT NULL,"
    "  command_id INTEGER NOT NULL UNIQUE,"
    "  device_addr INTEGER NOT NULL,"
    "  reg INTEGER NOT NULL,"
    "  value INTEGER NOT NULL,"
    "  state INTEGER NOT NULL);"
    "CREATE TABLE IF NOT EXISTS device_status("
    "  device_addr INTEGER PRIMARY KEY,"
    "  last_seen INTEGER NOT NULL,"
    "  online INTEGER NOT NULL,"
    "  fail_count INTEGER NOT NULL);";


static struct {
    sqlite3      *db;
    int           in_tx;            /* 1 = 遥测事务开着 */
    uint32_t      pending;          /* 事务里已 INSERT 但未 COMMIT 的条数 */
    uint64_t      tx_start_ms;
    uint32_t      batch_rows;
    uint32_t      flush_ms;
    storage_stats_t stats;
    char          last_err[128];
} g_st;


/*------------------------------------------------------------------------------
 * 记错误：把 SQLite 的原文存下来，日志里能直接看到"disk I/O error"之类
 *------------------------------------------------------------------------------*/
static int storage_fail(int rc, const char *what)
{
    const char *msg = (g_st.db != NULL) ? sqlite3_errmsg(g_st.db) : "no db handle";
    int         ext = (g_st.db != NULL) ? sqlite3_extended_errcode(g_st.db) : rc;

    (void)snprintf(g_st.last_err, sizeof(g_st.last_err), "%s: %s", what, msg);
    g_st.stats.dropped++;

    /* ★ 磁盘满是可恢复的（清表/换盘），必须单列出来，不能混进普通错误。
     *   判 SQLITE_FULL 或底层 errno=ENOSPC —— 后者是 emmc/分区写满时的真实表现。 */
    if ((rc & 0xFF) == SQLITE_FULL || (ext & 0xFF) == SQLITE_IOERR || errno == ENOSPC) {
        g_st.stats.disk_full_count++;
        LOG_ERROR(STORAGE_MOD, STORAGE_ERR_DISK_FULL, "磁盘满或 IO 错误: %s (%s)", what, msg);
        return STORAGE_ERR_DISK_FULL;
    }
    LOG_ERROR(STORAGE_MOD, STORAGE_ERR_DB, "%s 失败: %s", what, msg);
    return STORAGE_ERR_DB;
}


static int storage_exec(const char *sql)
{
    char *errmsg = NULL;
    int   rc;

    if (g_st.db == NULL) {
        return STORAGE_ERR_DB;
    }
    rc = sqlite3_exec(g_st.db, sql, NULL, NULL, &errmsg);
    if (rc != SQLITE_OK) {
        int ret = storage_fail(rc, "sqlite3_exec");
        LOG_ERROR(STORAGE_MOD, ret, "SQL 失败: %s", (errmsg != NULL) ? errmsg : "?");
        sqlite3_free(errmsg);
        return ret;
    }
    return STORAGE_OK;
}



/*==============================================================================
 * ★ 自动创建数据库的父目录
 *
 * 【为什么需要】
 *   SQLite 的 sqlite3_open() 不会自动创建上层目录。
 *   配置里写 /data/warehouse/warehouse.db 或 /tmp/wh-test/warehouse.db，
 *   如果那个目录不存在，就会报：
 *       unable to open database file
 *   而且失败发生在第一次 COMMIT（因为 WAL/-shm 文件创建不了），
 *   表现是"开机日志说就绪，之后每秒报提交失败"——极容易误导。
 *   (/tmp 在重启后会被清空，所以这个坑很常见)
 *
 * 做法：把 dirname(path) 逐层 mkdir（等价 mkdir -p）。
 *   已存在（EEXIST）算成功；其他错误不致命，让 sqlite3_open 去报真正的错。
 *==============================================================================*/
static void ensure_parent_dir(const char *path)
{
    char  buf[512];
    char *p;
    size_t n;

    if (path == NULL) { return; }
    n = strlen(path);
    if (n == 0U || n >= sizeof(buf)) { return; }

    (void)memcpy(buf, path, n + 1U);

    /* 只处理绝对路径：相对路径的父目录就是当前目录 */
    if (buf[0] != '/') { return; }

    /* 找最后一个 '/' 并截断，得到父目录 */
    p = strrchr(buf, '/');
    if (p == NULL || p == buf) { return; }   /* "/x.db" 这种情况不用建 */
    *p = '\0';

    /* 逐层创建：从 "/a" 开始 */
    for (p = buf + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(buf, 0775);
            *p = '/';
        }
    }
    (void)mkdir(buf, 0775);
}

/*==============================================================================
 * 打开
 *==============================================================================*/
int storage_open(const char *path, uint32_t batch_rows, uint32_t flush_ms)
{
    int rc;

    if (path == NULL || path[0] == '\0') {
        return STORAGE_ERR_PARAM;
    }
    memset(&g_st, 0, sizeof(g_st));
    g_st.batch_rows = (batch_rows == 0U) ? 20U : batch_rows;
    g_st.flush_ms   = (flush_ms == 0U) ? 1000U : flush_ms;

    /* ★ 先保证父目录存在，否则 sqlite3_open 会在首次写入时才报错 */
    ensure_parent_dir(path);

    rc = sqlite3_open(path, &g_st.db);
    if (rc != SQLITE_OK) {
        LOG_ERROR(STORAGE_MOD, STORAGE_ERR_DB, "打开数据库失败: %s (%s)",
                  path, sqlite3_errmsg(g_st.db));
        sqlite3_close(g_st.db);
        g_st.db = NULL;
        return STORAGE_ERR_DB;
    }

    /* 忙等 3s：万一还有别的进程在读，别立刻失败 */
    (void)sqlite3_busy_timeout(g_st.db, 3000);

    rc = storage_exec(SCHEMA_SQL);
    if (rc != STORAGE_OK) {
        LOG_ERROR(STORAGE_MOD, rc, "建表失败，存储不可用");
        return rc;
    }

    LOG_INFO(STORAGE_MOD, STORAGE_OK, "数据库就绪: %s (batch=%u, flush=%ums)",
             path, g_st.batch_rows, g_st.flush_ms);
    return STORAGE_OK;
}


void storage_close(void)
{
    if (g_st.db == NULL) {
        return;
    }
    /* 退出前把没提交的遥测落盘，否则最后几十条会凭空消失 */
    if (g_st.in_tx != 0) {
        (void)storage_flush(gw_now_ms());
    }
    (void)sqlite3_close(g_st.db);
    g_st.db    = NULL;
    g_st.in_tx = 0;
}


static void storage_maybe_trim(void);


/*==============================================================================
 * 遥测：攒批
 *==============================================================================*/
static int telemetry_begin(void)
{
    if (g_st.in_tx != 0) {
        return STORAGE_OK;
    }
    if (storage_exec("BEGIN;") != STORAGE_OK) {
        return STORAGE_ERR_DB;
    }
    g_st.in_tx       = 1;
    g_st.pending     = 0U;
    g_st.tx_start_ms = gw_now_ms();
    return STORAGE_OK;
}


int storage_put_telemetry(uint64_t ts_ms, uint8_t addr, const char *field, int32_t value)
{
    sqlite3_stmt *stmt = NULL;
    int           rc;

    if (g_st.db == NULL || field == NULL) {
        return STORAGE_ERR_PARAM;
    }
    if (telemetry_begin() != STORAGE_OK) {
        return STORAGE_ERR_DB;
    }

    rc = sqlite3_prepare_v2(g_st.db,
                            "INSERT INTO telemetry(ts, device_addr, field, value) VALUES(?,?,?,?);",
                            -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return storage_fail(rc, "prepare telemetry");
    }

    (void)sqlite3_bind_int64(stmt, 1, (sqlite3_int64)ts_ms);
    (void)sqlite3_bind_int(stmt, 2, (int)addr);
    (void)sqlite3_bind_text(stmt, 3, field, -1, SQLITE_STATIC);
    (void)sqlite3_bind_int(stmt, 4, (int)value);

    rc = sqlite3_step(stmt);
    (void)sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) {
        return storage_fail(rc, "insert telemetry");
    }

    g_st.pending++;
    g_st.stats.telemetry_rows++;

    /* 攒够了就提交 —— 但不在 insert 路径里做，交给 storage_flush，
     * 这样调用点的耗时是可预期的（不会偶发一次长事务）*/
    return STORAGE_OK;
}


int storage_flush(uint64_t now_ms)
{
    uint64_t age;

    if (g_st.db == NULL) {
        return STORAGE_ERR_DB;
    }
    if (g_st.in_tx == 0) {
        return STORAGE_OK;
    }

    age = (now_ms >= g_st.tx_start_ms) ? (now_ms - g_st.tx_start_ms) : 0U;
    if (g_st.pending < g_st.batch_rows && age < g_st.flush_ms) {
        return STORAGE_OK;      /* 还没到提交条件 */
    }

    if (storage_exec("COMMIT;") != STORAGE_OK) {
        /* ★ 提交失败必须回滚，否则事务会一直挂着，后面所有写都进不去 */
        (void)storage_exec("ROLLBACK;");
        g_st.in_tx   = 0;
        g_st.pending = 0U;
        return STORAGE_ERR_DB;
    }
    g_st.stats.commits++;
    g_st.in_tx   = 0;
    g_st.pending = 0U;

    /* ★ 每提交 50 次（约 10~半分钟）执行一次体积收敛 */
    storage_maybe_trim();

    return STORAGE_OK;
}


/*==============================================================================
 * ★ ★ 遥测保留策略（防止数据库撞大）
 *
 * 策略：只保留最近 STORAGE_TELEMETRY_KEEP 条遥测，
 *       超出的删掉，然后做一次增量 VACUUM 把文件真正缩小。
 *
 * 为什么要限制：
 *   板子磁盘只有十几 MB可用。
 *   用户看的是"当前状态"和"最近趋势"，
 *   不需要几十万条历史。保留 2000 条对演示完全够。
 *
 * 为什么用增量 VACUUM：
 *   完整 VACUUM 会锁库并重建整个文件（几 MB 时要好几秒），
 *   增量模式只回收空闲页，快得多。
 *==============================================================================*/
#define STORAGE_TELEMETRY_KEEP    2000U   /* 保留最近多少条遥测 */
#define STORAGE_TRIM_EVERY        50U     /* 每多少次提交收敛一次   */

static void storage_maybe_trim(void)
{
    static uint32_t s_since_trim = 0U;
    sqlite3_stmt   *st = NULL;

    if (g_st.db == NULL) {
        return;
    }
    s_since_trim++;
    if (s_since_trim < STORAGE_TRIM_EVERY) {
        return;
    }
    s_since_trim = 0U;

    /* ① 删掉旧遥测：保留 id 最大的 N 条 */
    if (sqlite3_prepare_v2(g_st.db,
            "DELETE FROM telemetry WHERE id <= "
            "(SELECT MAX(id) - ? FROM telemetry);", -1, &st, NULL) == SQLITE_OK) {
        (void)sqlite3_bind_int(st, 1, (int)STORAGE_TELEMETRY_KEEP);
        (void)sqlite3_step(st);
        sqlite3_finalize(st);
    }

    /* ② 删掉已发送的旧事件（保留最近 200 条） */
    if (sqlite3_prepare_v2(g_st.db,
            "DELETE FROM events WHERE sent=1 AND id <= "
            "(SELECT MAX(id) - 200 FROM events);", -1, &st, NULL) == SQLITE_OK) {
        (void)sqlite3_step(st);
        sqlite3_finalize(st);
    }

    /* ③ 增量回收空闲页 */
    (void)storage_exec("PRAGMA incremental_vacuum(64);");
}


/*==============================================================================
 * 事件：立即提交
 *==============================================================================*/
int storage_put_event(const gw_event_t *ev)
{
    sqlite3_stmt *stmt = NULL;
    int           rc;

    if (g_st.db == NULL || ev == NULL) {
        return STORAGE_ERR_PARAM;
    }

    rc = sqlite3_prepare_v2(g_st.db,
                            "INSERT INTO events(ts, level, device_addr, code, msg, sent)"
                            " VALUES(?,?,?,?,?,0);",
                            -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return storage_fail(rc, "prepare event");
    }

    (void)sqlite3_bind_int64(stmt, 1, (sqlite3_int64)ev->ts_ms);
    (void)sqlite3_bind_int(stmt, 2, (int)ev->level);
    (void)sqlite3_bind_int(stmt, 3, (int)ev->device_addr);
    (void)sqlite3_bind_int(stmt, 4, (int)ev->code);
    (void)sqlite3_bind_text(stmt, 5, ev->msg, -1, SQLITE_STATIC);

    rc = sqlite3_step(stmt);
    (void)sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) {
        return storage_fail(rc, "insert event");
    }
    g_st.stats.events_rows++;
    return STORAGE_OK;
}


int storage_fetch_unsent_events(storage_event_row_t *out, uint8_t cap)
{
    sqlite3_stmt *stmt = NULL;
    int           rc;
    int           got = 0;

    if (g_st.db == NULL || out == NULL || cap == 0U) {
        return STORAGE_ERR_PARAM;
    }
    if (cap > STORAGE_RESEND_BATCH) {
        cap = STORAGE_RESEND_BATCH;
    }

    rc = sqlite3_prepare_v2(g_st.db,
                            "SELECT id, ts, level, device_addr, code, msg FROM events"
                            " WHERE sent=0 ORDER BY id ASC LIMIT ?;",
                            -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return storage_fail(rc, "prepare fetch events");
    }
    (void)sqlite3_bind_int(stmt, 1, (int)cap);

    while (sqlite3_step(stmt) == SQLITE_ROW && got < (int)cap) {
        const unsigned char *msg;

        memset(&out[got], 0, sizeof(out[got]));
        out[got].id             = (uint32_t)sqlite3_column_int64(stmt, 0);
        out[got].ev.ts_ms       = (uint64_t)sqlite3_column_int64(stmt, 1);
        out[got].ev.level       = (uint8_t)sqlite3_column_int(stmt, 2);
        out[got].ev.device_addr = (uint8_t)sqlite3_column_int(stmt, 3);
        out[got].ev.code        = (uint16_t)sqlite3_column_int(stmt, 4);

        msg = sqlite3_column_text(stmt, 5);
        if (msg != NULL) {
            (void)snprintf(out[got].ev.msg, sizeof(out[got].ev.msg), "%s", (const char *)msg);
        }
        got++;
    }
    (void)sqlite3_finalize(stmt);
    return got;
}


int storage_mark_events_sent(const uint32_t *ids, uint8_t count)
{
    sqlite3_stmt *stmt = NULL;
    uint8_t       i;
    int           rc;

    if (g_st.db == NULL || ids == NULL || count == 0U) {
        return STORAGE_ERR_PARAM;
    }

    rc = sqlite3_prepare_v2(g_st.db, "UPDATE events SET sent=1 WHERE id=?;", -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return storage_fail(rc, "prepare mark sent");
    }

    for (i = 0U; i < count; i++) {
        (void)sqlite3_reset(stmt);
        (void)sqlite3_bind_int64(stmt, 1, (sqlite3_int64)ids[i]);
        rc = sqlite3_step(stmt);
        if (rc != SQLITE_DONE) {
            (void)sqlite3_finalize(stmt);
            return storage_fail(rc, "mark sent");
        }
    }
    (void)sqlite3_finalize(stmt);
    return STORAGE_OK;
}


uint32_t storage_unsent_event_count(void)
{
    sqlite3_stmt *stmt = NULL;
    uint32_t      n    = 0U;

    if (g_st.db == NULL) {
        return 0U;
    }
    if (sqlite3_prepare_v2(g_st.db, "SELECT COUNT(*) FROM events WHERE sent=0;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return 0U;
    }
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        n = (uint32_t)sqlite3_column_int64(stmt, 0);
    }
    (void)sqlite3_finalize(stmt);
    return n;
}


/*==============================================================================
 * 命令：立即提交
 *==============================================================================*/
int storage_put_command(const gw_command_t *cmd)
{
    sqlite3_stmt *stmt = NULL;
    int           rc;

    if (g_st.db == NULL || cmd == NULL) {
        return STORAGE_ERR_PARAM;
    }

    /* OR REPLACE：同 command_id 重发时覆盖，不报 UNIQUE 冲突 */
    rc = sqlite3_prepare_v2(g_st.db,
                            "INSERT OR REPLACE INTO commands"
                            "(ts, command_id, device_addr, reg, value, state) VALUES(?,?,?,?,?,?);",
                            -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return storage_fail(rc, "prepare command");
    }

    (void)sqlite3_bind_int64(stmt, 1, (sqlite3_int64)cmd->ts_ms);
    (void)sqlite3_bind_int64(stmt, 2, (sqlite3_int64)cmd->command_id);
    (void)sqlite3_bind_int(stmt, 3, (int)cmd->device_addr);
    (void)sqlite3_bind_int(stmt, 4, (int)cmd->reg);
    (void)sqlite3_bind_int(stmt, 5, (int)cmd->value);
    (void)sqlite3_bind_int(stmt, 6, (int)cmd->state);

    rc = sqlite3_step(stmt);
    (void)sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) {
        return storage_fail(rc, "insert command");
    }
    g_st.stats.commands_rows++;
    return STORAGE_OK;
}


int storage_update_command_state(uint32_t command_id, gw_cmd_state_t state)
{
    sqlite3_stmt *stmt = NULL;
    int           rc;

    if (g_st.db == NULL) {
        return STORAGE_ERR_DB;
    }
    rc = sqlite3_prepare_v2(g_st.db, "UPDATE commands SET state=? WHERE command_id=?;",
                            -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return storage_fail(rc, "prepare update command");
    }
    (void)sqlite3_bind_int(stmt, 1, (int)state);
    (void)sqlite3_bind_int64(stmt, 2, (sqlite3_int64)command_id);

    rc = sqlite3_step(stmt);
    (void)sqlite3_finalize(stmt);
    return (rc == SQLITE_DONE) ? STORAGE_OK : storage_fail(rc, "update command");
}


/*==============================================================================
 * 设备状态
 *==============================================================================*/
int storage_upsert_device_status(uint8_t addr, uint64_t last_seen_ms,
                                 uint8_t online, uint32_t fail_count)
{
    sqlite3_stmt *stmt = NULL;
    int           rc;

    if (g_st.db == NULL) {
        return STORAGE_ERR_DB;
    }
    rc = sqlite3_prepare_v2(g_st.db,
                            "INSERT INTO device_status(device_addr, last_seen, online, fail_count)"
                            " VALUES(?,?,?,?)"
                            " ON CONFLICT(device_addr) DO UPDATE SET"
                            "   last_seen=excluded.last_seen,"
                            "   online=excluded.online,"
                            "   fail_count=excluded.fail_count;",
                            -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return storage_fail(rc, "prepare device_status");
    }

    (void)sqlite3_bind_int(stmt, 1, (int)addr);
    (void)sqlite3_bind_int64(stmt, 2, (sqlite3_int64)last_seen_ms);
    (void)sqlite3_bind_int(stmt, 3, (int)((online != 0U) ? 1 : 0));
    (void)sqlite3_bind_int(stmt, 4, (int)fail_count);

    rc = sqlite3_step(stmt);
    (void)sqlite3_finalize(stmt);
    return (rc == SQLITE_DONE) ? STORAGE_OK : storage_fail(rc, "upsert device_status");
}


int storage_trim_events(uint32_t keep)
{
    char sql[160];

    if (g_st.db == NULL) {
        return STORAGE_ERR_DB;
    }
    if (keep == 0U) {
        keep = 5000U;
    }
    /* 已上报的才允许裁掉：没上报的还得补发 */
    (void)snprintf(sql, sizeof(sql),
                   "DELETE FROM events WHERE sent=1 AND id NOT IN "
                   "(SELECT id FROM events ORDER BY id DESC LIMIT %u);", (unsigned)keep);
    return storage_exec(sql);
}


const char *storage_last_error(void)
{
    return g_st.last_err;
}


void storage_get_stats(storage_stats_t *out)
{
    if (out == NULL) {
        return;
    }
    *out = g_st.stats;
}
