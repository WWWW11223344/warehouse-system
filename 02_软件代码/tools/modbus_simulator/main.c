/*==============================================================================
 * main.c
 *
 * 所属：tools/modbus_simulator/ · PC 侧工具
 * 作用：双从站模拟器主程序（地址 1 = STM32，地址 2 = WS231）
 *
 * 【它到底模拟了什么】
 *   真实现场是：网关（主站）—RS485—{STM32 从站, WS231 从站}。
 *   本程序占住一端串口，扮演【两个从站】：
 *     收到地址 1 的帧 → 按 STM32 的寄存器表回答
 *     收到地址 2 的帧 → 按 WS231 的寄存器表回答，并会定时主动上报
 *   再叠加可开关的故障注入，用来把网关的容错分支全部跑一遍。
 *
 * 【为什么数据要一直漂】
 *   固定值会让"只读到一次就不再更新"的 bug 隐藏起来 ——
 *   看板上数据一直是 26.4°C，看起来一切正常。
 *   让数值缓慢来回摆，看板卡住一眼就能看出来。
 *==============================================================================*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>

#ifdef _WIN32
#include <conio.h>
#endif

#include "sim_types.h"
#include "serial_port.h"
#include "slave_stm32.h"
#include "slave_ws231.h"
#include "fault_inject.h"

/* 协议层（只有 include 路径不同，源码就是顶层 protocol/ 那一份） */
#include "ring_buffer.h"
#include "frame_parser.h"
#include "modbus_codec.h"
#include "modbus.h"

/*==============================================================================
 * 常量
 *==============================================================================*/
#define RING_SIZE        1024U     /* 必须是 2 的幂 */
#define LOOP_SLEEP_MS    10U       /* 串口轮询间隔 */
#define TICK_PERIOD_MS   100U      /* 数据漂移/上报的推进周期 */
#define STAT_PERIOD_MS   5000U     /* 摘要打印周期 */
#define RX_IDLE_MS       30U       /* 帧间静默判定：这么久没有新字节就清残留 */
#define INFLIGHT_MS      20U       /* 发出响应后多久内认为"有请求在途" */

/*==============================================================================
 * 全局：Ctrl+C 退出标志
 *
 * 必须是 volatile sig_atomic_t —— 在信号处理函数里改的变量，
 * 用普通 int 会被编译器优化到寄存器里，主循环看不见变化。
 *==============================================================================*/
static volatile sig_atomic_t g_stop = 0;

static void on_sigint(int sig)
{
    (void)sig;
    g_stop = 1;
}

/*==============================================================================
 * 静态存储（规范禁止 malloc）
 *==============================================================================*/
static uint8_t       s_ring_mem[RING_SIZE];
static ring_buffer_t s_ring;

/*==============================================================================
 * 十六进制打印（--verbose）
 *==============================================================================*/
static void dump_hex(const char *tag, const uint8_t *b, size_t n)
{
    printf("    %s", tag);
    for (size_t i = 0; i < n; i++) {
        printf("%02X ", b[i]);
    }
    printf("\n");
}

/*==============================================================================
 * 用法
 *==============================================================================*/
static void print_usage(const char *prog)
{
    printf("用法：%s --port <串口> [选项]\n\n", prog);
    printf("必填：\n");
    printf("  --port <设备>      串口设备，如 COM10 / \\\\.\\COM10 / /dev/ttyUSB0 / /dev/pts/3\n\n");
    printf("从站配置：\n");
    printf("  --baud <波特率>    默认 9600（可选 9600/19200/38400/57600/115200）\n");
    printf("  --addr <地址>      节点 1（STM32）地址，默认 1\n");
    printf("  --addr2 <地址>     节点 2（WS231）地址，默认 2\n");
    printf("  --drift            开启数据漂移（默认就是开的）\n");
    printf("  --no-drift         关闭数据漂移（固定值，便于对照）\n");
    printf("  --report-ms <ms>   WS231 主动上报周期，默认 5000；填 0 关闭主动上报\n\n");
    printf("故障注入（默认全关，n 表示\"每 n 次响应触发一次\"）：\n");
    printf("  --drop <n>         丢包：每 n 次丢 1 次响应\n");
    printf("  --delay-ms <ms>    延迟：每次响应都延迟这么多毫秒\n");
    printf("  --split <n>        拆包：每 n 次把响应拆成两次发（中间隔 5ms）\n");
    printf("  --merge <n>        粘包：每 n 次把两帧合并成一次发\n");
    printf("  --badcrc <n>       CRC 错：每 n 次把 CRC 改坏\n\n");
    printf("其它：\n");
    printf("  --verbose          每收到一帧、每发一帧都打印\n\n");

    printf("  ★ 传感器注入（验证告警链用，-1 = 不注入）:\n");
    printf("  --smoke <0|1>      节点2(WS231) 烟雾\n");
    printf("  --water <0|1>      节点2 水浸\n");
    printf("  --door <0|1>       节点2 门磁\n");
    printf("  --temp <x10>       节点2 温度（×10，如 350 = 35.0°C）\n");
    printf("  --humidity <n>     节点2 湿度 %RH\n");
    printf("  --fault <0|1>      节点2 故障标记\n");
    printf("  --stm32-temp <x10> 节点1(STM32) 温度 ×10\n");
    printf("  --stm32-humidity <n> 节点1 湿度\n");
    printf("  --stm32-light <n>  节点1 光照 lx\n");
    printf("  --stm32-smoke <0|1> 节点1 烟雾\n");
    printf("  --stm32-presence <0|1> 节点1 人体\n");
    printf("  --help             显示这份帮助\n\n");
    printf("退出：Ctrl+C（Windows 下也可按 q 或 ESC）\n");
}

/*==============================================================================
 * 解析一个无符号整数参数
 *==============================================================================*/
static int parse_i32(const char *s, int32_t *out)
{
    char *end = NULL;
    long v;
    if (s == NULL || out == NULL) { return -1; }
    v = strtol(s, &end, 10);
    if (end == s || *end != '\0') { return -1; }
    *out = (int32_t)v;
    return 0;
}

static int parse_u32(const char *s, uint32_t *out)
{
    if (s == NULL || *s == '\0') {
        return -1;
    }
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 0);
    if (end == s || *end != '\0') {
        return -1;
    }
    *out = (uint32_t)v;
    return 0;
}

/*==============================================================================
 * 发送：先过一遍故障注入，再按段写出
 *
 * mark_inflight —— 1 = 这是一次"响应"，发完后要标记"有请求在途"，
 *                  让 WS231 的主动上报避开这个窗口。
 *==============================================================================*/
static void send_frame(serial_port_t *sp, fault_inject_t *fi,
                       const uint8_t *frame, size_t len,
                       int mark_inflight, uint32_t *inflight_until, int verbose)
{
    fi_action_t act;
    fault_inject_apply(fi, frame, len, &act);

    if (act.drop != 0U) {
        if (verbose) {
            printf("    [故障注入] 丢弃这一帧（%zu 字节）\n", len);
        }
        return;
    }
    if (act.nseg == 0U) {
        if (verbose) {
            printf("    [故障注入] 攒起来等下一帧一起发（粘包）\n");
        }
        return;
    }

    for (uint8_t i = 0U; i < act.nseg; i++) {
        if (act.seg[i].delay_ms > 0U) {
            sim_sleep_ms(act.seg[i].delay_ms);
        }
        if (serial_write_all(sp, act.seg[i].data, act.seg[i].len) != 0) {
            fprintf(stderr, "警告：串口写失败（%zu 字节）\n", act.seg[i].len);
            return;
        }
        if (verbose) {
            printf("    [发出] 第 %u/%u 段，%zu 字节\n", (unsigned)(i + 1U),
                   (unsigned)act.nseg, act.seg[i].len);
            dump_hex("", act.seg[i].data, act.seg[i].len);
        }
    }

    if (mark_inflight != 0 && inflight_until != NULL) {
        *inflight_until = sim_now_ms() + INFLIGHT_MS;
    }
}

/*==============================================================================
 * 处理一帧：先问 STM32，再问 WS231
 *
 * 【为什么按这个顺序】
 *   两个从站处理函数对"不是给我的帧"都返回 SILENT，
 *   所以顺序不影响正确性；但按地址排序更贴近真实总线行为，也便于日志阅读。
 *==============================================================================*/
static void dispatch_frame(serial_port_t *sp, slave_stm32_t *n1, slave_ws231_t *n2,
                           fault_inject_t *fi,
                           const uint8_t *frame, size_t len,
                           uint32_t *inflight_until, int verbose)
{
    uint8_t out[300];
    size_t  out_len = 0U;

    if (verbose) {
        printf("  [收到] %zu 字节\n", len);
        dump_hex("", frame, len);
    }

    sim_action_t act = slave_stm32_handle(n1, frame, len, out, sizeof(out), &out_len);
    if (act == SIM_SILENT) {
        act = slave_ws231_handle(n2, frame, len, out, sizeof(out), &out_len);
    }

    if (act == SIM_RESPOND && out_len > 0U) {
        send_frame(sp, fi, out, out_len, 1, inflight_until, verbose);
    } else if (verbose) {
        printf("    [静默] 不是给我的 / CRC 错（不发任何东西）\n");
    }
}

/*==============================================================================
 * 打印配置摘要
 *==============================================================================*/
static void print_config(const sim_config_t *cfg)
{
    printf("========================================\n");
    printf(" 双从站 Modbus RTU 模拟器\n");
    printf("========================================\n");
    printf(" 串口      : %s @ %u bps\n", cfg->port, (unsigned)cfg->baud);
    printf(" 节点 1    : 地址 %u（STM32，%u 个寄存器，表与 reg_map.h 一致）\n",
           (unsigned)cfg->addr_stm32, (unsigned)SIM_STM32_REG_COUNT);
    printf(" 节点 2    : 地址 %u（WS231，两段窗口 0x0000~0x0005 / 0x0010~0x0012）\n",
           (unsigned)cfg->addr_ws231);
    printf(" 数据漂移  : %s\n", cfg->drift ? "开（温度 20~35°C 来回摆）" : "关（固定值）");
    if (cfg->report_ms > 0U) {
        printf(" 主动上报  : 每 %u ms 一帧（无在途请求时才发）\n", (unsigned)cfg->report_ms);
    } else {
        printf(" 主动上报  : 关闭\n");
    }

    sim_config_t tmp = *cfg;
    fault_inject_t fi_dummy;
    fault_inject_init(&fi_dummy, &tmp);
    fault_inject_print(&fi_dummy);

    printf(" 退出      : Ctrl+C");
#ifdef _WIN32
    printf("（也可按 q 或 ESC）");
#endif
    printf("\n========================================\n\n");
}

/*==============================================================================
 * main
 *==============================================================================*/
int main(int argc, char **argv)
{
    sim_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.baud      = 9600U;
    cfg.addr_stm32 = SIM_STM32_ADDR_DEF;
    cfg.addr_ws231 = SIM_WS231_ADDR_DEF;
    cfg.drift      = 1;             /* 默认开漂移 */
    cfg.report_ms  = 5000U;         /* 默认 5 秒上报一次 */

    /* ★ 传感器注入：默认 -1 = 不注入，用漂移值 */
    cfg.inj_ws_smoke    = -1;
    cfg.inj_ws_water    = -1;
    cfg.inj_ws_door     = -1;
    cfg.inj_ws_temp_x10 = -1;
    cfg.inj_ws_humidity = -1;
    cfg.inj_ws_fault    = -1;
    cfg.inj_st_temp_x10 = -1;
    cfg.inj_st_humidity = -1;
    cfg.inj_st_light    = -1;
    cfg.inj_st_smoke    = -1;
    cfg.inj_st_presence = -1;

    /* ---- 解析命令行 ---- */
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = (i + 1 < argc) ? argv[i + 1] : NULL;

        if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(a, "--port") == 0 && v != NULL) {
            cfg.port = v; i++;
        } else if (strcmp(a, "--baud") == 0 && v != NULL) {
            if (parse_u32(v, &cfg.baud) != 0) {
                fprintf(stderr, "错误：--baud 只接受数字\n");
                return 2;
            }
            i++;
        } else if (strcmp(a, "--addr") == 0 && v != NULL) {
            uint32_t t = 0U;
            if (parse_u32(v, &t) != 0 || t == 0U || t > 247U) {
                fprintf(stderr, "错误：--addr 必须在 1~247 之间\n");
                return 2;
            }
            cfg.addr_stm32 = (uint8_t)t; i++;
        } else if (strcmp(a, "--addr2") == 0 && v != NULL) {
            uint32_t t = 0U;
            if (parse_u32(v, &t) != 0 || t == 0U || t > 247U) {
                fprintf(stderr, "错误：--addr2 必须在 1~247 之间\n");
                return 2;
            }
            cfg.addr_ws231 = (uint8_t)t; i++;
        } else if (strcmp(a, "--drift") == 0) {
            cfg.drift = 1;
        } else if (strcmp(a, "--no-drift") == 0) {
            cfg.drift = 0;
        } else if (strcmp(a, "--report-ms") == 0 && v != NULL) {
            if (parse_u32(v, &cfg.report_ms) != 0) {
                fprintf(stderr, "错误：--report-ms 只接受数字\n");
                return 2;
            }
            i++;
        } else if (strcmp(a, "--drop") == 0 && v != NULL) {
            if (parse_u32(v, &cfg.drop_n) != 0) { return 2; }
            i++;
        } else if (strcmp(a, "--delay-ms") == 0 && v != NULL) {
            if (parse_u32(v, &cfg.delay_ms) != 0) { return 2; }
            i++;
        } else if (strcmp(a, "--split") == 0 && v != NULL) {
            if (parse_u32(v, &cfg.split_n) != 0) { return 2; }
            i++;
        } else if (strcmp(a, "--merge") == 0 && v != NULL) {
            if (parse_u32(v, &cfg.merge_n) != 0) { return 2; }
            i++;
        } else if (strcmp(a, "--badcrc") == 0 && v != NULL) {
            if (parse_u32(v, &cfg.badcrc_n) != 0) { return 2; }
            i++;
        } else if (strcmp(a, "--smoke") == 0 && v != NULL) {
            if (parse_i32(v, &cfg.inj_ws_smoke) != 0) { return 2; } i++;
        } else if (strcmp(a, "--water") == 0 && v != NULL) {
            if (parse_i32(v, &cfg.inj_ws_water) != 0) { return 2; } i++;
        } else if (strcmp(a, "--door") == 0 && v != NULL) {
            if (parse_i32(v, &cfg.inj_ws_door) != 0) { return 2; } i++;
        } else if (strcmp(a, "--temp") == 0 && v != NULL) {
            if (parse_i32(v, &cfg.inj_ws_temp_x10) != 0) { return 2; } i++;
        } else if (strcmp(a, "--humidity") == 0 && v != NULL) {
            if (parse_i32(v, &cfg.inj_ws_humidity) != 0) { return 2; } i++;
        } else if (strcmp(a, "--fault") == 0 && v != NULL) {
            if (parse_i32(v, &cfg.inj_ws_fault) != 0) { return 2; } i++;
        } else if (strcmp(a, "--stm32-temp") == 0 && v != NULL) {
            if (parse_i32(v, &cfg.inj_st_temp_x10) != 0) { return 2; } i++;
        } else if (strcmp(a, "--stm32-humidity") == 0 && v != NULL) {
            if (parse_i32(v, &cfg.inj_st_humidity) != 0) { return 2; } i++;
        } else if (strcmp(a, "--stm32-light") == 0 && v != NULL) {
            if (parse_i32(v, &cfg.inj_st_light) != 0) { return 2; } i++;
        } else if (strcmp(a, "--stm32-smoke") == 0 && v != NULL) {
            if (parse_i32(v, &cfg.inj_st_smoke) != 0) { return 2; } i++;
        } else if (strcmp(a, "--stm32-presence") == 0 && v != NULL) {
            if (parse_i32(v, &cfg.inj_st_presence) != 0) { return 2; } i++;
        } else if (strcmp(a, "--verbose") == 0 || strcmp(a, "-v") == 0) {
            cfg.verbose = 1;
        } else {
            fprintf(stderr, "错误：不认识的参数 '%s'\n\n", a);
            print_usage(argv[0]);
            return 2;
        }
    }

    if (cfg.port == NULL) {
        fprintf(stderr, "错误：必须用 --port 指定串口\n\n");
        print_usage(argv[0]);
        return 2;
    }
    if (cfg.addr_stm32 == cfg.addr_ws231) {
        fprintf(stderr, "错误：两个从站地址不能相同（都是 %u）\n", (unsigned)cfg.addr_stm32);
        return 2;
    }
    if (!serial_baud_supported(cfg.baud)) {
        fprintf(stderr, "错误：不支持的波特率 %u\n", (unsigned)cfg.baud);
        return 2;
    }

    print_config(&cfg);

    /* ---- 打开串口 ---- */
    serial_port_t sp;
    if (serial_open(&sp, cfg.port, cfg.baud) != 0) {
        fprintf(stderr, "\n提示：没有真实串口时，先用 tools/serial_bridge/README.md 造一对虚拟串口。\n");
        return 3;
    }

    /* ---- 初始化各模块 ---- */
    slave_stm32_t  n1;
    slave_ws231_t  n2;
    fault_inject_t fi;
    frame_parser_t fp;

    slave_stm32_init(&n1, cfg.addr_stm32);
    slave_ws231_init(&n2, cfg.addr_ws231, (uint32_t)sim_baud_to_code(cfg.baud));

    /* ---- ★ 应用传感器注入（-1 = 跳过）---- */
    if (cfg.inj_ws_smoke    >= 0) { n2.smoke     = (uint16_t)cfg.inj_ws_smoke; }
    if (cfg.inj_ws_water    >= 0) { n2.water     = (uint16_t)cfg.inj_ws_water; }
    if (cfg.inj_ws_door     >= 0) { n2.door      = (uint16_t)cfg.inj_ws_door; }
    if (cfg.inj_ws_temp_x10 >= 0) { n2.temp_x10  = (int16_t)cfg.inj_ws_temp_x10; }
    if (cfg.inj_ws_humidity >= 0) { n2.humidity  = (uint16_t)cfg.inj_ws_humidity; }
    if (cfg.inj_ws_fault    >= 0) { n2.fault_flag = (uint16_t)cfg.inj_ws_fault; }

    /* ★ 节点1（STM32）的采集值存在 regs[] 数组里（下标 = 寄存器号）
     *   0=STATUS 1=LIGHT 2=PRESENCE 3=TEMP 4=HUMIDITY 5=SMOKE 6=FAN 7=FAULT
     *   ★ 注意：如果没加 --no-drift，slave_stm32_tick 每轮会覆盖这些值，
     *     所以注入时请配 --no-drift 使用。 */
    if (cfg.inj_st_light    >= 0) { n1.regs[SIM_STM32_LIGHT]    = (uint16_t)cfg.inj_st_light; }
    if (cfg.inj_st_presence >= 0) { n1.regs[SIM_STM32_PRESENCE] = (uint16_t)cfg.inj_st_presence; }
    if (cfg.inj_st_temp_x10 >= 0) { n1.regs[SIM_STM32_TEMP]     = (uint16_t)(int16_t)cfg.inj_st_temp_x10; }
    if (cfg.inj_st_humidity >= 0) { n1.regs[SIM_STM32_HUMIDITY] = (uint16_t)cfg.inj_st_humidity; }
    if (cfg.inj_st_smoke    >= 0) { n1.regs[SIM_STM32_SMOKE]    = (uint16_t)cfg.inj_st_smoke; }

    if (cfg.inj_ws_smoke >= 0 || cfg.inj_st_smoke >= 0 ||
        cfg.inj_ws_temp_x10 >= 0 || cfg.inj_st_temp_x10 >= 0) {
        printf("★ 已注入传感器值：节点1 温度=%d 光照=%d 烟雾=%d 人体=%d｜"
               "节点2 温度=%d 湿度=%d 烟雾=%d 水浸=%d 门磁=%d\n\n",
               (int)(int16_t)n1.regs[SIM_STM32_TEMP],
               (int)n1.regs[SIM_STM32_LIGHT],
               (int)n1.regs[SIM_STM32_SMOKE],
               (int)n1.regs[SIM_STM32_PRESENCE],
               (int)n2.temp_x10, (int)n2.humidity, (int)n2.smoke,
               (int)n2.water, (int)n2.door);
    }
    fault_inject_init(&fi, &cfg);
    frame_parser_init(&fp);
    (void)ring_init(&s_ring, s_ring_mem, sizeof(s_ring_mem));

    (void)signal(SIGINT, on_sigint);
    (void)signal(SIGTERM, on_sigint);

    uint32_t now            = sim_now_ms();
    uint32_t last_tick      = now;
    uint32_t last_stat      = now;
    uint32_t last_rx        = now;
    uint32_t inflight_until = 0U;
    uint32_t rx_total       = 0U;
    uint32_t tx_total       = 0U;
    uint32_t reports_total  = 0U;

    printf("已启动，等待主站（网关）发帧……\n\n");

    /* ---- 主循环：约 100ms 一轮，串口每 10ms 轮询一次 ---- */
    while (g_stop == 0) {
        now = sim_now_ms();

        /* ① 读串口 → 环形缓冲 → 分帧器
         *    环形缓冲隔离"收字节"和"解析"，否则 read 慢一点就会丢字节。 */
        uint8_t rxbuf[512];
        int got = serial_read(&sp, rxbuf, sizeof(rxbuf));
        if (got > 0) {
            uint32_t written = ring_write(&s_ring, rxbuf, (uint32_t)got);
            if (written < (uint32_t)got) {
                fprintf(stderr, "警告：环缓冲满，丢了 %u 字节\n",
                        (unsigned)((uint32_t)got - written));
            }
            rx_total += (uint32_t)got;
            last_rx = now;
        } else if (got < 0) {
            fprintf(stderr, "警告：串口读失败\n");
        }

        /* ② 把环缓冲里的字节喂给分帧器（用 peek + discard，不消费半个帧） */
        for (int guard = 0; guard < 8; guard++) {
            uint8_t chunk[512];
            uint32_t n = ring_peek(&s_ring, chunk, sizeof(chunk));
            if (n == 0U) {
                break;
            }
            (void)frame_parser_feed(&fp, chunk, (size_t)n);
            ring_discard(&s_ring, n);
        }

        /* ③ ★ 帧间静默：线上没有新字节了，残留的半个帧清掉
         *    这是"垃圾数据之后重新同步"的唯一手段 ——
         *    不清的话那个残留字节会让后面所有帧都错位。 */
        if (fp.len > 0U && (now - last_rx) >= RX_IDLE_MS) {
            uint32_t dropped = frame_parser_timeout(&fp);
            if (cfg.verbose && dropped > 0U) {
                printf("  [帧间静默] 清掉 %u 个凑不成帧的残留字节\n", (unsigned)dropped);
            }
        }

        /* ④ 切帧 → 分发。一次可能切出多帧（粘包/主动上报挤在一起） */
        uint8_t frame[256];
        size_t  flen = 0U;
        while (frame_parser_next(&fp, frame, sizeof(frame), &flen) == FP_OK) {
            dispatch_frame(&sp, &n1, &n2, &fi, frame, flen, &inflight_until, cfg.verbose);
            tx_total++;
        }

        /* ⑤ 每 100ms 推进数据漂移 + WS231 主动上报 */
        if ((now - last_tick) >= TICK_PERIOD_MS) {
            uint32_t elapsed = now - last_tick;
            last_tick = now;

            slave_stm32_tick(&n1, elapsed, cfg.drift);

            /* 主动上报帧和 0x03 响应帧格式一样，必须避开"响应在途"窗口 */
            int in_flight = (now < inflight_until) ? 1 : 0;
            uint8_t report[64];
            size_t  rlen = slave_ws231_tick(&n2, elapsed, cfg.report_ms, in_flight,
                                            cfg.drift, report, sizeof(report));
            if (rlen > 0U) {
                if (cfg.verbose) {
                    printf("  [主动上报] %zu 字节（主站没有问，WS231 自己发的）\n", rlen);
                }
                send_frame(&sp, &fi, report, rlen, 0, NULL, cfg.verbose);
                reports_total++;
                tx_total++;
            }
        }

        /* ⑥ 每 5 秒打印一次摘要 */
        if ((now - last_stat) >= STAT_PERIOD_MS) {
            last_stat = now;
            printf("---- 运行 %u 秒 ----\n", (unsigned)(now / 1000U));
            printf("  串口收 %u 字节，切出 %u 帧，发出 %u 帧（其中主动上报 %u 次）\n",
                   (unsigned)rx_total, (unsigned)fp.frames_ok,
                   (unsigned)tx_total, (unsigned)reports_total);
            printf("  分帧器：丢 %u 字节，重同步 %u 次\n",
                   (unsigned)fp.bytes_dropped, (unsigned)fp.resync_count);
            printf("  节点%u：收 %u 帧，答 %u 帧，地址不符 %u，CRC 错 %u\n",
                   (unsigned)n1.addr, (unsigned)n1.frames_in, (unsigned)n1.frames_answered,
                   (unsigned)n1.dropped_addr, (unsigned)n1.dropped_crc);
            printf("  节点%u：收 %u 帧，答 %u 帧，地址不符 %u，CRC 错 %u，上报 %u 次，改址 %u 次\n",
                   (unsigned)n2.addr, (unsigned)n2.frames_in, (unsigned)n2.frames_answered,
                   (unsigned)n2.dropped_addr, (unsigned)n2.dropped_crc,
                   (unsigned)n2.reports_sent, (unsigned)n2.addr_changed);
            fault_inject_print(&fi);
            slave_stm32_print_values(&n1);
            slave_ws231_print_values(&n2);
            printf("\n");
        }

        /* ⑦ Windows 下额外提供按键退出（没有 SIGINT 也能退） */
#ifdef _WIN32
        if (_kbhit()) {
            int c = _getch();
            if (c == 'q' || c == 'Q' || c == 27) {
                printf("\n收到按键退出。\n");
                g_stop = 1;
            }
        }
#endif

        sim_sleep_ms(LOOP_SLEEP_MS);
    }

    /* ---- 优雅退出 ---- */
    printf("\n正在退出……\n");

    /* 粘包开关开着时可能还有一帧攒着，冲出去再走 */
    fi_action_t act;
    fault_inject_flush(&fi, &act);
    if (act.nseg > 0U) {
        (void)serial_write_all(&sp, act.seg[0].data, act.seg[0].len);
        printf("  冲出了粘包滞留的最后一帧（%zu 字节）\n", act.seg[0].len);
    }

    printf("\n========================================\n");
    printf(" 退出摘要\n");
    printf("========================================\n");
    printf(" 串口收 %u 字节，切出 %u 帧，发出 %u 帧\n",
           (unsigned)rx_total, (unsigned)fp.frames_ok, (unsigned)tx_total);
    printf(" 分帧器：丢 %u 字节，重同步 %u 次\n",
           (unsigned)fp.bytes_dropped, (unsigned)fp.resync_count);
    fault_inject_print(&fi);
    printf(" 节点%u：收 %u 帧，答 %u 帧，地址不符 %u，CRC 错 %u\n",
           (unsigned)n1.addr, (unsigned)n1.frames_in, (unsigned)n1.frames_answered,
           (unsigned)n1.dropped_addr, (unsigned)n1.dropped_crc);
    printf(" 节点%u：收 %u 帧，答 %u 帧，地址不符 %u，CRC 错 %u，上报 %u 次，改址 %u 次\n",
           (unsigned)n2.addr, (unsigned)n2.frames_in, (unsigned)n2.frames_answered,
           (unsigned)n2.dropped_addr, (unsigned)n2.dropped_crc,
           (unsigned)n2.reports_sent, (unsigned)n2.addr_changed);
    printf("========================================\n");

    serial_close(&sp);
    return 0;
}
