#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""
华为规范格式自动整改器（只动空白，不改语义）
------------------------------------------------------------
覆盖条款：
    1-1  缩进 4 空格（TAB 展开）
    1-8  不使用 TAB 对齐
    1-10 大括号各独占一行，与引用它的语句左对齐
    1-11 关键操作符两侧留空格（仅处理 , 与 = 的明显缺失）

安全承诺：
    * 只改空白与换行，不增删任何 token。
    * 处理完校验：花括号数量必须与处理前一致，否则该文件不写回。
    * 保留原文件的编码（GBK/UTF-8）与行尾（CRLF/LF）。
    * 字符串、字符常量、注释内的内容一律不动。

用法：
    python fix_format.py --dry  <路径...>   只报不写
    python fix_format.py --apply <路径...>  实际写回
"""

import io
import os
import re
import sys

SKIP_DIRS = ('cmsis', 'stm32_stdperiph', 'third_party', 'FreeRTOS',
             'build', 'Objects', 'Listings', '.git')

TAB_W = 4


# ---------------------------------------------------------------- 编解码
def read_text(path):
    raw = open(path, 'rb').read()
    for enc in ('utf-8', 'gbk'):
        try:
            return raw.decode(enc), enc, ('\r\n' if b'\r\n' in raw else '\n')
        except UnicodeDecodeError:
            continue
    return raw.decode('latin-1'), 'latin-1', '\n'


def write_text(path, text, enc, eol):
    if eol == '\r\n':
        text = text.replace('\r\n', '\n').replace('\n', '\r\n')
    # 先编码、后开文件：open(...,'wb') 会立即把文件截断，
    # 若 encode 抛异常会留下 0 字节文件。
    data = text.encode(enc)
    with open(path, 'wb') as fp:
        fp.write(data)


# ---------------------------------------------------------------- 保护注释/字符串
def mask_specials(lines):
    """返回每行的遮罩串：注释与字符串内容用 '#' 覆盖，其余字符保留。

    只在单行内处理跨行的块注释，用 in_block 状态跟踪。
    遮罩串与原始行等长，用于判断某个位置是不是"真代码"。
    """
    masks = []
    in_block = False
    for line in lines:
        out = []
        i = 0
        strch = None
        while i < len(line):
            ch = line[i]
            if in_block:
                if ch == '*' and i + 1 < len(line) and line[i + 1] == '/':
                    out.append('##')
                    i += 2
                    in_block = False
                    continue
                out.append('#')
                i += 1
                continue
            if strch:
                out.append('#')
                if ch == '\\' and i + 1 < len(line):
                    out.append('#')
                    i += 2
                    continue
                if ch == strch:
                    strch = None
                i += 1
                continue
            if ch == '/' and i + 1 < len(line) and line[i + 1] == '*':
                out.append('##')
                i += 2
                in_block = True
                continue
            if ch == '/' and i + 1 < len(line) and line[i + 1] == '/':
                out.append('#' * (len(line) - i))
                i = len(line)
                continue
            if ch in ('"', "'"):
                strch = ch
                out.append('#')
                i += 1
                continue
            out.append(ch)
            i += 1
        masks.append(''.join(out))
    return masks


def expand_tabs(line):
    """TAB 按 4 列制表位展开为空格。"""
    if '\t' not in line:
        return line
    out = []
    col = 0
    for ch in line:
        if ch == '\t':
            n = TAB_W - (col % TAB_W)
            out.append(' ' * n)
            col += n
        else:
            out.append(ch)
            col += 1
    return ''.join(out)


def lead_width(line):
    return len(line) - len(line.lstrip(' '))


CTRL = re.compile(r'^(\s*)(\}?\s*else\s+if|\}?\s*else|if|for|while|switch|do)\b')


def split_trailing_brace(lines, masks):
    """把行尾的 { 挪到下一行（Allman 风格）。"""
    out = []
    out_mask = []
    changed = 0
    for idx, line in enumerate(lines):
        mask = masks[idx]
        stripped = line.rstrip()
        # 行尾必须是 '}' 之外的真实 '{'
        if not stripped.endswith('{'):
            out.append(line)
            out_mask.append(mask)
            continue
        pos = len(stripped) - 1
        if pos >= len(mask) or mask[pos] != '{':
            out.append(line)
            out_mask.append(mask)
            continue
        code = stripped[:pos].rstrip()
        if not code:
            out.append(line)
            out_mask.append(mask)
            continue
        # 不处理：预处理指令、宏续行、数组/结构体初始化、struct/enum/union 定义
        if code.lstrip().startswith('#'):
            out.append(line)
            out_mask.append(mask)
            continue
        if code.endswith('\\'):
            out.append(line)
            out_mask.append(mask)
            continue
        if re.search(r'=\s*$', code):
            out.append(line)
            out_mask.append(mask)
            continue
        if re.match(r'^\s*(struct|union|enum|typedef)\b', code):
            out.append(line)
            out_mask.append(mask)
            continue
        # 只处理控制语句、函数定义、单独 else / do
        looks_ctrl = CTRL.match(code) is not None
        looks_func = re.match(
            r'^\s*(?:static\s+)?(?:const\s+)?(?:inline\s+)?'
            r'(?:void|char|short|int|long|float|double|unsigned|signed|'
            r'[A-Za-z_]\w*(?:_t)?)[\s\*]+[A-Za-z_]\w*\s*\([^;{}]*\)\s*$',
            code) is not None
        if not (looks_ctrl or looks_func):
            out.append(line)
            out_mask.append(mask)
            continue

        indent = ' ' * lead_width(code)

        # 情形 A： } else {   ->   } / else / {
        m = re.match(r'^(\s*)\}\s*(else)\s*(?:/\*.*\*/\s*)?$', code)
        if m:
            out.append(' ' * len(m.group(1)) + '}')
            out_mask.append(' ' * len(m.group(1)) + '}')
            out.append(indent + 'else')
            out_mask.append(indent + 'else')
            out.append(indent + '{')
            out_mask.append(indent + '{')
            changed += 1
            continue

        # 情形 B： else { -> else / {
        if re.match(r'^\s*else\s*$', code):
            out.append(code)
            out_mask.append(mask[:len(code)])
            out.append(indent + '{')
            out_mask.append(indent + '{')
            changed += 1
            continue

        # 情形 C： } else if (x) {   ->   } / else if (x) / {
        ctrl = re.match(r'^(\s*)\}(\s*)(else\s+if|else|if|for|while|switch|do)\b(.*)$',
                        code)
        if ctrl:
            base = ' ' * len(ctrl.group(1))
            out.append(base + '}')
            out_mask.append(base + '}')
            out.append(base + ctrl.group(3) + ctrl.group(4).rstrip())
            out_mask.append(' ' * len(out[-1]))
            out.append(base + '{')
            out_mask.append(base + '{')
            changed += 1
            continue

        out.append(code)
        out_mask.append(mask[:len(code)])
        out.append(indent + '{')
        out_mask.append(indent + '{')
        changed += 1

    return out, out_mask, changed


def fix_comma_space(lines, masks):
    """1-11: 逗号后补一个空格（纯插入空格，不改 token）。"""
    changed = 0
    out = []
    for idx, line in enumerate(lines):
        mask = masks[idx]
        new = []
        i = 0
        while i < len(line):
            ch = line[i]
            if ch == ',' and mask[i] == ',' and i + 1 < len(line) and \
               mask[i + 1] not in (' ', '\t', '#', '\n') and mask[i + 1] != '':
                new.append(ch)
                new.append(' ')
                changed += 1
                i += 1
                continue
            new.append(ch)
            i += 1
        out.append(''.join(new))
    return out, changed


def expand_one_line_blocks(lines, masks):
    """1-6 / 1-7：把  if (x) { body; }  拆成三行。"""
    changed = 0
    out = []
    for idx, line in enumerate(lines):
        s = line.rstrip()
        m = re.match(r'^(\s*)((?:else\s+)?if|for|while)\s*\(.*\)\s*\{\s*([^{}]+?)\s*\}\s*$', s)
        if not m:
            out.append(line)
            continue
        mask = masks[idx]
        # 确保这一行有真实代码，不是注释
        if s.count('{') != 1 or s.count('}') != 1:
            out.append(line)
            continue
        if '#' in mask[:len(m.group(1)) + 3]:
            out.append(line)
            continue
        indent, kw, body = m.group(1), m.group(2), m.group(3)
        if not body.strip() or body.strip().startswith('/*'):
            out.append(line)
            continue
        head = s[:s.rindex('{')].rstrip()
        out.append(head)
        out.append(indent + '{')
        out.append(indent + '    ' + body.strip())
        out.append(indent + '}')
        changed += 1
    return out, changed


def brace_balance(text):
    masks = mask_specials(text.split('\n'))
    opens = closes = 0
    for line, mask in zip(text.split('\n'), masks):
        opens += mask.count('{')
        closes += mask.count('}')
    return opens, closes


# ---------------------------------------------------------------- 等价性校验
TOKEN_RE = re.compile(r'''
      "(?:\\.|[^"\\])*"          # 字符串
    | '(?:\\.|[^'\\])*'          # 字符常量
    | [A-Za-z_]\w*               # 标识符 / 关键字
    | \d[\w.]*                   # 数字
    | ->|\+\+|--|<<=|>>=|<<|>>|<=|>=|==|!=|&&|\|\||[+\-*/%&|^]=
    | \S                         # 其它单字符
''', re.X)


def tokenize(text):
    """抽出「代码 token」序列；注释内容单独返回，不参与 token。"""
    toks = []
    comments = []
    i = 0
    n = len(text)
    in_block = False
    while i < n:
        ch = text[i]
        if in_block:
            j = text.find('*/', i)
            if j < 0:
                comments.append(text[i:])
                i = n
            else:
                comments.append(text[i:j])
                i = j + 2
                in_block = False
            continue
        if ch == '/' and i + 1 < n and text[i + 1] == '*':
            in_block = True
            i += 2
            continue
        if ch == '/' and i + 1 < n and text[i + 1] == '/':
            j = text.find('\n', i)
            if j < 0:
                j = n
            comments.append(text[i + 2:j])
            i = j
            continue
        if ch.isspace():
            i += 1
            continue
        m = TOKEN_RE.match(text, i)
        if not m:
            i += 1
            continue
        toks.append(m.group(0))
        i = m.end()
    return toks, comments


def equivalence(before, after):
    """返回 (是否等价, 说明)。等价 = token 序列相同且注释文本序列相同。"""
    tb, cb = tokenize(before)
    ta, ca = tokenize(after)
    if tb != ta:
        for k in range(min(len(tb), len(ta))):
            if tb[k] != ta[k]:
                lo = max(0, k - 12)
                return False, 'TOKEN 差异@%d: ...%s【%s】!=【%s】%s...' % (
                    k, ' '.join(tb[lo:k]), tb[k], ta[k], ' '.join(ta[k + 1:k + 9]))
        return False, 'TOKEN 长度不同 %d -> %d' % (len(tb), len(ta))
    # 注释只允许空白差异（去行尾空格），文字内容必须一致
    cb2 = [re.sub(r'\s+', ' ', c).strip() for c in cb]
    ca2 = [re.sub(r'\s+', ' ', c).strip() for c in ca]
    cb2 = [c for c in cb2 if c]
    ca2 = [c for c in ca2 if c]
    if cb2 != ca2:
        for k in range(min(len(cb2), len(ca2))):
            if cb2[k] != ca2[k]:
                return False, '注释差异@%d: 【%s】 != 【%s】' % (
                    k, cb2[k][:70], ca2[k][:70])
        return False, '注释条数不同 %d -> %d' % (len(cb2), len(ca2))
    return True, 'ok'


def process(path, apply_changes):
    text, enc, eol = read_text(path)
    orig = text.replace('\r\n', '\n')
    before = brace_balance(orig)

    lines = orig.split('\n')
    lines = [expand_tabs(l) for l in lines]
    lines = [l.rstrip() for l in lines]

    lines, changed = expand_one_line_blocks(lines, mask_specials(lines))
    masks = mask_specials(lines)
    lines, masks, c2 = split_trailing_brace(lines, masks)
    changed += c2
    lines, c3 = fix_comma_space(lines, masks)
    changed += c3

    new = '\n'.join(lines)
    after = brace_balance(new)
    if before != after:
        return path, changed, 'ABORT 花括号数改变 %s -> %s' % (before, after)

    ok, why = equivalence(orig, new)
    if not ok:
        return path, changed, 'ABORT ' + why

    # 保证末尾有且仅有一个换行
    new = new.rstrip('\n') + '\n'

    if new == orig:
        return path, 0, '无变化'

    if apply_changes:
        write_text(path, new, enc, eol)
        return path, changed, '已写回(%s/%s)' % (enc, 'CRLF' if eol == '\r\n' else 'LF')
    return path, changed, '待改(dry)'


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


def main(argv):
    apply_changes = '--apply' in argv
    args = [a for a in argv[1:] if not a.startswith('--')]
    if not args:
        print(__doc__)
        return 2
    files = collect(args)
    tot = 0
    for f in files:
        p, n, msg = process(f, apply_changes)
        tot += n
        if n or msg.startswith('ABORT'):
            print('%-58s %4d  %s' % (os.path.basename(p)[:56], n, msg))
    print('\n共 %d 个文件，%d 处改动，模式=%s'
          % (len(files), tot, 'APPLY' if apply_changes else 'DRY'))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
