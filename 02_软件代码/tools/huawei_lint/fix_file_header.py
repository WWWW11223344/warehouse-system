#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""
华为规范 2-2 / 2-3 文件头注释补全器
------------------------------------------------------------
做法：不新加一整块，而是在文件原有的说明块内部补齐缺失字段，
      字段值尽量复用原块已有的「作用：」描述，避免重复与空话。

补齐字段（2-2 头文件 / 2-3 源文件 共同要求）：
    Copyright / Author / Version / Date / Function / History

用法：
    python fix_file_header.py --dry  <路径...>
    python fix_file_header.py --apply <路径...>
"""

import os
import re
import sys

SKIP_DIRS = ('cmsis', 'stm32_stdperiph', 'third_party', 'FreeRTOS',
             'build', 'Objects', 'Listings', '.git')

AUTHOR = 'WXY666'
OWNER = '汪贤云'
VERSION = 'V1.0'
DATE = '2026-12-10'

FIELDS = ('copyright', 'author', 'version', 'date', 'function', 'history')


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
    # 必须先编码成功再打开文件：
    #   open(path, 'wb') 会立刻把文件截断为 0 字节，
    #   若此时 encode() 抛异常，原文件就永久丢失了（本脚本曾因此毁过
    #   apps/freertos/main.c 一次，已用 git 恢复）。
    data = text.encode(enc)
    with open(path, 'wb') as fp:
        fp.write(data)


def find_block(lines):
    """找文件开头（前 8 行内）的 /* ... */ 说明块，返回 (起始行, 结束行) 或 None。"""
    start = None
    for i in range(min(8, len(lines))):
        s = lines[i].strip()
        if s.startswith('/*'):
            start = i
            break
        if s and not s.startswith('//') and not s.startswith('#'):
            return None
    if start is None:
        return None
    for j in range(start, min(start + 60, len(lines))):
        if '*/' in lines[j]:
            return start, j
    return None


def build_fields(lines, start, end, is_header, is_diag):
    """从原块中抽取 作用 文本，拼出缺失字段的行（不带前导  * ）。"""
    func = None
    for i in range(start, end + 1):
        m = re.search(r'(?:作用|功能)\s*[：:]\s*(.+)$', lines[i])
        if m:
            func = m.group(1).strip()
            break
    if not func:
        for i in range(start, end + 1):
            s = lines[i].strip().lstrip('*').strip()
            if not s:
                continue
            if s.startswith('/*') or s.startswith('//') or set(s) <= set('=-*'):
                continue
            if s.endswith('.c') or s.endswith('.h'):
                continue
            if re.match(r'^(所属|作用|功能|Copyright|Author|Version|Date|'
                        r'Function|History|Testing|@\w+)', s):
                continue
            if len(s) < 6:
                continue
            func = s
            break
    if not func:
        func = '见本文件内注释'

    out = []
    out.append('Copyright (C) 2026, %s (%s). All rights reserved.' % (OWNER, AUTHOR))
    out.append('Author   : %s' % AUTHOR)
    out.append('Version  : %s' % VERSION)
    out.append('Date     : %s' % DATE)
    out.append('Function : %s' % func)
    if is_diag:
        out.append('Testing  : 调测程序（依据规范 7-3 / 7-12，不计入产品代码）')
    out.append('History  : %s  %s  按华为《软件编程规范总则》整理首版'
               % (DATE, VERSION))
    return out


def process(path, apply_changes):
    text, enc, eol = read_text(path)
    body = text.replace('\r\n', '\n')
    lines = body.split('\n')

    head = '\n'.join(lines[:45]).lower()
    miss = [k for k in FIELDS if k not in head]
    if not miss:
        return path, 0, '已有完整头'

    is_header = path.endswith('.h')
    base = os.path.basename(path)
    is_diag = base.startswith('diag_') or base == 'hw_selftest.c'

    blk = find_block(lines)
    if blk is None:
        # 没有说明块：在最前面新加一整块
        fields = build_fields(lines, 0, min(3, len(lines) - 1), is_header, is_diag)
        new_block = ['/*' + '-' * 76,
                     ' * ' + base]
        new_block.append(' *')
        for f in fields:
            new_block.append(' * ' + f)
        new_block.append(' *' + '-' * 76 + '*/')
        new_block.append('')
        lines = new_block + lines
        changed = len(fields)
    else:
        start, end = blk
        fields = build_fields(lines, start, end, is_header, is_diag)
        # 插到「文件名那一行 + 空 * 行」之后；找不到就插在块首之后
        ins = start + 1
        for i in range(start, min(end + 1, start + 6)):
            if base in lines[i]:
                ins = i + 1
                if ins <= end and lines[ins].strip() in ('*', '*/', ''):
                    ins += 1
                break
        # 统一缩进：沿用块内其它行的写法
        indent = ''
        for i in range(start, end + 1):
            m = re.match(r'^(\s*)\*', lines[i])
            if m:
                indent = m.group(1) + '* '
                break
        add = [indent + f for f in fields]
        add.append(indent.rstrip())
        lines = lines[:ins] + add + lines[ins:]
        changed = len(fields)

    new = '\n'.join(lines)
    if not new.endswith('\n'):
        new += '\n'
    if new == body:
        return path, 0, '无变化'
    if apply_changes:
        write_text(path, new, enc, eol)
        return path, changed, '已补 %d 字段(%s)' % (changed, enc)
    return path, changed, '待补 %d 字段(dry)' % changed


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
        if n:
            print('%-56s %2d  %s' % (os.path.basename(p)[:54], n, msg))
    print('\n共 %d 文件，补 %d 处，模式=%s'
          % (len(files), tot, 'APPLY' if apply_changes else 'DRY'))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
