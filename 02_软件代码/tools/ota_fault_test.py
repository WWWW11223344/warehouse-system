# -*- coding: utf-8 -*-
"""
ota_fault_test.py —— OTA 异常保护测试（故障注入）

所属：tools/ · PC 端工具
依赖：复用 ota_test.py 的串口与帧工具（纯标准库），不重复实现

【为什么需要它】
    ota_test.py 只会走"正常路径"。而异常保护的每一道防线，
    都必须用【故意错误】的数据去打一遍才能证明它真的在起作用：
        · CRC 错会不会静默丢弃？
        · 没 BEGIN 就 DATA 会不会被拒？
        · offset 跳号会不会被拒？
        · 整包 CRC 不符会不会拒绝置升级标志？
    这些帧 ota_test.py 造不出来，只能自己拼。

【铁律：每个用例失败后，设备必须还活着】
    异常保护的意义不是"报个错"，而是【失败不影响运行】。
    所以每个用例结束时都会再探一次 0x03 —— 还能应答，才算真的保护住了。

    ★ 同时请盯着设备端串口：
      如果出现了新的一轮 "Bootloader 1.0-step5" 打印，
      说明设备被复位了（保护失效），这个用例算失败。

常用：
    # 跑全部用例
    python tools\\ota_fault_test.py --port COM7 --firmware app_v4.bin

    # 只跑某个
    python tools\\ota_fault_test.py --port COM7 --firmware app_v4.bin --case crc
    python tools\\ota_fault_test.py --port COM7 --firmware app_v4.bin --list
"""

import argparse
import os
import struct
import sys
import time

# 复用 ota_test.py 的串口与帧工具
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ota_test as ot


STATUS_NAME = ot.STATUS          # 0..5 → 名字


# ============================================================ 状态码
OTA_CLI_OK         = 0
OTA_CLI_ERR_STATE  = 1
OTA_CLI_ERR_OFFSET = 2
OTA_CLI_ERR_LEN    = 3
OTA_CLI_ERR_FLASH  = 4
OTA_CLI_ERR_CRC    = 5


class Injector:
    """把所有帧都发出去，但不抛异常 —— 异常保护测试要自己看 status"""

    def __init__(self, mb):
        self.mb = mb

    # ---------- 底层：发一帧，拿回原始响应 ----------
    def _xfer(self, payload, resp_len, timeout_ms):
        return self.mb._xfer(payload, resp_len, timeout_ms, allow_partial=True)

    # ---------- 私有功能码 ----------
    def begin(self, total, crc, version):
        p = bytes([0x41]) + struct.pack(">III", total, crc, version)
        _, r, dt = self._xfer(p, 9, self.mb.slow)
        return r, dt

    def data(self, offset, chunk):
        p = bytes([0x42]) + struct.pack(">I", offset) + bytes([len(chunk)]) + chunk
        _, r, dt = self._xfer(p, 9, self.mb.tmo)
        return r, dt

    def end(self):
        _, r, dt = self._xfer(bytes([0x43]), 9, self.mb.slow)
        return r, dt

    # ---------- 解读响应 ----------
    @staticmethod
    def parse(r, fc):
        """返回 (kind, value)；kind = 'exc' | 'status' | 'none'"""
        if len(r) < 5:
            return "none", None
        if r[1] == (fc | 0x80):
            return "exc", r[2]
        return "status", r[2]

    @staticmethod
    def desc(kind, val):
        if kind == "none":
            return "无响应"
        if kind == "exc":
            return "异常码 0x%02X" % val
        return "status=%d(%s)" % (val, STATUS_NAME.get(val, "?"))


# ============================================================ 探活
def alive(inf, mb, quiet=True):
    """发一条标准 0x03，确认从站还在应答"""
    _, r, _ = mb.probe(reg=0, count=1)
    ok = (len(r) >= 5) and ((r[1] & 0x80) == 0)
    if not quiet:
        print("      探活 0x03: %s" % ("OK" if ok else "无响应 ★"))
    return ok


# ============================================================ 各用例
def case_silent_crc(inf, mb, fw):
    """帧的 CRC 字节故意改错 → 必须【静默丢弃】，不回任何东西"""
    print("  做法: 发一帧 0x03，但把末尾 CRC 两个字节改坏")
    p = bytes([0x03]) + struct.pack(">HH", 0, 1)
    bad = bytearray(ot.frame(bytes([mb.slave]) + p))
    bad[-1] ^= 0xFF
    mb.ser.flush_rx()
    mb.ser.write(bytes(bad))
    r = mb.ser.read_avail(7, mb.tmo)

    ok = (len(r) == 0)
    print("  TX: %s   RX: %s" % (ot.hexs(bytes(bad)), ot.hexs(r) if r else "(无)"))
    print("  期望: 无响应（静默丢弃）  实际: %s  → %s"
          % ("无响应" if ok else "回话了", "PASS" if ok else "FAIL"))
    print("  ★ 设备端 dropped_crc 应该 +1")
    return ok


def case_silent_addr(inf, mb, fw):
    """发给别的从站地址 → 必须【静默】，否则会和总线上其它从站撞车"""
    print("  做法: 发一帧 0x03，但地址改成 2（本机是 1）")
    p = bytes([0x03]) + struct.pack(">HH", 0, 1)
    bad = ot.frame(bytes([2]) + p)
    mb.ser.flush_rx()
    mb.ser.write(bad)
    r = mb.ser.read_avail(7, mb.tmo)

    ok = (len(r) == 0)
    print("  TX: %s   RX: %s" % (ot.hexs(bad), ot.hexs(r) if r else "(无)"))
    print("  期望: 无响应（不是给我的）  实际: %s  → %s"
          % ("无响应" if ok else "回话了", "PASS" if ok else "FAIL"))
    print("  ★ 设备端 dropped_addr 应该 +1")
    return ok


def case_state(inf, mb, fw):
    """没发 0x41 就发 0x42 → 必须拒（ERR_STATE=1）"""
    print("  做法: 直接发一帧 0x42，不先发 0x41")
    r, _ = inf.data(0, fw[0:128])
    kind, val = Injector.parse(r, 0x42)
    ok = (kind == "status" and val == OTA_CLI_ERR_STATE)
    print("  RX: %s  → %s" % (ot.hexs(r) if r else "(无)", Injector.desc(kind, val)))
    print("  期望: status=1(ERR_STATE)  → %s" % ("PASS" if ok else "FAIL"))
    return ok


def case_offset(inf, mb, fw):
    """offset 跳号 → 必须拒（ERR_OFFSET=2），否则会写坏 Flash"""
    print("  做法: 发 0x41 开始，然后第一片就用 offset=256（跳过了 0）")
    total = len(fw)
    crc = ot.zlib.crc32(fw) & 0xFFFFFFFF
    r, _ = inf.begin(total, crc, 0x00040000)
    kind, val = Injector.parse(r, 0x41)
    if not (kind == "status" and val == OTA_CLI_OK):
        print("  0x41 就没成功: %s  → FAIL" % Injector.desc(kind, val))
        return False
    print("  0x41 OK")

    r, _ = inf.data(256, fw[0:128])
    kind, val = Injector.parse(r, 0x42)
    ok = (kind == "status" and val == OTA_CLI_ERR_OFFSET)
    print("  RX: %s  → %s" % (ot.hexs(r) if r else "(无)", Injector.desc(kind, val)))
    print("  期望: status=2(ERR_OFFSET)  → %s" % ("PASS" if ok else "FAIL"))
    return ok


def case_len(inf, mb, fw):
    """只传一部分就发 0x43 → 必须拒（ERR_LEN=3）"""
    print("  做法: 0x41 开始 → 只传 10 片 → 直接发 0x43")
    total = len(fw)
    crc = ot.zlib.crc32(fw) & 0xFFFFFFFF
    r, _ = inf.begin(total, crc, 0x00040000)
    kind, val = Injector.parse(r, 0x41)
    if not (kind == "status" and val == OTA_CLI_OK):
        print("  0x41 就没成功: %s  → FAIL" % Injector.desc(kind, val))
        return False

    for i in range(10):
        off = i * 128
        r, _ = inf.data(off, fw[off:off + 128])
        kind, val = Injector.parse(r, 0x42)
        if not (kind == "status" and val == OTA_CLI_OK):
            print("  第 %d 片就失败: %s  → FAIL" % (i + 1, Injector.desc(kind, val)))
            return False
        time.sleep(0.01)
    print("  已传 10/212 片（故意不传完）")

    r, dt = inf.end()
    kind, val = Injector.parse(r, 0x43)
    ok = (kind == "status" and val == OTA_CLI_ERR_LEN)
    print("  RX: %s  → %s  （耗时 %.2fs）" % (ot.hexs(r) if r else "(无)", Injector.desc(kind, val), dt))
    print("  期望: status=3(ERR_LEN)  → %s" % ("PASS" if ok else "FAIL"))
    return ok


def case_crc(inf, mb, fw):
    """头里的 CRC32 故意写错，但数据全传完 → 0x43 必须拒（ERR_CRC=5）"""
    print("  做法: 0x41 时把 crc32 故意 +1，数据照常传完，最后发 0x43")
    total = len(fw)
    good_crc = ot.zlib.crc32(fw) & 0xFFFFFFFF
    bad_crc = (good_crc + 1) & 0xFFFFFFFF
    print("  正确 CRC32 = 0x%08X，故意传 0x%08X" % (good_crc, bad_crc))

    r, _ = inf.begin(total, bad_crc, 0x00040000)
    kind, val = Injector.parse(r, 0x41)
    if not (kind == "status" and val == OTA_CLI_OK):
        print("  0x41 就没成功: %s  → FAIL" % Injector.desc(kind, val))
        return False

    n = (total + 127) // 128
    for i in range(n):
        off = i * 128
        r, _ = inf.data(off, fw[off:off + 128])
        kind, val = Injector.parse(r, 0x42)
        if not (kind == "status" and val == OTA_CLI_OK):
            print("  第 %d 片失败: %s  → FAIL" % (i + 1, Injector.desc(kind, val)))
            return False
        if (i + 1) % 40 == 0 or i == n - 1:
            print("    %d/%d 片" % (i + 1, n))
        time.sleep(0.01)

    r, dt = inf.end()
    kind, val = Injector.parse(r, 0x43)
    ok = (kind == "status" and val == OTA_CLI_ERR_CRC)
    print("  RX: %s  → %s  （耗时 %.2fs）" % (ot.hexs(r) if r else "(无)", Injector.desc(kind, val), dt))
    print("  期望: status=5(ERR_CRC)  → %s" % ("PASS" if ok else "FAIL"))
    print("  ★ 这一步失败是【好事】：说明坏固件没能置升级标志，A 区旧程序继续跑")
    return ok


CASES = [
    ("silent_crc", case_silent_crc, "CRC 错 → 静默丢弃"),
    ("silent_addr", case_silent_addr, "地址不符 → 静默丢弃"),
    ("state", case_state, "没 BEGIN 就 DATA → ERR_STATE"),
    ("offset", case_offset, "offset 跳号 → ERR_OFFSET"),
    ("len", case_len, "没传完就 END → ERR_LEN"),
    ("crc", case_crc, "整包 CRC 不符 → ERR_CRC"),
]


# ============================================================ 主流程
def main():
    ap = argparse.ArgumentParser(description="OTA 异常保护测试（故障注入）")
    ap.add_argument("--port", help="串口，如 COM7")
    ap.add_argument("--baud", type=int, default=9600)
    ap.add_argument("--slave", type=int, default=1)
    ap.add_argument("--firmware", help="正常的固件 bin（用来取长度和 CRC32）")
    ap.add_argument("--case", help="只跑指定用例（名字见 --list）")
    ap.add_argument("--list", action="store_true", help="列出所有用例")
    ap.add_argument("--no-alive", action="store_true", help="跳过每个用例后的探活")
    a = ap.parse_args()

    if a.list:
        print("可用用例：")
        for name, _, desc in CASES:
            print("  %-12s %s" % (name, desc))
        return 0

    if not a.port or not a.firmware:
        ap.error("需要 --port 和 --firmware")
    if not os.path.isfile(a.firmware):
        ap.error("固件不存在: %s" % a.firmware)

    fw = open(a.firmware, "rb").read()
    crc = ot.zlib.crc32(fw) & 0xFFFFFFFF

    print("=" * 66)
    print(" OTA 异常保护测试（故障注入）")
    print(" 固件 : %s  %d 字节  CRC32=0x%08X" % (os.path.basename(a.firmware), len(fw), crc))
    print(" 串口 : %s @ %d 8N1  从站 %d" % (a.port, a.baud, a.slave))
    print("=" * 66)
    print()
    print("⚠️ 请同时盯着设备端串口：")
    print("   每个用例结束时如果出现新的一轮 \"Bootloader 1.0-step5\"，")
    print("   说明设备被复位了 —— 那个用例算【保护失效】。")
    print()

    ser = ot.WinSerial(a.port, a.baud)
    atexit_done = False
    try:
        mb = ot.Mb(ser, a.slave, 1500, 15000)
        inf = Injector(mb)

        # 先探活，确认链路
        print("[前置] 探活 0x03 ……")
        if not alive(inf, mb, quiet=False):
            print("  ★ 链路不通，先修链路再测异常保护。")
            return 2
        print("  链路正常\n")

        todo = CASES if not a.case else [c for c in CASES if c[0] == a.case]
        if not todo:
            print("没有这个用例: %s" % a.case)
            return 2

        results = []
        for name, fn, desc in todo:
            print("-" * 66)
            print("[%s] %s" % (name, desc))
            try:
                ok = fn(inf, mb, fw)
            except Exception as e:
                print("  ★ 用例异常: %s" % e)
                ok = False

            # 每个用例后必须还活着
            if not a.no_alive:
                if not alive(inf, mb, quiet=False):
                    print("  ★★ 设备失联！异常保护失效，或者设备已经复位")
                    ok = False

            results.append((name, desc, ok))
            print()
            time.sleep(0.3)

        print("=" * 66)
        print(" 结果汇总")
        print("=" * 66)
        np = 0
        for name, desc, ok in results:
            print("  %-12s %-30s %s" % (name, desc, "PASS" if ok else "FAIL"))
            if ok:
                np += 1
        print()
        print("  通过 %d / %d" % (np, len(results)))
        if np != len(results):
            print("  ★ 有失败项：对照 docs 里《异常处理策略总纲》看是哪一层没兜住")
        print()
        print("  最后请人工确认设备端串口：")
        print("    · 全程没有出现新的一轮 Bootloader 打印（说明没被复位）")
        print("    · [param] flag 仍然是 0x00000000（说明没误置升级标志）")
        return 0 if np == len(results) else 1
    finally:
        try:
            ser.close()
        except Exception:
            pass


if __name__ == "__main__":
    sys.exit(main())
