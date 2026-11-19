/*==============================================================================
 * fb_probe.c —— GEC6818 屏幕探测工具（确定横屏旋转方向）
 *
 * 作用：在屏幕上画四个不同颜色的角标 + 边框，并打印 framebuffer 真实参数。
 *      根据实物屏幕上【颜色出现在哪个角】判断该旋转 90° 还是 270°。
 *
 * 编译（Ubuntu 交叉编译）：
 *   arm-linux-gnueabi-gcc -O2 -static -o fb_probe fb_probe.c
 *
 * 用法（板子上）：
 *   ./fb_probe             # 画标记，然后等 15 秒
 *   ./fb_probe 0           # 一直显示，Ctrl-C 退出
 *   ./fb_probe 15 90       # 15 秒，并尝试按 90° 旋转绘制
 *   ./fb_probe 15 270      # 15 秒，按 270° 旋转绘制
 *
 * 【为什么需要它】
 *   /sys/class/graphics/fb0/virtual_size 报的是 800,1440（竖屏），
 *   但开发板实物屏幕是横着装的。写入 framebuffer 时到底要不要旋转、
 *   往哪个方向转，靠猜很容易错 —— 画个角标一看就知道。
 *==============================================================================*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>

/*==============================================================================
 * 颜色（ARGB / xRGB8888：低 3 字节是 BGR）
 *==============================================================================*/
#define C_RED     0x00FF0000u
#define C_GREEN   0x0000FF00u
#define C_BLUE    0x000000FFu
#define C_YELLOW  0x00FFFF00u
#define C_WHITE   0x00FFFFFFu
#define C_BLACK   0x00000000u
#define C_GRAY    0x00808080u

static unsigned char *g_fb   = NULL;
static unsigned long  g_fbsz = 0;
static int            g_w    = 0;      /* framebuffer 物理宽度 */
static int            g_h    = 0;      /* framebuffer 物理高度 */
static int            g_bpp  = 0;
static long           g_line = 0;      /* stride（一行多少字节）*/
static int            g_rot  = 0;      /* 0 / 90 / 270 */

/* 逻辑屏幕尺寸（旋转后对外的坐标系）*/
static int LW = 0;
static int LH = 0;

/*==============================================================================
 * 单像素写（带旋转）
 *
 *   rot=0   : 不旋转，直接用物理坐标
 *   rot=90  : 逻辑坐标顺时针转 90° 画到物理屏
 *   rot=270 : 逻辑坐标逆时针转 90° 画到物理屏
 *==============================================================================*/
static void put_px(int x, int y, unsigned int color)
{
    int px, py;

    if (x < 0 || y < 0 || x >= LW || y >= LH) {
        return;
    }

    if (g_rot == 90) {
        /* 顺时针 90°：逻辑 (x,y) -> 物理 (g_w-1-y, x) */
        px = g_w - 1 - y;
        py = x;
    } else if (g_rot == 270) {
        /* 逆时针 90°：逻辑 (x,y) -> 物理 (y, g_h-1-x) */
        px = y;
        py = g_h - 1 - x;
    } else {
        px = x;
        py = y;
    }

    if (px < 0 || py < 0 || px >= g_w || py >= g_h) {
        return;
    }

    unsigned char *p = g_fb + (unsigned long)py * (unsigned long)g_line
                            + (unsigned long)px * (g_bpp / 8);
    p[0] = (unsigned char)(color & 0xFFu);         /* B */
    p[1] = (unsigned char)((color >> 8) & 0xFFu);  /* G */
    p[2] = (unsigned char)((color >> 16) & 0xFFu); /* R */
    if (g_bpp == 32) {
        p[3] = 0x00;
    }
}

static void fill_rect(int x, int y, int w, int h, unsigned int color)
{
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            put_px(x + i, y + j, color);
        }
    }
}

static void clear_screen(unsigned int color)
{
    fill_rect(0, 0, LW, LH, color);
}

/*==============================================================================
 * 5x7 点阵字体（只需要数字和大写字母）
 *==============================================================================*/
static const unsigned char FONT5X7[][5] = {
    /* '0' */ {0x3E,0x51,0x49,0x45,0x3E},
    /* '1' */ {0x00,0x42,0x7F,0x40,0x00},
    /* '2' */ {0x42,0x61,0x51,0x49,0x46},
    /* '3' */ {0x21,0x41,0x45,0x4B,0x31},
    /* '4' */ {0x18,0x14,0x12,0x7F,0x10},
    /* '5' */ {0x27,0x45,0x45,0x45,0x39},
    /* '6' */ {0x3C,0x4A,0x49,0x49,0x30},
    /* '7' */ {0x01,0x71,0x09,0x05,0x03},
    /* '8' */ {0x36,0x49,0x49,0x49,0x36},
    /* '9' */ {0x06,0x49,0x49,0x29,0x1E},
    /* 'A' */ {0x7E,0x11,0x11,0x11,0x7E},
    /* 'B' */ {0x7F,0x49,0x49,0x49,0x36},
    /* 'C' */ {0x3E,0x41,0x41,0x41,0x22},
    /* 'D' */ {0x7F,0x41,0x41,0x22,0x1C},
    /* 'E' */ {0x7F,0x49,0x49,0x49,0x41},
    /* 'F' */ {0x7F,0x09,0x09,0x09,0x01},
    /* 'G' */ {0x3E,0x41,0x49,0x49,0x7A},
    /* 'H' */ {0x7F,0x08,0x08,0x08,0x7F},
    /* 'I' */ {0x00,0x41,0x7F,0x41,0x00},
    /* 'J' */ {0x20,0x40,0x41,0x3F,0x01},
    /* 'K' */ {0x7F,0x08,0x14,0x22,0x41},
    /* 'L' */ {0x7F,0x40,0x40,0x40,0x40},
    /* 'M' */ {0x7F,0x02,0x0C,0x02,0x7F},
    /* 'N' */ {0x7F,0x04,0x08,0x10,0x7F},
    /* 'O' */ {0x3E,0x41,0x41,0x41,0x3E},
    /* 'P' */ {0x7F,0x09,0x09,0x09,0x06},
    /* 'Q' */ {0x3E,0x41,0x51,0x21,0x5E},
    /* 'R' */ {0x7F,0x09,0x19,0x29,0x46},
    /* 'S' */ {0x46,0x49,0x49,0x49,0x31},
    /* 'T' */ {0x01,0x01,0x7F,0x01,0x01},
    /* 'U' */ {0x3F,0x40,0x40,0x40,0x3F},
    /* 'V' */ {0x1F,0x20,0x40,0x20,0x1F},
    /* 'W' */ {0x3F,0x40,0x38,0x40,0x3F},
    /* 'X' */ {0x63,0x14,0x08,0x14,0x63},
    /* 'Y' */ {0x07,0x08,0x70,0x08,0x07},
    /* 'Z' */ {0x61,0x51,0x49,0x45,0x43},
    /* ' ' */ {0x00,0x00,0x00,0x00,0x00},
    /* '.' */ {0x00,0x60,0x60,0x00,0x00},
    /* '-' */ {0x08,0x08,0x08,0x08,0x08},
    /* ':' */ {0x00,0x36,0x36,0x00,0x00},
    /* '/' */ {0x20,0x10,0x08,0x04,0x02},
};

static const unsigned char *glyph(char c)
{
    if (c >= '0' && c <= '9') { return FONT5X7[c - '0']; }
    if (c >= 'A' && c <= 'Z') { return FONT5X7[10 + (c - 'A')]; }
    switch (c) {
    case ' ':  return FONT5X7[36];
    case '.':  return FONT5X7[37];
    case '-':  return FONT5X7[38];
    case ':':  return FONT5X7[39];
    case '/':  return FONT5X7[40];
    default:   return FONT5X7[36];
    }
}

/* scale 倍放大绘制一个字符 */
static void draw_char(int x, int y, char c, unsigned int color, int scale)
{
    const unsigned char *g = glyph(c);
    for (int col = 0; col < 5; col++) {
        for (int row = 0; row < 7; row++) {
            if (g[col] & (1u << row)) {
                fill_rect(x + col * scale, y + row * scale, scale, scale, color);
            }
        }
    }
}

static void draw_str(int x, int y, const char *s, unsigned int color, int scale)
{
    while (*s != '\0') {
        draw_char(x, y, *s, color, scale);
        x += 6 * scale;
        s++;
    }
}

/*==============================================================================
 * 主程序
 *==============================================================================*/
int main(int argc, char **argv)
{
    int   fd;
    int   hold_sec = 15;
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;

    if (argc >= 2) { hold_sec = atoi(argv[1]); }
    if (argc >= 3) { g_rot = atoi(argv[2]); }
    if (g_rot != 0 && g_rot != 90 && g_rot != 270) {
        printf("警告：旋转角只支持 0 / 90 / 270，改用 0\n");
        g_rot = 0;
    }

    fd = open("/dev/fb0", O_RDWR);
    if (fd < 0) {
        perror("打开 /dev/fb0 失败");
        return 1;
    }

    if (ioctl(fd, FBIOGET_VSCREENINFO, &var) < 0) {
        perror("FBIOGET_VSCREENINFO 失败");
        close(fd);
        return 1;
    }
    if (ioctl(fd, FBIOGET_FSCREENINFO, &fix) < 0) {
        perror("FBIOGET_FSCREENINFO 失败");
        close(fd);
        return 1;
    }

    g_w    = (int)var.xres;
    g_h    = (int)var.yres;
    g_bpp  = (int)var.bits_per_pixel;
    g_line = (long)fix.line_length;

    printf("========================================\n");
    printf(" framebuffer 参数\n");
    printf("========================================\n");
    printf("  xres           = %u\n", var.xres);
    printf("  yres           = %u\n", var.yres);
    printf("  xres_virtual   = %u\n", var.xres_virtual);
    printf("  yres_virtual   = %u\n", var.yres_virtual);
    printf("  xoffset        = %u\n", var.xoffset);
    printf("  yoffset        = %u\n", var.yoffset);
    printf("  bits_per_pixel = %u\n", var.bits_per_pixel);
    printf("  line_length    = %u   (stride)\n", fix.line_length);
    printf("  smem_len       = %u\n", fix.smem_len);
    printf("  rotate         = %u\n", var.rotate);
    printf("  width/height   = %u mm / %u mm\n", var.width, var.height);
    printf("\n");
    printf("  红(R)\n");
    printf("  绿(G)\n");
    printf("  蓝(B)\n");
    printf("  红偏移=%u 长度=%u\n", var.red.offset,   var.red.length);
    printf("  绿偏移=%u 长度=%u\n", var.green.offset, var.green.length);
    printf("  蓝偏移=%u 长度=%u\n", var.blue.offset,  var.blue.length);
    printf("  透明偏移=%u 长度=%u\n", var.transp.offset, var.transp.length);
    printf("\n");
    printf("========================================\n");
    printf(" 绘制模式：旋转 = %d 度\n", g_rot);
    printf("========================================\n");

    g_fbsz = (unsigned long)fix.line_length * (unsigned long)var.yres_virtual;
    if (g_fbsz == 0UL) {
        g_fbsz = (unsigned long)fix.line_length * (unsigned long)var.yres;
    }

    g_fb = (unsigned char *)mmap(NULL, g_fbsz, PROT_READ | PROT_WRITE,
                                 MAP_SHARED, fd, 0);
    if (g_fb == MAP_FAILED) {
        perror("mmap framebuffer 失败");
        close(fd);
        return 1;
    }

    /* 逻辑尺寸 = 物理尺寸按旋转调整 */
    if (g_rot == 0) {
        LW = g_w;
        LH = g_h;
    } else {
        LW = g_h;
        LH = g_w;
    }

    printf("  物理屏   : %d x %d\n", g_w, g_h);
    printf("  逻辑屏   : %d x %d\n", LW, LH);
    printf("\n");

    /*----------------------------------------------------------------------
     * 绘制：黑色底 + 四角彩色方块 + 边框
     *--------------------------------------------------------------------*/
    clear_screen(C_BLACK);

    /* 白边框，方便看清实际可显示范围 */
    fill_rect(0, 0, LW, 4, C_WHITE);          /* 上 */
    fill_rect(0, LH - 4, LW, 4, C_WHITE);     /* 下 */
    fill_rect(0, 0, 4, LH, C_WHITE);          /* 左 */
    fill_rect(LW - 4, 0, 4, LH, C_WHITE);     /* 右 */

    /* 四角标记：★ 看实物屏幕上哪个角是什么颜色，就知道该用哪个旋转角 */
    int S = 120;
    fill_rect(20,            20,            S, S, C_RED);     /* 左上 红 */
    fill_rect(LW - 20 - S,   20,            S, S, C_GREEN);   /* 右上 绿 */
    fill_rect(20,            LH - 20 - S,   S, S, C_BLUE);    /* 左下 蓝 */
    fill_rect(LW - 20 - S,   LH - 20 - S,   S, S, C_YELLOW);  /* 右下 黄 */

    /* 屏幕中央写文字说明 */
    int cx = LW / 2 - 220;
    int cy = LH / 2 - 60;
    fill_rect(cx - 20, cy - 20, 480, 140, C_GRAY);
    draw_str(cx, cy, "GEC6818", C_WHITE, 4);
    draw_str(cx, cy + 40, "FB PROBE", C_YELLOW, 3);

    char buf[64];
    snprintf(buf, sizeof(buf), "%dX%d R%d", g_w, g_h, g_rot);
    draw_str(cx, cy + 80, buf, C_WHITE, 3);

    /* 屏幕坐标提示 */
    draw_str(30, LH - 60, "LT=RED RT=GREEN", C_WHITE, 2);
    draw_str(30, LH - 30, "LB=BLUE RB=YELLOW", C_WHITE, 2);

    printf("========================================\n");
    printf(" ★ 请对照实物屏幕，看四角颜色：\n");
    printf("========================================\n");
    printf("   程序认为：    左上=红  右上=绿\n");
    printf("                 左下=蓝  右下=黄\n");
    printf("\n");
    printf("   【判读方法】\n");
    printf("     · 如果实物屏幕上颜色位置和上面一致\n");
    printf("         → ★ 当前旋转角 %d 就是对的\n", g_rot);
    printf("     · 如果颜色整体转了一下去（红跑到右上等）\n");
    printf("         → 换另一个角度再试\n");
    printf("\n");
    printf("   建议依次试：0 → 90 → 270\n");
    printf("\n");
    printf("========================================\n");

    if (hold_sec > 0) {
        printf("  显示 %d 秒后退出...\n", hold_sec);
        sleep((unsigned)hold_sec);
    } else {
        printf("  一直显示（Ctrl-C 退出）...\n");
        for (;;) {
            sleep(1);
        }
    }

    munmap(g_fb, g_fbsz);
    close(fd);

    printf("已退出，framebuffer 已恢复给系统\n");
    return 0;
}
