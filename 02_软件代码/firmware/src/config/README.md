# src/config/ · 自动生成

> `config_gen.h` 由 `config/params.csv` 生成，**已在 `.gitignore` 里，不要手改。**

---

## 生成方式

```bash
cd warehouse-system
python tools/scripts/gen_config.py
```

会生成：

```text
firmware/src/config/config_gen.h     ← C 宏，给 STM32
gateway/config/gateway.conf          ← key=value，给网关
```

---

## 生成出来的宏长什么样

`params.csv` 里的：

```csv
ctrl.temp.on,300,0.1C,fw,温控阈值（保留）
```

变成 `config_gen.h` 里的：

```c
#define CTRL_TEMP_ON     300    /* 0.1C: 温控阈值（保留） */
```

**命名规则**：点 `.` → 下划线 `_`，全部转大写。

---

## 怎么用

```c
#include "config_gen.h"

if (temp_x10 >= CTRL_TEMP_ON) {
    actuator_manager_request_fan(ACT_SRC_LOCAL, 1U);
}
```

**好处**：阈值不在代码里写死。改阈值只改 `params.csv` + 重跑脚本，
不用重新理解代码逻辑，也不会漏改别处。

---

## 为什么用"生成"而不是"运行期读配置"

| 方式 | 优点 | 缺点 |
|---|---|---|
| **生成 C 宏**（本项目）| 编译期常量，不占 RAM，编译器能优化 | 改配置要重新编译 |
| 运行期读 Flash/文件 | 不用重编 | 要占 RAM、要处理解析失败、读错格式会静默用默认值 |

STM32 的配置项很少变，**编译期常量更合适**。
网关侧则相反（改了不用重编），所以生成的是 `key=value` 文本。

**同一个 `params.csv`，两种形态** —— 这就是"唯一真源"的意义。