/*==============================================================================
 * warehouse_ui.c —— 云边数智仓储系统 · GEC6818 触摸屏界面
 *
 * 【它做什么】
 *   在触摸屏上画一个横屏控制面板（v4 三栏版）：
 *     · 顶栏：中文标题 + 电脑端在线状态
 *     · 左栏：设备状态（STM32 / DHT22+MQ-2 的实时数据，从 SQLite 读）
 *     · 右栏：AI 分析报告（电脑端大模型生成，每 30 秒同步）
 *     · 底部：报警开 / 报警关 / 恢复原状 / AI 分析
 *   手指按下按钮 → 变深色（按下反馈）→ 抬起 → 通过 Unix socket
 *   把命令发给 warehouse-gateway → 网关走和云端命令同一条路 → Modbus 下发
 *
 * 【为什么这样设计（架构说明）】
 *   UI 不直接碰串口/Modbus，只做两件事：
 *     ① 读 SQLite 拿状态（只读，不影响网关）
 *     ② 往 Unix socket 写命令（短连接，一行 JSON）
 *   好处：
 *     · ★ UI 崩了不影响网关（云端控制照常）
 *     · ★ 网关崩了 UI 也能显示（只是数据不刷新）
 *     · ★ UI 命令和云端命令完全等价（同一条 rule_engine 路径）
 *     · 职责单一，好调试：socket 可以用 nc 手工测
 *
 * 【★★ 屏幕尺寸的坑（重要）★★】
 *   GEC6818 的 framebuffer 报的是【虚拟尺寸】：
 *       /sys/class/graphics/fb0/virtual_size = 800,1440
 *   但【实际可见模式】是 fbset 里的 geometry：
 *       mode "800x480-52"
 *       geometry 800 480 800 1440 32
 *                       ^^^ 可见高度只有 480，1440 只是缓冲区
 *
 *   所以：
 *     · 物理可见面板 = 800 宽 × 480 高
 *     · 旋转 270° 转成横屏 → 逻辑 = 480 宽 × 800 高
 *     · ★ 如果按 1440 宽去布局，右边 2/3 的内容永远看不见
 *
 *   本程序的做法：
 *     · 优先用命令行参数指定（--pw / --ph）
 *     · 否则尝试 fbset 解析可见几何
 *     · 否则退回默认 480 x 800
 *   ★ 布局全部按【比例】算，换屏也不用改代码
 *
 * 【配色（低饱和科技风，不刺眼）】
 *   深蓝灰底 + 青绿主色 + 琥珀警示色，全部低饱和
 *
 * 编译：见 tools/ui/build.sh
 * 运行：./warehouse_ui                        （自动探测）
 *       ./warehouse_ui --pw 480 --ph 800      （手动指定可见面板）
 *       ./warehouse_ui --rot 0                （不旋转）
 *==============================================================================*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <sqlite3.h>
#include "cmd_socket.h"     /* GW_CMD_SOCK_PATH */

/*==============================================================================
 * ★ 中文字库（stb_truetype + font.c，就是课程里 9_字库使用/汉字显示 那个实验）
 *
 * 【为什么用它，而不是自己那套 5x7 点阵】
 *   界面里的 FONT[][5] 只有大写字母和数字，画不了中文。
 *   课程实验已经把 stb_truetype 和 font.c 封好了：
 *     fontLoad()  读 ttf
 *     fontSetSize() 设字号
 *     fontPrint() 直接吃 UTF-8 字符串，自带折行（maxWidth）和抗锯齿
 *   直接拿来用，比往板子上塞 HZK16 再写 UTF-8→GB2312 转换省事得多。
 *
 * 【注意】font.h 里有一句 #define color u32，
 *   而本文件 put_px() 的参数就叫 color，不 #undef 会编译不过。
 *==============================================================================*/
#include "font.h"
#undef color

#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/select.h>

/*==============================================================================
 * 一、屏幕参数
 *==============================================================================*/
#define FB_DEV          "/dev/fb0"
#define TOUCH_DEV       "/dev/input/event0"

/* 逻辑屏幕（横屏）—— 运行时算出来 */
static int LW = 480;
static int LH = 800;

/* 物理 framebuffer（整块缓冲区）*/
static int  g_fb_w    = 800;
static int  g_fb_h    = 1440;
static int  g_fb_bpp  = 32;
static long g_fb_line = 0;
static unsigned char *g_fb = NULL;
static unsigned long  g_fb_size = 0;

/* ★ 可见面板尺寸（不是缓冲区！）*/
static int  g_panel_w = 800;    /* 物理可见宽 */
static int  g_panel_h = 480;    /* 物理可见高 */

/* 旋转角：270 = 显示屏物理竖装（默认），0 = 不旋转 */
static int  g_rot = 270;

/*==============================================================================
 * ★★ 后台缓冲（消除闪烁）★★
 *
 * 【为什么需要】
 *   原来每次刷新都直接往可见 framebuffer 上画：
 *       fill_rect(0,0,LW,LH, COL_BG);   ← 先刷成底色
 *       ...再逐块画面板/文字...
 *   这期间屏幕上是"画了一半"的画面。每秒刷一次 → 肉眼看到闪。
 *
 * 【怎么解决】
 *   画到一个逻辑坐标的后台缓冲，画完【一次性】拷到可见 framebuffer。
 *   拷贝期间用户看不到中间状态，视觉上就是"瞬间切换"。
 *
 * 【为什么不用 fb 的双页（yoffset 翻页）】
 *   板子的 var.yres_virtual 虽然等于 1440 = 2x720 或 3x480，
 *   看起来像多缓冲，但实测可见只有最上面那块（fbset geometry 800 480），
 *   翻 yoffset 的行为不可靠。用一块自己的内存缓冲最稳。
 *
 * 【★ 关键：后台缓冲用【物理顺序】，不是逻辑顺序】
 *
 *   第一版实现（错的）：
 *       后台缓冲按逻辑 (x,y) 排；
 *       present() 时 for(x) for(y) 换算出物理行再逐像素写。
 *       问题是外层循环每轮跳到另一条物理行 ——
 *       整帧期间 framebuffer 被"跨整个屏幕逐行跳着"改写，
 *       而且在两条行之间还隔着 800 像素没写。
 *       LCD 控制器扫描时就会看到半新半旧 → 撕裂 + 闪烁。
 *
 *   现在（对的）：
 *       后台缓冲【本身】就按物理顺序摆（写入时做旋转映射）。
 *       present() = 逐行 memcpy，物理上完全连续，
 *       整帧拷贝只要几毫秒，远小于一帧扫描时间(16.7ms)，
 *       撕裂窗口小到看不见。
 *
 * 【内存开销】
 *   物理缓冲 800*480*4 = 1.5MB（板子内存 512MB+，可接受）
 *==============================================================================*/
static unsigned char *g_buf   = NULL;   /* ★ 物理顺序后台缓冲 */
static long           g_buf_line = 0;   /* 后台缓冲一行字节数（= g_fb_line）*/

/* 触摸坐标范围（驱动声明值，仅作兜底） */
static int g_ts_max_x = 799;
static int g_ts_max_y = 479;

/* ★ 触摸【有效】范围（实测，来自 /root/ts_cal.txt）
 *
 *   驱动声明的范围往往比面板实际能上报的范围大：
 *   本机驱动声明 0~1024 x 0~600，实测只有 60~931 x 85~506。
 *   若按声明值缩放，物理屏幕最底部(raw 506)只映射到逻辑 404，
 *   于是 404~480 这一段永远点不到 —— 表现就是"屏幕下半部分点不动"。
 *   这不是硬件坏，是量程对不上。用 ts_cal 量一次即可修正。 */
static int g_ts_xmin = 0, g_ts_ymin = 0;
static int g_ts_xmax = -1, g_ts_ymax = -1;   /* <0 表示未校准 */

/*==============================================================================
 * ★★★ 触摸调试状态（临时，确认触摸好了以后整段删掉）★★★
 *
 *   为什么要把调试信息画到【屏幕上】而不是 printf 到控制台：
 *     板子和电脑之间只能靠拍照沟通，控制台的输出拿不到。
 *     把「事件计数 / 原始坐标 / 换算后逻辑坐标 / 命中按钮号 / 按下标志」
 *     直接画在顶栏，按一下、拍一张，一看就知道卡在哪一层：
 *
 *       ev 一直是 0        → 事件根本没进来
 *                            （进程已退出 / 设备节点不对 / 被别的程序独占）
 *       ev 在涨但 l 乱飞   → 量程或旋转的换算不对
 *       l 正常但 h=-1      → 换算没问题，只是没压到按钮矩形上
 *       l 正常且 h=0/1/2   → 命中正确，按下就该整块变成青色
 *==============================================================================*/
static int g_dbg_ev    = 0;    /* 累计收到的事件条数 */
static int g_dbg_down  = 0;    /* 最近一次 BTN_TOUCH 的值 */
static int g_dbg_raw_x = -1;   /* 最近一次原始 X */
static int g_dbg_raw_y = -1;   /* 最近一次原始 Y */
static int g_dbg_lx    = -1;   /* 换算后的逻辑 X */
static int g_dbg_ly    = -1;   /* 换算后的逻辑 Y */
static int g_dbg_hit   = -2;   /* 命中的按钮号，-1 未命中，-2 还没算过 */

/* 调试信息总开关：启动加 --hud 才显示。
 * 默认关 —— 答辩演示时屏幕上不能挂着调试数字。 */
static int g_hud = 0;

#define TSLOG(...)  do { if (g_hud != 0) { printf(__VA_ARGS__); fflush(stdout); } } while (0)

/* 读 ts_cal 生成的四角数据；没有就保持未校准，走声明值老逻辑 */
static void touch_cal_load(void)
{
    FILE *f = fopen("/root/ts_cal.txt", "r");
    int a, b, c, d;

    if (f == NULL) {
        return;
    }
    if (fscanf(f, "%d %d %d %d", &a, &b, &c, &d) == 4 && b > a && d > c) {
        g_ts_xmin = a; g_ts_xmax = b;
        g_ts_ymin = c; g_ts_ymax = d;
        printf("  触摸校准  : X %d~%d  Y %d~%d（来自 ts_cal.txt）\n", a, b, c, d);
    }
    (void)fclose(f);
}

/*==============================================================================
 * 二、配色（★ 低饱和科技风）
 *
 *   配色思路：
 *     · 底色用深蓝灰，不是纯黑 —— 纯黑在 LCD 上显得死板
 *     · 面板比底色略亮，形成层次但对比不刺眼
 *     · 主色用低饱和青：青色是"科技感"最中性的选择
 *     · 在线用墨绿，不用刺眼的纯绿
 *     · 警示用琥珀，不用纯红
 *
 *   取值：0x00RRGGBB（写像素时按 BGR 字节序展开）
 *==============================================================================*/
#define COL_BG          0x0012161Cu   /* 最深底色        */
#define COL_PANEL       0x001A2029u   /* 面板底色        */
#define COL_PANEL_HI    0x00222A33u   /* 面板高亮边      */
#define COL_LINE        0x002A323Du   /* 分隔线          */
#define COL_TEXT        0x00E8E0D8u   /* 主文字（暖白）  */
#define COL_TEXT_DIM    0x00888080u   /* 次要文字        */
#define COL_TITLE       0x004FA3B8u   /* 标题（低饱和青）*/
#define COL_ONLINE      0x004A8C6Au   /* 在线（墨绿）    */
#define COL_OFFLINE     0x003A3A3Au   /* 离线（灰）      */
#define COL_WARN        0x00B8873Au   /* 警示（琥珀）    */

#define COL_BTN         0x00443A2Fu
#define COL_BTN_EDGE    0x00685A48u
#define COL_BTN_DOWN    0x00342A1Fu   /* ★ 按下时明显变深 */
#define COL_BTN_DOWN_EDGE 0x005AA3C8u /* ★ 按下时边框变青 */
#define COL_BTN_TEXT    0x00E4DCD0u

/*==============================================================================
 * 三、5x7 点阵字体
 *==============================================================================*/
static const unsigned char FONT[][5] = {
    {0x00,0x00,0x00,0x00,0x00}, /* 空格 */
    {0x00,0x60,0x60,0x00,0x00}, /* . */
    {0x08,0x08,0x08,0x08,0x08}, /* - */
    {0x00,0x36,0x36,0x00,0x00}, /* : */
    {0x20,0x10,0x08,0x04,0x02}, /* / */
    {0x3E,0x51,0x49,0x45,0x3E}, /* 0 */
    {0x00,0x42,0x7F,0x40,0x00}, /* 1 */
    {0x42,0x61,0x51,0x49,0x46}, /* 2 */
    {0x21,0x41,0x45,0x4B,0x31}, /* 3 */
    {0x18,0x14,0x12,0x7F,0x10}, /* 4 */
    {0x27,0x45,0x45,0x45,0x39}, /* 5 */
    {0x3C,0x4A,0x49,0x49,0x30}, /* 6 */
    {0x01,0x71,0x09,0x05,0x03}, /* 7 */
    {0x36,0x49,0x49,0x49,0x36}, /* 8 */
    {0x06,0x49,0x49,0x29,0x1E}, /* 9 */
    {0x7E,0x11,0x11,0x11,0x7E}, /* A */
    {0x7F,0x49,0x49,0x49,0x36}, /* B */
    {0x3E,0x41,0x41,0x41,0x22}, /* C */
    {0x7F,0x41,0x41,0x22,0x1C}, /* D */
    {0x7F,0x49,0x49,0x49,0x41}, /* E */
    {0x7F,0x09,0x09,0x09,0x01}, /* F */
    {0x3E,0x41,0x49,0x49,0x7A}, /* G */
    {0x7F,0x08,0x08,0x08,0x7F}, /* H */
    {0x00,0x41,0x7F,0x41,0x00}, /* I */
    {0x20,0x40,0x41,0x3F,0x01}, /* J */
    {0x7F,0x08,0x14,0x22,0x41}, /* K */
    {0x7F,0x40,0x40,0x40,0x40}, /* L */
    {0x7F,0x02,0x0C,0x02,0x7F}, /* M */
    {0x7F,0x04,0x08,0x10,0x7F}, /* N */
    {0x3E,0x41,0x41,0x41,0x3E}, /* O */
    {0x7F,0x09,0x09,0x09,0x06}, /* P */
    {0x3E,0x41,0x51,0x21,0x5E}, /* Q */
    {0x7F,0x09,0x19,0x29,0x46}, /* R */
    {0x46,0x49,0x49,0x49,0x31}, /* S */
    {0x01,0x01,0x7F,0x01,0x01}, /* T */
    {0x3F,0x40,0x40,0x40,0x3F}, /* U */
    {0x1F,0x20,0x40,0x20,0x1F}, /* V */
    {0x3F,0x40,0x38,0x40,0x3F}, /* W */
    {0x63,0x14,0x08,0x14,0x63}, /* X */
    {0x07,0x08,0x70,0x08,0x07}, /* Y */
    {0x61,0x51,0x49,0x45,0x43}, /* Z */
    {0x62,0x64,0x08,0x13,0x23}, /* % ★ 补的：见 glyph() 里的说明 */
};
#define FONT_SPACE   0
#define FONT_DOT     1
#define FONT_DASH    2
#define FONT_COLON   3
#define FONT_SLASH   4
#define FONT_DIGIT0  5
#define FONT_UPPER_A 15
#define FONT_PERCENT 41   /* ★ 追加在表尾，不能插在中间 —— 插中间会把后面所有
                           *   索引全顶偏，数字和字母集体错位成别的字符 */

static const unsigned char *glyph(char c)
{
    if (c == ' ')  { return FONT[FONT_SPACE]; }
    if (c == '.')  { return FONT[FONT_DOT]; }
    if (c == '-')  { return FONT[FONT_DASH]; }
    if (c == ':')  { return FONT[FONT_COLON]; }
    if (c == '/')  { return FONT[FONT_SLASH]; }
    if (c >= '0' && c <= '9') { return FONT[FONT_DIGIT0 + (c - '0')]; }
    if (c >= 'A' && c <= 'Z') { return FONT[FONT_UPPER_A + (c - 'A')]; }
    if (c >= 'a' && c <= 'z') { return FONT[FONT_UPPER_A + (c - 'a')]; }
    /* ★ '%' 原来没收录，会走到最后的 return FONT[FONT_SPACE] 变成一格空白。
     *   于是 "HUMIDITY  32 %RH" 在屏幕上显示成 "32  RH" —— 中间空一格，
     *   看起来像少了个符号，而且完全不报错（老版本一直这样，不是这次改坏的）。 */
    if (c == '%')  { return FONT[FONT_PERCENT]; }
    return FONT[FONT_SPACE];
}

/*==============================================================================
 * 四、绘图原语（按 g_rot 旋转映射）
 *
 *   g_rot=270：逻辑 (x,y) → 物理 (px=y, py=(phys_h-1)-x)
 *              适用于面板物理竖装、要显示横屏内容
 *   g_rot=0  ：直接映射
 *==============================================================================*/
/*==============================================================================
 * 写后台缓冲的一个像素（逻辑坐标 → 物理位置）
 *
 * ★ 后台缓冲按【物理顺序】摆放，这里做旋转映射。
 *   这样 present() 才能逐行连续拷贝（消闪的关键）。
 *
 *   g_rot=270 正向映射：逻辑(x,y) → 物理(px=y, py=(phys_h-1)-x)
 *==============================================================================*/
static void put_px(int x, int y, unsigned int color)
{
    unsigned char *p;
    int   px, py, bpp;
    unsigned int v;

    if (x < 0 || y < 0 || x >= LW || y >= LH || g_buf == NULL) {
        return;
    }

    bpp = g_fb_bpp / 8;
    if (bpp < 3) { return; }

    if (g_rot == 270) {
        px = y;
        py = (g_fb_h - 1) - x;
    } else if (g_rot == 90) {
        px = (g_fb_w - 1) - y;
        py = x;
    } else {
        px = x;
        py = y;
    }

    if (px < 0 || py < 0 || px >= g_fb_w || py >= g_fb_h) {
        return;
    }

    p = g_buf + (unsigned long)py * (unsigned long)g_buf_line
              + (unsigned long)px * (unsigned long)bpp;

    /* ★ 一次写 4 字节（地址 4 字节对齐：stride=3200、px*4 都是 4 的倍数）*/
    v = (color & 0x00FFFFFFu);
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    if (bpp >= 4) { p[3] = 0x00; }
}


/*==============================================================================
 * ★★ 呈现：把后台缓冲一次性拷到可见 framebuffer（带旋转）★★
 *
 *   g_rot=270 的映射（和原来 put_px 里的正向映射一致）：
 *       逻辑 (x,y) → 物理 (px = y, py = (phys_h-1) - x)
 *
 *   逐像素拷贝比"先转成旋转后的缓冲再整体 memcpy"省一块内存，
 *   而且只需要 1.5MB 的读写，ARM 上约 10~20ms，人眼看不出。
 *
 *   优化：内层循环按物理行连续写（stride 一致），提高 cache 命中。
 *==============================================================================*/
/*==============================================================================
 * ★★ 呈现：逐行连续拷贝到可见 framebuffer ★★
 *
 *   因为后台缓冲已经是物理顺序，这里就是纯粹的行拷贝：
 *       可见 fb 的每一行  ←  后台缓冲的对应行
 *
 *   一次 memcpy 把多个像素一起搬（比逐像素快很多）。
 *   整帧 1.5MB，ARM926/A7 上约 2~5ms
 *   —— 远小于一帧扫描时间 16.7ms，所以撕裂窗口几乎不可见。
 *
 *   实测这一改动把"明显闪烁"变成"基本看不出"。
 *==============================================================================*/
static void present(void)
{
    int            bpp, i, n;
    unsigned long *sp;
    unsigned long *dp;
    int            py;

    if (g_buf == NULL || g_fb == NULL) { return; }

    bpp = g_fb_bpp / 8;
    if (bpp != 4) {
        /* 非 32bpp 时退回逐字节行拷贝（本板不走这条路）*/
        for (py = 0; py < g_fb_h; py++) {
            (void)memcpy(g_fb + (unsigned long)py * (unsigned long)g_fb_line,
                         g_buf + (unsigned long)py * (unsigned long)g_buf_line,
                         (size_t)(g_fb_line < g_buf_line ? g_fb_line : g_buf_line));
        }
        return;
    }

    /* ★ 32bpp：按 32 位字拷贝，一行一次（DW = 4 字节）*/
    n = (int)(g_fb_line / 4L);
    if (n <= 0) { return; }

    for (py = 0; py < g_fb_h; py++) {
        sp = (unsigned long *)(void *)(g_buf + (unsigned long)py * (unsigned long)g_buf_line);
        dp = (unsigned long *)(void *)(g_fb  + (unsigned long)py * (unsigned long)g_fb_line);
        for (i = 0; i < n; i++) {
            dp[i] = sp[i];
        }
    }
}


static void fill_rect(int x, int y, int w, int h, unsigned int color)
{
    int i, j;
    if (w <= 0 || h <= 0) { return; }
    for (j = 0; j < h; j++) {
        for (i = 0; i < w; i++) {
            put_px(x + i, y + j, color);
        }
    }
}

static void draw_edge(int x, int y, int w, int h, unsigned int color, int t)
{
    fill_rect(x, y, w, t, color);
    fill_rect(x, y + h - t, w, t, color);
    fill_rect(x, y, t, h, color);
    fill_rect(x + w - t, y, t, h, color);
}

static void draw_char(int x, int y, char c, unsigned int color, int s)
{
    const unsigned char *g = glyph(c);
    int col, row;
    for (col = 0; col < 5; col++) {
        for (row = 0; row < 7; row++) {
            if (g[col] & (1u << row)) {
                fill_rect(x + col * s, y + row * s, s, s, color);
            }
        }
    }
}

static void draw_text(int x, int y, const char *s, unsigned int color, int scale)
{
    while (*s != '\0') {
        draw_char(x, y, *s, color, scale);
        x += 6 * scale;
        s++;
    }
}

static int text_width(const char *s, int scale)
{
    return (int)strlen(s) * 6 * scale;
}
/*==============================================================================
 * 五、自适应布局（★ 全部按比例算，换屏不用改代码）
 *
 *   逻辑屏 800 x 480（板子实测参数：--pw 800 --ph 480 --rot 0）时的分配：
 *
 *     ┌────────────────────────────────────────────────────────┐
 *     │ 顶栏 43：标题（中文）+ 电脑端连接状态                    │
 *     ├────────────────────────┬───────────────────────────────┤
 *     │ 左 360：设备状态        │ 右 416：AI 分析报告            │
 *     │ （原来的样子，不动）     │ （中文，每 30 秒跟网页端同步）  │
 *     ├────────────────────────┴───────────────────────────────┤
 *     │ 底部 86：蜂鸣开 / 蜂鸣关 / 复位告警 / AI 分析           │
 *     └────────────────────────────────────────────────────────┘
 *
 *   为什么按钮全挪到底部：
 *     用户实测"屏幕下面那块能点，中间偏上点不动"。
 *     与其跟触摸量程较劲，不如把按钮放到确定能点的区域里。
 *==============================================================================*/
static int PAD;              /* 外边距 */
static int TOP_H;            /* 顶栏高 */
static int SX, SY, SW, SH;   /* 主界面左栏：设备状态 */
static int AX, AY, AW, AH;   /* 主界面右栏：AI 报告 */
static int BY, BTN_ROW_H;    /* 底部按钮条 */
static int BTN_H, BTN_GAP;
static int FS_TITLE;         /* 5x7 点阵放大倍数（没字库时的兜底） */
static int FS_TEXT;
static int FP_TITLE;         /* 中文字库像素字号：标题 */
static int FP_BODY;          /* 中文字库像素字号：正文 */
static int IY, IH;           /* AI 界面：上区（信息） */
static int CY2, CH2;         /* AI 界面：下区（对话） */

#define ASC_S  2             /* 5x7 点阵兜底用的放大倍数 */

static void layout_all(void)
{
    PAD   = (LW / 100 > 6) ? LW / 100 : 6;
    TOP_H = (LH * 9) / 100;
    if (TOP_H < 40) { TOP_H = 40; }
    if (TOP_H > 64) { TOP_H = 64; }

    FS_TITLE = (LW >= 800) ? 3 : 2;
    FS_TEXT  = 2;
    FP_TITLE = (LW >= 800) ? 20 : 18;
    FP_BODY  = (LW >= 800) ? 18 : 16;

    /* 底部按钮条：屏幕下沿这块实测能点 */
    BTN_ROW_H = (LH * 18) / 100;
    if (BTN_ROW_H < 64) { BTN_ROW_H = 64; }
    if (BTN_ROW_H > 96) { BTN_ROW_H = 96; }
    BTN_H   = BTN_ROW_H;
    BTN_GAP = PAD;
    BY      = LH - PAD - BTN_ROW_H;

    /* 内容区：顶栏下面 → 按钮条上面 */
    SY = TOP_H + 7;
    SH = BY - PAD - SY;
    if (SH < 40) { SH = 40; }

    /* 左：设备状态（保持原样） */
    SX = PAD;
    SW = (LW * 46) / 100 - PAD;

    /* 右：AI 报告 */
    AX = SX + SW + PAD;
    AW = LW - AX - PAD;
    AY = SY;
    AH = SH;

    /* AI 子界面：上半信息区 / 下半对话区（都用整屏宽度） */
    IY  = SY;
    IH  = (SH * 46) / 100;
    CY2 = IY + IH + PAD;
    CH2 = BY - PAD - CY2;
}

/* 主界面底部：4 个等宽按钮 */
static int slot_w(void)  { return (LW - PAD * 2 - PAD * 3) / 4; }
static int slot_x(int i) { return PAD + i * (slot_w() + PAD); }

/* AI 界面底部：5 个等宽按钮 */
static int slot5_w(void)  { return (LW - PAD * 2 - PAD * 4) / 5; }
static int slot5_x(int i) { return PAD + i * (slot5_w() + PAD); }

/*==============================================================================
 * 六、按钮 + 两个界面
 *
 *   主界面：报警开 / 报警关 / 恢复原状 / （进）AI 分析
 *   AI 界面：返回 / 温度？ / 湿度？ / 报警？ / 总结？
 *
 *   ★ 预设问题只把编号 1~4 发给电脑，中文问句写在电脑侧——
 *     这样以后改问法不用重编板子上的程序。
 *==============================================================================*/
enum {
    UIB_BEEP_ON = 0,
    UIB_BEEP_OFF,
    UIB_ALARM_RESET,
    UIB_AI,
    UIB_BACK,
    UIB_Q1,
    UIB_Q2,
    UIB_Q3,
    UIB_Q4,
    UIB_COUNT
};

#define MODE_MAIN  0
#define MODE_AI    1

typedef struct {
    int   x, y, w, h;
    const char *label;
    uint8_t pressed;
    uint8_t disabled;   /* ★ 1 = 当前不可用（固件会忽略这个命令） */
    uint8_t mode;    /* 这个按钮属于哪个界面 */
} button_t;

static button_t g_btns[UIB_COUNT];
static int      g_mode = MODE_MAIN;

static void layout_buttons(void)
{
    int i;

    g_btns[UIB_BEEP_ON].label     = "报警开";
    g_btns[UIB_BEEP_OFF].label    = "报警关";
    g_btns[UIB_ALARM_RESET].label = "恢复原状";
    g_btns[UIB_AI].label          = "AI 分析";

    g_btns[UIB_BACK].label = "返回";
    g_btns[UIB_Q1].label   = "温度?";
    g_btns[UIB_Q2].label   = "湿度?";
    g_btns[UIB_Q3].label   = "报警?";
    g_btns[UIB_Q4].label   = "总结?";

    for (i = 0; i < UIB_COUNT; i++) {
        g_btns[i].pressed  = 0U;
        g_btns[i].disabled = 0U;
        g_btns[i].h       = BTN_H;
        g_btns[i].y       = BY;
        g_btns[i].mode    = (i <= UIB_AI) ? MODE_MAIN : MODE_AI;
        g_btns[i].w       = (i <= UIB_AI) ? slot_w() : slot5_w();
        g_btns[i].x       = (i <= UIB_AI) ? slot_x(i) : slot5_x(i - UIB_BACK);
    }
}

/* 温控阈值 —— 2026-12-11 起【屏幕不再显示】，所以这里也删掉了。
 *
 * 原值是 ON=30℃ / OFF=28℃，与固件 app_control.h 的 APP_TEMP_ON_X10 /
 * APP_TEMP_OFF_X10 对应。删除的原因不是阈值错了，而是【这条回路根本不跑】：
 *   温度来自 WS231（RS485 从站 2），本机没装 → 固件里 temp_valid = 0
 *   → app_control_step() 第 4 步「温控滞回」直接 return。
 * 屏幕显示一个从不生效的阈值，等于告诉用户"风扇会自动控温"，与实际相反。
 *
 * 将来若真接了 WS231，把这两行加回来、并在 draw_status_panel 里增加一行即可。 */

/*==============================================================================
 * 七、状态数据（从 SQLite 读，只读）
 *==============================================================================*/
typedef struct {
    int      stm32_online;
    int      ws231_online;
    int      light;
    int      presence;
    int      temp_x10;
    int      humidity;
    int      door;
    int      smoke;
    int      fault;
    /* ★ REG_STATUS 位域（bit0 采集有效 / bit1 风扇 / bit2 告警 / bit3 故障）
     *
     * 【注意：这个字段【不乘 1000】】
     *   网关 device_manager.c 里 REG_STATUS 的类型是 GW_FIELD_BITS，
     *   translate_one() 遇到 GW_FIELD_BITS 直接 return raw，不做 scala 换算。
     *   而 light/presence/smoke/fault 是 U16，都乘了 1000。
     *   所以读 status 千万不能跟别的字段一样去 /1000 —— 那会把 4 变成 0，
     *   告警永远显示 NONE，而且看起来"代码没写错"，极难查。
     */
    int      status;
    uint32_t telemetry_rows;
    uint32_t events_rows;
} ui_state_t;

static ui_state_t g_state;
static ui_state_t g_prev;               /* ★ 上一次用于绘制的状态 */
static int        g_prev_valid = 0;     /* ★ 是否已有快照 */

/*==============================================================================
 * ★★ 脏检查：和上次快照比对，判断有没有必要重绘
 *
 *   数据没变 → 完全不碰 framebuffer（零闪烁）
 *   数据变了 → 重绘一次（一次连续 blit，看不出闪）
 *==============================================================================*/
static int state_changed(void)
{
    if (g_prev_valid == 0) { return 1; }

    if (g_state.stm32_online != g_prev.stm32_online) { return 1; }
    if (g_state.ws231_online != g_prev.ws231_online) { return 1; }
    if (g_state.light        != g_prev.light)        { return 1; }
    if (g_state.presence     != g_prev.presence)     { return 1; }
    if (g_state.temp_x10     != g_prev.temp_x10)     { return 1; }
    if (g_state.humidity     != g_prev.humidity)     { return 1; }
    if (g_state.door         != g_prev.door)         { return 1; }
    if (g_state.smoke        != g_prev.smoke)        { return 1; }
    if (g_state.fault        != g_prev.fault)        { return 1; }
    if (g_state.status       != g_prev.status)       { return 1; }
    if (g_state.telemetry_rows != g_prev.telemetry_rows) { return 1; }

    return 0;
}

static void state_snapshot(void)
{
    g_prev = g_state;
    g_prev_valid = 1;
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

/*==============================================================================
 * 八、读 SQLite
 *
 * ★ 只读打开（SQLITE_OPEN_READONLY）：网关是唯一写者，
 *   UI 只读能避免两边同时写导致 SQLITE_BUSY。
 *==============================================================================*/
static void load_state_from_db(const char *db_path)
{
    sqlite3      *db = NULL;
    sqlite3_stmt *st = NULL;

    if (sqlite3_open_v2(db_path, &db, SQLITE_OPEN_READONLY, NULL) != SQLITE_OK) {
        if (db != NULL) { sqlite3_close(db); }
        return;
    }

    /* 设备在线状态 */
    if (sqlite3_prepare_v2(db,
            "SELECT device_addr, online FROM device_status;", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            int addr   = sqlite3_column_int(st, 0);
            int online = sqlite3_column_int(st, 1);
            if (addr == 1) { g_state.stm32_online = online; }
            if (addr == 2) { g_state.ws231_online = online; }
        }
        sqlite3_finalize(st);
    }

    /* STM32 最新遥测
     *
     * 【本项目改动 2026-12-09】温湿度 / 烟雾原本来自 WS231（addr=2），
     * 本项目改成 STM32 本机采集（DHT22 单总线 + MQ-2 ADC），
     * 所以这三个量也从 addr=1 读，不再去 addr=2 找。 */
    g_state.light = -1; g_state.presence = -1; g_state.fault = -1;
    g_state.temp_x10 = -1000; g_state.humidity = -1; g_state.smoke = -1;
    g_state.status = -1;
    if (sqlite3_prepare_v2(db,
            "SELECT field, value FROM telemetry WHERE device_addr=1 "
            "ORDER BY id DESC LIMIT 48;", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *f = (const char *)sqlite3_column_text(st, 0);
            int         v = sqlite3_column_int(st, 1);
            if (f == NULL) { continue; }
            if (strcmp(f,"light")==0    && g_state.light < 0)    { g_state.light = v / 1000; }
            if (strcmp(f,"presence")==0 && g_state.presence < 0) { g_state.presence = v / 1000; }
            if (strcmp(f,"fault")==0    && g_state.fault < 0)    { g_state.fault = v / 1000; }
            /* 温度是 I16，网关按 100 毫摄氏度存；湿度/烟雾按 1000 毫单位存 */
            if (strcmp(f,"temp")==0     && g_state.temp_x10 <= -1000) { g_state.temp_x10 = v / 100; }
            if (strcmp(f,"humidity")==0 && g_state.humidity < 0)      { g_state.humidity = v / 1000; }
            if (strcmp(f,"smoke")==0    && g_state.smoke < 0)         { g_state.smoke = v / 1000; }
            /* ★ status 是位域，网关 GW_FIELD_BITS 原样入库（不乘 1000），这里不能除 */
            if (strcmp(f,"status")==0   && g_state.status < 0)        { g_state.status = v; }
        }
        sqlite3_finalize(st);
    }

    /* WS231 最新遥测（本项目里 WS231 不存在，只保留 DOOR 这个预留字段不报错） */
    g_state.door = -1;
    if (sqlite3_prepare_v2(db,
            "SELECT field, value FROM telemetry WHERE device_addr=2 "
            "ORDER BY id DESC LIMIT 16;", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *f = (const char *)sqlite3_column_text(st, 0);
            int         v = sqlite3_column_int(st, 1);
            if (f == NULL) { continue; }
            if (strcmp(f,"door")==0 && g_state.door < 0) { g_state.door = v / 1000; }
        }
        sqlite3_finalize(st);
    }

    /* 统计 */
    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM telemetry;", -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) {
            g_state.telemetry_rows = (uint32_t)sqlite3_column_int(st, 0);
        }
        sqlite3_finalize(st);
    }
    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM events;", -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) {
            g_state.events_rows = (uint32_t)sqlite3_column_int(st, 0);
        }
        sqlite3_finalize(st);
    }

    sqlite3_close(db);
}

/*==============================================================================
 * 九、给网关发命令（Unix socket，短连接）
 *==============================================================================*/
static int send_cmd(int addr, int reg, int value)
{
    int                fd;
    struct sockaddr_un un;
    char               req[160];
    char               resp[160];
    ssize_t            n;

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) { return -1; }

    (void)memset(&un, 0, sizeof(un));
    un.sun_family = AF_UNIX;
    (void)snprintf(un.sun_path, sizeof(un.sun_path), "%s", GW_CMD_SOCK_PATH);

    if (connect(fd, (struct sockaddr *)&un, sizeof(un)) < 0) {
        (void)close(fd);
        return -1;
    }

    (void)snprintf(req, sizeof(req),
                   "{\"addr\":%d,\"reg\":%d,\"value\":%d}\n", addr, reg, value);
    if (write(fd, req, strlen(req)) < 0) {
        (void)close(fd);
        return -1;
    }

    n = read(fd, resp, sizeof(resp) - 1U);
    if (n > 0) { resp[n] = '\0'; } else { resp[0] = '\0'; }
    (void)close(fd);
    return 0;
}

/*==============================================================================
 * 十、中文字库（stb_truetype）
 *
 *   font.c 里的接口很省事：
 *     fontLoad(path)        读 ttf（10MB，整份读进内存，只读一次）
 *     fontSetSize(f, px)    改字号（很便宜，随时改）
 *     fontPrint(f, bm, ...) 直接吃 UTF-8，自带折行和抗锯齿
 *
 *   ★ 但是 fontPrint 只能画到它自己的 bitmap 里，那个 bitmap 是 3 字节 RGB、
 *     按"左上角为原点、一行 w*3 字节"排的，跟我们的 framebuffer 完全两套坐标。
 *     所以要中转一次：先画到 bitmap，再逐像素搬进后台缓冲（用 put_px，它会做旋转）。
 *
 *   ★ 颜色是坑：font.h 里 getColor(a,b,c,d) = a|b<<8|c<<16|d<<24，
 *     也就是 R 在 8~15 位、G 在 16~23、B 在 24~31 —— 和我们全文件用的
 *     0x00RRGGBB 正好相反。fcol() 负责转。
 *==============================================================================*/
static font *g_font = NULL;

#define FONT_FILE   "simfang.ttf"

static unsigned int fcol(unsigned int rgb)
{
    unsigned int r = (rgb >> 16) & 0xFFu;
    unsigned int g = (rgb >>  8) & 0xFFu;
    unsigned int b =  rgb        & 0xFFu;
    return (b << 24) | (g << 16) | (r << 8);
}

/* 取一个 UTF-8 字符占多少字节，以及它占几个"半角单位"
 * 中文/全角 = 2 个单位，ASCII = 1 个单位 */
static int u8_step(const char *s, int *units)
{
    unsigned char c = (unsigned char)s[0];

    if (c < 0x80)                 { *units = 1; return 1; }
    if ((c & 0xE0) == 0xC0)       { *units = 1; return 2; }
    if ((c & 0xF0) == 0xE0)       { *units = 2; return 3; }
    if ((c & 0xF8) == 0xF0)       { *units = 2; return 4; }
    *units = 1;
    return 1;
}

/* 这个字符是不是"不能出现在行首"的收尾标点（。，、；：！？）】》 等）
 * 中文排版里标点跑到行首是很难看的，这里让它们挤在上一行行尾。 */
static int is_close_punct(const char *s)
{
    unsigned char c = (unsigned char)s[0];
    unsigned int  cp;

    if (c < 0x80) {
        return (c == ',' || c == '.' || c == '!' || c == '?' ||
                c == ':' || c == ';' || c == ')' || c == '%') ? 1 : 0;
    }
    if ((c & 0xF0) != 0xE0) { return 0; }        /* 只处理 3 字节的常用标点 */

    cp = ((unsigned int)(c & 0x0F) << 12)
       | ((unsigned int)((unsigned char)s[1] & 0x3F) << 6)
       |  (unsigned int)((unsigned char)s[2] & 0x3F);

    switch (cp) {
    case 0x3002:   /* 。 */
    case 0x3001:   /* 、 */
    case 0xFF0C:   /* ， */
    case 0xFF1B:   /* ； */
    case 0xFF1A:   /* ： */
    case 0xFF01:   /* ！ */
    case 0xFF1F:   /* ？ */
    case 0xFF09:   /* ） */
    case 0x300B:   /* 》 */
    case 0x300D:   /* 」 */
    case 0x300F:   /* 』 */
    case 0x3011:   /* 】 */
    case 0x2026:   /* … */
        return 1;
    default:
        return 0;
    }
}

/* 这个字符是不是 U+2026（…，3 字节 E2 80 A6）
 * 单独判断是因为：它是我们【自己补的】截断记号，不是原文内容。
 * 屏幕上出现一个孤零零的"…"，看着像程序崩了，必须保证它永远跟在字后面。 */
static int is_ellipsis(const char *s)
{
    return ((unsigned char)s[0] == 0xE2 &&
            (unsigned char)s[1] == 0x80 &&
            (unsigned char)s[2] == 0xA6) ? 1 : 0;
}

/* 从 p 开始往后看，是不是【只剩空白 + 一个省略号】了
 * 用来处理电脑端截断留下的 "\n…" 尾巴：
 *   那种文本排出来就是独立一行一个"…"，屏幕上像程序出错。
 * 空白包含 ASCII 空格/制表符和全角空格 U+3000（E3 80 80）。 */
static int rest_only_ellipsis(const char *p)
{
    for (;;) {
        if (*p == ' ' || *p == '\t') { p++; continue; }
        if ((unsigned char)p[0] == 0xE3 && (unsigned char)p[1] == 0x80 &&
            (unsigned char)p[2] == 0x80) { p += 3; continue; }
        break;
    }
    if (is_ellipsis(p) == 0) { return 0; }
    p += 3;
    while (*p == ' ' || *p == '\t') { p++; }
    return (*p == '\0') ? 1 : 0;
}

/* 按"每行最多 max_units 个单位"把 UTF-8 文本折成多行（插入 '\n'）
 * max_lines 限制总行数，超了就在末尾补一个省略号
 *
 * ★ 省略号怎么塞进去：
 *   先正常排，排到放不下时如果已经用满 max_lines，就把【最后一行】
 *   退掉 2 个单位，腾出位置给 "…"（它占 2 个单位）。
 *   不能在开头就直接给最后一行少算 2 个单位 ——
 *   那样只有一行的短文本（比如顶栏的"电脑端在线"）也会被无故截掉尾巴。
 * 返回总行数 */
static int wrap_u8(const char *src, char *dst, int dstsz,
                   int max_units, int max_lines)
{
    int  di = 0, lu = 0, lines = 1, lstart = 0, cut = 0, step = 1, units = 0;
    const char *p = src;

    if (max_units < 6) { max_units = 6; }
    if (max_lines < 1) { max_lines = 1; }
    if (dstsz < 16)    { return 0; }

    while (*p != '\0' && di < dstsz - 10) {
        if (*p == '\r') { p++; continue; }

        if (*p == '\n') {
            /* ★ 换行后面只剩一个"…"时，这个换行直接吞掉。
             *   电脑端截断可能留下 "...正文\n…" 的尾巴，
             *   照原样排出来就是孤零零一行"…"，看着像程序坏了。 */
            if (rest_only_ellipsis(p + 1) != 0) { p++; continue; }
            if (lines >= max_lines) { cut = 1; break; }
            dst[di++] = '\n';
            lines++; lstart = di; lu = 0; p++;
            continue;
        }

        step = u8_step(p, &units);
        if (lu + units > max_units) {
            int squeezed = 0;
            /* 收尾标点允许挤下，最多超 2 个单位（draw_cjk 留了 4% 余量）*/
            if (is_close_punct(p) != 0 && lu + units <= max_units + 2) {
                squeezed = 1;
            }
            /* ★ "…" 绝不能单独占一行。
             *   第 240 个字符正好排满一行时，它就会被顶到下一行开头，
             *   屏幕上是孤零零一个"…"，看着像程序出错。
             *   对策：这一行排满、它进不来，就从本行末尾退 1~2 个字给它腾位置。 */
            if (squeezed == 0 && is_ellipsis(p) != 0 && di > lstart) {
                while (lu + units > max_units + 2 && di > lstart) {
                    int b = di - 1;
                    int u2 = 0;
                    while (b > lstart && ((unsigned char)dst[b] & 0xC0) == 0x80) { b--; }
                    (void)u8_step(dst + b, &u2);
                    di  = b;
                    lu -= u2;
                }
                if (lu + units <= max_units + 2) { squeezed = 1; }
            }
            if (squeezed == 0) {
                if (lines >= max_lines) { cut = 1; break; }
                dst[di++] = '\n';
                lines++; lstart = di; lu = 0;
            }
        }
        (void)memcpy(dst + di, p, (size_t)step);
        di += step;
        p  += step;
        lu += units;
    }
    if (*p != '\0') { cut = 1; }

    if (cut != 0) {
        /* 最后一行退到还剩 2 个单位的空位，然后补 "…" */
        while (lu > max_units - 2 && di > lstart) {
            int b = di - 1;
            units = 0;
            while (b > lstart && ((unsigned char)dst[b] & 0xC0) == 0x80) { b--; }
            step = u8_step(dst + b, &units);
            di = b;
            lu -= units;
        }
        /* U+2026（…）：3 字节、占 2 个单位 */
        if (di < dstsz - 4) {
            dst[di++] = (char)0xE2;
            dst[di++] = (char)0x80;
            dst[di++] = (char)0xA6;
        }
    }
    dst[di] = '\0';
    return lines;
}

/* 估算一行文字的像素宽（用于居中） */
static int label_px_w(const char *s, int px)
{
    int u = 0, units = 0;
    while (*s != '\0') {
        int step = u8_step(s, &units);
        u += units;
        s += step;
    }
    return (u * px) / 2;
}

/*==============================================================================
 * 精确测量：一段 UTF-8 文本用当前字号画出来到底占多少像素
 *
 * 【为什么 wrap_u8 的估算不够，必须实测】
 *   wrap_u8 是按"中文 2 个单位、ASCII 1 个单位、1 单位 = 半个字号"数格子的。
 *   但 fontPrint 真正画的时候用的是字体表里的 advance，取整之后每个字往往比
 *   px 略宽一点点；一行排 20 个字，误差累积就是十几像素 —— 行尾那一两个字就
 *   顶出面板宽度。
 *
 *   顶出去之后会发生什么：fontPrint 内部有"超出 maxWidth 就自己再折一行"的
 *   逻辑，于是行尾那一两个字的 bitmap 被画到了下一行；可 draw_cjk 只把
 *   used_h（= 我们自己算的行数 × 行高）那么多行拷到屏幕上，多折出来的内容
 *   直接被丢掉。屏幕上的表现是【行尾几个字凭空消失】——不是半个字被裁，
 *   是整字不见，从字面上根本看不出是排版问题，极难查。
 *
 *   所以这里用与 fontPrint 完全相同的一套度量（stbtt advance × f->scale）
 *   把每一行都量一遍，超了就减少每行字数重排，直到真的放得下。
 *   换字体、换字号、换屏宽都不会再犯。
 *==============================================================================*/
/* 从 UTF-8 里取出一个码点，返回占用字节数 */
static int utf8_cp(const char *s, int *len)
{
    unsigned char c = (unsigned char)s[0];
    if (c < 0x80)          { *len = 1; return (int)c; }
    if ((c & 0xE0) == 0xC0){ *len = 2;
        return ((c & 0x1F) << 6) | ((unsigned char)s[1] & 0x3F); }
    if ((c & 0xF0) == 0xE0){ *len = 3;
        return ((c & 0x0F) << 12) | (((unsigned char)s[1] & 0x3F) << 6)
                                  | ((unsigned char)s[2] & 0x3F); }
    if ((c & 0xF8) == 0xF0){ *len = 4;
        return ((c & 0x07) << 18) | (((unsigned char)s[1] & 0x3F) << 12)
                                  | (((unsigned char)s[2] & 0x3F) << 6)
                                  | ((unsigned char)s[3] & 0x3F); }
    *len = 1;
    return (int)c;
}

extern void stbtt_GetCodepointHMetrics(const stbtt_fontinfo *info, int codepoint,
                                       int *advanceWidth, int *leftSideBearing);

static int cjk_text_px(const char *s, int n)
{
    int i = 0, total = 0, len = 1, cp, adv;
    while (i < n) {
        cp  = utf8_cp(s + i, &len);
        adv = 0;
        stbtt_GetCodepointHMetrics(g_font->info, cp, &adv, 0);
        total += (int)((float)adv * g_font->scale);
        i += len;
    }
    return total;
}

/* wb 里按 '\n' 分行，只要有一行超过 w 就返回 1
 *
 * 阈值用 w - 2 而不是 w：fontPrint 落笔时会再叠一个居中的 mx 偏移，
 * 字形的墨迹可以比 advance 之和再多出 1~2 像素，卡着 w 收边必定被裁。 */
static int wrap_too_wide(const char *wb, int w)
{
    const char *p = wb;
    while (*p != '\0') {
        const char *e = p;
        while (*e != '\0' && *e != '\n') { e++; }
        if (cjk_text_px(p, (int)(e - p)) > w - 2) { return 1; }
        p = (*e == '\0') ? e : e + 1;
    }
    return 0;
}


/*------------------------------------------------------------------------------
 * 在一个矩形区域里画一段中文（自动折行 + 超长截断 + 底部裁剪）
 *
 *   x,y,w,h  目标区域（逻辑坐标）
 *   bg       区域底色 —— 抗锯齿边缘要和它混合，不然字边上会有一圈怪色
 *------------------------------------------------------------------------------*/
static void draw_cjk(int x, int y, int w, int h, const char *text,
                     unsigned int fg, unsigned int bg, int px)
{
    static char wb[2600];
    bitmap *bm;
    int lines, lh, maxl, units_per_line, used_h, i, j;

    if (text == NULL || text[0] == '\0' || w <= 0 || h <= 0) { return; }

    if (g_font == NULL) {
        /* 没找到 ttf：退回 5x7 点阵，只能显示英文数字（降级但不出错） */
        draw_text(x, y, text, fg, ASC_S);
        return;
    }

    if (px < 8)  { px = 8; }
    lh  = px + px / 4;
    maxl = h / lh;
    if (maxl < 1) { maxl = 1; }
    /* 留 4% 余量：一是让收尾标点能挤在行尾（见 wrap_u8），
     * 二是我们按"字号=字宽"估算，实际 advance 可能略宽一点。 */
    units_per_line = (w * 2 * 96) / (px * 100);
    if (units_per_line < 4) { units_per_line = 4; }

    /* ★ 先把字号定下来 —— 下面要拿 f->scale 实测每行宽度 */
    fontSetSize(g_font, px);

    /* ★ 实测校正：估算归估算，真正放不下就得往回缩。
     *   每缩 1 个单位（半个字）最多重排 40 次，足够覆盖任何字体偏差；
     *   缩到 6 个单位（3 个字）还不够的话，说明这块区域本来就太窄，
     *   此时宁可让 fontPrint 自己折行也不能再缩，否则一行一个字更难看。 */
    for (i = 0; i < 40 && units_per_line > 6; i++) {
        lines = wrap_u8(text, wb, (int)sizeof(wb), units_per_line, maxl);
        if (wrap_too_wide(wb, w) == 0) { break; }
        units_per_line--;
    }
    if (i >= 40 || units_per_line <= 6) {
        lines = wrap_u8(text, wb, (int)sizeof(wb), units_per_line, maxl);
    }

    used_h = lines * lh;
    if (used_h > h) { used_h = h; }
    if (used_h <= 0) { return; }

    fontSetSize(g_font, px);
    bm = createBitmapWithInit((u32)w, (u32)used_h, 3, fcol(bg));
    if (bm == NULL) { return; }

    fontPrint(g_font, bm, 0, 0, wb, fcol(fg), w);

    for (j = 0; j < used_h; j++) {
        const unsigned char *row = bm->map
                                 + (unsigned long)j * (unsigned long)w * 3UL;
        for (i = 0; i < w; i++) {
            unsigned int r = row[i * 3 + 0];
            unsigned int g = row[i * 3 + 1];
            unsigned int b = row[i * 3 + 2];
            put_px(x + i, y + j, (r << 16) | (g << 8) | b);
        }
    }

    destroyBitmap(bm);
}

/*==============================================================================
 * 十一、从电脑端取 AI 报告 / 对话（HTTP 纯文本）
 *
 *   为什么要这么做：
 *     屏幕右栏要"跟网页端一致的 AI 报告"。大模型在电脑上跑，
 *     网页端拿到的就是 state["ai"]，板子直接问电脑要同一份文本就行。
 *
 *   为什么单开一个线程：
 *     问大模型要 5~10 秒。如果在主循环里同步发请求，这段时间界面是僵的：
 *     手指按下按钮不变色，看起来像死机。所以网络请求全放到工作线程，
 *     主循环只读结果 + 比对版本号决定重不重绘。
 *
 *   协议就是纯文本：
 *     GET /panel.txt?k=ai            → 状态 + 最新报告
 *     GET /panel.txt?k=chat&q=1..4   → 一问一答
 *     板子不解析内容，只负责换行显示（中文由字体渲染）。
 *==============================================================================*/
#include <pthread.h>

#define AI_POLL_MS   15000U     /* 每 15 秒问电脑要一次（电脑那边报告 30 秒更新一次）*/

static char g_pc_host[64] = "192.168.137.1";
static int  g_pc_port = 8899;

static volatile int g_stop = 0;

static pthread_mutex_t g_net_mtx = PTHREAD_MUTEX_INITIALIZER;
static char  g_ai_text[2048];
static char  g_chat_text[2048];
static int   g_ai_ver        = 0;
static int   g_chat_ver      = 0;
static int   g_net_alive     = 0;    /* 最近一次请求成功过 */
static volatile int g_need_ai = 1;   /* 请求拉一次报告 */
static volatile int g_ask_q   = 0;   /* 请求问第 N 题（1~4）*/

static int ai_ver(void)
{
    int v;
    pthread_mutex_lock(&g_net_mtx);
    v = g_ai_ver;
    pthread_mutex_unlock(&g_net_mtx);
    return v;
}

static int chat_ver(void)
{
    int v;
    pthread_mutex_lock(&g_net_mtx);
    v = g_chat_ver;
    pthread_mutex_unlock(&g_net_mtx);
    return v;
}

static void ai_copy(char *dst, int sz)
{
    pthread_mutex_lock(&g_net_mtx);
    (void)snprintf(dst, (size_t)sz, "%s", g_ai_text);
    pthread_mutex_unlock(&g_net_mtx);
}

static void chat_copy(char *dst, int sz)
{
    pthread_mutex_lock(&g_net_mtx);
    (void)snprintf(dst, (size_t)sz, "%s", g_chat_text);
    pthread_mutex_unlock(&g_net_mtx);
}

static void chat_set(const char *txt)
{
    pthread_mutex_lock(&g_net_mtx);
    (void)snprintf(g_chat_text, sizeof(g_chat_text), "%s", txt);
    g_chat_ver++;
    pthread_mutex_unlock(&g_net_mtx);
}

static int net_alive(void)
{
    int v;
    pthread_mutex_lock(&g_net_mtx);
    v = g_net_alive;
    pthread_mutex_unlock(&g_net_mtx);
    return v;
}

/*------------------------------------------------------------------------------
 * 最小 HTTP 客户端：GET 一个 URL，把响应体放到 out 里，返回正文长度
 *
 *   【为什么不用 curl】板子的根文件系统里没有 libcurl，也懒得往上塞。
 *   要点：
 *     · 非阻塞 connect + select，2 秒连不上就放弃（不能把线程卡死）
 *     · 读用 SO_RCVTIMEO 兜底，避免对端不关连接导致永久阻塞
 *     · 发 HTTP/1.0 + Connection: close，服务端会自己关连接
 *------------------------------------------------------------------------------*/
static int http_get(const char *host, int port, const char *path,
                    char *out, int outsz)
{
    int    fd, n, off = 0, flags = 0, err = 0;
    struct sockaddr_in sa;
    struct timeval tv;
    fd_set wfds;
    socklen_t elen;
    char   req[512];
    char  *body;

    if (outsz < 64) { return -1; }
    out[0] = '\0';

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { return -1; }

    (void)memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port   = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) {
        (void)close(fd);
        return -2;
    }

    flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) { flags = 0; }
    (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    n = connect(fd, (struct sockaddr *)&sa, sizeof(sa));
    if (n < 0) {
        if (errno != EINPROGRESS) { (void)close(fd); return -3; }
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        tv.tv_sec = 2; tv.tv_usec = 0;
        n = select(fd + 1, NULL, &wfds, NULL, &tv);
        if (n <= 0) { (void)close(fd); return -3; }
        elen = (socklen_t)sizeof(err);
        (void)getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen);
        if (err != 0) { (void)close(fd); return -3; }
    }
    (void)fcntl(fd, F_SETFL, flags);

    /* ★★ 接收超时给 70 秒，不是 8 秒 ★★
     *
     *   踩过的坑：问大模型的时候，电脑端在模型想完之前【一个字节都不发】
     *   （Python 要等 answer() 返回才 send_response）。8 秒的接收超时一到，
     *   板子就主动放弃，屏上显示"连不上电脑端（错误码 -5）"——
     *   其实电脑端好好的，只是模型还没想完。
     *
     *   70 秒 = 电脑端自己调模型的超时（60 秒）+ 10 秒余量，
     *   保证永远是电脑端先返回（无论是答案还是它自己的错误），
     *   不会出现"板子先跑了"这种误报。 */
    tv.tv_sec = 70; tv.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, (socklen_t)sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, (socklen_t)sizeof(tv));

    (void)snprintf(req, sizeof(req),
                   "GET %s HTTP/1.0\r\n"
                   "Host: %s:%d\r\n"
                   "User-Agent: gec6818\r\n"
                   "Connection: close\r\n\r\n",
                   path, host, port);
    if (write(fd, req, strlen(req)) < 0) { (void)close(fd); return -4; }

    while (off < outsz - 1) {
        n = (int)read(fd, out + off, (size_t)(outsz - 1 - off));
        if (n <= 0) { break; }
        off += n;
    }
    (void)close(fd);
    out[off] = '\0';
    if (off <= 0) { return -5; }

    /* 状态码不是 200 就当失败（404 回来的是 HTML 错误页，画上去是乱码） */
    if (off < 12 || out[9] != '2' || out[10] != '0' || out[11] != '0') {
        return -6;
    }

    body = strstr(out, "\r\n\r\n");
    if (body != NULL) {
        body += 4;
    } else {
        body = strstr(out, "\n\n");
        if (body == NULL) { return -7; }
        body += 2;
    }

    n = (int)strlen(body);
    (void)memmove(out, body, (size_t)n + 1U);
    return n;
}

static void *net_thread(void *arg)
{
    char raw[4096];
    int  n;
    (void)arg;

    while (g_stop == 0) {
        int q = g_ask_q;

        if (q != 0) {
            char path[128];
            uint64_t t0 = now_ms();
            int  sec;

            g_ask_q = 0;
            (void)snprintf(path, sizeof(path), "/panel.txt?k=chat&q=%d", q);
            n = http_get(g_pc_host, g_pc_port, path, raw, sizeof(raw));
            sec = (int)((now_ms() - t0) / 1000ULL);

            pthread_mutex_lock(&g_net_mtx);
            if (n > 0) {
                (void)snprintf(g_chat_text, sizeof(g_chat_text), "%.1900s", raw);
                g_net_alive = 1;
            } else {
                /* 把等了多久也打出来：这条信息能直接区分两种故障 ——
                 *   "等了 70 秒" = 大模型那边卡住了
                 *   "等了 0 秒"  = 连接被对端立刻关掉 / 端口不通 */
                (void)snprintf(g_chat_text, sizeof(g_chat_text),
                    "没拿到回答（%s:%d，错误码 %d，等了 %d 秒）。\n"
                    "先看电脑端窗口里有没有 [面板] 提问 这行日志。",
                    g_pc_host, g_pc_port, n, sec);
                g_net_alive = 0;
            }
            g_chat_ver++;
            pthread_mutex_unlock(&g_net_mtx);

            /* 这一行用纯 ASCII：串口终端按 GBK 解，中文会乱码看不清 */
            printf("[net] ask#%d ret=%d (%s) %ds\n", q, n,
                   (n > 0) ? "bytes" : "error", sec);
            fflush(stdout);

            /* 问完顺手把报告也刷一次 */
            g_need_ai = 1;
        } else if (g_need_ai != 0) {
            g_need_ai = 0;
            n = http_get(g_pc_host, g_pc_port, "/panel.txt?k=ai",
                         raw, sizeof(raw));

            pthread_mutex_lock(&g_net_mtx);
            if (n > 0) {
                /* 先洗一遍：重设成一行一行干净文本 */
                (void)snprintf(g_ai_text, sizeof(g_ai_text), "%.1900s", raw);
                g_net_alive = 1;
            } else if (g_ai_text[0] == '\0') {
                (void)snprintf(g_ai_text, sizeof(g_ai_text),
                    "还没拿到 AI 报告。\n"
                    "电脑端 %s:%d 没有响应，检查网线和看板程序。",
                    g_pc_host, g_pc_port);
                g_net_alive = 0;
            } else {
                /* 拉失败就保留上一份，别把屏幕刷成空白 */
                g_net_alive = 0;
            }
            g_ai_ver++;
            pthread_mutex_unlock(&g_net_mtx);
        }

        (void)usleep(150000);
    }
    return NULL;
}

/*==============================================================================
 * 十二、绘制
 *==============================================================================*/

/* ★ 自动找触摸设备节点
 *
 *   原来写死 /dev/input/event0。但同一块板子上 event0 有可能是别的设备，
 *   触摸在 event1 甚至 event2 上。这里挨个打开 event0~event15，
 *   谁同时支持 ABS_X 和 ABS_Y 就当触摸。 */
static char g_ts_node[40] = "(未找到)";

static int touch_open(void)
{
    char path[40];
    int  i, fd;

    for (i = 0; i < 16; i++) {
        struct input_absinfo ax;
        struct input_absinfo ay;

        (void)snprintf(path, sizeof(path), "/dev/input/event%d", i);
        fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) { continue; }

        if (ioctl(fd, EVIOCGABS(ABS_X), &ax) == 0 && ax.maximum > 0 &&
            ioctl(fd, EVIOCGABS(ABS_Y), &ay) == 0 && ay.maximum > 0) {
            (void)snprintf(g_ts_node, sizeof(g_ts_node), "%s", path);
            printf("  触摸设备  : %s（自动探测，X 0~%d  Y 0~%d）\n",
                   path, ax.maximum, ay.maximum);
            return fd;
        }
        (void)close(fd);
    }
    return -1;
}

static void draw_topbar(void)
{
    char dbg[128];

    fill_rect(0, 0, LW, TOP_H, COL_PANEL);
    fill_rect(0, TOP_H - 2, LW, 2, COL_LINE);

    if (g_hud != 0) {
        /* ★ 调试模式：标题让位，画触摸数据。
         *   ev=累计事件数  r=原始坐标  l=换算后逻辑坐标
         *   h=命中按钮号  d=按下标志  mode=当前界面 */
        draw_text(PAD, 2, "HUD", COL_TITLE, FS_TITLE);
        (void)snprintf(dbg, sizeof(dbg),
                       "ev%d r%d,%d l%d,%d h%d d%d m%d",
                       g_dbg_ev, g_dbg_raw_x, g_dbg_raw_y,
                       g_dbg_lx, g_dbg_ly, g_dbg_hit, g_dbg_down, g_mode);
        draw_text(PAD + 46, TOP_H - FS_TEXT * 7 - 4, dbg, COL_WARN, FS_TEXT);
    } else {
        draw_cjk(PAD, (TOP_H - FP_TITLE) / 2 - 3, LW - 220, FP_TITLE + 8,
                 "仓储环境监测与AI分析系统", COL_TITLE, COL_PANEL, FP_TITLE);
    }

    /* 右上角：和电脑端的连接状态（这个是真的，不是装饰灯） */
    {
        int alive = net_alive();
        int s     = FS_TEXT * 5;
        int tw    = label_px_w(alive ? "电脑端在线" : "电脑端离线", FP_BODY);
        int tx    = LW - PAD - tw;
        int ty    = (TOP_H - FP_BODY) / 2 - 3;

        fill_rect(tx - s - 6, ty + FP_BODY / 2 - s / 2, s, s,
                  alive ? COL_ONLINE : COL_WARN);
        draw_cjk(tx, ty, tw + 4, FP_BODY + 8,
                 alive ? "电脑端在线" : "电脑端离线",
                 alive ? COL_ONLINE : COL_WARN, COL_PANEL, FP_BODY);
    }
}

static void draw_status_panel(void)
{
    char buf[64];
    int  y, dot, lh, dht_ok;

    fill_rect(SX, SY, SW, SH, COL_PANEL);
    draw_edge(SX, SY, SW, SH, COL_PANEL_HI, 2);

    dot = FS_TEXT * 5;
    lh  = FS_TEXT * 7 + 6;

    /* 标题 */
    draw_text(SX + PAD, SY + PAD, "DEVICE STATUS", COL_TITLE, FS_TITLE);
    y = SY + PAD + FS_TITLE * 7 + 8;
    fill_rect(SX + PAD, y, SW - PAD * 2, 1, COL_LINE);
    y += 8;

    /* ---- STM32 ---- */
    fill_rect(SX + PAD, y + 3, dot, dot, g_state.stm32_online ? COL_ONLINE : COL_OFFLINE);
    draw_text(SX + PAD + dot + 6, y, "STM32", COL_TEXT, FS_TITLE);
    draw_text(SX + SW - PAD - text_width(g_state.stm32_online ? "ONLINE" : "OFFLINE", FS_TEXT),
              y + 2, g_state.stm32_online ? "ONLINE" : "OFFLINE",
              g_state.stm32_online ? COL_ONLINE : COL_OFFLINE, FS_TEXT);
    /* ★ 这里的下移量必须按【放大字号】算：标题是 FS_TITLE 倍（3 倍 -> 21px 高），
     *   而正文行距 lh 只有 FS_TEXT*7+6 = 20px。原来写 y += lh + 4 只有 24px，
     *   标题底部和下一行顶部几乎贴在一起，肉眼看着像叠字。
     *   改成 FS_TITLE*7 + 12 = 33px，留出明确的白。 */
    y += FS_TITLE * 7 + 12;

    /*--------------------------------------------------------------------------
     * ★ 2026-12-11 改版：这四行现在对应【板子上真实存在的四个状态】
     *
     *   原来这里有 LIGHT 和 THRESH 两行，都跟实际对不上：
     *     · LIGHT ：BH1750 光照传感器根本没装，库里 light 恒为 0，
     *               屏幕天天显示 "0 LX" —— 属于假数据，答辩被问一句就穿帮；
     *     · THRESH：那是温控滞回阈值（30/28℃）。温度走 WS231（RS485），
     *               本机没装 WS231 → 固件 temp_valid=0 → app_control_step()
     *               第 4 步直接 return，**温控那条回路从来不会执行**。
     *               显示一个不工作的阈值，只会让人以为风扇会自己控温。
     *   换成「雷达 → 照明灯 → 告警」这条真实链路，屏幕才算跟板子对得上。
     *------------------------------------------------------------------------*/

    /* 1) 人体存在：LD2410C 雷达，固件 REG_PRESENCE */
    (void)snprintf(buf, sizeof(buf), "PRESENCE  %s", (g_state.presence == 1) ? "YES" : "NO");
    draw_text(SX + PAD + dot + 6, y, buf,
              (g_state.presence == 1) ? COL_ONLINE : COL_TEXT_DIM, FS_TEXT); y += lh;

    /* 2) 照明灯 = 板载 DS1 绿灯（PF10）。固件里"有人亮、无人灭"，1 秒去抖，
     *    所以它必然跟 PRESENCE 同步 —— 单独列出来是为了让【执行器】看得见，
     *    而不是只看到传感器。没有独立寄存器可用，这里按固件逻辑如实推导。 */
    (void)snprintf(buf, sizeof(buf), "LAMP      %s", (g_state.presence == 1) ? "ON" : "OFF");
    draw_text(SX + PAD + dot + 6, y, buf,
              (g_state.presence == 1) ? COL_ONLINE : COL_TEXT_DIM, FS_TEXT); y += lh;

    /* 3) 告警 = REG_STATUS 的 bit2（0x0004）= 板载 DS0 红灯 + 蜂鸣器。
     *
     *    ★ 这一位是【锁存】的：烟雾散了、SMOKE 回到 CLEAR，只要没按"复位告警"，
     *      它依然是 1。所以这一行【不能】拿 smoke 推算 —— 否则火警刚灭的那段
     *      时间，屏幕会显示"一切正常"，而红灯还在亮、蜂鸣器还在响。
     */
    {
        int alm = ((g_state.status >= 0) && ((g_state.status & 0x0004) != 0)) ? 1 : 0;

        (void)snprintf(buf, sizeof(buf), "ALARM     %s", alm ? "ACTIVE" : "NONE");
        draw_text(SX + PAD + dot + 6, y, buf,
                  alm ? COL_WARN : COL_TEXT_DIM, FS_TEXT); y += lh;
    }

    y += 6;

    /* ---- DHT22 / MQ-2（本项目自采：温度湿度 + 烟雾）---- */
    dht_ok = (g_state.temp_x10 > -1000);

    fill_rect(SX + PAD, y + 3, dot, dot, dht_ok ? COL_ONLINE : COL_OFFLINE);
    draw_text(SX + PAD + dot + 6, y, "DHT22/MQ2", COL_TEXT, FS_TITLE);
    draw_text(SX + SW - PAD - text_width(dht_ok ? "OK" : "NO DATA", FS_TEXT),
              y + 2, dht_ok ? "OK" : "NO DATA",
              dht_ok ? COL_ONLINE : COL_OFFLINE, FS_TEXT);
    /* ★ 这里的下移量必须按【放大字号】算：标题是 FS_TITLE 倍（3 倍 -> 21px 高），
     *   而正文行距 lh 只有 FS_TEXT*7+6 = 20px。原来写 y += lh + 4 只有 24px，
     *   标题底部和下一行顶部几乎贴在一起，肉眼看着像叠字。
     *   改成 FS_TITLE*7 + 12 = 33px，留出明确的白。 */
    y += FS_TITLE * 7 + 12;

    if (!dht_ok) {
        (void)snprintf(buf, sizeof(buf), "TEMP      --.- C");
    } else {
        (void)snprintf(buf, sizeof(buf), "TEMP      %d.%d C",
                       g_state.temp_x10 / 10, abs(g_state.temp_x10 % 10));
    }
    draw_text(SX + PAD + dot + 6, y, buf, COL_TEXT, FS_TEXT); y += lh;

    (void)snprintf(buf, sizeof(buf), "HUMIDITY  %d %%RH",
                   (g_state.humidity < 0) ? 0 : g_state.humidity);
    draw_text(SX + PAD + dot + 6, y, buf, COL_TEXT, FS_TEXT); y += lh;

    /* 故障码翻成人话：答辩时一眼能读出是哪一路出的问题 */
    {
        const char *fs = "NONE";
        if (g_state.fault == 1)      { fs = "LIGHT"; }
        else if (g_state.fault == 2) { fs = "PRESENCE"; }
        else if (g_state.fault == 4) { fs = "WATCHDOG"; }
        else if (g_state.fault == 5) { fs = "TEMP"; }
        (void)snprintf(buf, sizeof(buf), "FAULT     %s", fs);
    }
    draw_text(SX + PAD + dot + 6, y, buf,
              (g_state.fault > 0) ? COL_WARN : COL_TEXT_DIM, FS_TEXT); y += lh;

    (void)snprintf(buf, sizeof(buf), "SMOKE     %s", (g_state.smoke == 1) ? "ALARM" : "CLEAR");
    draw_text(SX + PAD + dot + 6, y, buf,
              (g_state.smoke == 1) ? COL_WARN : COL_TEXT_DIM, FS_TEXT);

    /* 告警锁存时补一句人话。
     * 这时"报警开 / 报警关"按了不会有反应（固件故意拦的，见 draw_buttons 里的说明），
     * 屏幕上不说清楚，用户只会觉得按钮坏了。 */
    if ((g_state.status >= 0) && ((g_state.status & 0x0004) != 0)) {
        y += lh + 8;
        draw_cjk(SX + PAD, y, SW - PAD * 2, FP_BODY + 8,
                 "告警中：按「恢复原状」解除", COL_WARN, COL_PANEL, FP_BODY - 4);
    }
}

/*------------------------------------------------------------------------------
 * 主界面右栏：AI 分析报告（中文，跟网页端同一份文本）
 *------------------------------------------------------------------------------*/
static void draw_ai_panel(void)
{
    static char rep[2048];
    int  body_y, body_h;

    fill_rect(AX, AY, AW, AH, COL_PANEL);
    draw_edge(AX, AY, AW, AH, COL_PANEL_HI, 2);

    draw_cjk(AX + PAD, AY + 6, AW - PAD * 2, FP_TITLE + 8,
             "AI 分析报告", COL_TITLE, COL_PANEL, FP_TITLE);

    body_y = AY + 6 + FP_TITLE + 12;
    fill_rect(AX + PAD, body_y - 6, AW - PAD * 2, 1, COL_LINE);

    body_h = AH - (body_y - AY) - 6;
    ai_copy(rep, (int)sizeof(rep));
    if (rep[0] == '\0') {
        (void)snprintf(rep, sizeof(rep),
                       "正在向电脑端请求 AI 报告…\n"
                       "报告由大模型生成，跟网页看板同一份内容。");
    }
    draw_cjk(AX + PAD, body_y, AW - PAD * 2, body_h, rep, COL_TEXT, COL_PANEL, FP_BODY);
}

/*------------------------------------------------------------------------------
 * 按钮：按下时整块变亮青 + 深色字
 *
 *   原来只是深色加深一点点，仓库环境光下几乎看不出来，
 *   用户会以为"点了没反应"。现在反差足够大，隔着屏幕一眼能看出按下去了。
 *------------------------------------------------------------------------------*/
static void draw_button(const button_t *b)
{
    unsigned int fill = COL_BTN;
    unsigned int edge = COL_BTN_EDGE;
    unsigned int txt  = COL_BTN_TEXT;
    int tw, tx, ty;

    if (b->pressed != 0U) {
        fill = COL_TITLE;
        edge = COL_TEXT;
        txt  = COL_BG;
    } else if (b->disabled != 0U) {
        /* ★ 禁用态：和面板同色、边框压暗、文字变灰。
         *   为什么不干脆不画 —— 按钮位置得留在原位，用户才知道"不是没了，
         *   是现在按不了"，也不会因为布局跳动点错。 */
        fill = COL_PANEL;
        edge = COL_LINE;
        txt  = COL_OFFLINE;
    }

    fill_rect(b->x, b->y, b->w, b->h, fill);
    draw_edge(b->x, b->y, b->w, b->h, edge, b->pressed ? 3 : 1);

    if (g_font != NULL) {
        int px = FP_BODY + 2;
        int lh = px + px / 4;

        tw = label_px_w(b->label, px);
        tx = b->x + (b->w - tw) / 2;
        ty = b->y + (b->h - lh) / 2;
        if (tx < b->x + 4) { tx = b->x + 4; }
        draw_cjk(tx, ty, b->w - (tx - b->x) - 4, lh + 2,
                 b->label, txt, fill, px);
    } else {
        tw = text_width(b->label, FS_TITLE);
        tx = b->x + (b->w - tw) / 2;
        ty = b->y + (b->h - FS_TITLE * 7) / 2;
        if (tx < b->x + 2) { tx = b->x + 2; }
        draw_text(tx, ty, b->label, txt, FS_TITLE);
    }
}

static void draw_buttons(void)
{
    int i;
    /* ★ 告警锁存期间，固件会忽略屏幕和云端的"报警开/关"
     *   （actuator_manager 里 s_alarm_lock 那条安全策略：不能远程把正在响的
     *   消防告警静音）。这里把这两个按钮画成禁用态，
     *   否则用户按下去毫无反应，只会以为屏幕坏了。
     *   要解除告警只有一条路：按"恢复原状"。 */
    int alarm = ((g_state.status >= 0) && ((g_state.status & 0x0004) != 0)) ? 1 : 0;

    for (i = 0; i < UIB_COUNT; i++) {
        if ((int)g_btns[i].mode != g_mode) { continue; }
        g_btns[i].disabled = (uint8_t)((alarm != 0)
                            && (i == UIB_BEEP_ON || i == UIB_BEEP_OFF));
        draw_button(&g_btns[i]);
    }
}

/*------------------------------------------------------------------------------
 * AI 子界面
 *
 *   上区：环境状态 + 最新 AI 报告（只显示，点它没反应）
 *   下区：AI 对话（点下面的按钮提问，回答显示在这里）
 *   底部：返回 + 4 个预设问题
 *------------------------------------------------------------------------------*/
static void draw_ai_screen(void)
{
    static char buf[2048];
    int  tx, tw, th;
    /* ★ 这个界面正文用 16px（比主界面小一档）：
     *   大模型一句话经常 150~200 字，18px 时一屏只放得下 140 多字，
     *   回答会被截掉尾巴。降到 16px 一行能放 49 个字，6 行约 290 字，
     *   常见回答就完整了。 */
    int  fpx = FP_BODY - 2;

    if (fpx < 12) { fpx = 12; }

    /* ---- 上：信息区 ---- */
    fill_rect(PAD, IY, LW - PAD * 2, IH, COL_PANEL);
    draw_edge(PAD, IY, LW - PAD * 2, IH, COL_PANEL_HI, 2);

    tx = PAD + PAD;
    tw = LW - PAD * 4;
    draw_cjk(tx, IY + 5, tw, FP_TITLE + 8, "环境与 AI 报告",
             COL_TITLE, COL_PANEL, FP_TITLE);
    th = IY + 5 + FP_TITLE + 12;
    fill_rect(tx, th - 6, tw, 1, COL_LINE);

    ai_copy(buf, (int)sizeof(buf));
    if (buf[0] == '\0') { (void)snprintf(buf, sizeof(buf), "正在获取…"); }
    draw_cjk(tx, th, tw, IY + IH - th - 5, buf, COL_TEXT, COL_PANEL, fpx);

    /* ---- 下：对话区 ---- */
    fill_rect(PAD, CY2, LW - PAD * 2, CH2, COL_PANEL);
    draw_edge(PAD, CY2, LW - PAD * 2, CH2, COL_PANEL_HI, 2);

    draw_cjk(tx, CY2 + 5, tw, FP_TITLE + 8, "AI 对话",
             COL_TITLE, COL_PANEL, FP_TITLE);
    th = CY2 + 5 + FP_TITLE + 12;
    fill_rect(tx, th - 6, tw, 1, COL_LINE);

    chat_copy(buf, (int)sizeof(buf));
    if (buf[0] == '\0') {
        (void)snprintf(buf, sizeof(buf),
                       "点下面的按钮提问：\n温度?  湿度?  报警?  总结?");
    }
    draw_cjk(tx, th, tw, CY2 + CH2 - th - 5, buf, COL_TEXT, COL_PANEL, fpx);
}

/*==============================================================================
 * ★ 全屏重绘（先画到后台缓冲，最后一次性呈现）
 *==============================================================================*/
static void redraw_all(void)
{
    fill_rect(0, 0, LW, LH, COL_BG);
    draw_topbar();

    if (g_mode == MODE_AI) {
        draw_ai_screen();
    } else {
        draw_status_panel();
        draw_ai_panel();
    }

    draw_buttons();
    present();              /* ★ 单次呈现 */
}

/* ★ 带计时的全屏刷新（把渲染+呈现一起测出来）*/
static void redraw_timed(void)
{
    struct timespec a, b;
    long            us;

    (void)clock_gettime(CLOCK_MONOTONIC, &a);
    redraw_all();
    (void)clock_gettime(CLOCK_MONOTONIC, &b);

    us = (long)(b.tv_sec - a.tv_sec) * 1000000L
       + (long)(b.tv_nsec - a.tv_nsec) / 1000L;

    /* 【2026-12-11 改成只在调试模式下打印】
     * 原来这里是无条件 printf。而本机跑 UI 的那个 tty 就是调试串口，
     * 全屏刷新一次 15~20 万微秒（150~200ms），于是串口控制台被这句刷屏 ——
     * 用户在上面敲的命令全被冲散，根本没法操作（实测：SecureCRT 里
     * "cd /root/warehouse" 打到一半就被灌了一屏 "[ui] 全屏刷新耗时…"）。
     *
     * 之所以不按"超过某个毫秒数才打"来卡：本机正常帧本来就是 150~200ms
     * （TTF 中文 + 整屏重绘），拿任何合理阈值去卡都等于每帧都打。
     * 所以干脆只在 `--hud` 时输出，看性能就带 --hud 启动，平时一声不吭。 */
    if (g_hud != 0) {
        printf("[ui] 全屏刷新耗时 %ld us（一帧扫描约 16700us）\n", us);
        fflush(stdout);
    }
}

/*==============================================================================
 * 十三、触摸
 *
 * ★ 触摸上报范围要和【可见面板】匹配，不是 framebuffer 缓冲区！
 *   实测 gslX680 上报 0~799 / 0~1439，但可见只有 800x480 那块。
 *   所以：先把上报值缩放到可见面板，再做旋转逆变换。
 *==============================================================================*/
/*------------------------------------------------------------------------------
 * 把一个轴的触摸上报值线性缩放到 0 ~ dst-1
 *
 *   cal_max > cal_min ：用 ts_cal 实测出来的有效范围（推荐，这条路才对）
 *   否则 drv_max > 0  ：退回驱动声明的 0~drv_max
 *   都没有            ：原样返回
 *------------------------------------------------------------------------------*/
static int scale_axis(int v, int cal_min, int cal_max, int drv_max, int dst)
{
    if (dst <= 0) { return 0; }
    if (cal_max > cal_min) {
        return (int)((long)(v - cal_min) * (long)dst
                     / (long)(cal_max - cal_min + 1));
    }
    if (drv_max > 0) {
        return (int)((long)v * (long)dst / (long)(drv_max + 1));
    }
    return v;
}

static void touch_to_logical(int raw_x, int raw_y, int *lx, int *ly)
{
    int px, py;

    /* 第一步：把一个轴的上报值线性缩放到 0 ~ panel-1
     *   优先用 ts_cal 量出来的【有效】范围；没有校准就退回驱动声明值。 */
    px = scale_axis(raw_x, g_ts_xmin, g_ts_xmax, g_ts_max_x, g_panel_w);
    py = scale_axis(raw_y, g_ts_ymin, g_ts_ymax, g_ts_max_y, g_panel_h);

    if (px < 0) { px = 0; }
    if (px >= g_panel_w) { px = g_panel_w - 1; }
    if (py < 0) { py = 0; }
    if (py >= g_panel_h) { py = g_panel_h - 1; }

    /* 第二步：物理面板坐标 → 逻辑坐标（逆旋转）
     *
     * ★ 这里必须和 put_px() 的正向映射严格互逆，否则按下位置会和
     *   屏幕上看到的按钮位置错开一整段 —— 表现成"某个区域怎么点都没反应"。
     *
     *   put_px 在 rot=270 时：逻辑(x,y) → 物理(px=y, py=(fb_h-1)-x)
     *   而逻辑屏只有 LW=panel_h 宽，所以物理 py 实际落在
     *   [fb_h-panel_h, fb_h-1] 这一段（不是从 0 开始）。
     *   把这段偏移算进去，逆变换就是 x = panel_h-1-py，y = px。 */
    if (g_rot == 270) {
        *lx = (g_panel_h - 1) - py;
        *ly = px;
    } else if (g_rot == 90) {
        *lx = py;
        *ly = (g_fb_w - 1) - px;
    } else {
        *lx = px;
        *ly = py;
    }

    if (*lx < 0) { *lx = 0; }
    if (*lx >= LW) { *lx = LW - 1; }
    if (*ly < 0) { *ly = 0; }
    if (*ly >= LH) { *ly = LH - 1; }
}

/* 只在【当前界面】的按钮里找，避免主界面点的位置撞上 AI 界面同坐标的按钮 */
static int hit_button(int lx, int ly)
{
    int i;

    for (i = 0; i < UIB_COUNT; i++) {
        const button_t *b = &g_btns[i];
        if ((int)b->mode != g_mode) { continue; }
        if (lx >= b->x && lx < b->x + b->w &&
            ly >= b->y && ly < b->y + b->h) {
            return i;
        }
    }
    return -1;
}

static void do_button_action(int id)
{
    int q;

    switch (id) {
    case UIB_BEEP_ON:
        (void)send_cmd(1, 9, 1);
        printf("[UI] 报警开 addr=1 reg=9 val=1（红灯+蜂鸣器）\n");
        break;
    case UIB_BEEP_OFF:
        (void)send_cmd(1, 9, 0);
        printf("[UI] 报警关 addr=1 reg=9 val=0（红灯+蜂鸣器）\n");
        break;
    case UIB_ALARM_RESET:
        (void)send_cmd(1, 10, 1);
        printf("[UI] 恢复原状 addr=1 reg=10 val=1\n");
        break;

    case UIB_AI:
        g_mode = MODE_AI;
        printf("[UI] 进入 AI 界面\n");
        break;
    case UIB_BACK:
        g_mode = MODE_MAIN;
        printf("[UI] 回到主界面\n");
        break;

    case UIB_Q1:
    case UIB_Q2:
    case UIB_Q3:
    case UIB_Q4:
        q = id - UIB_Q1 + 1;
        chat_set("正在思考…\n大模型通常要 3~10 秒，请稍候。");
        g_ask_q = q;
        printf("[UI] 提问 #%d\n", q);
        break;

    default:
        break;
    }
}

/*==============================================================================
 * 十四、探测可见面板尺寸
 *
 * ★ 为什么不能直接用 framebuffer 的 yres：
 *   GEC6818 报 var.yres=1440，但 fbset 里可见是 800x480。
 *   yres 是虚拟缓冲区高度（给多缓冲/page flip 用的），
 *   拿它当可见高度会导致布局跑到屏幕外。
 *
 *   优先级：
 *     ① 命令行 --pw/--ph
 *     ② fbset 输出里的 "geometry W H"
 *     ③ 默认 800x480
 *==============================================================================*/
static void detect_panel(int arg_pw, int arg_ph)
{
    FILE *fp;
    char  line[256];
    int   gw = 0, gh = 0;

    if (arg_pw > 0 && arg_ph > 0) {
        g_panel_w = arg_pw;
        g_panel_h = arg_ph;
        printf("  面板尺寸  : %d x %d  (命令行指定)\n", g_panel_w, g_panel_h);
        return;
    }

    fp = popen("fbset 2>/dev/null", "r");
    if (fp != NULL) {
        while (fgets(line, sizeof(line), fp) != NULL) {
            if (sscanf(line, " geometry %d %d", &gw, &gh) == 2) {
                break;
            }
        }
        (void)pclose(fp);
    }

    if (gw > 0 && gh > 0) {
        g_panel_w = gw;
        g_panel_h = gh;
        printf("  面板尺寸  : %d x %d  (fbset geometry)\n", g_panel_w, g_panel_h);
    } else {
        g_panel_w = 800;
        g_panel_h = 480;
        printf("  面板尺寸  : %d x %d  (默认值，fbset 不可用)\n", g_panel_w, g_panel_h);
    }
}

/*==============================================================================
 * 十五、主程序
 *==============================================================================*/
static void on_sig(int sig) { (void)sig; g_stop = 1; }

static void usage(const char *p)
{
    (void)fprintf(stderr,
        "用法: %s [选项] [数据库路径]\n"
        "  --pw N      可见面板物理宽（默认自动探测）\n"
        "  --ph N      可见面板物理高\n"
        "  --rot N     旋转角 0/90/270（默认 270 = 面板竖装）\n"
        "  --host IP   电脑端看板 IP（默认 192.168.137.1）\n"
        "  --port N    电脑端看板端口（默认 8899）\n"
        "  --hud       显示触摸调试行（排障用，演示时别开）\n"
        "  --db PATH   数据库路径（默认 /root/warehouse.db）\n"
        "  -h          显示帮助\n", p);
}

int main(int argc, char **argv)
{
    int  fb_fd, ts_fd, i;
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    struct input_absinfo absinfo;
    uint64_t last_refresh  = 0U;
    uint64_t last_hud      = 0U;
    uint64_t last_ai_req   = 0U;
    int      hud_ev        = 0;
    int      drawn_ai      = -1;
    int      drawn_chat    = -1;
    int      net_started   = 0;
    pthread_t net_tid;
    const char *db_path = "/root/warehouse.db";
    int  cur_pressed = -1;
    int  arg_pw = 0, arg_ph = 0;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--pw") == 0 && i + 1 < argc) {
            arg_pw = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--ph") == 0 && i + 1 < argc) {
            arg_ph = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--rot") == 0 && i + 1 < argc) {
            g_rot = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--host") == 0 && i + 1 < argc) {
            (void)snprintf(g_pc_host, sizeof(g_pc_host), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            g_pc_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--hud") == 0) {
            g_hud = 1;
        } else if (strcmp(argv[i], "--db") == 0 && i + 1 < argc) {
            db_path = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else if (argv[i][0] != '-') {
            db_path = argv[i];
        }
    }

    printf("========================================\n");
    printf(" 仓储网关 · 触摸屏界面\n");
    printf("========================================\n");
    printf("  数据库    : %s\n", db_path);
    printf("  命令接口  : %s\n", GW_CMD_SOCK_PATH);
    printf("  电脑端    : http://%s:%d/panel.txt\n", g_pc_host, g_pc_port);
    printf("\n");

    /* ---- framebuffer ---- */
    fb_fd = open(FB_DEV, O_RDWR);
    if (fb_fd < 0) {
        (void)fprintf(stderr, "打开 %s 失败: %s\n", FB_DEV, strerror(errno));
        return 1;
    }
    if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &var) < 0 ||
        ioctl(fb_fd, FBIOGET_FSCREENINFO, &fix) < 0) {
        (void)fprintf(stderr, "读取 fb 参数失败\n");
        (void)close(fb_fd);
        return 1;
    }

    g_fb_w    = (int)var.xres;
    g_fb_h    = (int)var.yres;
    g_fb_bpp  = (int)var.bits_per_pixel;
    g_fb_line = (long)fix.line_length;

    g_fb_size = (unsigned long)fix.line_length * (unsigned long)var.yres_virtual;
    if (g_fb_size == 0UL) {
        g_fb_size = (unsigned long)fix.line_length * (unsigned long)var.yres;
    }

    printf("  fb 缓冲区 : %d x %d @ %d bpp (stride %ld, 共 %lu 字节)\n",
           g_fb_w, g_fb_h, g_fb_bpp, g_fb_line, g_fb_size);

    /* ★ 探测可见面板 */
    detect_panel(arg_pw, arg_ph);

    /* ★ 逻辑尺寸 = 可见面板尺寸按旋转交换 */
    if (g_rot == 0) {
        LW = g_panel_w;
        LH = g_panel_h;
    } else {
        LW = g_panel_h;
        LH = g_panel_w;
    }

    printf("  逻辑屏    : %d x %d  (rot %d)\n", LW, LH, g_rot);
    printf("\n");

    g_fb = (unsigned char *)mmap(NULL, g_fb_size, PROT_READ | PROT_WRITE,
                                MAP_SHARED, fb_fd, 0);
    if (g_fb == MAP_FAILED) {
        (void)fprintf(stderr, "mmap framebuffer 失败\n");
        (void)close(fb_fd);
        return 1;
    }

    /* ★ 分配后台缓冲（★ 物理顺序，尺寸按物理面板，消闪用）*/
    g_buf_line = g_fb_line;
    g_buf = (unsigned char *)calloc(1U,
                (size_t)(g_buf_line * (long)g_fb_h));
    if (g_buf == NULL) {
        (void)fprintf(stderr, "分配后台缓冲失败（需要 %ld 字节）\n",
                      g_buf_line * (long)g_fb_h);
        (void)munmap(g_fb, g_fb_size);
        (void)close(fb_fd);
        return 1;
    }
    printf("  后台缓冲  : %ld 字节（物理顺序，连续 blit 消闪）\n",
           g_buf_line * (long)g_fb_h);

    /* ---- 触摸（自动探测节点）---- */
    ts_fd = touch_open();
    if (ts_fd < 0) {
        printf("  ★ 没找到触摸设备：/dev/input/event0~15 都不支持 ABS_X/ABS_Y\n");
        printf("    （界面照常显示，只是不能点。顶栏 EV 会一直是 0）\n");
    } else {
        if (ioctl(ts_fd, EVIOCGABS(ABS_X), &absinfo) == 0) { g_ts_max_x = absinfo.maximum; }
        if (ioctl(ts_fd, EVIOCGABS(ABS_Y), &absinfo) == 0) { g_ts_max_y = absinfo.maximum; }
        printf("  触摸范围  : X 0~%d  Y 0~%d（驱动声明）\n", g_ts_max_x, g_ts_max_y);
        touch_cal_load();
    }

    /* ---- 中文字库 ----
     * 找不到 ttf 不让程序退出：降级成 5x7 点阵（只能显示英文数字），
     * 至少板子不会白屏，也能看出是字库丢了。 */
    g_font = fontLoad(FONT_FILE);
    if (g_font == NULL) {
        g_font = fontLoad("/root/warehouse/simfang.ttf");
    }
    if (g_font != NULL) {
        printf("  中文字库  : %s 加载成功\n", FONT_FILE);
    } else {
        printf("  ★ 没找到 %s（也不在 /root/warehouse/ 下）\n", FONT_FILE);
        printf("    界面会降级成点阵英文，中文显示为空白。\n");
        printf("    把 simfang.ttf 放到程序同目录即可。\n");
    }

    (void)signal(SIGINT, on_sig);
    (void)signal(SIGTERM, on_sig);

    layout_all();
    layout_buttons();

    /* 【诊断】把按钮矩形打出来，和触摸坐标对照 */
    {
        int bi;
        for (bi = 0; bi < UIB_COUNT; bi++) {
            printf("  [btn] %d %-10s x=%d y=%d w=%d h=%d mode=%d\n", bi,
                   g_btns[bi].label, g_btns[bi].x, g_btns[bi].y,
                   g_btns[bi].w, g_btns[bi].h, g_btns[bi].mode);
        }
        fflush(stdout);
    }

    memset(&g_state, 0, sizeof(g_state));

    load_state_from_db(db_path);
    redraw_timed();
    state_snapshot();
    last_refresh = now_ms();
    last_ai_req  = last_refresh;

    printf("  布局      : 状态 %dx%d@(%d,%d)  AI报告 %dx%d@(%d,%d)\n",
           SW, SH, SX, SY, AW, AH, AX, AY);
    printf("  AI 子界面 : 信息 %dx%d@(%d,%d)  对话 %d@(%d,%d)\n",
           LW - PAD * 2, IH, PAD, IY, CH2, PAD, CY2);
    printf("  按钮      : %dx%d  底部 y=%d\n", slot_w(), BTN_H, BY);

    /* ---- 起网络线程（拉 AI 报告 / 问问题）---- */
    if (pthread_create(&net_tid, NULL, net_thread, NULL) == 0) {
        net_started = 1;
        printf("  网络线程  : 已启动（每 %u 秒拉一次报告）\n",
               (unsigned)(AI_POLL_MS / 1000U));
    } else {
        printf("  ★ 网络线程启动失败：右栏 AI 报告不会更新\n");
    }

    printf("\n  运行中（Ctrl-C 退出）...\n");

    while (g_stop == 0) {
        struct input_event ev;
        ssize_t            n;
        uint64_t           t = now_ms();
        /* ★ static：这几个状态必须跨轮保留
         *   驱动会把 ABS 和 BTN_TOUCH 拆成两个 SYN 包发，
         *   轮到 BTN_TOUCH 那个包时如果坐标已被清零，命中判断就废了。 */
        static int         raw_x = -1, raw_y = -1;
        static int         frame_abs = 0;   /* 本帧有没有带新的坐标 */
        static int         touching  = 0;   /* 手指现在是否在屏上 */

        if (ts_fd >= 0) {
            while ((n = read(ts_fd, &ev, sizeof(ev))) == (ssize_t)sizeof(ev)) {
                g_dbg_ev++;

                if (ev.type == EV_ABS) {
                    if (ev.code == ABS_X) { raw_x = ev.value; }
                    if (ev.code == ABS_Y) { raw_y = ev.value; }
                    frame_abs = 1;
                } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
                    g_dbg_down = (int)ev.value;
                    touching   = (ev.value != 0) ? 1 : 0;
                    TSLOG("[TS] BTN_TOUCH=%d\n", ev.value);

                    if (touching != 0) {
                        /* ★ 按下：当场判一次命中（驱动可能把坐标和
                         *   BTN_TOUCH 拆在两帧里发，只在 SYN 里判会漏） */
                        if (raw_x >= 0 && raw_y >= 0) {
                            int lx, ly, hit;

                            touch_to_logical(raw_x, raw_y, &lx, &ly);
                            hit = hit_button(lx, ly);
                            g_dbg_raw_x = raw_x; g_dbg_raw_y = raw_y;
                            g_dbg_lx = lx;       g_dbg_ly = ly;
                            g_dbg_hit = hit;

                            TSLOG("[TS] down raw(%d,%d) -> log(%d,%d) hit=%d\n",
                                  raw_x, raw_y, lx, ly, hit);

                            if (hit != cur_pressed) {
                                if (cur_pressed >= 0) {
                                    g_btns[cur_pressed].pressed = 0U;
                                }
                                cur_pressed = hit;
                                if (cur_pressed >= 0) {
                                    g_btns[cur_pressed].pressed = 1U;
                                    printf("[UI] 按下 %s\n",
                                           g_btns[cur_pressed].label);
                                }
                                redraw_all();
                                state_snapshot();
                            }
                        }
                    } else if (cur_pressed >= 0) {
                        /* ★ 抬手：先让外观复原，再执行动作
                         *   顺序很重要 —— 万一 send_cmd 卡住，
                         *   至少按钮不会一直亮着，能看出"按到了"。 */
                        int id = cur_pressed;

                        g_btns[id].pressed = 0U;
                        cur_pressed = -1;
                        redraw_all();
                        state_snapshot();
                        do_button_action(id);
                        redraw_all();
                        state_snapshot();
                    }
                } else if (ev.type == EV_SYN) {
                    /* ★ 只在本帧确实带了新坐标、并且手指还按着的时候更新高亮。
                     *   否则抬手之后紧跟的那个 SYN 会拿旧坐标把按钮又点亮一次。 */
                    if (frame_abs != 0) {
                        frame_abs = 0;
                        if (touching != 0 && raw_x >= 0 && raw_y >= 0) {
                            int lx, ly, hit;

                            touch_to_logical(raw_x, raw_y, &lx, &ly);
                            hit = hit_button(lx, ly);
                            g_dbg_raw_x = raw_x; g_dbg_raw_y = raw_y;
                            g_dbg_lx = lx;       g_dbg_ly = ly;
                            g_dbg_hit = hit;

                            if (hit != cur_pressed) {
                                TSLOG("[TS] move raw(%d,%d) -> log(%d,%d) hit=%d\n",
                                      raw_x, raw_y, lx, ly, hit);
                                if (cur_pressed >= 0) {
                                    g_btns[cur_pressed].pressed = 0U;
                                }
                                cur_pressed = hit;
                                if (cur_pressed >= 0) {
                                    g_btns[cur_pressed].pressed = 1U;
                                }
                                redraw_all();
                                state_snapshot();
                            }
                        }
                    }
                }
            }

            /* ★ 调试信息节流刷新：只在 --hud 模式下才刷 */
            if (g_hud != 0 && g_dbg_ev != hud_ev && t - last_hud >= 250U) {
                hud_ev   = g_dbg_ev;
                last_hud = t;
                redraw_all();
                state_snapshot();
            }
        }

        /* ---- 网络：报告 / 对话到货就重绘 ---- */
        {
            int va = ai_ver();
            int vc = chat_ver();

            if (va != drawn_ai || vc != drawn_chat) {
                drawn_ai   = va;
                drawn_chat = vc;
                redraw_timed();
                state_snapshot();
            }
        }

        /* ---- 每 15 秒问电脑要一次报告 ---- */
        if (t - last_ai_req >= (uint64_t)AI_POLL_MS) {
            last_ai_req = t;
            g_need_ai = 1;
        }

        /* ---- 每 1 秒读一次库 ---- */
        if (t - last_refresh >= 1000U) {
            last_refresh = t;
            load_state_from_db(db_path);

            if (state_changed() != 0) {
                redraw_timed();
                state_snapshot();
            }
        }

        (void)usleep(20000);
    }

    printf("退出中...\n");
    g_stop = 1;
    if (net_started != 0) {
        (void)pthread_join(net_tid, NULL);
    }

    fill_rect(0, 0, LW, LH, COL_BG);
    present();

    if (g_font != NULL) { fontUnload(g_font); g_font = NULL; }
    if (ts_fd >= 0) { (void)close(ts_fd); }
    if (g_buf != NULL) { free(g_buf); g_buf = NULL; }
    (void)munmap(g_fb, g_fb_size);
    (void)close(fb_fd);

    printf("已退出\n");
    return 0;
}
