# tools/ui —— 触摸屏控制面板（GEC6818）

板上跑的 v4 三栏版（顶栏 + 左栏设备状态 + 右栏 AI 报告 + 底部 4 个按钮）。
本目录是它的完整源码，编译产物 `warehouse_ui` 也在里面。

## 编译

```bash
# 在 Ubuntu 上（不能是 Windows）
sudo apt install -y gcc-arm-linux-gnueabi
cd <仓库根>
bash 02_软件代码/tools/ui/build.sh
```

产物 `warehouse_ui` = ELF 32-bit ARM、静态链接。

## ★ 两个必须自备的外部依赖（体积太大，故意不入库）

| 依赖 | 放哪 | 说明 |
|---|---|---|
| `sqlite3.c` 或 `libsqlite3.a` | 本目录 | sqlite amalgamation。没有 .a 时 build.sh 会用它现场编 |
| `simfang.ttf`（仿宋） | 本目录（编译期不用，**板上运行期用**） | 中文全靠它渲染，漏了就是满屏方块 |

板子上要一起拷：

```bash
wget -O /root/warehouse/warehouse_ui  http://192.168.137.1:8000/warehouse_ui_build/warehouse_ui
wget -O /root/warehouse/simfang.ttf   http://192.168.137.1:8000/warehouse_ui_build/simfang.ttf
chmod +x /root/warehouse/warehouse_ui
killall warehouse_ui; cd /root/warehouse && ./warehouse_ui --db /tmp/warehouse.db --pw 800 --ph 480 --rot 0 &
```

## 文件说明

| 文件 | 作用 |
|---|---|
| `warehouse_ui.c` | 全部界面逻辑（三栏布局、触摸、Framebuffer 绘制、中文排版） |
| `font.c/.h` | 字库封装（`fontLoad` / `fontSetSize` / `fontPrint`） |
| `truetype.c/.h` | stb_truetype 本体（课程实验 9_字库使用 的那套） |
| `cmd_socket.h` | 与网关的 Unix socket 协议定义 |
| `build.sh` | 交叉编译脚本 |

## 两个踩过的坑（都写进代码注释了）

1. **`font.o` / `truetype.o` 必须和主程序用完全相同的 `-march/-mfpu/-mfloat-abi`**
   （`-march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=soft`）。混合软/硬浮点编出来的程序
   不一定报错，但字会画到错误位置、甚至整屏花掉，极难查。
2. **中文字宽不能用「中文 2 单位 / ASCII 1 单位」去估算**。真实 advance 取整后偏宽，
   累积十几像素就顶出面板，`fontPrint` 会自己再折一次行，多出来的那截被 `draw_cjk`
   整段丢弃 —— 表现是「行尾整字消失」。现在用 `cjk_text_px()` 按与 `fontPrint`
   完全相同的度量实测宽度，再循环重排。
