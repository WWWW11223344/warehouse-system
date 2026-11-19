# apps/bootloader/ · 二阶段（固件在线升级 · Step 5 已实现）

本目录是**完全独立的 Bootloader 工程**，它只做两件事：

1. 上电检查参数区与 A 区是否可运行
2. 跳到 `0x08020000` 的 App

搬运升级（B区→A区）在 Step 5 加入。

## 与 App 工程的关系

| | bootloader.uvprojx | FreeRTOS.uvprojx |
|---|---|---|
| 链接地址 | `0x08000000` | `0x08020000` |
| 大小上限 | 64 KB | 256 KB |
| 输出目录 | `build/boot/obj/` | `build/obj/` |
| `VECT_TAB_OFFSET` | **不定义**（默认 0x00） | `0x00020000` |
| 看门狗 | **不启用** | 启用（2000ms） |
| 入口 | `main()` | `main()` |

**为什么两个工程可以共用源码**：`bsp_flash.c` / `crc32.c` / `fw_image.c` /
`bsp_clock.c` / `bsp_uart.c` 都通过 `#ifndef` 或参数化做到与地址无关。

## 为什么输出目录必须分开

两个工程如果都写 `build/obj/`，同名的 `.o`（`bsp_flash.o`、`crc32.o`、
`system_stm32f4xx.o`…）会互相覆盖，导致**鬼一样的重编译和链接错误**。
所以 Bootloader 用 `build/boot/obj/`。

## 为什么不开看门狗

Step 5 搬运时要擦 A 区两个 128KB 扇区 ≈ **2.2 秒**（实测）。
擦除期间 Flash 控制器阻塞 AHB 总线，CPU 取指停顿 → **喂不了狗**，
而 IWDG 跑在独立 LSI 振荡器上照样倒数 → 2 秒超时复位 → 升级永远失败。

Bootloader 生命周期只有几十毫秒（跳转前），卡死了重新上电即可恢复，
不需要看门狗。**App 里的看门狗保持原样，不受影响。**

## 什么时候擦除 A 区（Step 5 注意）

擦 1 个 128KB 扇区 ≈ 1.1 秒 < 2.0 秒超时 → 单扇区安全。
**绝对不能连续擦 2 个扇区而不喂狗**。正确写法：

```
擦 S5  → 喂狗 → 擦 S6 → 喂狗
```

如果将来一定要在 App 里擦，给 `bsp_flash` 加一个喂狗钩子：

```c
typedef void (*bsp_flash_feed_fn)(void);
void bsp_flash_set_feed_hook(bsp_flash_feed_fn fn);   /* Bootloader 里传 NULL */
```
