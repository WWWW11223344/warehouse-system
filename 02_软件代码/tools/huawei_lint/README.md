# huawei_lint —— 华为《软件编程规范总则》检查与整改工具

依据 `D:/feike_cs/华为编程规范和范例.pdf`（12 章 / 103 条编号规则）编写。
纯 Python 3 标准库，无第三方依赖，Windows / Linux 均可直接跑。

## 文件说明

| 文件 | 作用 | 会改文件吗 |
|---|---|---|
| `check_huawei.py` | 静态检查，输出各规则违规数与文件排名 | 不会，纯只读 |
| `fix_format.py` | 排版自动整改：1-1 缩进 / 1-8 TAB / 1-10 大括号 / 1-11 逗号空格 / 1-6 单行块展开 | 会（`--apply`） |
| `fix_file_header.py` | 文件头注释补全：2-2 / 2-3 六字段 | 会（`--apply`） |
| `add_func_headers.py` | 2-4 函数头补全（逐函数撰写，`H` 表里是要写的内容） | 会（`--apply`） |

## 当前状态（2026-12-10 实测）

用本目录检查器、同一口径：

| 范围 | 文件 | 违规 |
|---|---:|---:|
| 产品代码 | 67 | **0** |
| 诊断 / 自检程序 | 18 | 341 |
| 合计 | 85 | 341 |

整改前基线（`git archive dd96db5` 导出后实测）：产品 698、诊断 581、合计 1279。
剩余 341 条全在 `diag_*.c`、`hw_selftest.c`、`test_fw_ota_host.c`，
依据规范 7-3 / 7-12 属调测代码，不计入产品合规率。
详见 `../docs/华为规范符合性报告.md`。

## 快速用法

```bash
# 检查全部自有代码（huawei_lint 在 02_软件代码/tools/ 下，firmware 在它上一层）
python check_huawei.py ../../firmware

# 只看某个文件
python check_huawei.py ../../firmware/src/app/sensor_manager.c

# 导出 JSON（用于对比整改前后趋势）
python check_huawei.py --json report.json "../../firmware"

# 排版整改：先 dry-run 看清楚，再 apply
python fix_format.py --dry   <目录...>
python fix_format.py --apply <目录...>

# 文件头补全
python fix_file_header.py --dry   <目录...>
python fix_file_header.py --apply <目录...>
```

## 内置的安全措施

1. **只读优先**：`check_huawei.py` 不写任何文件；两个 fix 脚本默认 dry-run，
   必须显式 `--apply` 才落盘。
2. **写前双校验**：`fix_format.py` 在写回前核对
   ① 花括号计数与整改前一致；② 代码 token 序列与注释文字逐字相同。
   任一不通过就放弃该文件并打印 `ABORT`，绝不写半成品。
3. **编码与行尾保持**：按 UTF-8 → GBK 顺序探测读入，写回沿用原编码与原行尾（CRLF/LF）。
4. **先编码后开文件**：`open(path,'wb')` 会立刻把文件截断为 0 字节，如果之后再编码失败，
   原文件就永久丢失。两个脚本都改成先 `text.encode(enc)` 成功、再打开文件写。
   （这条是踩坑踩出来的：`apps/freertos/main.c` 曾被毁过一次，靠 Git 恢复。）
5. **跳过第三方**：`cmsis` / `stm32_stdperiph` / `third_party` / `FreeRTOS` 默认不扫。

## 能判定的规则（16 条）

1-1 缩进　1-3 行宽　1-6 一行一语句　1-7 控制语句加 `{}`　1-8 无 TAB
1-10 大括号独占一行　1-11 操作符空格　2-1 注释率　2-2 头文件头　2-3 源文件头
2-4 函数头注释　3-4 单字符变量名　4-2 魔法数字　9-16 switch 有 default
12-1 宏表达式加括号　12-2 多语句宏用 `do{}while(0)`

其余约 87 条（命名语义、错误码处理、可测性、程序效率等）属人工评审范围，
脚本不做判断，避免输出「看起来达标」的假结论。

## 已知局限

- `4-2` 魔法数字用正则启发式判定。枚举体与「常量表花括号初值」已豁免
  （它们是定义不是使用），但位宽、移位位数等仍会被报出，需人工复核后再改。
  建议改完立刻做二进制比对：把 `10` 换成 `10U` 会改变有符号/无符号语义，
  这类问题读代码发现不了。
- `1-11` 只检查 `=`、比较符与逗号后空格，`+ - * /` 两侧空格不做判断。
- `2-4` 只判断函数上方 5 行内有无注释块，不评价注释内容是否准确。
  给 `add_func_headers.py` 加新条目时要注意：**定义行的行首不能是
  `if/for/while/switch/else/do/return/case`**，否则会命中函数体内的调用行，
  把注释块插进别的函数中间（这个坑踩过，见报告第七节）。
- 混合编码文件（部分 UTF-8 部分 GBK）会被判为无法解码；本工程已全部统一为 GBK
  （`apps/freertos/FreeRTOSConfig.h` 为 UTF-8）。
