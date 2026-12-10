#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""
华为规范 4-2 魔法数字整改（本工程专用）
------------------------------------------------------------
做法：在文件顶部插入「本文件常量」宏定义块，再把裸数字替换成宏名。
      宏值与被替换的数字完全一致，因此生成的目标代码不应发生任何变化
      —— 改完用编译后的二进制 MD5 比对即可证明。

用法： python fix_magic.py --dry | --apply [文件名关键字]
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fix_file_header as F

FW = (r"G:/仓储环境监测与AI分析系统/别人的   云边数智仓储系统_warehouse-system"
      r"/云边数智仓储系统_warehouse-system/02_软件代码/firmware")

# relpath -> { "anchor": 插入位置标记行, "defines": [(宏名, 值, 注释)], "repl": [(行号, 原文, 新文)] }
D = {}

# ============================================================ sensor_manager.c
D["src/app/sensor_manager.c"] = {
 "anchor": "#if (SENSOR_SIM_FALLBACK != 0U)",
 "defines": [
   ("SM_MS_PER_SEC", "1000U", "毫秒/秒"),
   ("SM_SIM_CYCLE_S", "60U", "模拟曲线周期 60 秒"),
   ("SM_T_RISE_START_S", "10U", "0~9 秒恒定 27.0C"),
   ("SM_T_RISE_END_S", "40U", "10~39 秒线性爬升到 32.0C"),
   ("SM_T_PLATEAU_END_S", "50U", "40~49 秒保持 32.0C"),
   ("SM_T_LOW_X10", "270U", "端点低 27.0C（0.1C 单位）"),
   ("SM_T_HIGH_X10", "320U", "端点高 32.0C（0.1C 单位）"),
   ("SM_T_SPAN_X10", "50U", "两端点温差 5.0C（0.1C 单位）"),
   ("SM_T_RISE_SPAN_S", "30U", "爬升段跨度 30 秒"),
   ("SM_T_FALL_SPAN_S", "10U", "回落段跨度 10 秒"),
   ("SM_SIM_HUMI_BASE", "48U", "无传感器时模拟湿度基数 %RH"),
   ("SM_SIM_HUMI_SPAN", "5U", "模拟湿度浮动幅度 %RH"),
   ("SM_SIM_STEP_MS", "5000U", "模拟值每 5 秒变一次"),
   ("SM_DHT_START_LOW_US", "30U", "主机起始低电平 30us，DHT22 规格值"),
   ("SM_DHT_BIT_SAMPLE_US", "40U", "每位先低 40us 再采样，用来区分 0/1"),
   ("SM_DHT_EDGE_GUARD", "20000U", "等边沿的防死等上限"),
   ("SM_ADC_GUARD_MAX", "200000U", "等 ADC 转换完成的防死等上限"),
   ("SM_BIT_ONE", "0x01U", "位值 1"),
   ("SM_X10", "10U", "整数与 0.1 单位的换算系数"),
   ("SM_HUMI_RAW_MAX", "100U", "湿度原始值上限 %RH"),
   ("SM_TEMP_RAW_MAX", "80U", "温度原始值上限 C"),
   ("SM_HUMI_VALID_X10", "1000U", "合法湿度上限 100.0%RH（0.1 单位）"),
   ("SM_TEMP_VALID_MIN_X10", "(-400)", "合法温度下限 -40.0C（0.1 单位）"),
   ("SM_TEMP_VALID_MAX_X10", "800", "合法温度上限 80.0C（0.1 单位）"),
   ("SM_TEMP_ABS_MASK", "0x7FU", "温度绝对值掩码"),
   ("SM_TEMP_SIGN_MASK", "0x80U", "温度符号位"),
   ("SM_PRINT_PERIOD_MS", "1000U", "串口打印周期 1 秒"),
 ],
 "repl": [
   (97,  "(now_ms / 1000U) % 60U", "(now_ms / SM_MS_PER_SEC) % SM_SIM_CYCLE_S"),
   (99,  "if (p < 10U)", "if (p < SM_T_RISE_START_S)"),
   (101, "(int16_t)270", "(int16_t)SM_T_LOW_X10"),
   (103, "if (p < 40U)", "if (p < SM_T_RISE_END_S)"),
   (105, "(int16_t)(270U + (p - 10U) * 50U / 30U)",
          "(int16_t)(SM_T_LOW_X10 + (p - SM_T_RISE_START_S) * SM_T_SPAN_X10 / SM_T_RISE_SPAN_S)"),
   (107, "if (p < 50U)", "if (p < SM_T_PLATEAU_END_S)"),
   (109, "(int16_t)320", "(int16_t)SM_T_HIGH_X10"),
   (111, "(int16_t)(320U - (p - 50U) * 50U / 10U)",
          "(int16_t)(SM_T_HIGH_X10 - (p - SM_T_PLATEAU_END_S) * SM_T_SPAN_X10 / SM_T_FALL_SPAN_S)"),
   (245, "Delay_us(30U)", "Delay_us(SM_DHT_START_LOW_US)"),
   (256, "> 20000U", "> SM_DHT_EDGE_GUARD"),
   (264, "> 20000U", "> SM_DHT_EDGE_GUARD"),
   (278, "> 20000U", "> SM_DHT_EDGE_GUARD"),
   (283, "Delay_us(40U)", "Delay_us(SM_DHT_BIT_SAMPLE_US)"),
   (287, "| 0x01U", "| SM_BIT_ONE"),
   (292, "> 20000U", "> SM_DHT_EDGE_GUARD"),
   (313, "(buf[0] <= 100U) && (buf[2] <= 80U)",
          "(buf[0] <= SM_HUMI_RAW_MAX) && (buf[2] <= SM_TEMP_RAW_MAX)"),
   (315, "(uint16_t)buf[0] * 10U", "(uint16_t)buf[0] * SM_X10"),
   (316, "(int16_t)buf[2] * 10)", "(int16_t)buf[2] * SM_X10)"),
   (322, "& 0x7FU", "& SM_TEMP_ABS_MASK"),
   (323, "& 0x80U", "& SM_TEMP_SIGN_MASK"),
   (381, "> 200000U", "> SM_ADC_GUARD_MAX"),
   (466, "(h <= 1000U) && (t > -400) && (t < 800)",
          "(h <= SM_HUMI_VALID_X10) && (t > SM_TEMP_VALID_MIN_X10) && (t < SM_TEMP_VALID_MAX_X10)"),
   (471, "h / 10U", "h / SM_X10"),
   (489, "48U + (uint16_t)((now_ms / 5000U) % 5U)",
          "SM_SIM_HUMI_BASE + (uint16_t)((now_ms / SM_SIM_STEP_MS) % SM_SIM_HUMI_SPAN)"),
   (589, ">= 1000U", ">= SM_PRINT_PERIOD_MS"),
   (592, "tv / 10)", "tv / SM_X10)"),
   (593, "tv % 10)", "tv % SM_X10)"),
 ],
}


def apply_one(rel, spec, dry):
    path = os.path.join(FW, rel)
    text, enc, eol = F.read_text(path)
    lines = text.replace('\r\n', '\n').split('\n')

    # 1) 逐行替换，从下往上，避免行号漂移
    done = 0
    for no, old, new in sorted(spec["repl"], reverse=True):
        line = lines[no - 1]
        if old not in line:
            print("  ! 未匹配 L%d: %s" % (no, old[:50]))
            continue
        lines[no - 1] = line.replace(old, new, 1)
        done += 1

    # 2) 插入常量块
    anchor = spec["anchor"]
    idx = None
    for i, l in enumerate(lines):
        if anchor in l:
            idx = i
            break
    if idx is None:
        print("  ! 锚点未找到:", anchor)
        return 0

    block = ['/*' + '=' * 76,
             ' * 本文件常量（规范 4-2：有物理含义的数字必须命名，不许直接写裸数字）',
             ' *=' + '=' * 75 + '*/']
    for name, val, note in spec["defines"]:
        block.append('#define %-22s %-10s /* %s */' % (name, val, note))
    block.append('')
    lines[idx:idx] = block

    new = '\n'.join(lines)
    if not new.endswith('\n'):
        new += '\n'
    if not dry:
        F.write_text(path, new, enc, eol)
    return done


def main():
    dry = '--apply' not in sys.argv
    want = [a for a in sys.argv[1:] if not a.startswith('--')]
    total = 0
    for rel in sorted(D):
        if want and not any(w in rel for w in want):
            continue
        n = apply_one(rel, D[rel], dry)
        total += n
        print('%-28s %2d 处替换  %s' % (os.path.basename(rel), n, 'dry' if dry else '已写'))
    print('\n合计 %d 处，模式=%s' % (total, 'DRY' if dry else 'APPLY'))


if __name__ == '__main__':
    main()
