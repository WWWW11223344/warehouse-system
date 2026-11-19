# -*- coding: utf-8 -*-
"""
ota_test.py —— 通过 RS485 给 STM32 刷固件（OTA 私有功能码 0x41/0x42/0x43）

所属：tools/ · PC 端工具
依赖：纯标准库（ctypes 调 Win32 串口 API，不需要 pyserial）

常用：
    # 0) 列出系统里所有串口
    python ota_test.py --list

    # 1) 探测链路：发一条标准 0x03 读寄存器，确认 STM32 会不会应答
    python ota_test.py --probe --port COM7

    # 2) 只统计不发送
    python ota_test.py --dry-run --port COM7 --firmware app.bin

    # 3) 真上传
    python ota_test.py --port COM7 --firmware new_fw.bin --version 0x00040000

【为什么需要 --probe】
    0x41（BEGIN）是私有功能码，设备不回可能有 5 种原因（端口错/A-B 反/设备没跑
    Modbus 从站/分帧没认出私有功能码/固件没烧进去）。
    而 0x03 是设备一定支持的 —— 先确认 0x03 能通，就把问题范围砍掉一半。
"""

import argparse
import atexit
import ctypes
import ctypes.wintypes as wt
import os
import struct
import sys
import time
import zlib

# ============================================================ CRC16/Modbus
def crc16_modbus(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if (crc & 1) else (crc >> 1)
    return crc


def frame(payload: bytes) -> bytes:
    """payload = addr + FC + PD，自动追加【小端】CRC16"""
    c = crc16_modbus(payload)
    return payload + bytes([c & 0xFF, (c >> 8) & 0xFF])


def hexs(b: bytes) -> str:
    return " ".join("%02X" % x for x in b)


# ============================================================ 列出串口
def list_ports():
    """从注册表 HKLM\\HARDWARE\\DEVICEMAP\\SERIALCOMM 读设备->COM 映射"""
    import winreg
    rows = []
    try:
        k = winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE,
                           r"HARDWARE\DEVICEMAP\SERIALCOMM")
    except OSError:
        print("读不到 SERIALCOMM（可能没有任何串口）")
        return rows
    i = 0
    while True:
        try:
            name, val, _ = winreg.EnumValue(k, i)
        except OSError:
            break
        rows.append((val, name))
        i += 1
    winreg.CloseKey(k)
    print("=" * 66)
    print(" 系统里的串口（%d 个）" % len(rows))
    print("=" * 66)
    for com, dev in sorted(rows):
        print("  %-8s  <- %s" % (com, dev))
    print()
    print(" 提示：想知道哪个是 USB-485，去【设备管理器 → 端口(COM 和 LPT)】")
    print("       插拔一次看哪个 COM 号出现/消失，那个就是 485。")
    print("       USB-485 通常显示为 'USB-SERIAL CH340 (COMx)' 或 'Prolific USB-to-Serial'。")
    return rows


# ============================================================ Win32 串口
GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
OPEN_EXISTING = 3
PURGE_TXCLEAR = 0x0004
PURGE_RXCLEAR = 0x0008

ERROR_ACCESS_DENIED = 5
ERROR_FILE_NOT_FOUND = 2


class DCB(ctypes.Structure):
    _fields_ = [
        ("DCBlength", wt.DWORD),
        ("BaudRate", wt.DWORD),
        ("flags", wt.DWORD),
        ("wReserved", wt.WORD),
        ("XonLim", wt.WORD),
        ("XoffLim", wt.WORD),
        ("ByteSize", wt.BYTE),
        ("Parity", wt.BYTE),
        ("StopBits", wt.BYTE),
        ("XonChar", ctypes.c_char),
        ("XoffChar", ctypes.c_char),
        ("ErrorChar", ctypes.c_char),
        ("EofChar", ctypes.c_char),
        ("EvtChar", ctypes.c_char),
        ("wReserved1", wt.WORD),
    ]


class COMMTIMEOUTS(ctypes.Structure):
    _fields_ = [
        ("ReadIntervalTimeout", wt.DWORD),
        ("ReadTotalTimeoutMultiplier", wt.DWORD),
        ("ReadTotalTimeoutConstant", wt.DWORD),
        ("WriteTotalTimeoutMultiplier", wt.DWORD),
        ("WriteTotalTimeoutConstant", wt.DWORD),
    ]


class WinSerial:
    def __init__(self, port, baud):
        k = ctypes.WinDLL("kernel32", use_last_error=True)
        self.k = k

        # ★ 必须显式声明 argtypes，否则 64 位下 HANDLE 会被截成 32 位
        k.CreateFileW.argtypes = [wt.LPCWSTR, wt.DWORD, wt.DWORD,
                                  ctypes.c_void_p, wt.DWORD, wt.DWORD,
                                  wt.HANDLE]
        k.CreateFileW.restype = wt.HANDLE
        k.GetCommState.argtypes = [wt.HANDLE, ctypes.POINTER(DCB)]
        k.GetCommState.restype = wt.BOOL
        k.SetCommState.argtypes = [wt.HANDLE, ctypes.POINTER(DCB)]
        k.SetCommState.restype = wt.BOOL
        k.SetCommTimeouts.argtypes = [wt.HANDLE, ctypes.POINTER(COMMTIMEOUTS)]
        k.SetCommTimeouts.restype = wt.BOOL
        k.PurgeComm.argtypes = [wt.HANDLE, wt.DWORD]
        k.PurgeComm.restype = wt.BOOL
        k.WriteFile.argtypes = [wt.HANDLE, ctypes.c_void_p, wt.DWORD,
                                ctypes.POINTER(wt.DWORD), ctypes.c_void_p]
        k.WriteFile.restype = wt.BOOL
        k.ReadFile.argtypes = [wt.HANDLE, ctypes.c_void_p, wt.DWORD,
                               ctypes.POINTER(wt.DWORD), ctypes.c_void_p]
        k.ReadFile.restype = wt.BOOL
        k.CloseHandle.argtypes = [wt.HANDLE]
        k.CloseHandle.restype = wt.BOOL

        path = port if port.startswith("\\\\.\\") else "\\\\.\\" + port
        self.h = None
        last_err = 0
        for attempt in range(3):
            h = k.CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, None,
                              OPEN_EXISTING, 0, None)
            if h and h != wt.HANDLE(-1).value:
                self.h = h
                break
            last_err = ctypes.get_last_error()
            if last_err == ERROR_ACCESS_DENIED and attempt < 2:
                time.sleep(0.6)
                continue
            break

        if self.h is None:
            if last_err == ERROR_ACCESS_DENIED:
                raise OSError(
                    "打不开 %s：错误码 5 = ACCESS_DENIED（端口被别的程序占着）\n"
                    "  排查：① 关掉 SecureCRT / 串口助手 / 网关端的上位机\n"
                    "        ② 拔插一次 USB-485 让驱动重新加载\n"
                    "        ③ 确认 COM 号没写错（用 --list 看）\n"
                    "        ④ ★ 拔掉 USB-485 等 3 秒再插回（CH340 驱动常残留\"端口忙\"状态）\n"
                    "        ⑤ 还不行就换个 USB 口，或重启一次电脑" % port)
            if last_err == ERROR_FILE_NOT_FOUND:
                raise OSError(
                    "打不开 %s：错误码 2 = 端口不存在\n"
                    "  排查：USB-485 插好了吗？用 --list 看实际是 COM 几" % port)
            raise OSError("打不开串口 %s（错误码 %d）" % (port, last_err))

        dcb = DCB()
        dcb.DCBlength = ctypes.sizeof(DCB)
        if not k.GetCommState(self.h, ctypes.byref(dcb)):
            raise OSError("GetCommState 失败（错误码 %d）" % ctypes.get_last_error())
        dcb.BaudRate = baud
        dcb.ByteSize = 8
        dcb.Parity = 0        # NOPARITY
        dcb.StopBits = 0      # ONESTOPBIT
        if not k.SetCommState(self.h, ctypes.byref(dcb)):
            raise OSError("SetCommState 失败（波特率 %d 不被支持？错误码 %d）"
                          % (baud, ctypes.get_last_error()))
        self.set_timeout(1000)
        k.PurgeComm(self.h, PURGE_TXCLEAR | PURGE_RXCLEAR)
        # ★ 注册退出钩子：即使 Ctrl+C / 未捕获异常，也保证正常关端口，
        #   否则 CH340 驱动会留下"端口忙"标记，下次打不开（错误码 5）
        atexit.register(self.close)

    def set_timeout(self, ms):
        to = COMMTIMEOUTS()
        to.ReadIntervalTimeout = 0xFFFFFFFF
        to.ReadTotalTimeoutMultiplier = 0xFFFFFFFF
        to.ReadTotalTimeoutConstant = ms
        to.WriteTotalTimeoutMultiplier = 0
        to.WriteTotalTimeoutConstant = ms
        self.k.SetCommTimeouts(self.h, ctypes.byref(to))

    def write(self, data: bytes):
        n = wt.DWORD(0)
        buf = ctypes.create_string_buffer(data, len(data))
        ok = self.k.WriteFile(self.h, buf, len(data), ctypes.byref(n), None)
        if not ok or n.value != len(data):
            raise OSError("串口写失败（写出 %d/%d，错误码 %d）"
                          % (n.value, len(data), ctypes.get_last_error()))

    def read_avail(self, want: int, timeout_ms: int):
        self.set_timeout(timeout_ms)
        out = bytearray()
        deadline = time.time() + timeout_ms / 1000.0
        n = wt.DWORD(0)
        chunk = ctypes.create_string_buffer(512)
        while len(out) < want and time.time() < deadline:
            ok = self.k.ReadFile(self.h, chunk, 512, ctypes.byref(n), None)
            if ok and n.value > 0:
                out.extend(chunk.raw[:n.value])
        return bytes(out)

    def flush_rx(self):
        self.k.PurgeComm(self.h, PURGE_RXCLEAR)

    def close(self):
        if self.h:
            try:
                self.k.PurgeComm(self.h, PURGE_TXCLEAR | PURGE_RXCLEAR)
            except Exception:
                pass
            self.k.CloseHandle(self.h)
            self.h = None


# ============================================================ Modbus 事务
class Mb:
    def __init__(self, ser, slave, tmo, slow):
        self.ser = ser
        self.slave = slave
        self.tmo = tmo
        self.slow = slow

    def _xfer(self, payload, resp_len, timeout_ms, allow_partial=False):
        tx = frame(bytes([self.slave]) + payload)
        self.ser.flush_rx()
        self.ser.write(tx)
        t0 = time.time()
        if allow_partial:
            r = self.ser.read_avail(resp_len, timeout_ms)
        else:
            r = b""
            deadline = time.time() + timeout_ms / 1000.0
            while len(r) < resp_len and time.time() < deadline:
                more = self.ser.read_avail(resp_len - len(r),
                                           max(1, int((deadline - time.time()) * 1000)))
                if not more:
                    break
                r += more
        dt = time.time() - t0
        return tx, r, dt

    def probe(self, reg=0, count=1):
        """标准 0x03 读保持寄存器 —— 用来确认链路和从站都活着"""
        p = bytes([0x03]) + struct.pack(">HH", reg, count)
        tx, r, dt = self._xfer(p, 7, self.tmo, allow_partial=True)
        return tx, r, dt

    def probe_loop(self, times, interval, reg=0, count=1):
        """连发 times 次，用来一边发一边看 STM32 串口的 modbus 计数器变化"""
        ok = 0
        for i in range(times):
            p = bytes([0x03]) + struct.pack(">HH", reg, count)
            tx, r, dt = self._xfer(p, 7, self.tmo, allow_partial=True)
            good = (len(r) >= 5 and not (r[1] & 0x80))
            if good:
                ok += 1
            print("  [%2d/%2d] TX:%s  RX:%s  %s  (%.2fs)"
                  % (i + 1, times, hexs(tx),
                     hexs(r) if r else "(无)",
                     "OK" if good else "无响应", dt))
            if i + 1 < times:
                time.sleep(interval)
        print("\n  合计 %d/%d 次成功" % (ok, times))
        return ok

    def begin(self, total, crc, version):
        p = bytes([0x41]) + struct.pack(">III", total, crc, version)
        tx, r, dt = self._xfer(p, 9, self.slow, allow_partial=True)
        if len(r) < 5:
            raise TimeoutError("0x41 无响应（收到 %d 字节，耗时 %.2fs）\n"
                               "  TX: %s" % (len(r), dt, hexs(tx)))
        self._check(r, 0x41)
        return r[2], struct.unpack(">I", r[3:7])[0], dt, hexs(tx), hexs(r)

    def data(self, offset, chunk):
        p = bytes([0x42]) + struct.pack(">I", offset) + bytes([len(chunk)]) + chunk
        tx, r, dt = self._xfer(p, 9, self.tmo, allow_partial=True)
        if len(r) < 5:
            raise TimeoutError("0x42 无响应 offset=%d（收到 %d 字节）\n  TX: %s"
                               % (offset, len(r), hexs(tx)))
        self._check(r, 0x42)
        return r[2], struct.unpack(">I", r[3:7])[0], dt

    def end(self):
        p = bytes([0x43])
        tx, r, dt = self._xfer(p, 9, self.slow, allow_partial=True)
        if len(r) < 5:
            raise TimeoutError("0x43 无响应（收到 %d 字节）\n  TX: %s" % (len(r), hexs(tx)))
        self._check(r, 0x43)
        return r[2], struct.unpack(">I", r[3:7])[0], dt

    def _check(self, r, fc):
        if crc16_modbus(r[:-2]) != (r[-2] | (r[-1] << 8)):
            raise ValueError("响应 CRC 错: %s" % hexs(r))
        if r[1] == (fc | 0x80):
            raise RuntimeError("从站返回异常码 0x%02X（FC=0x%02X）—— 说明帧到了设备，"
                               "但设备不认这个功能码" % (r[2], fc))
        if r[1] != fc:
            raise ValueError("响应功能码不对: 0x%02X（期望 0x%02X）  %s"
                             % (r[1], fc, hexs(r)))


STATUS = {0: "OK", 1: "ERR_STATE", 2: "ERR_OFFSET", 3: "ERR_LEN",
          4: "ERR_FLASH", 5: "ERR_CRC"}


def do_probe(a):
    ser = WinSerial(a.port, a.baud)
    mb = Mb(ser, a.slave, a.timeout, a.slow_timeout)
    try:
        if a.probe_count > 1:
            print("\n[probe] 连发 %d 次标准 0x03（间隔 %.1fs）……"
                  % (a.probe_count, a.probe_interval))
            print("  ★ 现在切到 SecureCRT(COM3) 盯着 5 秒报告的 modbus 计数器")
            print("     in 涨 → 帧到了；crc 涨 → 波特率/干扰；都不动 → 字节没到\n")
            n = mb.probe_loop(a.probe_count, a.probe_interval, 0, 1)
            return 0 if n > 0 else 1

        print("\n[probe] 发标准 0x03 读保持寄存器 reg=0 count=1 ……")
        tx, r, dt = mb.probe(0, 1)
        print("  TX: %s" % hexs(tx))
        print("  RX: %s    (收到 %d 字节, %.2fs)" % (hexs(r) if r else "(无)", len(r), dt))
        if len(r) >= 5 and not (r[1] & 0x80):
            print("\n  ✅ 设备应答了标准 0x03 —— 说明：")
            print("     · COM 口对、波特率对、A/B 没接反、STM32 在跑 Modbus 从站")
            print("     → 那么 0x41 不通就只可能是【固件里没编进 OTA 客户端】")
        elif len(r) >= 5 and (r[1] & 0x80):
            print("\n  ⚠ 设备回了异常码 0x%02X —— 链路是通的，但功能/地址被拒" % r[2])
        else:
            print("\n  ❌ 设备没应答。按这个顺序查：")
            print("     ① 设备确定在跑【DIAG_MODE = 0】的正式固件吗？")
            print("        （DIAG 13/14/15 那些模式【不跑 Modbus 从站】，一定不应答）")
            print("        用 SecureCRT 看 COM3 的启动日志确认")
            print("     ② COM 号对吗？（--list 看，再对照设备管理器）")
            print("     ③ RS485 的 A/B 两根线对调试一下（交换再试）")
            print("     ④ STM32 端 A/B/GND 还接着吗？（USB 拔插别把端子带掉）")
            print("     ⑤ 波特率必须是 9600（STM32 的 bsp_rs485_init(9600)）")
        return 0 if (len(r) >= 5 and not (r[1] & 0x80)) else 1
    finally:
        ser.close()


def main():
    ap = argparse.ArgumentParser(description="RS485 固件上传（Modbus 私有功能码 OTA）")
    ap.add_argument("--list", action="store_true", help="只列出系统串口")
    ap.add_argument("--probe", action="store_true", help="发标准 0x03 探测链路")
    ap.add_argument("--probe-count", type=int, default=1,
                    help="probe 连发次数（>1 时可一边发一边看设备计数器）")
    ap.add_argument("--probe-interval", type=float, default=0.5,
                    help="probe 连发间隔秒数")
    ap.add_argument("--port")
    ap.add_argument("--baud", type=int, default=9600)
    ap.add_argument("--slave", type=int, default=1)
    ap.add_argument("--firmware")
    ap.add_argument("--version", type=lambda s: int(s, 0), default=0x00040000)
    ap.add_argument("--chunk", type=int, default=128)
    ap.add_argument("--timeout", type=int, default=1500)
    ap.add_argument("--slow-timeout", type=int, default=8000)
    ap.add_argument("--dry-run", action="store_true")
    a = ap.parse_args()

    if a.list:
        list_ports()
        return 0
    if not a.port:
        print("缺少 --port（用 --list 先看有哪些口）")
        return 2
    if a.probe:
        return do_probe(a)
    if not a.firmware:
        print("缺少 --firmware")
        return 2
    if a.chunk % 4 != 0:
        print("chunk 必须是 4 的倍数（Flash 写入要 4 字节对齐）")
        return 2

    fw = open(a.firmware, "rb").read()
    total = len(fw)
    crc = zlib.crc32(fw) & 0xFFFFFFFF
    frames = (total + a.chunk - 1) // a.chunk

    print("=" * 66)
    print(" 固件 : %s" % os.path.basename(a.firmware))
    print(" 大小 : %d 字节 (%.1f KB)" % (total, total / 1024.0))
    print(" CRC32: 0x%08X" % crc)
    print(" 版本 : 0x%08X" % a.version)
    print(" 分片 : %d 片 × %d 字节" % (frames, a.chunk))
    print(" 串口 : %s @ %d 8N1  从站 %d" % (a.port, a.baud, a.slave))
    print("=" * 66)
    if a.dry_run:
        print("dry-run：只做统计，不发串口")
        return 0

    ser = WinSerial(a.port, a.baud)
    mb = Mb(ser, a.slave, a.timeout, a.slow_timeout)
    t_start = time.time()
    try:
        print("\n[0x41] BEGIN ……（设备擦 B 区两个扇区，约 2.4 秒，请耐心等）")
        st, written, dt, tx, rx = mb.begin(total, crc, a.version)
        print("        TX: %s" % tx)
        print("        RX: %s" % rx)
        print("        响应 %.2fs  status=%s  next=%d" % (dt, STATUS.get(st, st), written))
        if st != 0:
            print("★ BEGIN 失败，终止")
            return 1

        print("[0x42] 发送 %d 片 ……" % frames)
        off = 0
        for i in range(frames):
            chunk = fw[off:off + a.chunk]
            st, nxt, dt = mb.data(off, chunk)
            if st != 0:
                print("★ 第 %d 片失败 status=%s offset=%d"
                      % (i + 1, STATUS.get(st, st), off))
                return 1
            if nxt != off + len(chunk):
                print("★ next_offset=%d 与预期 %d 不符" % (nxt, off + len(chunk)))
                return 1
            off += len(chunk)
            if (i + 1) % 32 == 0 or i + 1 == frames:
                el = time.time() - t_start
                spd = off / el if el > 0 else 0
                eta = (total - off) / spd if spd > 0 else 0
                print("        %3d/%3d  %5.1f%%  %6.1f KB/s  剩余约 %.0fs"
                      % (i + 1, frames, 100.0 * off / total, spd / 1024.0, eta))

        print("\n[0x43] END ……（设备整包校验 + 存参数，约 1 秒）")
        st, actual, dt = mb.end()
        print("        响应 %.2fs  status=%s  实测CRC32=0x%08X"
              % (dt, STATUS.get(st, st), actual))
        if st != 0:
            print("★ END 失败（期望 0x%08X）" % crc)
            return 1

        el = time.time() - t_start
        print("\n" + "=" * 66)
        print(" ★ 上传成功！耗时 %.1f 秒，平均 %.1f KB/s" % (el, total / el / 1024.0))
        print(" 设备已置 boot_flag=UPDATE，现在按【复位键】触发 Bootloader 搬运")
        print("=" * 66)
        return 0
    finally:
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
