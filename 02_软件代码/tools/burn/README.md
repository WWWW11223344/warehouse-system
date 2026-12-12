# tools/burn —— J-Link 烧录脚本

板子分区：**bootloader 在 `0x08000000`**，**app 在 `0x08020000`**（槽 256 KB = 扇区 5），
`0x08010000` 是参数区（别碰）。

## 用法

```bat
:: 把需要的 .bin 放在同一目录，然后
"C:\Program Files\SEGGER\JLink\JLink.exe" -CommanderScript burn_sim0.jlink
:: 本机实际路径： E:\Keil_v5\ARM\Segger\JLink.exe  (V4.96d)
```

## ★★ 烧录铁律（08-12 全片擦除事故换来的）

1. **烧 app 只用 `loadbin` / `loadfile` + `verifybin`，绝不加 `erase`。**
   J-Link Commander 的 `erase` 是**全片擦除**，会把 bootloader 一起擦掉，
   板子直接不启动（当时是拿 `bootloader.hex` 回烧才救回来）。
2. 看到日志里 `Erase:` 超过 3 秒要立刻警觉 —— 那不是在擦一个扇区。
3. `savebin` 先备份，再写。脚本里都已包含。
4. `g` 在 V4.96d 会报 `Unknown command`，正常；`r` 复位即可。
5. **脚本必须是 LF 行尾 + 正斜杠路径**，CRLF 的 `\r` 会被吃进命令。

## 各脚本

| 脚本 | 用途 |
|---|---|
| `burn_sim0.jlink` | **当前线上版本**：`SENSOR_SIM_FALLBACK=0`（关闭模拟兜底），先备份 app 区到 `app_before_sim0.bin` |
| `burn_real_beep.jlink` | 真值 + 蜂鸣器提示音 |
| `burn_beep.jlink` / `burn_mute.jlink` | 演示用：带提示音 / 静音 |
| `burn_sim_on.jlink` / `burn_sim_off.jlink` | 早期模拟兜底开关 |
| `burn_th1500.jlink` | MQ-2 阈值改 1500 那版 |
| `_rd.jlink` | 只读不写的探测脚本 |
