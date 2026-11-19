#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""十六进制帧解析小工具（调试用）

用法示例：
    python frame_tool.py "01 03 0C 00 00 01 35 00 28 00 00 00 01 00 00 50 26"
    python frame_tool.py 01 03 00 00 00 06 C5 C8
    echo "01 03 02 FF CE 78 20" | python frame_tool.py -
    python frame_tool.py --dev ws231 --start 0x0001 "01 03 02 FF CE 78 20"

功能：CRC 校验（错了会告诉你正确值）、按功能码解释字段、温度按 int16 换算成 °C、
      一行里有多个帧时自动切分、字节数统计。

【为什么值得单独写一个】
    联调时最常见的三个问题都能一眼看出来：
      ① CRC 对不上（多半是波特率/串口参数不对，或者帧真的被干扰破坏了）
      ② 温度显示成 6548.6°C（说明把 int16 当 uint16 解析了）
      ③ 收到的是异常帧却被当成正常数据（没先看功能码的最高位）

【⚠️ 地址 1 有两重含义】
    STM32 的从站地址是 1，而 WS231【出厂地址也是 1】（必须先改成 2）。
    所以看到地址 1 时不能想当然：本工具默认按 STM32 解释，
    但如果是一帧"从 0x0000 读 6 个寄存器"的响应，那就是 WS231 的手册原帧。
    拿不准就用 --dev ws231 / --dev stm32 强制指定。
"""

import argparse
import re
import sys

try:
    sys.stdout.reconfigure(encoding="utf-8")
except Exception:
    pass


# =============================================================================
# CRC-16/MODBUS（多项式 0xA001 反射写法，初值 0xFFFF）
# =============================================================================
def crc16_modbus(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            if crc & 1:
                crc = (crc >> 1) ^ 0xA001
            else:
                crc >>= 1
    return crc & 0xFFFF


def crc_bytes(data):
    """返回报文里 CRC 的两个字节（低字节在前）"""
    c = crc16_modbus(data)
    return [c & 0xFF, (c >> 8) & 0xFF]


def crc_ok(frame):
    if len(frame) < 5:
        return False
    return crc16_modbus(frame[:-2]) == (frame[-2] | (frame[-1] << 8))


# =============================================================================
# 十六进制文本 -> 字节
# =============================================================================
def hex_to_bytes(text):
    cleaned = re.sub(r"0[xX]", " ", text)
    cleaned = re.sub(r"[^0-9A-Fa-f]", " ", cleaned)
    out = []
    for t in cleaned.split():
        if len(t) > 2:
            for i in range(0, len(t) - 1, 2):        # 允许 "01030C" 连写
                out.append(int(t[i:i + 2], 16))
        else:
            out.append(int(t, 16))
    return out


def hexs(data):
    return " ".join("%02X" % b for b in data)


# =============================================================================
# 寄存器表 —— 两台从站的顺序完全不同，不能共用
#   STM32：状态 / 光照 / 人体 / 温度 / 湿度 / 烟雾 / 风扇 / 故障 …
#   WS231：故障 / 温度 / 湿度 / 水浸 / 门磁 / 烟雾
# =============================================================================
STM32_REGS = {
    0x0000: ("STATUS", "u16", "状态位 bit0 采集有效 bit1 风扇开 bit2 告警 bit3 故障"),
    0x0001: ("LIGHT", "u16", "光照 lx"),
    0x0002: ("PRESENCE", "u16", "人体存在 0 无人 / 1 有人"),
    0x0003: ("TEMP", "i16", "温度 ×10，有符号"),
    0x0004: ("HUMIDITY", "u16", "湿度 %RH"),
    0x0005: ("SMOKE", "u16", "烟雾 0 无 / 1 有"),
    0x0006: ("FAN_STATE", "u16", "风扇实际状态"),
    0x0007: ("FAULT_CODE", "u16", "故障码"),
    0x0008: ("FAN_CMD", "u16", "风扇命令（只写）"),
    0x0009: ("BUZZER_CMD", "u16", "蜂鸣器命令（只写）"),
    0x000A: ("ALARM_RESET", "u16", "写 1 复位告警（只写）"),
    0x000B: ("SEQ", "u16", "主站序号（只写）"),
}

WS231_REGS = {
    0x0000: ("FAULT", "u16", "故障标记 0 正常 / 1 温湿度传感器异常"),
    0x0001: ("TEMP", "i16", "温度 ×10，有符号"),
    0x0002: ("HUMIDITY", "u16", "湿度 %RH"),
    0x0003: ("WATER", "u16", "水浸（预留）"),
    0x0004: ("DOOR", "u16", "门磁（预留）"),
    0x0005: ("SMOKE", "u16", "烟雾 0 无 / 1 有"),
    0x0010: ("DEV_ADDR", "u16", "从机地址寄存器（可写）"),
    0x0011: ("BAUDRATE", "u16", "波特率编码 0=9600 … 4=115200"),
    0x0012: ("VERSION", "u16", "版本号"),
}

EXC = {
    0x01: "功能码不支持", 0x02: "寄存器地址非法", 0x03: "数据值非法",
    0x04: "从站内部故障", 0x05: "确认（正在处理）", 0x06: "从站忙",
}

FC_NAME = {
    0x01: "读线圈", 0x02: "读离散输入", 0x03: "读保持寄存器",
    0x04: "读输入寄存器", 0x05: "写单个线圈", 0x06: "写单个保持寄存器",
    0x0F: "写多个线圈", 0x10: "写多个保持寄存器",
}


def lookup(reg, prefer):
    """查寄存器名。优先用 prefer 那张表，查不到再去另一张表里找（并标出来源）"""
    if prefer == "ws231":
        first, second = (WS231_REGS, "WS231"), (STM32_REGS, "STM32")
    else:
        first, second = (STM32_REGS, "STM32"), (WS231_REGS, "WS231")
    if reg in first[0]:
        e = first[0][reg]
        return e[0], e[1], e[2], first[1]
    if reg in second[0]:
        e = second[0][reg]
        return e[0], e[1], e[2], second[1] + " 表"
    return None


def fmt_temp(raw):
    """×10 的 int16 值 → °C 字符串（负数要显示成 -5.0 而不是 0.5）"""
    t = raw - 0x10000 if raw >= 0x8000 else raw
    a = abs(t)
    return "%s%d.%d °C（原始 0x%04X）" % ("-" if t < 0 else "", a // 10, a % 10, raw)


# =============================================================================
# 猜这一帧有多长（用于切分和 CRC 校验）
# =============================================================================
def guess_length(buf, i):
    if len(buf) - i < 2:
        return []
    fc = buf[i + 1]
    cands = []

    if fc & 0x80:
        cands.append(5)                                   # 异常响应固定 5 字节
    if fc in (0x03, 0x04):
        if len(buf) - i >= 3:
            bc = buf[i + 2]
            if bc % 2 == 0 and 2 <= bc <= 250:
                cands.append(5 + bc)                      # 响应帧
        cands.append(8)                                   # 请求帧
    elif fc == 0x06:
        cands.append(8)
    elif fc == 0x10:
        if len(buf) - i >= 6:
            cands.append(9 + (((buf[i + 4] << 8) | buf[i + 5]) * 2))
        cands.append(8)                                   # 响应帧
    elif fc == 0x0F:
        if len(buf) - i >= 6:
            n = (buf[i + 4] << 8) | buf[i + 5]
            cands.append(9 + (n + 7) // 8)

    for c in (5, 6, 7, 8, 9, 10, 12, 14, 17):
        cands.append(c)

    seen, out = set(), []
    for c in cands:
        if c not in seen and 4 <= c <= len(buf) - i:
            seen.add(c)
            out.append(c)
    return out


def primary_length(buf, i):
    """结构上唯一能确定的帧长（不看 CRC）。

    专门用于"帧在、但 CRC 错了"的情况：这时候最该告诉用户的是
    "正确 CRC 应该是多少"，而不是把整帧当垃圾吐出来。
    """
    if len(buf) - i < 2 or buf[i] == 0:
        return None
    fc = buf[i + 1]
    if fc & 0x80:
        return 5
    if fc in (0x03, 0x04):
        if len(buf) - i >= 3:
            bc = buf[i + 2]
            if bc % 2 == 0 and 2 <= bc <= 250 and len(buf) - i >= 5 + bc:
                return 5 + bc
        return 8 if len(buf) - i >= 8 else None
    if fc == 0x06:
        return 8 if len(buf) - i >= 8 else None
    if fc == 0x10 and len(buf) - i >= 6:
        if len(buf) - i == 8:
            return 8
        n = (buf[i + 4] << 8) | buf[i + 5]
        if len(buf) - i >= 9 + n * 2:
            return 9 + n * 2
    return None


def split_frames(buf):
    """把一串字节切成帧，返回 (帧列表, 没认出来的字节数)

    优先挑 CRC 校验通过的长度；一个都验不过时，退而用"结构上能确定"的长度，
    这样坏帧也能被打印出来（并告诉你正确 CRC 是多少）。
    """
    frames, i, dropped = [], 0, 0
    while len(buf) - i >= 5:
        hit = None
        for c in guess_length(buf, i):
            if crc_ok(buf[i:i + c]):
                hit = c
                break
        if hit is None:
            p = primary_length(buf, i)
            if p is not None and len(buf) - i >= p:
                frames.append(buf[i:i + p])
                i += p
                continue
            i += 1                     # 认不出就往后挪一个字节重找帧头
            dropped += 1
            continue
        frames.append(buf[i:i + hit])
        i += hit
    dropped += len(buf) - i
    return frames, dropped


def pick_device(addr, start_reg, count, force):
    """决定用哪张寄存器表。返回 (dev, 是否有歧义)"""
    if force != "auto":
        return force, False
    if addr == 2:
        return "ws231", False
    if addr == 1:
        # WS231 出厂地址也是 1：从 0x0000 读 6 个寄存器的响应 = 手册原帧
        if start_reg == 0 and count == 6:
            return "ws231", True
        return "stm32", True
    return "stm32", False


# =============================================================================
# 解释一帧
# =============================================================================
def describe(frame, index, start_reg, force_dev, quiet):
    addr, fc = frame[0], frame[1]
    print("帧 %d：共 %d 字节" % (index, len(frame)))
    print("  原始  : %s" % hexs(frame))

    if crc_ok(frame):
        c = crc16_modbus(frame[:-2])
        print("  CRC   : ✅ 正确（报文里是 %02X %02X，16 位值 0x%04X）"
              % (frame[-2], frame[-1], c))
    else:
        want = crc_bytes(frame[:-2])
        print("  CRC   : ❌ 错误（报文里是 %02X %02X，应该是 %02X %02X）"
              % (frame[-2], frame[-1], want[0], want[1]))
        print("          多半是波特率/串口参数不一致，或者这帧真被干扰破坏了")

    # ---- 异常响应：先看功能码最高位 ----
    if fc & 0x80:
        code = frame[2] if len(frame) > 2 else 0
        print("  从站  : 地址 %d" % addr)
        print("  功能  : 0x%02X —— 异常响应（原功能码 0x%02X）" % (fc, fc & 0x7F))
        print("  异常码: 0x%02X %s" % (code, EXC.get(code, "未知")))
        print("          ⚠️ 解析响应前必须先看功能码最高位，"
              "否则会把异常帧当成正常数据用")
        print("")
        return

    name = FC_NAME.get(fc, "未知功能码")
    is_read = fc in (0x03, 0x04)

    # ---- 读请求：8 字节 ----
    if is_read and len(frame) == 8:
        s = (frame[2] << 8) | frame[3]
        n = (frame[4] << 8) | frame[5]
        dev, amb = pick_device(addr, s, n, force_dev)
        print("  从站  : 地址 %d（%s）" % (addr, "WS231" if dev == "ws231" else "STM32 节点"))
        if amb:
            print("          ⚠️ 地址 1 有歧义：STM32 是 1，WS231 出厂地址也是 1")
        print("  功能  : 0x%02X %s · 请求帧" % (fc, name))
        print("  起始  : 0x%04X" % s)
        print("  数量  : %d 个寄存器（响应会带 %d 字节数据）" % (n, n * 2))
        print("  数据域: 0 字节（请求帧不带数据）")
        print("")
        return

    # ---- 读响应：5 + 字节数 ----
    if is_read:
        bc = frame[2]
        count = bc // 2
        dev, amb = pick_device(addr, start_reg, count, force_dev)
        table = WS231_REGS if dev == "ws231" else STM32_REGS
        print("  从站  : 地址 %d（%s）" % (addr, "WS231" if dev == "ws231" else "STM32 节点"))
        if amb:
            print("          ⚠️ 地址 1 有歧义（WS231 出厂也是 1）；"
                  "如不对请用 --dev ws231 / --dev stm32")
        print("  功能  : 0x%02X %s · 响应帧" % (fc, name))
        print("  字节数: %d（= %d 个寄存器）" % (bc, count))
        if bc % 2 != 0:
            print("          ⚠️ 字节数不是偶数，这帧肯定是坏的")
        if len(frame) != bc + 5:
            print("          ⚠️ 实际长度 %d ≠ 5+%d，长度与字节数字段对不上"
                  % (len(frame), bc))
        print("  寄存器:")
        for k in range(count):
            raw = (frame[3 + k * 2] << 8) | frame[3 + k * 2 + 1]
            a = start_reg + k
            got = lookup(a, dev)
            if got:
                rname, rtype, rnote, src = got
                val = fmt_temp(raw) if rtype == "i16" else str(raw)
                print("    [0x%04X] %-10s = %-24s %s%s"
                      % (a, rname, val, rnote, "" if src.startswith(dev.upper()[:2]) or
                         ("WS231" if dev == "ws231" else "STM32") in src else "（%s）" % src))
            else:
                print("    [0x%04X] %-10s = %d" % (a, "?", raw))
        if start_reg != 0:
            print("          （地址按 --start 0x%04X 推算）" % start_reg)
        print("")
        return

    # ---- 0x06 写单个 ----
    if fc == 0x06 and len(frame) >= 8:
        r = (frame[2] << 8) | frame[3]
        v = (frame[4] << 8) | frame[5]
        dev, _ = pick_device(addr, r, 1, force_dev)
        got = lookup(r, dev)
        print("  从站  : 地址 %d" % addr)
        print("  功能  : 0x06 写单个保持寄存器")
        print("  寄存器: 0x%04X%s" % (r, "（%s）" % got[0] if got else ""))
        print("  值    : %d" % v)
        if r == 0x0010:
            print("          ★ 0x0010 是 WS231 的从机地址寄存器，"
                  "写 %d 就是把它的地址改成 %d" % (v, v))
            print("            注意：响应帧仍用【旧地址】回；改完必须换新地址问，"
                  "否则会一直超时")
        print("  提示  : 0x06 的响应与请求逐字节相同（原样回显）")
        print("")
        return

    # ---- 0x10 写多个 ----
    if fc == 0x10 and len(frame) >= 8:
        s = (frame[2] << 8) | frame[3]
        n = (frame[4] << 8) | frame[5]
        print("  从站  : 地址 %d" % addr)
        print("  功能  : 0x10 写多个保持寄存器")
        if len(frame) == 8:
            print("  类型  : 响应帧（只回显起始地址和数量）")
            print("  起始  : 0x%04X   数量: %d" % (s, n))
            print("")
            return
        print("  类型  : 请求帧")
        print("  起始  : 0x%04X   数量: %d   字节数: %d" % (s, n, frame[6]))
        for k in range(min(n, (len(frame) - 9) // 2)):
            raw = (frame[7 + k * 2] << 8) | frame[7 + k * 2 + 1]
            a = s + k
            got = lookup(a, "stm32")
            print("    写到 [0x%04X] %s = %d" % (a, got[0] if got else "?", raw))
        print("")
        return

    # ---- 其它 ----
    print("  从站  : 地址 %d" % addr)
    print("  功能  : 0x%02X %s" % (fc, name))
    if not quiet:
        print("  数据域: %d 字节 —— %s" % (len(frame) - 4, hexs(frame[2:-2])))
        print("  说明  : 本项目只实现 0x03 / 0x04 / 0x06 / 0x10，其余不解释")
    print("")


def main():
    ap = argparse.ArgumentParser(description="Modbus RTU 十六进制帧解析")
    ap.add_argument("frames", nargs="*", help="十六进制字节；用 - 表示从 stdin 读")
    ap.add_argument("--start", default="0x0000",
                    help="读响应的起始寄存器地址（响应帧不带这个信息），默认 0x0000")
    ap.add_argument("--dev", default="auto", choices=["auto", "stm32", "ws231"],
                    help="用哪张寄存器表，默认 auto（按地址猜）")
    ap.add_argument("--quiet", action="store_true", help="少打印数据域原始字节")
    args = ap.parse_args()

    text = " ".join(args.frames)
    if not args.frames or text.strip() == "-":
        text = sys.stdin.read()

    buf = hex_to_bytes(text)
    if not buf:
        print('没有解析出任何字节。用法：python frame_tool.py "01 03 00 00 00 06 C5 C8"')
        return 2

    try:
        start_reg = int(args.start, 0)
    except ValueError:
        print("错误：--start 只接受数字，如 0x0003")
        return 2

    frames, dropped = split_frames(buf)
    print("========================================")
    print(" 输入 %d 字节，切出 %d 帧%s"
          % (len(buf), len(frames),
             ("，有 %d 个字节没能组成帧" % dropped) if dropped else ""))
    print("========================================\n")

    for i, f in enumerate(frames, 1):
        describe(f, i, start_reg, args.dev, args.quiet)

    if dropped:
        print("⚠️ 有 %d 个字节没能组成合法帧（CRC 全对不上）——" % dropped)
        print("   要么是帧头错位，要么这些字节本来是垃圾或半个帧。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
