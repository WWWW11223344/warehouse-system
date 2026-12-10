#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""
华为《软件编程规范总则》C 代码静态检查器   v2
------------------------------------------------------------
用途：对项目自有 C 源码逐条核对可机械判定的规范条目，输出违规清单。
      规则编号与《华为编程规范和范例.pdf》一致（如 1-1、2-2、12-1）。

用法：
    python check_huawei.py <目录或文件> ...
    python check_huawei.py --json out.json src/app src/bsp

v2 修复：
    * 用状态机把 /* */ 与 // 注释整体抹成空格，得到纯代码行，
      避免把注释里的数字、分号当代码（v1 会误报 4-2 和 1-6）。
    * 1-3 只量代码部分宽度，行尾对齐注释不计入。
    * 字符串内容不参与数字/分号判定。

设计原则：
    1. 只报可机械判定的；需要人判断的不报（例如 3-1 命名是否有意义）。
    2. 第三方库（cmsis / stm32_stdperiph / third_party）默认跳过，
       依据 1-1 说明「由开发工具自动生成的代码可以有不一致」。
    3. 不修改任何文件，纯只读。
"""

import io
import os
import re
import sys
import json

MAX_LINE = 80          # 1-3

SKIP_DIRS = ('cmsis', 'stm32_stdperiph', 'third_party', 'FreeRTOS',
             'build', 'Objects', 'Listings', '.git')

MAGIC_OK = {'0', '1', '2', '0U', '1U', '2U', '0u', '1u',
            '0x00', '0xFF', '0xFFFF', '0xFFFFFFFF'}

FUNC_DEF = re.compile(
    r'^(?:static\s+)?(?:const\s+)?(?:inline\s+)?'
    r'(?:void|char|short|int|long|float|double|unsigned|signed|'
    r'[A-Za-z_]\w*(?:_t)?)[\s\*]+'
    r'([A-Za-z_]\w*)\s*\([^;]*\)\s*$')


def read_text(path):
    raw = open(path, 'rb').read()
    for enc in ('utf-8', 'gbk', 'latin-1'):
        try:
            return raw.decode(enc), enc
        except UnicodeDecodeError:
            continue
    return raw.decode('latin-1'), 'latin-1'


def split_code_and_comment(text):
    """把源码拆成 纯代码行 列表（注释与字符串内容抹为空）。

    block: 是否处于 /* */ 内
    strch: 当前字符串定界符（None 表示不在字符串内）
    """
    code_lines = []
    cur = []
    i = 0
    n = len(text)
    in_block = False
    strch = None
    while i < n:
        ch = text[i]
        if ch == '\n':
            code_lines.append(''.join(cur))
            cur = []
            i += 1
            continue
        if in_block:
            if ch == '*' and i + 1 < n and text[i + 1] == '/':
                in_block = False
                i += 2
                continue
            cur.append(' ')
            i += 1
            continue
        if strch:
            if ch == '\\' and i + 1 < n:
                cur.append('  ')
                i += 2
                continue
            if ch == strch:
                strch = None
                cur.append(' ')
            else:
                cur.append(' ')
            i += 1
            continue
        if ch == '/' and i + 1 < n and text[i + 1] == '*':
            in_block = True
            cur.append('  ')
            i += 2
            continue
        if ch == '/' and i + 1 < n and text[i + 1] == '/':
            # 行注释：吞到行尾
            while i < n and text[i] != '\n':
                i += 1
            continue
        if ch in ('"', "'"):
            strch = ch
            cur.append(' ')
            i += 1
            continue
        cur.append(ch)
        i += 1
    if cur:
        code_lines.append(''.join(cur))
    return code_lines


def comment_chars(text):
    """统计真正落在注释里的字符数（含注释符号本身）。"""
    i = 0
    n = len(text)
    cnt = 0
    in_block = False
    strch = None
    while i < n:
        ch = text[i]
        if in_block:
            cnt += 1
            if ch == '*' and i + 1 < n and text[i + 1] == '/':
                cnt += 1
                in_block = False
                i += 2
                continue
            i += 1
            continue
        if strch:
            if ch == '\\' and i + 1 < n:
                i += 2
                continue
            if ch == strch:
                strch = None
            i += 1
            continue
        if ch == '/' and i + 1 < n and text[i + 1] == '*':
            in_block = True
            cnt += 2
            i += 2
            continue
        if ch == '/' and i + 1 < n and text[i + 1] == '/':
            while i < n and text[i] != '\n':
                cnt += 1
                i += 1
            continue
        if ch in ('"', "'"):
            strch = ch
            i += 1
            continue
        i += 1
    return cnt


class FileCheck(object):
    def __init__(self, path, text, is_header):
        self.path = path
        self.text = text
        self.raw = text.split('\n')
        self.code = split_code_and_comment(text)
        self.is_header = is_header
        self.viol = []
        self.def_ctx = self.mark_def_context()

    def add(self, rule, lineno, msg):
        self.viol.append((rule, lineno, msg))

    def mark_def_context(self):
        """标记「定义区」行：枚举体内部、以及常量声明的花括号初值表。

        4-2（禁止魔法数字）针对的是代码里凭空出现的数字，
        而枚举项的值、常量表的表项本身就是定义，不是使用，
        所以这些行不该算魔法数字。
        """
        out = [False] * len(self.code)
        active = None
        depth = 0
        for i, line in enumerate(self.code):
            s = line.strip()
            if active is None:
                if re.search(r'\benum\b[^;{}]*\{', s):
                    active = 'enum'
                    depth = 0
                elif (re.search(r'=\s*\{', s) and
                      not re.match(r'(if|for|while|switch|else|do)\b', s)):
                    active = 'init'
                    depth = 0
                else:
                    continue
            out[i] = True
            depth += s.count('{') - s.count('}')
            if depth <= 0:
                active = None
                depth = 0
        return out

    def cl(self, no):
        """取第 no 行（1 起）的代码文本。"""
        return self.code[no - 1] if 0 < no <= len(self.code) else ''

    # -------------------------------------------------- 1 排版
    def r1_1_indent(self):
        # 括号未闭合时的续行是对齐，不是缩进违规 -> 用括号深度判断
        depth = 0
        for no, line in enumerate(self.code, 1):
            body = line.strip()
            if not body:
                continue
            lead = len(line) - len(line.lstrip(' '))
            prev_depth = depth
            depth += line.count('(') - line.count(')')
            if prev_depth > 0:
                continue
            if lead == 0 or lead % 4 == 0:
                continue
            prev = self.cl(no - 1).rstrip() if no >= 2 else ''
            if prev.endswith((',', '&&', '||', '+', '=', '{', '\\')):
                continue
            self.add('1-1', no, '缩进 %d 空格，非 4 的倍数' % lead)

    def r1_3_long(self):
        for no, line in enumerate(self.code, 1):
            body = line.rstrip()
            if len(body) > MAX_LINE and not body.lstrip().startswith('#'):
                self.add('1-3', no, '代码行宽 %d > %d' % (len(body), MAX_LINE))

    def r1_6_multi_stmt(self):
        for no, line in enumerate(self.code, 1):
            s = line.strip()
            if not s or s.startswith('#') or s.endswith('\\'):
                continue
            if re.match(r'^(for|while)\s*\(', s):
                continue
            if s.startswith(('struct', 'union', 'enum', 'typedef')):
                continue
            if re.search(r';\s*[^\s;)]', s):
                self.add('1-6', no, '一行出现多条语句')

    def r1_7_braces(self):
        for i, line in enumerate(self.code):
            s = line.strip()
            m = re.match(r'^(if|for|while|else)\b', s)
            if not m:
                continue
            if s.count('(') != s.count(')'):
                continue        # 语句跨行，尚未写完，不算违规
            if s.endswith(';'):
                self.add('1-7', i + 1, '控制语句直接跟分号')
                continue
            if '{' in s:
                continue
            if s.endswith('\\') or s.startswith('else if'):
                continue
            if s.count('(') != s.count(')'):
                continue
            nxt = self.cl(i + 2).strip() if i + 2 <= len(self.code) else ''
            if not nxt.startswith('{'):
                self.add('1-7', i + 1, '控制语句后缺 {')

    def r1_8_tab(self):
        for no, line in enumerate(self.raw, 1):
            if '\t' in line:
                self.add('1-8', no, '含 TAB')

    def r1_10_brace_style(self):
        for no, line in enumerate(self.code, 1):
            s = line.strip()
            if not s.endswith('{') or s == '{':
                continue
            if re.match(r'^(struct|union|enum)\b', s):
                continue
            if re.search(r'=\s*\{$', s) or s.endswith('({'):
                continue
            if re.match(r'^(if|for|while|switch|else)\b', s) and \
               s.endswith('{'):
                self.add('1-10', no, '左大括号未独占一行')
            elif re.match(r'^\}?\s*(else)\s*\{$', s):
                self.add('1-10', no, '左大括号未独占一行')
            elif s.endswith(')') is False and s.endswith('{'):
                pass

    def r1_11_space(self):
        for no, line in enumerate(self.code, 1):
            s = line.rstrip()
            if not s.strip() or s.lstrip().startswith('#'):
                continue
            if re.search(r'[A-Za-z0-9_\)\]]=[^=]', s):
                self.add('1-11', no, '= 两侧缺空格')
                continue
            if re.search(r'[A-Za-z0-9_](>|<)[^=]', s):
                self.add('1-11', no, '比较符两侧缺空格')
                continue
            if re.search(r',[A-Za-z0-9_\(]', s):
                self.add('1-11', no, '逗号后缺空格')

    # -------------------------------------------------- 2 注释
    def r2_23_file_header(self):
        head = '\n'.join(self.raw[:45]).lower()
        need = ['copyright', 'author', 'version', 'date', 'function', 'history']
        miss = [k for k in need if k not in head]
        if miss:
            rule = '2-2' if self.is_header else '2-3'
            self.add(rule, 1, '文件头缺字段: ' + '/'.join(miss))

    def r2_1_ratio(self):
        if len(self.text) < 400:
            return
        c = comment_chars(self.text)
        ratio = 100.0 * c / len(self.text)
        self.last_ratio = ratio
        if ratio < 20.0:
            self.add('2-1', 1, '注释率 %.1f%% < 20%%' % ratio)

    def r2_4_func_comment(self):
        for i, line in enumerate(self.code):
            s = line.strip()
            m = FUNC_DEF.match(s)
            if not m:
                continue
            name = m.group(1)
            if name in ('if', 'for', 'while', 'switch', 'return', 'sizeof',
                        'else', 'do'):
                continue
            if s.startswith('#'):
                continue
            window = self.raw[max(0, i - 5):i]
            if any(('*/' in w) or w.strip().startswith(('//', '*')) for w in window):
                continue
            self.add('2-4', i + 1, '函数 %s() 缺函数头注释' % name)

    # -------------------------------------------------- 3 / 4
    def r3_4_single_char(self):
        for no, line in enumerate(self.code, 1):
            s = line.strip()
            if not s or s.startswith('#'):
                continue
            if re.match(r'^for\s*\(\s*(int\s+)?[ijk]\b', s):
                continue
            m = re.match(r'^(?:static\s+)?(?:const\s+)?(?:unsigned\s+)?'
                         r'(?:u?int\d+_t|char|short|int|long|float|double|'
                         r'bool|size_t)\s+([A-Za-z])\s*(?:[;=,\[])', s)
            if m and m.group(1) not in 'ijk':
                self.add('3-4', no, '单字符变量名 %s' % m.group(1))

    def r4_2_magic(self):
        allow_ctx = re.compile(
            r'GPIO_Pin_|GPIO_Mode_|GPIO_Speed_|GPIO_OType_|GPIO_PuPd_|'
            r'RCC_|ADC_Channel_|ADC_SampleTime_|USART_|TIM_|NVIC_|'
            r'EXTI_|FLASH_|SPI_|I2C_|CAN_|DMA_|PWR_')
        for no, line in enumerate(self.code, 1):
            s = line.strip()
            if not s or s.startswith('#'):
                continue
            if self.def_ctx[no - 1]:
                continue            # 枚举项 / 常量表表项属于定义，不算魔法数字
            if allow_ctx.search(s):
                continue
            for m in re.finditer(r'(?<![A-Za-z0-9_.])(\d{2,}|0x[0-9A-Fa-f]{2,})[uUlL]*'
                                 r'(?![A-Za-z0-9_])', s):
                tok = m.group(1)
                if tok in MAGIC_OK:
                    continue
                self.add('4-2', no, '魔法数字 %s' % tok)
                break

    # -------------------------------------------------- 9 / 12
    def r9_16_switch_default(self):
        for i, line in enumerate(self.code):
            if not re.match(r'^\s*switch\s*\(', line):
                continue
            depth = 0
            seen = False
            for j in range(i, min(i + 400, len(self.code))):
                s = self.code[j]
                depth += s.count('{') - s.count('}')
                if re.match(r'^\s*default\s*:', s):
                    seen = True
                if depth == 0 and j > i:
                    break
            if not seen:
                self.add('9-16', i + 1, 'switch 缺 default')

    def r12_1_macro_paren(self):
        for no, code_line in enumerate(self.code, 1):
            if '#define' not in code_line:
                continue
            raw = code_line.rstrip()
            m = re.match(r'^\s*#define\s+([A-Za-z_]\w*)\s+(.+)$', raw)
            if not m:
                continue
            name, expr = m.group(1), m.group(2).strip()
            if expr.endswith('\\'):
                continue
            if '(' not in expr or expr.startswith(('do', 'do {')):
                continue
            if re.match(r'^[A-Za-z_]\w*\($', expr):
                continue
            if not (expr.startswith('(') and expr.endswith(')')):
                self.add('12-1', no, '宏 %s 表达式未整体加括号' % name)

    def r12_2_macro_multi(self):
        for no, code_line in enumerate(self.code, 1):
            if '#define' not in code_line:
                continue
            raw = code_line.rstrip()
            m = re.match(r'^\s*#define\s+([A-Za-z_]\w*)\s+(.+)$', raw)
            if not m:
                continue
            expr = m.group(2)
            if re.search(r';\s*\S', expr) and 'do' not in expr:
                self.add('12-2', no, '宏 %s 含多条语句但未用 do{}while(0)' % m.group(1))

    def run(self):
        self.r1_1_indent()
        self.r1_3_long()
        self.r1_6_multi_stmt()
        self.r1_7_braces()
        self.r1_8_tab()
        self.r1_10_brace_style()
        self.r1_11_space()
        self.r2_23_file_header()
        self.r2_1_ratio()
        self.r2_4_func_comment()
        self.r3_4_single_char()
        self.r4_2_magic()
        self.r9_16_switch_default()
        self.r12_1_macro_paren()
        self.r12_2_macro_multi()
        return self.viol


MEANING = {
    '1-1': '缩进须为 4 空格倍数',
    '1-3': '单行不超过 80 字符',
    '1-6': '一行只写一条语句',
    '1-7': '控制语句必须加 {}',
    '1-8': '不许用 TAB 对齐',
    '1-10': '大括号各独占一行',
    '1-11': '操作符两侧加空格',
    '2-1': '注释量 >= 20%',
    '2-2': '头文件头注释完整',
    '2-3': '源文件头注释完整',
    '2-4': '函数须有函数头注释',
    '3-4': '禁止单字符变量名',
    '4-2': '禁止魔法数字',
    '9-16': 'switch 必须有 default',
    '12-1': '宏表达式整体加括号',
    '12-2': '多语句宏用 do{}while(0)',
}


def collect(paths):
    out = []
    for p in paths:
        if os.path.isfile(p):
            out.append(p)
            continue
        for root, dirs, files in os.walk(p):
            dirs[:] = sorted(d for d in dirs if d not in SKIP_DIRS)
            for f in sorted(files):
                if f.endswith(('.c', '.h')):
                    out.append(os.path.join(root, f))
    return sorted(set(out))


def scan(files):
    per_rule, per_file, total = {}, {}, 0
    for f in files:
        text, _enc = read_text(f)
        viol = FileCheck(f, text, f.endswith('.h')).run()
        total += len(viol)
        per_file[f] = len(viol)
        for rule, no, msg in viol:
            per_rule.setdefault(rule, []).append((f, no, msg))
    return per_rule, per_file, total


def main(argv):
    args = [a for a in argv[1:] if not a.startswith('--')]
    as_json = '--json' in argv
    tgt = None
    for i, a in enumerate(argv):
        if a == '--json' and i + 1 < len(argv):
            tgt = argv[i + 1]
            if tgt in args:
                args.remove(tgt)
    if not args:
        print(__doc__)
        return 2

    files = collect(args)
    per_rule, per_file, total = scan(files)

    print('=' * 74)
    print('华为《软件编程规范总则》静态检查  文件 %d 个  违规 %d 条' % (len(files), total))
    print('=' * 74)
    print('')
    print('%-8s %-6s %s' % ('规则', '次数', '含义'))
    for rule in sorted(per_rule, key=lambda r: (-len(per_rule[r]), r)):
        print('%-8s %-6d %s' % (rule, len(per_rule[rule]), MEANING.get(rule, '')))
    print('')
    print('--- 违规最多的 15 个文件 ---')
    for f, n in sorted(per_file.items(), key=lambda kv: -kv[1])[:15]:
        print('%5d  %s' % (n, os.path.basename(f)))

    if as_json and tgt:
        data = {'files': len(files), 'total': total,
                'per_rule': {r: len(v) for r, v in per_rule.items()},
                'per_file': {os.path.basename(k): v for k, v in per_file.items()}}
        io.open(tgt, 'w', encoding='utf-8').write(
            json.dumps(data, ensure_ascii=False, indent=1))
        print('\nJSON 已写: %s' % tgt)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
