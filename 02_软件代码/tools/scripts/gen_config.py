#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
从 config/params.csv 生成两个产物：
  firmware/src/config/config_gen.h   （编译期宏，给 STM32）
  gateway/config/gateway.conf        （运行期 key=value 文本，给网关）

用法：
    python tools/scripts/gen_config.py
    python tools/scripts/gen_config.py --csv config/params.csv
    python tools/scripts/gen_config.py --out-conf tmp/gateway.conf

CSV 约定（表头行可以出现在文件中间，前面允许有注释）：
    key,value,unit,used_by,note
  - 空行跳过
  - # 开头的行是注释：
      * "# ---------- 小节名 ----------"  → 当作产物里的小节标题
      * 看起来像参数行（第一段是点分参数名）→ 当作"被注释掉的模板行"，抄进产物
      * 其它 → 当作自由注释
  - used_by 按 + 切成 token 精确匹配：
      含 fw        → 进 config_gen.h
      含 gw 或 sim → 进 gateway.conf
"""

import argparse
import csv
import io
import os
import re
import sys

try:
    sys.stdout.reconfigure(encoding="utf-8")
except Exception:
    pass

FIELDS = ["key", "value", "unit", "used_by", "note"]

# 点分参数名：sensor.bh1750.period 这种
KEY_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*(\.[A-Za-z0-9_]+)+$")
# 被横线包起来的小节标题：---------- 传感器采集周期 ----------
SECTION_RE = re.compile(r"^-{2,}\s*(.+?)\s*-{2,}$")

HEADER_H = """/*==============================================================================
 * config_gen.h
 *
 * Copyright (C) 2026, 汪贤云 (WXY666). All rights reserved.
 * Author   : WXY666
 * Version  : V1.0
 * Date     : 2026-12-10
 * Function : 全部可配参数的宏定义，固件侧配置的唯一来源
 * History  : 2026-12-10  V1.0  按华为规范 2-2 补齐文件头六字段
 *
 * ★ 本文件由 tools/scripts/gen_config.py 从 config/params.csv 自动生成，【不要手改】。
 *   要改参数请改 config/params.csv，然后重新生成：
 *       python tools/scripts/gen_config.py
 *
 * 【命名规则】ctrl.temp.on → CFG_CTRL_TEMP_ON
 * 【单位】参数值一律是整数，单位写在注释里（如 0.1C 表示 0.1 摄氏度）。
 *         固件里不做浮点比较，所以温度阈值直接用整数比（300 就是 30.0°C）。
 *==============================================================================*/

#ifndef __CONFIG_GEN_H__
#define __CONFIG_GEN_H__

"""

HEADER_CONF = """# ★ 本文件由 tools/scripts/gen_config.py 从 config/params.csv 自动生成，不要手改。
#   重新生成：python tools/scripts/gen_config.py
#   格式：一行一个 key=value，# 开头是注释

"""


def macro_name(key):
    """ctrl.temp.on -> CFG_CTRL_TEMP_ON"""
    return "CFG_" + re.sub(r"[^0-9A-Za-z]+", "_", key).strip("_").upper()


def is_int(text):
    return re.fullmatch(r"[+-]?\d+", text) is not None


def is_float(text):
    try:
        float(text)
        return True
    except ValueError:
        return False


def c_literal(value, unit):
    """把 CSV 的值转成 C 字面量，返回 (宏名后缀, 字面量, 附加说明)"""
    value = value.strip()
    if is_int(value):
        lit = value + "U" if not value.startswith("-") else "(" + value + ")"
        return "", lit, None
    if is_float(value) and unit.strip() in ("C", "c"):
        # 温度写成了小数（如 30.0）：按规范转成 ×10 的整数，避免固件里用浮点
        x10 = int(round(float(value) * 10))
        return "_X10", str(x10), "%s C 换算成 ×10 整数" % value
    if is_float(value):
        return "", value + "f", None
    return "", '"%s"' % value.replace('"', '\\"'), None


def parse_csv(path):
    """返回 (生效行, 被注释掉的模板行, 自由注释)"""
    rows, skipped, frees = [], [], []
    header = None
    section = ""

    with io.open(path, "r", encoding="utf-8-sig", newline="") as fh:
        lines = fh.read().splitlines()

    for raw in lines:
        line = raw.strip()
        if not line:
            continue

        if line.startswith("#"):
            # 表头之前的注释是文件级说明（怎么用这个 CSV），不进产物
            if header is None:
                continue
            body = line.lstrip("#").strip()
            sec = SECTION_RE.match(body)
            if sec:
                section = sec.group(1)
                frees = []
            elif "," in body and KEY_RE.match(body.split(",")[0].strip()):
                skipped.append(body)          # 被注释掉的模板参数行
            else:
                frees.append(body)            # 普通说明文字
            continue

        if header is None:
            header = [c.strip() for c in line.split(",")]
            if header[:3] != FIELDS[:3]:
                raise SystemExit("错误：%s 的 CSV 表头应为 %s" % (path, ",".join(FIELDS)))
            continue

        parts = next(csv.reader([line]))
        parts = [p.strip() for p in parts] + [""] * len(FIELDS)
        row = dict(zip(FIELDS, parts[:len(FIELDS)]))
        if not row["key"]:
            continue
        row["section"] = section
        row["free"] = frees
        frees = []
        rows.append(row)

    if header is None:
        raise SystemExit("错误：%s 里找不到 CSV 表头" % path)

    return rows, skipped, frees


def unit_note(row):
    """note 和 unit 合成一句注释，例：STM32 轮询周期（ms）"""
    note = row["note"].strip()
    unit = row["unit"].strip()
    if unit and unit != "-":
        return ("%s（%s）" % (note, unit)) if note else unit
    return note


def build_header(rows, skipped):
    out = [HEADER_H]
    cur_sec = None
    if not rows:
        out.append("/* 警告：params.csv 里没有 used_by 含 fw 的生效参数 */\n\n")
    for r in rows:
        if r["section"] != cur_sec:
            cur_sec = r["section"]
            out.append("\n/* ---- %s ---- */\n" % (cur_sec or "参数"))
        for f in r["free"]:
            out.append("/* %s */\n" % f)
        suffix, lit, extra = c_literal(r["value"], r["unit"])
        note = unit_note(r)
        if extra:
            note = ("%s；%s" % (note, extra)) if note else extra
        out.append("#define %-28s %-12s /* %s */\n"
                   % (macro_name(r["key"]) + suffix, lit, note))
    out.append("\n")

    if skipped:
        out.append("/* ---- 以下是从 params.csv 抄来的模板行，目前被 # 注释掉了 ----\n"
                   " * 要用它们：去掉 params.csv 里对应行的 #，然后重新生成\n")
        for s in skipped:
            out.append(" *   %s\n" % s)
        out.append(" */\n\n")

    out.append("#endif /* __CONFIG_GEN_H__ */\n")
    return out


def build_conf(rows, skipped):
    out = [HEADER_CONF]
    cur_sec = None
    if not rows:
        out.append("# 警告：params.csv 里没有 used_by 含 gw/sim 的生效参数\n\n")
    for r in rows:
        if r["section"] != cur_sec:
            cur_sec = r["section"]
            out.append("\n# ---- %s ----\n" % (cur_sec or "参数"))
        for f in r["free"]:
            out.append("# %s\n" % f)
        toks = r["used_by"].split("+")
        if "sim" in toks and "gw" not in toks:
            out.append("# [模拟器] %s\n" % unit_note(r))
        elif unit_note(r):
            out.append("# %s\n" % unit_note(r))
        out.append("%s=%s\n" % (r["key"], r["value"]))
    out.append("\n")

    if skipped:
        out.append("# ---- 以下是从 params.csv 抄来的模板行，目前被 # 注释掉了 ----\n")
        for s in skipped:
            out.append("# 未启用：%s\n" % s)
        out.append("\n")
    return out


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    root = os.path.dirname(os.path.dirname(here))          # tools/scripts/ -> 仓库根

    ap = argparse.ArgumentParser(description="从 params.csv 生成固件配置头和网关配置")
    ap.add_argument("--csv", default=os.path.join(root, "config", "params.csv"))
    ap.add_argument("--out-h", default=os.path.join(root, "firmware", "src", "config", "config_gen.h"))
    ap.add_argument("--out-conf", default=os.path.join(root, "gateway", "config", "gateway.conf"))
    ap.add_argument("--enc-h", default="gbk",
                    help="config_gen.h 的编码。Keil(ARMCC) 在中文 Windows 上按 GBK 解析，默认 gbk；"
                         "若你的 Keil 用 UTF-8 可传 utf-8")
    args = ap.parse_args()

    rows, skipped, _ = parse_csv(args.csv)

    fw_rows = [r for r in rows if "fw" in r["used_by"].split("+")]
    gw_rows = [r for r in rows if ({"gw", "sim"} & set(r["used_by"].split("+")))]
    bad = [r["key"] for r in rows if not ({"fw", "gw", "sim"} & set(r["used_by"].split("+")))]

    # 确定性输出：同样的输入必然得到同样的字节
    #
    # ★ 编码要分开定：
    #   config_gen.h 给 ARMCC（Keil）读。Keil 在中文 Windows 上按 GBK 解析源文件，
    #   如果写成 UTF-8，里面的中文注释会报
    #       warning #870-D: invalid multibyte character sequence
    #   所以这里必须写 GBK。改回 utf-8 会让 Keil 侧出现一批这种警告。
    #   gateway.conf 给 Linux 网关读，UTF-8 是最合适的。
    for path, lines, enc in ((args.out_h,    build_header(fw_rows, skipped), args.enc_h),
                             (args.out_conf, build_conf(gw_rows, skipped),   "utf-8")):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with io.open(path, "w", encoding=enc, newline="\n") as fh:
            fh.write("".join(lines))

    print("输入            : %s" % args.csv)
    print("生效参数        : %d 条（fw %d 条，gw/sim %d 条）"
          % (len(rows), len(fw_rows), len(gw_rows)))
    print("被 # 注释的模板 : %d 条（已作为注释抄进产物，照着填即可）" % len(skipped))
    print("生成 config_gen.h : %s（%d 个宏，编码 %s）" % (args.out_h, len(fw_rows), args.enc_h))
    print("生成 gateway.conf : %s（%d 条 key=value）" % (args.out_conf, len(gw_rows)))
    if bad:
        print("警告：以下参数的 used_by 既不含 fw 也不含 gw/sim，会被忽略：%s"
              % ", ".join(bad))
    if not rows:
        print("")
        print("警告：params.csv 里没有生效参数（全被 # 注释掉了），产物只有表头。")


if __name__ == "__main__":
    main()
