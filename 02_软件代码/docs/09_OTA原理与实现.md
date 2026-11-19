# OTA 固件在线升级 —— 从原理到本项目实现

> 「OTA」听着玄，其实就是**让芯片自己给自己写 Flash**，不用接调试器。
> 真正难的只有三件事：**跳转**、**擦除耗时会撞上看门狗**、**断电了怎么办**。
> 这一篇把三件事讲透，每一条都对照你仓库里的真代码。
>
> 📖 **如果只想先搞懂"整体怎么跑"，直接看下一节「零、三分钟看懂」** —— 一张流程图 + 五个数字 + 术语表。

---

---

## 零、三分钟看懂（先读这一节，后面都是它的展开）

**一句话**：

> **运行中的 App 通过串口收到新固件 → 写进"暂存区 B" → 主动复位 → 上电第一段程序（Bootloader）校验 B 区没问题 → 才搬进"运行区 A" → 跳过去跑新固件。**

**一张图看全流程**：

```mermaid
%%{init: {'theme':'base','themeVariables':{'fontSize':'17px','fontFamily':'微软雅黑'},'flowchart':{'nodeSpacing':30,'rankSpacing':38,'padding':8}}}%%
flowchart TD
    A["App 正常运行中"] --> B["PC 发 0x41<br/>擦 B 区 + 写 32 字节固件头"]
    B --> C["0x42 逐片写 B 区<br/>214 片 × 128 字节"]
    C --> D["0x43 整包校验<br/>CRC32 与声明值比对"]
    D --> E["存 boot_flag=UPDATE<br/>App 主动复位"]
    E --> F["Bootloader 上电<br/>校验 B 区"]
    F --> G["擦 A 区 → 搬 B→A<br/>→ 复核 A 区 CRC"]
    G --> H["跳转，新 App 运行"]
```

**五个必须记住的数字**：

| 数字 | 是什么 | 为什么会问 |
|---|---|---|
| **4 块 + 参数区** | Boot / 参数 / A / B | 布局是全部设计的地基（第五节） |
| **32 字节** | `fw_header_t` 大小 | 搬运时必须跳过它（第 5 步） |
| **128 字节** | 每次 `0x42` 的数据量 | 27 KB 固件 = **214 片**，决定总耗时 |
| **2.4 秒** | 连擦两个扇区 | **大于看门狗 2 秒** ← 这就是坑 1 的由来 |
| **37 秒** | 9600 bps 下传一遍 | 实测值，被问到时报这个 |

**术语表（后面不再解释）**：

| 名词 | 地址 / 取值 | 一句话 |
|---|---|---|
| **Bootloader** | `0x08000000`（64 KB） | 上电第一段程序。只干两件事：**搬运**、**跳转** |
| **参数区** | `0x08010000`（64 KB） | 存 `boot_flag` 等。**跨复位唯一的通信渠道** |
| **A 区 / 运行区** | `0x08020000`（256 KB） | 平时跑的程序在这儿 |
| **B 区 / 暂存区** | `0x08060000`（256 KB） | 新固件先放这儿，**从不运行** |
| **`boot_flag`** | `NORMAL` / `UPDATE`(`0xA5A5A5A5`) | "该不该搬新固件"的开关 |
| **`fw_header_t`** | 32 字节 | `magic` + `version` + `length` + `crc32` + `app_base` |
| **`0x41`~`0x44`** | 私有 Modbus 功能码 | BEGIN / DATA / END / QUERY |
| **`retry_cnt`** | 0~3 | 搬运失败次数，超过就放弃（防无限重启） |

⚠️ **两个最容易被问倒的前提**（本文第三节 3.1 和第五节 5.1 详述）：

```text
① 向量表的地址 = 程序的链接基址，两者必须一致 —— 因为表里存的是绝对地址
② 分区大小不是随便切的 —— 扇区粒度 → 前 64KB 给 Bootloader
   → 独占一个扇区给参数 → 剩下的 A/B 必须等大
```

⚠️ **最容易混的一对**：

```text
A 区  = 正在跑的        （被擦 = 板子变砖）
B 区  = 新固件待的地方   （被擦 = 只是这次升级失败，无所谓）
→ 所以顺序永远是：先确认 B 好，再动 A
```

---

## 一、先给结论

普通下载固件：PC → J-Link → 直接写 Flash。

OTA：**运行中的程序**通过串口 / 网络收到新固件，自己写进 Flash，然后重启切过去。

所以它必须解决三个问题：

| 问题 | 为什么必须解决 |
|---|---|
| 新固件写哪儿 | 不能直接覆盖正在运行的自己（会把自己擦掉，当场停摆） |
| 什么时候切换 | 得有个"标记"告诉上电后的第一段程序：该搬新固件了 |
| 写坏了怎么办 | 擦除不可逆，中途断电不能变砖 |

**本项目的答案**：Flash 切四块 + 一个参数区标志 + Bootloader 负责搬运。

---

## 二、Flash 为什么能这么切

STM32F407ZGT6 有 1MB Flash，但**扇区大小不一样**：

```text
扇区     大小     地址范围
S0~S3    16 KB   0x08000000 ~ 0x0800FFFF   （4 个 16KB，共 64KB）
S4       64 KB   0x08010000 ~ 0x0801FFFF
S5,S6   128 KB   0x08020000 ~ 0x0805FFFF
S7,S8   128 KB   0x08060000 ~ 0x0809FFFF
S9~S11  128 KB   0x080A0000 ~ 0x080FFFFF
```

⚠️ **第一个坑就在这里**：**擦除的最小单位是"扇区"，不能擦一半**。

```text
你想擦 0x08020000 ~ 0x0802FFFF（64KB）
→ 做不到。S5 是 128KB，一擦就是 0x08020000 ~ 0x0803FFFF 整块
→ 所以分区边界必须【落在扇区边界上】

如果 App 放在 0x08030000，擦它就得擦 S5+S6，
而 S5 的前半截可能是别的数据 → 一起没了
```

✅ **判据**：

> **切 Flash 分区时，先查扇区表，边界只能落在扇区起点。**

---

## 三、🔧 最小可跑的"跳转"（20 行）

> **为什么从这里开始？** OTA 拆到最底，只需要两个原语：
> **会写 Flash**（把新固件写进去）+ **会跳转**（把 CPU 交给另一段程序）。
> 这两个各只有 20~30 行代码，先跑通它们，后面的东西才有地基。
>


### 3.1 先搞懂：中断向量表是什么，它的地址为什么只能"等于链接地址"

⚠️ **不看这一小节，后面的 `SCB->VTOR = app_addr` 就只能死记。**

**向量表就是一张"地址表"**，放在程序的最开头，每项 4 字节：

```text
偏移      内容                     含义
──────────────────────────────────────────────────────────
+0x00    初始 MSP 值              复位后第一个字装进 MSP（栈顶）
+0x04    Reset_Handler 地址       复位后第一个字装进 PC（第一条指令）
+0x08    NMI_Handler 地址
+0x0C    HardFault_Handler 地址
+0x10    MemManage_Handler 地址
  ……
+0x38    SysTick_Handler 地址      ← 注意这个，后面要考
+0x40    IRQ0 地址（如 WWDG）
+0x44    IRQ1 地址（如 PVD）
  ……（F407 有 82 个外部中断，最多到 +0x14C）
```

**CPU 怎么找这张表**：

```text
中断 n 触发时：  入口地址 = SCB->VTOR + 4 × n

所以 VTOR = 这张表【在 Flash 里的实际地址】。
```

**「地址选择依据」就一句话**：

> **向量表的地址 = 程序链接时指定的起始地址。这两个必须是同一个值，不能一个照抄另一个。**

为什么必须一致 —— 因为表里的内容是**绝对地址**：

```text
假设 App 链接在 0x08020000，那编译器会生成：

  0x08020000: 0x2000AC00    ← MSP（SRAM 里的地址）
  0x08020004: 0x0802025D    ← Reset_Handler（★ 绝对地址，0x0802xxxx）
  0x08020038: 0x0802xxxx    ← SysTick_Handler（★ 也是 0x0802xxxx）

这些 0x0802xxxx 是【写死在 Flash 里的常量】，不会因为搬到别处而变化。

于是：
  · VTOR 必须 = 0x08020000，CPU 才能读到这张表        → 表的位置要对
  · 表里的地址也必须是 0x0802xxxx，才能跳到真函数       → 程序必须链在 0x08020000
→ 两者由【同一个链接基址】决定，天然必须一致。
```

**⚠️ 由此推出一条特别容易绕晕的结论**：

```text
B 区（0x08060000）里的那份固件，向量表里写的仍然是 0x0802xxxx。

为什么：它是【按 A 区地址编译】的（VECT_TAB_OFFSET=0x20000、IROM=0x08020000）。
       所以 B 区那份固件【永远不能直接运行】—— 表里的地址全指向 A 区。

这正好解释了两件事：
  ① 为什么必须"搬过去"而不是"跳过去"
  ② 为什么 fw_header 里要存 app_base 并校验
      → 防止有人把"给别的地址编的固件"传上来。
        装进去之后向量表指向错的地址，一开中断就 HardFault，
        而且在板子上极难看出来（程序能跑，只是中断不对）
```

**对齐要求（考试爱问）**：

```text
SCB->VTOR 的低 7 位是【保留】的，所以向量表基址必须 128 字节对齐。
本项目都是 0x08020000 / 0x08060000 这种，天然满足。
→ 但如果有人把 App 起始地址定成 0x08020100（没对齐），
  写进 VTOR 会被硬件截断成 0x08020100 的低 7 位清零 —— 地址悄悄变了。
```

**三行验证方法**（不靠猜，靠读）：

```bash
# ① 从 axf/bin 里读前 8 字节，看 MSP 和 Reset 是否落在正确范围
arm-none-eabi-objdump -s -j .isr_vector firmware.axf | head -20
#   MSP 应在 0x20000000~0x20020000（SRAM）
#   Reset 应在 0x08020000~0x0805FFFF（A 区），且最低位 = 1（Thumb）

# ② 调试器里直接看寄存器（最可靠）
#   print /x SCB->VTOR        → 必须等于当前程序的链接基址

# ③ 板子上跑起来看串口打印的 MSP 值
#   不同固件 MSP 不同，可以当"版本指纹"
```

---

### 3.2 再往上一层：链接地址本身是由什么决定的

3.1 说"向量表地址 = 链接地址"。那**链接地址又是谁定的**？

⚠️ **答案：链接地址不是"选"出来的，是被上游三层约束一层层压出来的。**

```mermaid
%%{init: {'theme':'base','themeVariables':{'fontSize':'17px','fontFamily':'微软雅黑'},'flowchart':{'nodeSpacing':30,'rankSpacing':38,'padding':8}}}%%
flowchart TD
    A["① 硬件：复位固定从 0x08000000 取向量"] --> B["→ Bootloader 必须链在 0x08000000<br/>（没有选择余地）"]
    B --> C["② 分区设计：扇区边界<br/>+ A/B 必须等大<br/>+ 参数区独占扇区"]
    C --> D["→ App 落在 0x08020000"]
    D --> E["③ 链接：IROM / scatter 写 0x08020000"]
    E --> F["→ 所有绝对地址生成为 0x0802xxxx<br/>→ 向量表在镜像开头<br/>→ VTOR 必须指向它"]
```

#### 第一层（唯一没有选择余地的一层）：硬件决定 Bootloader 的地址

```text
Cortex-M 的复位向量【固定在地址 0x00000000】—— 这是内核规格，不能改。
但 STM32 的代码在 0x08000000，为什么也能启动？

因为 STM32 做了【存储器重映射（memory aliasing）】：

  BOOT0 = 0（从主 Flash 启动）
    → 硬件把 0x00000000 这个地址空间【映射到】0x08000000
    → CPU 读 0x00000000 时，实际读到的是 Flash 的 0x08000000

所以：
  · 复位时 CPU 访 0x00000000  → 被映射到 0x08000000 → 读到你的向量表 ✅
  · 之后代码里写的地址是【真实地址】0x0800xxxx / 0x0802xxxx

★ 关键推论：Bootloader 必须链在 0x08000000，不是因为它"方便"，
  是因为 BOOT0=0 时 0x00000000 就被映射到那里 —— 别的地址收不到复位。

★ 另一个常考的点：VTOR 里要写【真实地址】（0x08020000），
  不能写别名地址 0x00000000。因为 VTOR 是给 CPU 内核用的，
  它不做重映射，你给 0 它就去 SRAM/系统区找表了。
```

```text
顺带说清三种 BOOT 配置（面试可能问）：
  BOOT0=0                 → 从主 Flash 启动（正常跑程序）
  BOOT0=1, BOOT1=0        → 从系统存储区启动（ST 内置的串口 ISP 下载器）
  BOOT0=1, BOOT1=1        → 从 SRAM 启动（调试用）
→ 所以"板子变砖还能救"不是靠 OTA，是靠 BOOT0 拨到 1 用 ISP 重刷。
```

#### 第二层：分区布局决定 App 的地址

```text
Bootloader 占掉 0x08000000~0x0800FFFF（S0~S3），
参数区必须独占一个扇区（S4，0x08010000），
→ 剩下的第一个扇区起点就是 S5 = 0x08020000
→ App 只能链在这儿

★ 这一层的推导细节在 5.1 节（扇区粒度 / A-B 等大 / 参数区独占），
  这里只需要记住结论：App 的地址是【分区设计的产物】，不是随手挑的。
```

#### 第三层：链接地址是怎么"告诉"编译器的

```text
它不改代码，它改【链接器参数】。落地在两个地方：

① 链接器的 ROM 起始地址
   Keil：Options → Target → IROM1  Start=0x08020000  Size=0x40000
        （底层是 --ro_base / scatter 文件里 ER_IROM1 的起始）
   GCC ：linker script 里
        MEMORY { FLASH (rx) : ORIGIN = 0x08020000, LENGTH = 256K }

② 运行时设 VTOR 的偏移（这是【另一件事】，但必须和第①项匹配）
   VECT_TAB_OFFSET = 0x20000   →  SystemInit 里 SCB->VTOR = 0x08000000 + 0x20000

★ 这两项必须一致，但它们是【两个独立的配置项】——
  这正是本项目踩过的坑（3.1 节末尾 / 第八节坑 2）：
  IROM 改对了、VECT_TAB_OFFSET 忘了改 → 链接地址对，但 VTOR 被冲回 0。
```

#### ⚠️ 三个"地址不一致"的后果（对号入座就能定位）

| 哪里不一致 | 现象 | 定位方法 |
|---|---|---|
| **烧录地址 ≠ 链接地址** | 板子完全没反应（PC 跳到不存在的地方） | 看 `.hex` 的第一条数据地址是不是 0x08020000 |
| **链接地址 ≠ 实际加载地址** | 同上，或跑到一半 HardFault | 同上 + 看 map 文件的 RO base |
| **VTOR ≠ 链接地址** | 主循环能跑，**一进中断就 HardFault** | 调试器里 `print /x SCB->VTOR` |

```text
★ 第三种最坑：因为它"能跑"，你会以为是某个外设配错了。
  判据：跳转类问题，先看 SCB->VTOR 的值，别读代码。
```

#### 为什么不能"把 App 也链在 0x08000000，然后跳过去"

```text
很多人第一反应是这个。它不成立，原因就是"绝对地址"：

  如果 App 链在 0x08000000，那它内部所有函数地址都是 0x0800xxxx，
  向量表里的 Reset / SysTick 也是 0x0800xxxx。
  但你把它烧到了 0x08020000 —— 实际代码在 0x0802xxxx。

  → 向量表里写的是 0x0800xxxx（Bootloader 的地盘）
  → 一进中断就跳到 Bootloader 的代码里
  → 而且函数指针、跳转表、字面量池里的地址全是错的

★ 结论：一个镜像的链接地址，必须等于它【实际将被执行的地址】。
  OTA 之所以要做"搬运"，就是为了让新固件出现在它被链接时所承诺的那个地址上。
```

---

跳转的本质：**手工做一遍硬件复位时做的事**。

```c
/* 🔧 纯 Cortex-M，任何 M4/M3 都能用，不依赖任何 BSP */
#include <stdint.h>

#define APP_ADDR   0x08020000UL     /* 新程序的起始地址 */

typedef void (*app_entry_t)(void);

void jump_to(uint32_t app_addr)
{
    /* ① 新程序镜像的前两个字就是跳转所需的全部信息 */
    uint32_t sp = *(volatile uint32_t *)(app_addr);        /* +0 初始栈顶 */
    uint32_t pc = *(volatile uint32_t *)(app_addr + 4U);   /* +4 Reset_Handler */

    __disable_irq();                 /* ② 关全局中断，改 VTOR/MSP 期间不能被打断 */

    for (uint32_t i = 0U; i < 8U; i++) {
        NVIC->ICER[i] = 0xFFFFFFFFUL;    /* ③ 清掉所有中断使能 */
        NVIC->ICPR[i] = 0xFFFFFFFFUL;    /*    清掉所有悬起位 */
    }
    SysTick->CTRL = 0UL;             /* ④ 停掉 SysTick */

    SCB->VTOR = app_addr;            /* ⑤ 向量表重定位（★ 关键） */
    __set_MSP(sp);                   /* ⑥ 换栈（最后一步，之后不能用本函数的局部变量） */

    ((app_entry_t)pc)();             /* ⑦ 跳 */
}
```

### 逐段为什么

**① 为什么读前两个字就够**

```text
Cortex-M 复位时，硬件自动做两件事：
  MSP ← [0x08000000]       （向量表第 0 项 = 初始栈顶）
  PC  ← [0x08000004]       （向量表第 1 项 = Reset_Handler）

所以任何合法的固件镜像，最前面 8 个字节都是这两个值。
"跳转" = 手工把 MSP 和 PC 设成新镜像的这两个值。
```

**②③④ 为什么要清中断**

```text
Bootloader 初始化串口时打开了 USART 中断。
如果不清 NVIC 就跳过去：
  App 一开全局中断 → 立刻进 Bootloader 的 USART 中断函数
  → 那个函数地址在 0x0800xxxx，但 App 已经在跑自己的代码
  → 跳到无关地址 → HardFault
```

**⑤ 为什么 VTOR 是"关键"**

```text
VTOR = 向量表基址。中断发生时，CPU 去 VTOR + 4*n 取入口地址。

不设 VTOR：
  新程序在 0x08020000 跑，但 VTOR 还指向 0x08000000
  → 来一个中断，CPU 去 0x08000000 找入口
  → 那是 Bootloader 的向量表
  → 跳进 Bootloader 的中断函数（可能已经被搬走/不对） → 跑飞

设了 VTOR = 0x08020000：
  中断去 0x08020000 + 4*n 取入口 → 正是新程序的向量表 ✅
```

**⑥ 为什么 `__set_MSP` 必须是最后一个动作**

```text
改了 MSP 之后，这个函数自己的局部变量、返回地址全在新栈上
→ 函数已经"不能正常返回"了
→ 所以只能紧接着跳走，后面不能再有任何代码
```

### ⚠️ 光在 Bootloader 里设 VTOR 还不够

这是最容易漏的一环。看 ST 标准库的 `SystemInit()`：

```c
#ifndef VECT_TAB_OFFSET
#define VECT_TAB_OFFSET  0x00        /* ← 默认 0 */
#endif

SCB->VTOR = FLASH_BASE | VECT_TAB_OFFSET;   /* FLASH_BASE = 0x08000000 */
```

```text
时序：
  Bootloader 把 VTOR 设成 0x08020000  ✅
  → 跳过去
  → 新程序的启动代码调用 SystemInit()
  → SystemInit 把 VTOR 又写回 0x08000000  ❌ ← 前面白设了
  → 中断全部跑飞
```

✅ **所以 App 工程必须在编译选项里定义 `VECT_TAB_OFFSET`**：

- SystemInit()里面的一个宏，决定中断向量表放在哪里。

```text
Keil  → Options for Target → C/C++ → Define
        STM32F40_41xxx,USE_STDPERIPH_DRIVER,VECT_TAB_OFFSET=0x20000
                                                     ↑ 和链接地址一致
```

⚠️ **这个值必须和 IROM 起始地址的偏移对上**：

| App 链接在哪 | IROM Start | VECT_TAB_OFFSET |
|---|---|---|
| 0x08000000 | 0x08000000 | 不用定义（默认 0） |
| **0x08020000** | **0x08020000** | **0x20000** |

---

## 四、🔧 最小可跑的"写 Flash"（含一个隐藏陷阱）

```c
/* 🔧 以 F407 为例：擦除 → 按字写 → 校验 */
#include "stm32f4xx_flash.h"

int flash_write_once(uint32_t addr, const uint32_t *words, uint32_t count)
{
    FLASH_Status st;

    FLASH_Unlock();

    /* ① 擦除：只能整扇区擦，且要等它做完 */
    st = FLASH_EraseSector(FLASH_Sector_5, VoltageRange_3);
    if (st != FLASH_COMPLETE) { FLASH_Lock(); return -1; }

    /* ② 写：F407 最小写入单位是【字】（32 位），不能写半字/字节 */
    for (uint32_t i = 0U; i < count; i++) {
        st = FLASH_ProgramWord(addr + i * 4U, words[i]);
        if (st != FLASH_COMPLETE) { FLASH_Lock(); return -2; }
    }

    FLASH_Lock();
    return 0;
}
```

### ⚠️ 两个必须知道的限制

**限制 1：写入地址和长度都要 4 字节对齐**

```text
FLASH_ProgramWord 只接受 4 字节对齐的地址。
如果网关发来的分片长度是 137 字节：
  第 1 片写在 offset 0      → 对齐 ✅
  第 2 片写在 offset 137    → 不对齐 ❌ 写失败

✅ 解法：分片长度取 4 的倍数。
   本项目 OTA_CHUNK_MAX = 128（既是 4 的倍数，也刚好一个 flash 行）
```

**限制 2：擦除期间 CPU 会被"停住"**

```text
Flash 控制器擦除时，会阻塞 AHB 总线取指。
→ CPU 取不到指令 → 程序"卡"在那里（不是死循环，是被硬件暂停）

后果：
  · 这期间看门狗照常在数（它跑在独立 LSI 上）
  · 你也没法"边擦边喂狗"——CPU 根本没在执行你的代码
```

✅ **这一点直接决定了下一节的全部设计。**

---

## 五、🎯 本项目的四区布局

`firmware/src/bsp/bsp_flash.h` 里定死的（Bootloader 和 App 共用同一份）：

```c
/* S0..S3  16KB x4  = 64KB   0x08000000 ~ 0x0800FFFF  → Bootloader */
/* S4      64KB             0x08010000 ~ 0x0801FFFF  → 参数区     */
/* S5,S6   128KB x2 = 256KB  0x08020000 ~ 0x0805FFFF  → A 区(运行) */
/* S7,S8   128KB x2 = 256KB  0x08060000 ~ 0x0809FFFF  → B 区(暂存) */
/* S9..S11 128KB x3 = 384KB  0x080A0000 ~ 0x080FFFFF  → 未用       */

#define ADDR_BOOT          0x08000000UL
#define ADDR_PARAM         0x08010000UL
#define ADDR_APP_A         0x08020000UL
#define ADDR_APP_B         0x08060000UL
```

```text
0x08000000 ┌──────────────┐
           │ Bootloader   │  64KB  永远不动，负责校验+搬运+跳转
0x08010000 ├──────────────┤
           │ 参数区        │  64KB  只有 64 字节有用：boot_flag / fw_len / crc32
0x08020000 ├──────────────┤
           │ A 区（运行）   │ 256KB  App 正在跑的这一份
0x08060000 ├──────────────┤
           │ B 区（暂存）   │ 256KB  新固件先收这里，验证通过才动 A 区
0x080A0000 ├──────────────┤
           │ 未使用        │ 384KB
0x08100000 └──────────────┘
```

### 5.1 ★★ 分区大小怎么定：四条依据（不是随便切的）

这是"AB 怎么划分"的完整答案。**结论先给**：每一条都是被某个约束逼出来的，改任何一条都要连带改别处。

```mermaid
%%{init: {'theme':'base','themeVariables':{'fontSize':'17px','fontFamily':'微软雅黑'},'flowchart':{'nodeSpacing':30,'rankSpacing':38,'padding':8}}}%%
flowchart TD
    A["1MB Flash（F407ZGT6）"] --> B["S0~S3 = 64KB<br/>→ Bootloader"]
    B --> C["S4 = 64KB<br/>→ 参数区（必须独占扇区）"]
    C --> D["剩下 S5~S11 = 896KB"]
    D --> E{"A/B 必须【等大】<br/>且是扇区整数倍"}
    E --> F["各 2 个扇区 = 256KB<br/>A: 0x08020000  B: 0x08060000"]
    E --> G["留白 384KB（S9~S11）<br/>不划进任何区"]
```

#### 依据一：扇区粒度决定了"最小可切块"

```text
F407 的扇区不是等大的：
  S0~S3  16KB × 4
  S4     64KB      ← 只有这一个 64KB 扇区
  S5~S11 128KB × 7

★ 擦除只能整扇区擦 → 分区边界只能落在【扇区起点】
  所以"切 100KB 给 Bootloader"是不可能的，只能 64KB 或 128KB。
```

#### 依据二：Bootloader 占"前 64KB"，因为它必须是 OTA 的"不动点"

```text
三个约束同时指向这个选择：

① 它必须是最低的地址（硬件复位后从 0x08000000 取第一对 MSP/PC）
② 它必须【永远不被擦】—— 它是唯一能在 A 区毁掉后还能干活的东西
③ 它要尽量小 —— 因为它不能被 OTA 自己升级（升级它 = 升级过程中断电就彻底没救）

实际 10,880 B，占 64KB 的 16.6%，剩下的 53KB 是给它将来加东西的余量。
```

#### 依据三：A 和 B **必须等大**

```text
四条理由，最后一条最硬：

① 校验用同一个容量上限
   fw_verify(ADDR_APP_B, SIZE_APP_SLOT, ADDR_APP_A, &hdr)
   传进去的是【一个】 SIZE_APP_SLOT —— 如果 A/B 不等大，这个函数要两个参数，
   调用点全都要改，而且容易传错顺序。

② 搬运是整块复制
   for (off = 0; off < hdr.length; off += OTA_CHUNK) 从 B 写到 A
   如果 A 比 B 小，写到一半就越界了。

③ 对称性 = 可换位
   等大的话，理论上可以"B 作为运行区、A 作为暂存区"（A/B 互换），
   实现双备份/回滚。不等大就永远做不到。

④ ★ 最硬的：两者都必须是"能装下任何一版固件"的槽
   今天 App 27KB，但任何人都不该假设明天还是 27KB。
   槽的大小必须按"未来最大"来定，而"未来最大"对 A/B 是同一个数。
```

#### 依据四：留余量，而不是"按当前大小切"

```text
现成的事实：App 只有 27,320 B，但给了 256KB —— 用了 10.4%，空着 89.6%。
为什么不切 32KB 一个？

① 扇区粒度不允许：S5 一个就 128KB，切不出 32KB。
② 重新分区的代价极高：
   分区一变 → Bootloader 的 ADDR_APP_A/B 要改
            → App 的 IROM / VECT_TAB_OFFSET 要改
            → 两个工程都得重编重刷
            → ★ 已经部署在客户现场的板子【无法原地升级】（因为搬家的地址变了）
③ OTA 本身就占地方：加了 OTA 之后 App 大了 240 字节（27,076 → 27,320）。
   功能只会越来越多。
```

#### 为什么还剩 384KB 不划进 A/B

```text
剩下的 S9~S11 有 384KB，理论上可以 A/B 各 3 个扇区（384+384=768KB）。

不这么做的理由：
  · 现在的 256KB 已经是 9 倍余量，再给 384KB 是浪费
  · 留白有用：
      - 以后加一个"日志分区"或"参数备份分区"
      - 以后想加"第三个固件槽"（回滚到上一版）
  · ★ 关键：Flash 分区是【最难改的设计】——
    一旦产品出货，分区布局就冻结了。
    所以宁可留空白，也不要一次用尽。
```

#### ✅ 一张"如果你要改"的连带影响表

| 你改了什么 | 必须同步改什么 |
|---|---|
| A 区地址 | Bootloader 的 `ADDR_APP_A`、App 的 `IROM`、`VECT_TAB_OFFSET` |
| B 区地址 | Bootloader 的 `ADDR_APP_B`、PC 侧上传工具的预期（如果它校验地址） |
| A/B 大小 | `SIZE_APP_SLOT`、`fw_verify` 的调用、App 的 `IROM` size |
| 参数区位置 | `ADDR_PARAM`、`param_t` 的擦除扇区号 |
| 任何一项 | **已部署设备无法原地升级**（新固件的向量表地址变了） |

> ⚠️ **判据：分区布局是"一次定死、长期不变"的设计。**
> 定之前先算三件事：**当前固件多大、预计长大到多少、扇区怎么切才对称**。

### 为什么必须"两块地"而不是一块

```text
【只有一块 A 区】
  升级：先擦 A → 收到一半断电
  → A 区被擦了、新固件还没写完
  → 【板上没有任何可运行的程序】= 变砖
  → 只能重新接 J-Link 救

【A + B 两块】
  升级：先收进 B（A 完好）→ 校验通过 → 才搬去 A
  断电发生在收 B 的过程中 → A 还是旧的 → 照常启动
★ 最坏情况只是"这次升级失败"，不是"设备变砖"
```

### 参数区：唯一的"跨复位"通信渠道

```c
typedef struct {
    uint32_t magic;        /* 必须 = 0x57415245（"WARE"），否则整块视为无效 */
    uint32_t boot_flag;    /* 0 = 正常启动；0xA5A5A5A5 = 待升级 */
    uint32_t fw_len;       /* B 区固件数据长度 */
    uint32_t fw_crc32;     /* B 区整段 CRC32（App 算好，Bootloader 复核） */
    uint32_t fw_version;
    uint32_t retry_cnt;    /* 失败重试次数，防无限重启 */
    uint32_t reserved[9];
    uint32_t crc;          /* 本结构体（不含本字段）的 CRC32 */
} param_t;                 /* == 64 字节 */
```

```text
App 想升级 → 写参数区 boot_flag = 0xA5A5A5A5 → 复位
Bootloader → 读参数区 → 看到 flag → 开始搬运

★ 没有这个区，Bootloader 没法区分"正常上电"和"刚收完新固件"
★ 加 crc 字段是因为：擦写过程中断电，参数区可能只写了一半
  → magic 对但内容乱 → crc 校验能拦住
```

---

## 六、🎯 升级的六步（对照真代码）

**先看这六个步骤在"谁和谁之间"发生**：

```mermaid
%%{init: {'theme':'base','themeVariables':{'fontSize':'16px','fontFamily':'微软雅黑'}}}%%
sequenceDiagram
    autonumber
    participant PC as PC 工具
    participant APP as App（从站）
    participant BTL as Bootloader

    PC->>APP: 0x41 BEGIN（总长度 + CRC32 + 版本）
    APP-->>PC: status=0，B 区已擦好
    loop 214 次
        PC->>APP: 0x42 DATA（偏移 + 128 字节）
        APP-->>PC: status=0，next=偏移+128
    end
    PC->>APP: 0x43 END
    APP-->>PC: status=0 + 实测 CRC32
    Note over APP: 置 boot_flag = UPDATE
    APP->>BTL: App 主动复位
    BTL->>BTL: 校验 B → 擦 A → 搬运 → 复核
    BTL-->>PC: 跳转，新 App 打印启动日志
```

✅ **这张图最重要的一句话**：

> **第 1~4 步发生在 App 里，第 5~6 步发生在 Bootloader 里。**
> 两者之间靠「复位 + 参数区 `boot_flag`」衔接 —— 中间没有任何内存共享。
> 这就是为什么参数区必须是"独立扇区"：**它是唯一跨复位的通信渠道。**


### 第 1 步：App 开始会话（0x41）

`ota_client_begin()` 做的三件事：

```c
    /* ① 参数检查：不能为 0，也不能超过 B 区容量 */
    if ((total_len == 0U) || (total_len > (SIZE_APP_SLOT - FW_HEADER_SIZE)))
    {
        return OTA_CLI_ERR_LEN;
    }

    /* ② 擦 B 区两个扇区 —— 逐扇区擦，中间喂狗 */
    (void)watchdog_feed_now();
    if (bsp_flash_erase_sector(SECTOR_APP_B) != 0)   return OTA_CLI_ERR_FLASH;
    (void)watchdog_feed_now();
    if (bsp_flash_erase_sector(SECTOR_APP_B + 1U) != 0) return OTA_CLI_ERR_FLASH;
    (void)watchdog_feed_now();

    /* ③ 先把 32 字节固件头写进去 */
    hdr.magic    = FW_MAGIC;      /* "FWH1" */
    hdr.version  = version;
    hdr.length   = total_len;
    hdr.crc32    = expect_crc32;
    hdr.app_base = ADDR_APP_A;    /* 期望运行在 A 区 */
    bsp_flash_write(ADDR_APP_B, &hdr, FW_HEADER_SIZE);
```

⚠️ **注意那个 `app_base` 字段**：

```text
它记录"这个固件期望运行在哪"。
Bootloader 搬运前会检查：app_base 必须等于 ADDR_APP_A，否则拒绝。

★ 防的是什么：把给别的板子/别的地址编的固件刷进来。
  如果没有这个检查，固件会被搬到 A 区，但里面的向量表是给 0x08000000 用的
  → 跳过去必然跑飞，而且你还不知道原因。
```

### 第 2 步：逐片写数据（0x42）

```c
    /* 必须顺序发送：offset 必须精确等于已写字节数 */
    if (offset != s_ota.written)          return OTA_CLI_ERR_OFFSET;

    /* 写入地址必须 4 字节对齐 */
    if ((offset & 0x3U) != 0U)            return OTA_CLI_ERR_OFFSET;

    /* 不能超出预期总长 */
    if ((offset + (uint32_t)len) > s_ota.total) return OTA_CLI_ERR_LEN;

    /* 写 B 区（★ 跳过 32 字节头） */
    if (bsp_flash_write(ADDR_APP_B + FW_HEADER_SIZE + offset, data, len) != 0)
    {
        s_ota.st = OTA_ST_IDLE;    /* 写坏了退出会话，让网关从头重来 */
        return OTA_CLI_ERR_FLASH;
    }
    s_ota.written += (uint32_t)len;
```

### 第 3 步：结束并校验（0x43）

```c
    /* 没用同一套 fw_verify 之外的判断 —— 关键就在这里 */
    fst = fw_verify(ADDR_APP_B, SIZE_APP_SLOT, ADDR_APP_A, &hdr);
    if (fst != FW_OK)
    {
        s_ota.st = OTA_ST_IDLE;
        return OTA_CLI_ERR_CRC;
    }

    /* 校验通过 → 写参数区，置升级标志 */
    p.boot_flag  = BOOT_FLAG_UPDATE;   /* 0xA5A5A5A5 */
    p.fw_version = hdr.version;
    p.fw_len     = hdr.length;
    p.fw_crc32   = hdr.crc32;
    param_save(&p);                    /* 擦 S4 + 写，约 0.7 秒 */
```

✅ **这一步最值得说的一点**：

> **App 校验用的 `fw_verify()` 和 Bootloader 搬运前用的是【同一个函数】。**
> 所以不可能出现"App 说 OK、Bootloader 说不行"这种自相矛盾。
> 这就是"唯一真源"在升级流程里的价值。

### 第 4 步：复位，进 Bootloader

```c
                if (ota_client_take_reset() != 0)
                {
                    printf("[ota] 升级已受理，复位进 Bootloader 搬运\r\n");
                    vTaskDelay(pdMS_TO_TICKS(50U));   /* 等主站收完这帧 */
                    NVIC_SystemReset();
                }
```

⚠️ **为什么复位不能放在 `ota_client_end()` 里面** —— 见第八节的坑 4。

**这一步是 Bootloader 的全部决策。先看图，再看下面的代码**：

```mermaid
%%{init: {'theme':'base','themeVariables':{'fontSize':'17px','fontFamily':'微软雅黑'},'flowchart':{'nodeSpacing':30,'rankSpacing':38,'padding':8}}}%%
flowchart TD
    A["Bootloader 上电"] --> B{"boot_flag<br/>== UPDATE ?"}
    B -->|"否"| J["直接跳 A 区 App<br/>（正常上电走这条）"]
    B -->|"是"| D{"校验 B 区<br/>magic / 长度 / CRC32"}
    D -->|"失败"| Z["清 UPDATE 标志<br/>跳旧 App<br/>★ A 区一个字节不动"]
    D -->|"通过"| E["擦 A 区<br/>分扇区 + 扇区之间喂狗"]
    E --> F["搬 B→A<br/>★ 跳过 32 字节头"]
    F --> G{"复核 A 区 CRC32"}
    G -->|"一致"| H["清 flag → 跳新 App"]
    G -->|"不一致"| I["retry_cnt++<br/>超 3 次就放弃本次升级"]
```

```text
★ 图上三条"不走到底"的路径，各有各的用意：
   B 否        → 正常上电，不该做任何搬运（别每上电都搬 3 秒）
   D 校验失败  → 保护 A 区：宁可不升级，也不能把好程序擦掉
   G 复核失败  → 承认失败、记次数，但不无限重试
```

### 第 5 步：Bootloader 搬运（`ota.c`）

```c
    /* ① ★ 先校验 B 区：失败就一个字节都不动 A 区 */
    fst = fw_verify(ADDR_APP_B, SIZE_APP_SLOT, ADDR_APP_A, &hdr);
    if (fst != FW_OK)
    {
        return OTA_ERR_VERIFY;      /* A 区完好，跳旧 App */
    }

    /* ② 擦 A 区：逐扇区擦（为将来开看门狗留余地） */
    bsp_flash_erase_sector(SECTOR_APP_A);        /* S5，约 1.2 秒 */
    bsp_flash_erase_sector(SECTOR_APP_A + 1U);   /* S6，约 1.2 秒 */

    /* ③ 搬数据部分（★ 跳过 B 区的 32 字节头） */
    for (off = 0U; off < hdr.length; off += OTA_CHUNK)   /* OTA_CHUNK = 256 */
    {
        n = hdr.length - off;  if (n > OTA_CHUNK) n = OTA_CHUNK;
        bsp_flash_read(ADDR_APP_B + FW_HEADER_SIZE + off, buf, n);
        bsp_flash_write(ADDR_APP_A + off, buf, n);
    }

    /* ④ 搬完复核 A 区 CRC32 */
    crc = fw_crc_region(ADDR_APP_A, hdr.length);
    if (crc != hdr.crc32) return OTA_ERR_CRC;
```

⚠️ **③ 里那个"跳过 32 字节头"是最容易搞错的地方**：

```text
B 区： [32字节头][固件数据]
A 区： [固件数据]           ← 裸镜像，没有头

为什么 A 区不能带头？
  因为 A 区第一个字必须是"初始 MSP"，第二字必须是 Reset_Handler。
  如果前面塞了 32 字节头，A 区的向量表就整体后移 32 字节
  → 硬件复位取到的 MSP 是头的 magic 值
  → 直接跑飞

★ "传输格式"和"运行格式"是两回事：
   传输时带头（方便校验），运行时必须裸镜像。
```

### 第 6 步：跳转

```c
    /* 检查 A 区向量表合理性：MSP 在 SRAM、PC 在 App 区、Thumb 位为 1 */
    jst = jump_check(ADDR_APP_A);
    ...
    (void)jump_to_app(ADDR_APP_A);
```

---

## 七、⚠️ 坑 1：擦除耗时会撞上看门狗（最见功底）

这是整个 OTA 里**最容易被忽略、也最能说明你踩过坑**的一条。

```text
实测数据（本项目的注释里记着）：
  擦 1 个 128KB 扇区  ≈ 1.245 秒
  擦 S4（64KB）       ≈ 0.7  秒
  看门狗超时          =  2.000 秒

A 区 = S5 + S6 两个扇区
  连擦两个 ≈ 2.4~2.5 秒  >  2.0 秒  → 【会被看门狗复位】
```

⚠️ **而且"边擦边喂狗"这条路走不通**：

```text
擦除期间 Flash 控制器阻塞 AHB 总线 → CPU 取不到指令 → 被硬件暂停
→ 你的喂狗代码根本没在执行
→ 想"擦一会儿喂一次"做不到

★ 看门狗跑在独立的 LSI 振荡器上，它不管 CPU 在干什么，照数不误
```

### 三个正确解法（本项目用了前两个）

| 解法 | 做法 | 代价 |
|---|---|---|
| **① 分扇区，擦完一个喂一次** | `擦 S5 → 喂狗 → 擦 S6 → 喂狗` | 每扇区 1.245s < 2.0s ✅ |
| **② Bootloader 里干脆不开看门狗** | 它生命周期只有几秒，卡死重上电即可 | 需要人干预（但概率极低） |
| ③ 擦之前先把看门狗喂到最大 | 临时改重装载值 | 改硬件配置，复杂 |

本项目的选择写在 `ota_client.c` 的注释里：

```text
  · 擦一个扇区后喂狗  → 1.245s < 2.0s，安全
  · 连擦两个不喂狗    → 2.4s > 2.0s，【会被复位，OTA 必然失败】
而且擦除期间 CPU 停指，只能在两个扇区之间喂。
这就是 bsp_flash.h 提供 erase_sector（单扇区）而不是只用
erase_sectors（连擦）的原因。
```

✅ **面试时这一条的价值**：

> 它证明你**算过时间**、**知道 Flash 控制器会阻塞总线**、**知道看门狗跑在独立时钟上**。
> 编不出这种细节。

---

## 八、⚠️ 坑 2~5：四个能让人查一天的坑

### 坑 2：只重定位 VTOR 不够（前面第三节已详述）

```text
Bootloader 设了 VTOR → App 的 SystemInit 又冲回 0x08000000
→ 症状：能跑，但一进中断就 HardFault
→ 而"进中断"这个条件让你误以为是某个外设的问题
★ 解法：App 工程定义 VECT_TAB_OFFSET=0x20000
```

### 坑 3：先擦后校验 → 变砖

```text
【错误顺序】
  擦 A 区 → 读 B 区 → 发现 B 区坏了
  → A 区已经空了，B 区也没用 → 【板上没有可运行程序】

【正确顺序】
  校验 B 区 → 通过才擦 A 区
  → B 区坏了就什么都不做，跳旧 App
  → 最坏只是"这次升级失败"
```

✅ **一句话**：

> **擦除是不可逆的。所以"确认能成功"必须排在"开始破坏"之前。**

**三个断电点，命运完全不同**（这是「不会变砖」的完整答案）：

```mermaid
%%{init: {'theme':'base','themeVariables':{'fontSize':'17px','fontFamily':'微软雅黑'},'flowchart':{'nodeSpacing':30,'rankSpacing':38,'padding':8}}}%%
flowchart TD
    A["断电发生在哪一步？"] --> B["① 还在收 B 区"]
    A --> C["② 正在擦 / 搬 A 区"]
    A --> D["③ 已经搬完"]

    B --> B2["A 区完好，flag 仍是 NORMAL<br/>→ 重上电直接跳旧 App　✅ 无损"]
    C --> C2["A 区已毁，flag 仍是 UPDATE<br/>→ Bootloader 重新校验 B → 重搬<br/>→ CRC 一致　✅ 可恢复"]
    D --> D2["flag 已清成 NORMAL<br/>→ 直接跳新 App　✅ 无损"]
```

```text
★ 三种结果没有一个变成砖，原因是：
   ① 和 ③ 断在「破坏之前」或「完成之后」—— A 区始终是好的或新的
   ② 断在中间时，【B 区是完好的】—— 因为 B 区只在收数据时写，
      搬 A 区的时候一个字节都没动 B
   → 所以「重搬一次」就恢复了，不需要人工干预
```


### 坑 4：复位时机 —— 应答还没发出去就重启

```text
【错误做法】在 ota_client_end() 里直接 NVIC_SystemReset()

时序：
  主站发 0x43 → STM32 校验通过 → 立刻复位
  → 响应帧【还没发出去】
  → 主站等 5 秒超时 → 判定失败 → 重传 0x43
  → 又复位一次…… 每次主站都显示"失败"，但设备每次都真的升级了

★ 这种 bug 的可怕之处：
  设备行为是【对的】，只有上位机在喊错。
  → 你会去查上位机、查串口、查协议
  → 很难想到是"复位太早"
```

✅ **正确做法**（本项目就是）：

```text
  ota_client_end()        只置标志 reset_req
  task_modbus             把响应发完（等 TC）
                          → 再 take_reset()
                          → 停 50ms（让主站收完这一帧）
                          → 才 NVIC_SystemReset()
```

### 坑 5：固件头缺失 / 长度字段被写坏

```text
固件头里 length 是外部传进来的。
如果它是 0xFFFFFFFF：
  for (off = 0; off < 0xFFFFFFFF; off += 256) 读地址空间
  → 越界读、跑到不该去的地方 → 卡死或 HardFault
```

✅ **所以 `fw_verify()` 必须做四道检查**：

| 检查 | 拦住什么 |
|---|---|
| `magic != FW_MAGIC` | 空白 Flash、野数据 |
| `length == 0` 或 `> 槽容量` | 长度被写坏 / 越界 |
| `app_base != ADDR_APP_A` | 给别处编的固件 |
| `crc32` 不匹配 | 数据没写完 / 被写坏 |

⚠️ **而且头要放在数据【前面】**：

```text
头在最后：
  想判断"有没有好固件"必须先读完整个镜像才知道长度
  → Bootloader 上电要白等几秒

头在最前：
  读 32 字节就能排除"空白 Flash / 野数据"，连 CRC 都不用算
  → 上电立刻可以做判断
```

---

## 九、🎯 私有功能码：为什么不用标准 Modbus 功能码

```c
#define OTA_FC_BEGIN     0x41U    /* 开始：擦 B 区、写固件头 */
#define OTA_FC_DATA      0x42U    /* 数据：写一片 */
#define OTA_FC_END       0x43U    /* 结束：整包校验 → 置标志 */
#define OTA_FC_QUERY     0x44U    /* 查询：断线重连后看进度 */
```

```text
Modbus 规范把 0x41~0x48 留给用户自定义。
用它们的理由：
  · 不用抢标准功能码（0x03/0x06/0x10 已被寄存器读写占用）
  · 从站对"不支持的功能码"要回异常 0x01，所以老固件收到 0x41 会明确拒绝
  · 帧结构和标准功能码完全一样（地址+功能码+数据+CRC），复用现成的分帧器和 CRC
```

⚠️ **但这 4 个功能码有一个特殊之处：响应可能很慢**

```text
0x41 要擦 B 区两个扇区 ≈ 2.4 秒
0x43 要擦参数区 S4 ≈ 0.7 秒

而普通 Modbus 主站超时是 500 ms
→ 必须对 0x41 / 0x43 【单独用长超时，建议 5 秒】
```

✅ 这条写在 `ota_client.h` 的注释里：

> ★ 擦除期间应答会超时。网关侧必须对 0x41 / 0x43 用长超时（建议 5 秒）。

---

## 十、✅ 上板操作流程（真要动手时看这一节）

⚠️ **从"单工程"切到"Bootloader + App"是一个有风险的动作**：如果只把 App 刷到 `0x08020000` 而 Bootloader 没刷到 `0x08000000`，板子会**完全没有反应**（因为 CPU 从 0x08000000 取指，那里是空白 Flash）。

### 正确顺序（务必按这个来）

```text
第 0 步  确认两个工程都能编过
        · bootloader.uvprojx → IROM 0x08000000 / 0x10000
        · freertos_app.uvprojx → IROM 0x08020000 / 0x40000
                                 Define 含 VECT_TAB_OFFSET=0x20000

第 1 步  先刷 Bootloader
        Keil 打开 bootloader.uvprojx → Download
        → 此时串口应能看到：
            Bootloader 1.0-step5
            本程序 @ 0x08000000（S0-S3, 64KB）
            App 运行区 A @ 0x08020000（S5-S6, 256KB）
            [A区] ★ 检查失败: 初始 MSP 不在 SRAM 范围（A 区没固件？）
            [halt] 停在 Bootloader，每 3 秒重试一次……
        ★ 这个"停住重试"是故意的：它让你可以在不重启的情况下去刷 App

第 2 步  再刷 App
        Keil 打开 freertos_app.uvprojx → Download
        → 3 秒内 Bootloader 会检测到 A 区合法：
            [halt] A 区出现了合法固件 → 继续启动
            [jump] 跳转！
            然后就是 App 自己的打印（SYSCLK = 168000000 Hz …）

第 3 步  验证跳转 OK
        上电 → Bootloader 打印 → 紧接着 App 打印  = 体系成立 ✅
```

### 如果板子"死了"（刷完没任何输出）

```text
原因几乎一定是"只刷了 App，没刷 Bootloader"。

救法（任选）：
  ① 用 CubeProgrammer 全片擦除后，重刷 Bootloader + App
  ② 或者临时把 App 改回单工程模式：
       IROM 改回 0x08000000 / 0x100000
       去掉 Define 里的 VECT_TAB_OFFSET
     重新编译下载 → 恢复到没有 Bootloader 的状态
```

✅ **建议**：第一次切换时把 `bootloader.axf` 和 `freertos_app.bin` 都留着，
万一变砖可以分别用调试器写进去。

### 升级实操（端到端）

```text
① PC 生成 .fw 镜像（32 字节头 + bin）
② 网关通过 RS485 依次发：
     0x41 (total_len, crc32, version)   ← 主站超时给 5 秒
     0x42 (offset, len, data) × N       ← len 必须是 4 的倍数
     0x43                                ← 主站超时给 5 秒
③ STM32 回 OK → 自动复位
④ Bootloader 打印搬运过程（擦 S5/S6 各约 1.2 秒）→ 跳新 App
```

---

## 十一、实测数据（可复现）

这一节不是设计目标，是**这台机器上真跑出来的数**。面试时说「我量过」比说「大概」有力得多。

### 两个工程的真实体积（Keil 产物）

```text
                      Code    RO Data   RW Data   ZI Data   ROM 合计   容量     占比
Bootloader            9,308    1,520       52      1,964    10,880 B   64 KB   16.6%
App(FreeRTOS)        25,168    1,640      272     43,760    27,080 B  256 KB   10.3%

App 的 RAM = 272 + 43,760 = 44,032 B / 128 KB = 33.6%
```

```text
★ 两个都还有大量余量：
   Bootloader 16.6% —— 以后加命令、加日志随便加
   App 10.3% —— 那 43.8 KB 的 ZI 主要是空闲任务栈 + 各任务栈 + 缓冲区
```

⚠️ **一个必须注意的差异：MicroLIB 开与不开差 38%**

```text
同一份源码，两种编译方式：

Keil 默认（useUlib = 1，勾了 MicroLIB）  Boot 10,880 B / App 27,080 B   ← 实际发布的
手动 armlink（链完整的 ARM C 库）        Boot 17,624 B / App 43,812 B

差的 38% 全是 C 库：printf 的浮点格式化、malloc、文件缓冲……
MicroLIB 砍掉了绝大部分，代价是 printf 不支持 %f。

★ 所以"我的固件多大"这个问题，必须先说清"哪种编译方式"。
  面试时被问到体积，答"27 KB，Keil + MicroLIB，占 A 区 10.3%"才是准确的。
```

### OTA 镜像验收逻辑：15 项全过

把 `fw_verify()` 搬到 PC 上跑（`firmware/tests/test_fw_ota_host.c`），喂真固件：

| # | 用例 | 期望 | 结果 |
|---|---|---|---|
| 1 | 合法固件 | FW_OK | ✅ |
| 2 | magic 被写坏 | FW_ERR_MAGIC | ✅ |
| 3 | CRC 字段不符 | FW_ERR_CRC | ✅ |
| 4 | **payload 改 1 个 bit** | FW_ERR_CRC | ✅ |
| 5 | length = 0 | FW_ERR_LENGTH | ✅ |
| 6 | length > 槽容量 | FW_ERR_LENGTH | ✅ |
| 7 | app_base 不匹配 | FW_ERR_ADDRESS | ✅ |
| 8 | B 区(0x08060000) → A 区(0x08020000) 搬运 + CRC 复核 + 向量表合法性 | 全过 | ✅ |

```text
用例 4 是最值得说的：只翻转一个 bit，CRC32 就抓住了。
这正是"传输过程中偶发 bit 翻转"的真实场景 —— 不测这个，
你永远不知道 CRC 到底是真在起作用，还是恰好凑巧相等。
```

**CRC32 还做了独立交叉核对**：项目里的 `crc32.c` 算出 `0x7A1B8FC6`（app_v4.bin），
Python 的 `zlib.crc32` 对同一个 bin 也算出 `0x7A1B8FC6` —— 两个独立实现完全一致。

```text
★ 这一步排除了「自己算自己验、两边一起错」的可能。
  比如 CRC32 有两种常见变体（标准 CRC-32 与 CRC-32/MPEG，初值/取反不同），
  如果两边都用同一个错变体，单测永远过 —— 只有拿另一个实现对比才暴露。
```

### 向量表合法性（就是 `jump_check()` 在板子上判断的那三条）

从生成的 bin 里直接读前 8 字节：

```text
App 镜像   初始 MSP = 0x2000AC00   → 在 SRAM(0x20000000~0x20020000) 内 ✅
           Reset    = 0x0802025D   → 在 A 区(0x08020000~0x0805FFFF) 内 ✅，Thumb 位 = 1 ✅

Bootloader 初始 MSP = 0x200007E0   → SRAM 内 ✅
           Reset    = 0x0800019D   → 在 0x08000000~0x08010000 内 ✅，Thumb 位 = 1 ✅
```

⚠️ **这两个数值会随每版编译变化**（MSP = SRAM 基址 + RW + ZI；Reset 是入口地址偏移）。
**方法才是重点**，具体数字只是"某一版的指纹"——
但正因为会变，**它们可以反过来当"版本指纹"用**：串口打印的 MSP 变了，就说明固件换了。

### 异常保护：真机故障注入 6/6

不是"看代码觉得没问题"，是用【故意错误】的帧把每道防线打一遍
（`tools/ota_fault_test.py`）：

| 用例 | 做法 | 期望 | 实测 |
|---|---|---|---|
| 静默丢弃·CRC | 0x03 帧的 CRC 改坏 | 无响应 | 无响应 ✅ |
| 静默丢弃·地址 | 地址改成 2（本机是 1） | 无响应 | 无响应 ✅ |
| 状态机 | 没 BEGIN 就发 DATA | `status=1` | `01 42 01 ...` ✅ |
| 偏移 | 第一片就用 offset=256 | `status=2` | `01 42 02 ...` ✅ |
| 未传完 | 只传 10 片就 END | `status=3` | `01 43 03 ...` ✅ |
| 整包 CRC | 头里 CRC32 故意 +1，数据全传完 | `status=5` | `01 43 05 19 5B 69 08` ✅ |

```text
最后一个用例的响应值得看一眼：
   01 43 05 | 19 5B 69 08 | 90 2A
   ↑  ↑  ↑     ↑
   地址 fc status  【实测】CRC32 = 0x195B6908
                  而主站声明的是 0x195B6909
★ 应答里带回"我算出来是多少"而不是只报错，
  主站一眼就能看出差多少 —— 这比"ERR_CRC"有用得多。

★ 每个用例结束后都再探一次 0x03：全部 OK，全程没有出现 Bootloader 打印。
  也就是说 —— 六次故障注入，设备一次都没复位、旧程序一直正常跑。
  这才是"异常保护"的真正判据，不是"报了错就算通过"。
```

### 协议层单元测试

```text
crc16            10 项     ring_buffer       81 项     modbus_slave_logic  126 项
modbus_codec      7 项     frame_parser     107 项     device_manager       48 项
                                                          rule_engine          62 项
                                          合计 441 项，全过
```

### 怎么自己复现

```text
① 编译量体积
   Keil 里 Build 两个工程，看 Build Output 的 Program Size；
   或用 fromelf --text -z xxx.axf

② 跑镜像验收逻辑（需要先有 app.bin）
   sh tools/scripts/run_ota_host_test.sh <路径>/app.bin

③ 跑协议层单测
   sh tools/scripts/run_tests.sh
```

---

## 十二、🔧 一个给"断电测试"用的钩子

前面第八节讲了"搬运中断电也不变砖"是 A/B 双区的核心价值。**但这个结论要能验证。**

问题在于时间窗口太窄：

```text
擦 S5 ≈ 1.13 s
擦 S6 ≈ 1.09 s
搬运  ≈ 0.10 s
────────────────
从"开始擦"到"搬完"总共 ≈ 2.3 秒

人手断电几乎掐不准 —— 实测第一次尝试就完全没断上（flag 变成 0x00000000，
说明搬运已经完整走完）。
```

所以加一个**仅测试用**的挂起，把窗口拉长：

```c
/* ota.c：擦完 A 区、搬运之前 */
#ifdef OTA_TEST_HOLD_MS
    printf("[ota] ★ 测试挂起 %u ms（A 区已空、B 区完好）→ 现在断电！\r\n",
           (unsigned)OTA_TEST_HOLD_MS);
    Delay_ms((uint32_t)OTA_TEST_HOLD_MS);
    printf("[ota] ★ 挂起结束，继续搬运\r\n");
#endif
```

```text
用法：bootloader.uvprojx → Options → C/C++ → Define 里加
        OTA_TEST_HOLD_MS=3000
      重新编译下载 Bootloader（体积从 17,692 → 17,812 字节，远小于 64KB）

★ 默认不定义这个宏 = 零开销，生产固件完全不受影响。
★ 挂起点选在"擦完 S6、搬运之前" —— 正是 A 区全空、B 区完好的最坏状态。
```

**验证判据**（断电后重新上电）：

```text
[param] 有效  flag=0xA5A5A5A5          ← 标志还在（否则说明断晚了）
[upgrade] ★ 检测到 boot_flag = UPDATE  ← 自动重搬
[ota] B 区合法: crc32=...              ← B 区完好
[ota] A 区 CRC = ...  OK 一致          ← 救回来了
[upgrade] ★ 搬运成功
[jump] 跳转！
```

⚠️ **测完记得把宏删掉再编一次**，否则以后每次升级都白等 3 秒。

---

## 十三、速查表

| 我要做的事 | 关键点 |
|---|---|
| 切 Flash 分区 | 边界必须落在**扇区起点**（F407 扇区 16K/64K/128K 不等） |
| 跳转 | 读 `[addr]`=MSP、`[addr+4]`=PC；关中断→清 NVIC→停 SysTick→**设 VTOR**→换 MSP→跳 |
| **向量表地址** | **必须等于程序链接基址** | 表里存的是绝对地址，两者不一致就 HardFault |
| **VTOR 对齐** | **128 字节**（低 7 位保留） | 0x08020100 会被硬件截断 |
| **分区大小依据** | 扇区粒度 → 前 64KB 给 Boot → 独立扇区给参数 → 剩下的 A/B **等大** | 布局一旦出货就冻结 |
| 中断跑飞 | App 必须定义 **`VECT_TAB_OFFSET`** = 链接地址偏移 |
| 写 Flash | **地址和长度都要 4 字节对齐**；分片长度取 4 的倍数 |
| 擦除 | 只能整扇区；**期间 CPU 被硬件停住**，喂不了狗 |
| 看门狗 vs 擦除 | 128KB≈1.245 s，**两扇区 2.4 s > 2 s 超时** → 必须分扇区喂 |
| 防变砖 | **先校验 B 区，通过才擦 A 区**；A/B 双区 |
| 传输 vs 运行格式 | 传输镜像带头；**A 区必须是裸镜像**（跳过头 32 字节） |
| 固件头位置 | 放**最前面**（上电读 32 字节就能判断，不用算 CRC） |
| 头里必须有 | magic / version / length / crc32 / **app_base** |
| 校验一致性 | App 和 Bootloader 用**同一个** `fw_verify()` |
| 复位时机 | **响应发完 + 等 TC + 停 50ms** 再复位 |
| 私有功能码 | 0x41~0x44；`0x41`/`0x43` 主站要**长超时 5 秒** |
| 失败处理 | `retry_cnt` 上限 3 次，防止无限重启 |

---

## 十四、一页看懂全流程（ASCII 版，含帧字段细节）

> 前面几张 Mermaid 图讲的是「流程」，这一张补的是「每一帧里到底装了什么」。

```text
        PC/网关                         STM32
           │                              │
           │──── 0x41 开始 ──────────────►│ 擦 B 区(S7,S8) 逐扇区喂狗
           │◄─── OK ──────────────────────│ 写 32 字节头
           │                              │
           │──── 0x42 数据 ──────────────►│ 写 B 区（跳过头）
           │◄─── OK + next_offset ────────│
           │        …… 重复 N 次 ……        │
           │                              │
           │──── 0x43 结束 ──────────────►│ fw_verify(B 区)
           │◄─── OK ──────────────────────│ 参数区置 UPDATE
           │                              │ 复位 ─┐
           │                              │◄──────┘
           │                              │
           │                    ┌─────────┴──────────┐
           │                    │ Bootloader 启动     │
           │                    │ 读参数区：UPDATE    │
           │                    │ 校验 B 区（不过就不动A）│
           │                    │ 擦 S5 → 擦 S6       │
           │                    │ B+32 → A 搬 256B/片  │
           │                    │ 复核 A 区 CRC32      │
           │                    │ 清标志 → 跳 A 区     │
           │                    └─────────┬──────────┘
           │                              │
           │                       新固件开始运行
```
