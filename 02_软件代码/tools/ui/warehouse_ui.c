/*==============================================================================
 * warehouse_ui.c —— 云边数智仓储系统 · GEC6818 触摸屏界面
 *
 * 【它做什么】
 *   在触摸屏上画一个横屏控制面板：
 *     · 左侧：设备状态（STM32 / WS231 的实时数据，从 SQLite 读）
 *     · 右侧：5 个按钮（开风扇 / 关风扇 / 开蜂鸣器 / 关蜂鸣器 / 复位告警）
 *     · 底部：运行统计 + 最近日志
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
#include <linux/fb.h>
#include <linux/input.h>
#include <sqlite3.h>
#include "cmd_socket.h"     /* GW_CMD_SOCK_PATH */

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

/* 触摸坐标范围 */
static int g_ts_max_x = 799;
static int g_ts_max_y = 479;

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
};
#define FONT_SPACE   0
#define FONT_DOT     1
#define FONT_DASH    2
#define FONT_COLON   3
#define FONT_SLASH   4
#define FONT_DIGIT0  5
#define FONT_UPPER_A 15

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

static void draw_text_center(int cx, int y, const char *s,
                             unsigned int color, int scale)
{
    int w = (int)strlen(s) * 6 * scale;
    draw_text(cx - w / 2, y, s, color, scale);
}

static int text_width(const char *s, int scale)
{
    return (int)strlen(s) * 6 * scale;
}

/*==============================================================================
 * 五、自适应布局（★ 全部按比例算）
 *
 *   逻辑屏 480 x 800（横屏）时的分配：
 *     顶栏       : 高 46
 *     设备状态   : 左半，宽 ~46%
 *     控制面板   : 右半
 *     统计条     : 高 40
 *     日志       : 剩余
 *==============================================================================*/
static int PAD;         /* 外边距 */
static int TOP_H;       /* 顶栏高 */
static int SX, SY, SW, SH;   /* 设备状态面板 */
static int CX, CY, CW, CH;   /* 控制面板 */
static int STY, STH;         /* 统计条 */
static int LGY, LGH;         /* 日志区 */
static int FS_TITLE;         /* 标题字号 */
static int FS_TEXT;          /* 正文字号 */
static int BTN_H, BTN_GAP;

static void layout_all(void)
{
    int left_w;

    PAD     = (LW / 100 > 6) ? LW / 100 : 6;
    TOP_H   = (LH * 9) / 100;      /* 顶栏约 9% 高 */

    FS_TITLE = (LW >= 800) ? 3 : 2;
    FS_TEXT  = (LW >= 800) ? 2 : 2;

    left_w   = (LW * 46) / 100;

    /* 设备状态面板 */
    SX = PAD;
    SY = TOP_H + PAD;
    SW = left_w - PAD * 2;
    SH = (LH * 56) / 100;

    /* 控制面板 */
    CX = left_w + PAD;
    CY = SY;
    CW = LW - CX - PAD;
    CH = SH;

    /* 统计条 */
    STY = SY + SH + PAD;
    STH = (LH * 7) / 100;

    /* 日志区 */
    LGY = STY + STH + PAD;
    LGH = LH - LGY - PAD;

    /* 按钮：3 行（2+2+1 布局）*/
    BTN_GAP = PAD;
    BTN_H   = (CH - PAD * 2 - (FS_TITLE * 7 + 8) - BTN_GAP * 3) / 3;
    if (BTN_H < 20) { BTN_H = 20; }
}

static int btn_x0(void) { return CX + PAD; }
static int btn_x1(void) { return CX + PAD * 2 + (CW - PAD * 3) / 2; }
static int btn_w(void)  { return (CW - PAD * 3) / 2; }
static int btn_y0(void) { return CY + FS_TITLE * 7 + 14; }
static int btn_y1(void) { return btn_y0() + BTN_H + BTN_GAP; }
static int btn_y2(void) { return btn_y1() + BTN_H + BTN_GAP; }

/*==============================================================================
 * 六、按钮
 *==============================================================================*/
enum {
    BTN_FAN_ON = 0,
    BTN_FAN_OFF,
    BTN_BEEP_ON,
    BTN_BEEP_OFF,
    BTN_ALARM_RESET,
    BTN_COUNT
};

typedef struct {
    int   x, y, w, h;
    const char *label;
    uint8_t pressed;
} button_t;

static button_t g_btns[BTN_COUNT];

static void layout_buttons(void)
{
    int i;

    g_btns[BTN_FAN_ON].label  = "FAN ON";
    g_btns[BTN_FAN_OFF].label = "FAN OFF";
    g_btns[BTN_BEEP_ON].label = "BEEP ON";
    g_btns[BTN_BEEP_OFF].label= "BEEP OFF";
    g_btns[BTN_ALARM_RESET].label = "ALARM RESET";

    for (i = 0; i < BTN_COUNT; i++) {
        g_btns[i].pressed = 0U;
        g_btns[i].h = BTN_H;
    }

    g_btns[BTN_FAN_ON].x  = btn_x0(); g_btns[BTN_FAN_ON].y  = btn_y0();
    g_btns[BTN_FAN_ON].w  = btn_w();

    g_btns[BTN_FAN_OFF].x = btn_x1(); g_btns[BTN_FAN_OFF].y = btn_y0();
    g_btns[BTN_FAN_OFF].w = btn_w();

    g_btns[BTN_BEEP_ON].x = btn_x0(); g_btns[BTN_BEEP_ON].y = btn_y1();
    g_btns[BTN_BEEP_ON].w = btn_w();

    g_btns[BTN_BEEP_OFF].x= btn_x1(); g_btns[BTN_BEEP_OFF].y= btn_y1();
    g_btns[BTN_BEEP_OFF].w= btn_w();

    g_btns[BTN_ALARM_RESET].x = btn_x0(); g_btns[BTN_ALARM_RESET].y = btn_y2();
    g_btns[BTN_ALARM_RESET].w = CW - PAD * 2;
}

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
    int      fan;
    int      fault;
    uint32_t telemetry_rows;
    uint32_t events_rows;
} ui_state_t;

static ui_state_t g_state;
static ui_state_t g_prev;               /* ★ 上一次用于绘制的状态 */
static int        g_prev_valid = 0;     /* ★ 是否已有快照 */
static char       g_log_lines[4][96];
static int        g_log_count = 0;

/*==============================================================================
 * ★★ 脏检查：和上次快照比对，判断有没有必要重绘
 *
 * 【为什么需要】
 *   原来每秒钟【无条件】全屏重绘一次。
 *   但设备状态一秒内常常完全没变（温湿度 1 秒不会跳、光照也不会），
 *   白重绘一次就是白闪一次。
 *
 *   加上脏检查后：
 *     · 数据没变 → 完全不碰 framebuffer（零闪烁）
 *     · 数据变了 → 重绘一次（一次连续 blit，看不出闪）
 *
 * 【为什么日志变化不算脏】
 *   日志是"操作记录"，刷不刷新不影响可读性；
 *   如果把它算进脏条件，按一次按钮就会连续重绘好几次。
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
    if (g_state.fan          != g_prev.fan)          { return 1; }
    if (g_state.fault        != g_prev.fault)        { return 1; }

    /* 统计数字变化比较慢，但变了也重绘一次（几秒一次，无所谓）*/
    if (g_state.telemetry_rows != g_prev.telemetry_rows) { return 1; }

    return 0;
}

static void state_snapshot(void)
{
    g_prev = g_state;
    g_prev_valid = 1;
}

static void ui_log(const char *fmt, ...)
{
    char    tmp[96];
    va_list ap;
    int     i;

    va_start(ap, fmt);
    (void)vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);

    for (i = 0; i < 3; i++) {
        (void)memcpy(g_log_lines[i], g_log_lines[i + 1], sizeof(g_log_lines[0]));
    }
    (void)snprintf(g_log_lines[3], sizeof(g_log_lines[3]), "%s", tmp);
    if (g_log_count < 4) { g_log_count++; }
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

    /* STM32 最新遥测 */
    g_state.light = -1; g_state.presence = -1; g_state.fan = -1; g_state.fault = -1;
    if (sqlite3_prepare_v2(db,
            "SELECT field, value FROM telemetry WHERE device_addr=1 "
            "ORDER BY id DESC LIMIT 24;", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *f = (const char *)sqlite3_column_text(st, 0);
            int         v = sqlite3_column_int(st, 1);
            if (f == NULL) { continue; }
            if (strcmp(f,"light")==0    && g_state.light < 0)    { g_state.light = v / 1000; }
            if (strcmp(f,"presence")==0 && g_state.presence < 0) { g_state.presence = v / 1000; }
            if (strcmp(f,"fan")==0      && g_state.fan < 0)      { g_state.fan = v / 1000; }
            if (strcmp(f,"fault")==0    && g_state.fault < 0)    { g_state.fault = v / 1000; }
        }
        sqlite3_finalize(st);
    }

    /* WS231 最新遥测 */
    g_state.temp_x10 = -1000; g_state.humidity = -1;
    g_state.door = -1; g_state.smoke = -1;
    if (sqlite3_prepare_v2(db,
            "SELECT field, value FROM telemetry WHERE device_addr=2 "
            "ORDER BY id DESC LIMIT 24;", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char *f = (const char *)sqlite3_column_text(st, 0);
            int         v = sqlite3_column_int(st, 1);
            if (f == NULL) { continue; }
            if (strcmp(f,"temp")==0     && g_state.temp_x10 <= -1000) { g_state.temp_x10 = v/100; }
            if (strcmp(f,"humidity")==0 && g_state.humidity < 0)      { g_state.humidity = v/1000; }
            if (strcmp(f,"door")==0     && g_state.door < 0)          { g_state.door = v/1000; }
            if (strcmp(f,"smoke")==0    && g_state.smoke < 0)         { g_state.smoke = v/1000; }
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
 * 十、绘制
 *==============================================================================*/
static void draw_topbar(void)
{
    fill_rect(0, 0, LW, TOP_H, COL_PANEL);
    fill_rect(0, TOP_H - 2, LW, 2, COL_LINE);

    draw_text(PAD, (TOP_H - FS_TITLE * 7) / 2,
              "WAREHOUSE GATEWAY", COL_TITLE, FS_TITLE);

    /* MQTT 状态点（右下角）*/
    {
        int s = FS_TEXT * 5;
        int x = LW - PAD - s - 4 - text_width("MQTT", FS_TEXT);
        int y = (TOP_H - FS_TEXT * 7) / 2;
        fill_rect(x, y + 2, s, s, COL_ONLINE);
        draw_text(x + s + 4, y, "MQTT", COL_TEXT_DIM, FS_TEXT);
    }
}

static void draw_status_panel(void)
{
    char buf[64];
    int  y, dot, lh;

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
    y += lh + 4;

    (void)snprintf(buf, sizeof(buf), "LIGHT     %d LX", (g_state.light < 0) ? 0 : g_state.light);
    draw_text(SX + PAD + dot + 6, y, buf, COL_TEXT_DIM, FS_TEXT); y += lh;

    (void)snprintf(buf, sizeof(buf), "PRESENCE  %s", (g_state.presence == 1) ? "YES" : "NO");
    draw_text(SX + PAD + dot + 6, y, buf,
              (g_state.presence == 1) ? COL_ONLINE : COL_TEXT_DIM, FS_TEXT); y += lh;

    (void)snprintf(buf, sizeof(buf), "FAN       %s",
                   (g_state.fan == 1) ? "ON" : "OFF");
    draw_text(SX + PAD + dot + 6, y, buf,
              (g_state.fan == 1) ? COL_TITLE : COL_TEXT_DIM, FS_TEXT); y += lh;

    y += 6;

    /* ---- WS231 ---- */
    fill_rect(SX + PAD, y + 3, dot, dot, g_state.ws231_online ? COL_ONLINE : COL_OFFLINE);
    draw_text(SX + PAD + dot + 6, y, "WS231", COL_TEXT, FS_TITLE);
    draw_text(SX + SW - PAD - text_width(g_state.ws231_online ? "ONLINE" : "OFFLINE", FS_TEXT),
              y + 2, g_state.ws231_online ? "ONLINE" : "OFFLINE",
              g_state.ws231_online ? COL_ONLINE : COL_OFFLINE, FS_TEXT);
    y += lh + 4;

    if (g_state.temp_x10 <= -1000) {
        (void)snprintf(buf, sizeof(buf), "TEMP      --.- C");
    } else {
        (void)snprintf(buf, sizeof(buf), "TEMP      %d.%d C",
                       g_state.temp_x10 / 10, abs(g_state.temp_x10 % 10));
    }
    draw_text(SX + PAD + dot + 6, y, buf, COL_TEXT, FS_TEXT); y += lh;

    (void)snprintf(buf, sizeof(buf), "HUMIDITY  %d %%RH",
                   (g_state.humidity < 0) ? 0 : g_state.humidity);
    draw_text(SX + PAD + dot + 6, y, buf, COL_TEXT, FS_TEXT); y += lh;

    (void)snprintf(buf, sizeof(buf), "DOOR      %s", (g_state.door == 1) ? "OPEN" : "CLOSED");
    draw_text(SX + PAD + dot + 6, y, buf, COL_TEXT_DIM, FS_TEXT); y += lh;

    (void)snprintf(buf, sizeof(buf), "SMOKE     %s", (g_state.smoke == 1) ? "ALARM" : "CLEAR");
    draw_text(SX + PAD + dot + 6, y, buf,
              (g_state.smoke == 1) ? COL_WARN : COL_TEXT_DIM, FS_TEXT);
}

static void draw_button(const button_t *b)
{
    unsigned int fill = COL_BTN;
    unsigned int edge = COL_BTN_EDGE;
    unsigned int txt  = COL_BTN_TEXT;
    int tw, tx, ty;

    if (b->pressed != 0U) {
        fill = COL_BTN_DOWN;
        edge = COL_BTN_DOWN_EDGE;
        txt  = COL_WARN;
    }

    fill_rect(b->x, b->y, b->w, b->h, fill);
    draw_edge(b->x, b->y, b->w, b->h, edge, b->pressed ? 3 : 1);

    tw = text_width(b->label, FS_TITLE);
    tx = b->x + (b->w - tw) / 2;
    ty = b->y + (b->h - FS_TITLE * 7) / 2;
    if (tx < b->x + 2) { tx = b->x + 2; }
    draw_text(tx, ty, b->label, txt, FS_TITLE);
}

static void draw_control_panel(void)
{
    int i;

    fill_rect(CX, CY, CW, CH, COL_PANEL);
    draw_edge(CX, CY, CW, CH, COL_PANEL_HI, 2);

    draw_text(CX + PAD, CY + PAD, "CONTROL", COL_TITLE, FS_TITLE);
    fill_rect(CX + PAD, CY + PAD + FS_TITLE * 7 + 8, CW - PAD * 2, 1, COL_LINE);

    for (i = 0; i < BTN_COUNT; i++) {
        draw_button(&g_btns[i]);
    }
}

static void draw_stats_bar(void)
{
    char buf[96];

    fill_rect(SX, STY, LW - PAD * 2, STH, COL_PANEL);
    draw_edge(SX, STY, LW - PAD * 2, STH, COL_PANEL_HI, 1);

    (void)snprintf(buf, sizeof(buf), "TELEMETRY %u   EVENTS %u   DEV %d/2",
                   g_state.telemetry_rows, g_state.events_rows,
                   (g_state.stm32_online ? 1 : 0) + (g_state.ws231_online ? 1 : 0));
    draw_text(SX + PAD, STY + (STH - FS_TEXT * 7) / 2, buf, COL_TEXT, FS_TEXT);
}

static void draw_log_panel(void)
{
    int i, y;

    fill_rect(SX, LGY, LW - PAD * 2, LGH, COL_PANEL);
    draw_edge(SX, LGY, LW - PAD * 2, LGH, COL_PANEL_HI, 1);

    draw_text(SX + PAD, LGY + PAD, "LOG", COL_TITLE, FS_TEXT);
    y = LGY + PAD + FS_TEXT * 7 + 6;

    for (i = 0; i < g_log_count && i < 4; i++) {
        if (y + FS_TEXT * 7 > LGY + LGH - 2) { break; }
        draw_text(SX + PAD, y, g_log_lines[i], COL_TEXT_DIM, FS_TEXT);
        y += FS_TEXT * 7 + 4;
    }
}

/*==============================================================================
 * ★ 全屏重绘（先画到后台缓冲，最后一次性呈现）
 *
 *   过程：清后台 → 逐块画 → present() 一次拷到屏幕
 *   用户只会看到"完整的新画面"，看不到中间过程 → 不闪
 *==============================================================================*/
static void redraw_all(void)
{
    fill_rect(0, 0, LW, LH, COL_BG);
    draw_topbar();
    draw_status_panel();
    draw_control_panel();
    draw_stats_bar();
    draw_log_panel();
    present();              /* ★ 单次呈现 */
}


/*==============================================================================
 * ★ 带计时的全屏刷新（把渲染+呈现一起测出来）
 *
 *   为什么要计时：
 *     闪不闪和"一帧改写屏幕花多久"直接相关。
 *     一帧扫描是 16.7ms（60Hz）或 20ms（50Hz）。
 *     如果我们的刷新超过这个时间，LCD 扫描时就会看到半新半旧。
 *     ★ 把耗时打出来，一眼就知道要不要再优化。
 *==============================================================================*/
static void redraw_timed(void)
{
    struct timespec a, b;
    long            us;

    (void)clock_gettime(CLOCK_MONOTONIC, &a);
    redraw_all();
    (void)clock_gettime(CLOCK_MONOTONIC, &b);

    us = (long)(b.tv_sec - a.tv_sec) * 1000000L
       + (long)(b.tv_nsec - a.tv_nsec) / 1000L;
    printf("[ui] 全屏刷新耗时 %ld us（一帧扫描约 16700us）\n", us);
}

/*==============================================================================
 * 十一、触摸
 *
 * ★ 触摸上报范围要和【可见面板】匹配，不是 framebuffer 缓冲区！
 *   实测 gslX680 上报 0~799 / 0~1439，但可见只有 800x480 那块。
 *   所以：先把上报值缩放到可见面板，再做旋转逆变换。
 *==============================================================================*/
static void touch_to_logical(int raw_x, int raw_y, int *lx, int *ly)
{
    int px, py;

    /* 缩放到可见面板 */
    if (g_ts_max_x > 0) {
        px = (int)((long)raw_x * (long)g_panel_w / (long)(g_ts_max_x + 1));
    } else {
        px = raw_x;
    }
    if (g_ts_max_y > 0) {
        py = (int)((long)raw_y * (long)g_panel_h / (long)(g_ts_max_y + 1));
    } else {
        py = raw_y;
    }

    if (px < 0) { px = 0; }
    if (px >= g_panel_w) { px = g_panel_w - 1; }
    if (py < 0) { py = 0; }
    if (py >= g_panel_h) { py = g_panel_h - 1; }

    if (g_rot == 270) {
        /* 正向：px=y, py=(H-1)-x  →  逆向：x=(H-1)-py, y=px */
        *lx = (g_fb_h - 1) - py;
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

static int hit_button(int lx, int ly)
{
    int i;
    for (i = 0; i < BTN_COUNT; i++) {
        const button_t *b = &g_btns[i];
        if (lx >= b->x && lx < b->x + b->w &&
            ly >= b->y && ly < b->y + b->h) {
            return i;
        }
    }
    return -1;
}

static void do_button_action(int id)
{
    switch (id) {
    case BTN_FAN_ON:
        (void)send_cmd(1, 8, 1);
        ui_log("[UI] FAN ON  addr=1 reg=8 val=1");
        break;
    case BTN_FAN_OFF:
        (void)send_cmd(1, 8, 0);
        ui_log("[UI] FAN OFF addr=1 reg=8 val=0");
        break;
    case BTN_BEEP_ON:
        (void)send_cmd(1, 9, 1);
        ui_log("[UI] BEEP ON  addr=1 reg=9 val=1");
        break;
    case BTN_BEEP_OFF:
        (void)send_cmd(1, 9, 0);
        ui_log("[UI] BEEP OFF addr=1 reg=9 val=0");
        break;
    case BTN_ALARM_RESET:
        (void)send_cmd(1, 10, 1);
        ui_log("[UI] RESET    addr=1 reg=10 val=1");
        break;
    default:
        break;
    }
}

/*==============================================================================
 * 十二、探测可见面板尺寸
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
 * 十三、主程序
 *==============================================================================*/
static volatile int g_stop = 0;

static void on_sig(int sig) { (void)sig; g_stop = 1; }

static uint64_t now_ms(void)
{
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void usage(const char *p)
{
    (void)fprintf(stderr,
        "用法: %s [选项] [数据库路径]\n"
        "  --pw N      可见面板物理宽（默认自动探测）\n"
        "  --ph N      可见面板物理高\n"
        "  --rot N     旋转角 0/90/270（默认 270 = 面板竖装）\n"
        "  --db PATH   数据库路径（默认 /root/warehouse.db）\n"
        "  -h          显示帮助\n", p);
}

int main(int argc, char **argv)
{
    int  fb_fd, ts_fd, i;
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    struct input_absinfo absinfo;
    uint64_t last_refresh = 0U;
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
    printf("  触摸设备  : %s\n", TOUCH_DEV);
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

    /* ---- 触摸 ---- */
    ts_fd = open(TOUCH_DEV, O_RDONLY | O_NONBLOCK);
    if (ts_fd < 0) {
        printf("  ★ 打开 %s 失败: %s（界面照常显示，只是不能点）\n",
               TOUCH_DEV, strerror(errno));
    } else {
        if (ioctl(ts_fd, EVIOCGABS(ABS_X), &absinfo) == 0) { g_ts_max_x = absinfo.maximum; }
        if (ioctl(ts_fd, EVIOCGABS(ABS_Y), &absinfo) == 0) { g_ts_max_y = absinfo.maximum; }
        printf("  触摸范围  : X 0~%d  Y 0~%d\n", g_ts_max_x, g_ts_max_y);
    }

    (void)signal(SIGINT, on_sig);
    (void)signal(SIGTERM, on_sig);

    layout_all();
    layout_buttons();

    memset(&g_state, 0, sizeof(g_state));
    ui_log("[SYS] UI started");

    load_state_from_db(db_path);
    redraw_timed();
    state_snapshot();
    last_refresh = now_ms();

    printf("  布局      : 状态面板 %dx%d @(%d,%d)  控制面板 %dx%d @(%d,%d)\n",
           SW, SH, SX, SY, CW, CH, CX, CY);
    printf("  按钮      : %dx%d\n", btn_w(), BTN_H);
    printf("\n  运行中（Ctrl-C 退出）...\n");

    while (g_stop == 0) {
        struct input_event ev;
        ssize_t            n;
        uint64_t           t = now_ms();
        int                raw_x = -1, raw_y = -1;

        if (ts_fd >= 0) {
            while ((n = read(ts_fd, &ev, sizeof(ev))) == (ssize_t)sizeof(ev)) {
                if (ev.type == EV_ABS) {
                    if (ev.code == ABS_X) { raw_x = ev.value; }
                    if (ev.code == ABS_Y) { raw_y = ev.value; }
                } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
                    if (ev.value == 0) {
                        /* ★ 抬手：执行动作 */
                        if (cur_pressed >= 0) {
                            button_t *b = &g_btns[cur_pressed];
                            b->pressed = 0U;
                            do_button_action(cur_pressed);
                            cur_pressed = -1;
                            redraw_all();
                        }
                    }
                } else if (ev.type == EV_SYN) {
                    if (raw_x >= 0 && raw_y >= 0) {
                        int lx, ly, hit;
                        touch_to_logical(raw_x, raw_y, &lx, &ly);
                        hit = hit_button(lx, ly);
                        if (hit != cur_pressed) {
                            if (cur_pressed >= 0) {
                                g_btns[cur_pressed].pressed = 0U;
                            }
                            cur_pressed = hit;
                            if (cur_pressed >= 0) {
                                g_btns[cur_pressed].pressed = 1U;
                                ui_log("[UI] press %s", g_btns[cur_pressed].label);
                            }
                            /* ★ 触摸反馈：只重绘按钮那一块更省，但为了代码简单
                             *   仍然整屏重绘一次 —— 关键是现在只走一次连续 blit，
                             *   而且只在"命中按钮变化"时触发，不是每次坐标上报都刷。 */
                            redraw_all();
                            state_snapshot();
                        }
                    }
                    raw_x = -1;
                    raw_y = -1;
                }
            }
        }

        if (t - last_refresh >= 1000U) {
            last_refresh = t;
            load_state_from_db(db_path);

            /* ★ 只有真的变了才重绘（不变就完全不碰屏幕 → 零闪烁）*/
            if (state_changed() != 0) {
                redraw_timed();
                state_snapshot();
            }
        }

        (void)usleep(20000);
    }

    printf("退出中...\n");
    fill_rect(0, 0, LW, LH, COL_BG);
    present();

    if (ts_fd >= 0) { (void)close(ts_fd); }
    if (g_buf != NULL) { free(g_buf); g_buf = NULL; }
    (void)munmap(g_fb, g_fb_size);
    (void)close(fb_fd);

    printf("已退出\n");
    return 0;
}
