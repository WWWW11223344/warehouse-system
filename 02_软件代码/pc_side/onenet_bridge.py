# -*- coding: utf-8 -*-
"""
OneNET 桥接 v2：本地 MQTT(1884) -> 中国移动 OneNET 物联网平台
【常连接版】自己用 socket 实现最小 MQTT 3.1.1 客户端，不依赖 paho-mqtt。

为什么不用 paho：
    这台机器 pip 源不通，装不上 paho。而 MQTT 3.1.1 的连接和发布本身只有
    几十行字节拼装，手写反而少一个依赖。
    v1 用的是 mosquitto_pub 子进程，每发一条就"连上-发-断开"，平台捕捉不到
    持续在线状态，设备会一直显示"未激活"。v2 保持一条长连接 + 心跳，平台才认。

单位换算（固件发的是 milli 值，即实际值 x1000）：
    temp     30600 -> 30.6   (float, 摄氏度)
    humidity 51000 -> 51     (int32, %RH)
    smoke        0 -> 0      (int32, ADC 原始值 0~4095)
    presence  1000 -> 1      (int32, 0=无人 1=有人)
换算后再按物模型取值范围钳位，越界会被平台判非法整条拒收。

【about presence】
    LD2410C 人体雷达由 STM32 通过串口读，固件里是 REG_PRESENCE（0/1）。
    网关侧 device_manager.c 的 STM32_FIELDS 把 presence 标成 GW_FIELD_U16，
    milli_per_unit=1000，所以到了 MQTT 遥测里是 1000 / 0 —— 这里必须再折回
    0/1，否则 OneNET 上会看到"人体存在=1000"，跟物模型的 0~1 范围对不上，
    平台会整条判非法。用 >=500 而不是 ==1000，是防将来固件改成别的放大倍数。
"""

import base64
import hashlib
import hmac
import json
import os
import queue
import socket
import struct
import subprocess
import sys
import threading
import time
from urllib.parse import quote

HERE = os.path.dirname(os.path.abspath(__file__))
CONF_FILE = os.path.join(HERE, "onenet_conf.txt")
MOSQ_SUB = r"C:\Program Files\mosquitto\mosquitto_sub.exe"

ONENET_HOST = "mqtts.heclouds.com"
ONENET_PORT = 1883

# 物模型取值范围，必须和 OneNET 后台「功能定义」里填的一致
LIMITS = {
    "temp": (-40.0, 80.0),
    "humidity": (0, 100),
    "smoke": (0, 4095),
    "presence": (0, 1),        # ★ 雷达人体存在：0=无人 1=有人
}


# ---------------------------------------------------------------- 单实例锁

_LOCK = None


def single_instance():
    """
    用一个本地端口当锁。OneNET 的 clientID 固定是设备名，
    同时跑两个实例会互相踢下线，表现成"连不稳"。
    重复双击 bat 时在这里直接拦住，比事后排查省事。
    """
    global _LOCK
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        s.bind(("127.0.0.1", 47531))
        s.listen(1)
        _LOCK = s          # 保持引用，进程活着端口就一直被占
        return
    except OSError:
        print("[ERR] 已经有一个桥接在运行了（本地端口 47531 被占用）。")
        print("      Two instances will kick each other offline.")
        print("      请先关掉那个黑窗口，再启动。")
        sys.exit(1)


# ---------------------------------------------------------------- 配置

def load_conf():
    if not os.path.exists(CONF_FILE):
        print("[ERR] 找不到配置文件: %s" % CONF_FILE)
        sys.exit(1)

    conf = {}
    with open(CONF_FILE, "r", encoding="utf-8-sig") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            conf[k.strip()] = v.strip()

    if not conf.get("pid") or not conf.get("dev"):
        print("[ERR] pid / dev 没填全，去 onenet_conf.txt 里检查")
        sys.exit(1)
    if not conf.get("key") and not conf.get("access_key"):
        print("[ERR] key 和 access_key 都是空的，至少填一个")
        sys.exit(1)

    conf["scope"] = "device" if conf.get("key") else "product"
    if conf["scope"] == "product":
        conf["key"] = conf["access_key"]

    conf.setdefault("local_host", "127.0.0.1")
    conf.setdefault("local_port", "1884")
    conf.setdefault("interval", "5")
    # ★ presence 开关：OneNET 对物模型是严格校验的 —— 上报一个没在
    #   「功能定义」里登记过的标识符，平台会判整条消息非法并整条丢弃，
    #   表现是 temp/humidity/smoke 一起不更新，很容易误判成网络问题。
    #   所以留一个开关：先在后台加好 presence 属性再开（默认开）；
    #   万一平台上还没加，把 onenet_conf.txt 里 presence=0 就退回三参数上报。
    conf.setdefault("presence", "1")
    return conf


# ---------------------------------------------------------------- Token

def gen_token(pid, dev, key, et, scope="device"):
    """
    sign = base64(hmac_md5(base64decode(key), StringForSignature))
    StringForSignature = et + "\\n" + method + "\\n" + res + "\\n" + version

    【关键】密钥本身是 base64，必须先解码成二进制再当 HMAC 的 key。
    直接拿字符串去算，服务器永远回 bad user name or password。
    """
    res = ("products/%s" % pid) if scope == "product" else \
          ("products/%s/devices/%s" % (pid, dev))

    try:
        raw_key = base64.b64decode(key)
    except Exception:
        raw_key = key.encode("utf-8")

    sign_before = "%s\nmd5\n%s\n2018-10-31" % (et, res)
    sign = base64.b64encode(
        hmac.new(raw_key, sign_before.encode("utf-8"), hashlib.md5).digest()).decode("ascii")

    return "version=2018-10-31&res=%s&et=%s&method=md5&sign=%s" % (
        quote(res, safe=""), et, quote(sign, safe=""))


# ---------------------------------------------------------------- 最小 MQTT 客户端

def _enc_len(n):
    """MQTT 的 Remaining Length 用 7 位一组的变长编码。"""
    out = bytearray()
    while True:
        b = n % 128
        n //= 128
        if n > 0:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


def _mstr(s):
    """MQTT 字符串：2 字节大端长度 + UTF-8 内容。"""
    b = s.encode("utf-8") if isinstance(s, str) else s
    return struct.pack("!H", len(b)) + b


class Mqtt:
    """只做三件事：连上、发布、心跳。够用了。"""

    def __init__(self, cid, user, pwd, host=ONENET_HOST, port=ONENET_PORT):
        self.cid, self.user, self.pwd = cid, user, pwd
        self.host, self.port = host, port
        self.sock = None
        self.alive = False
        self.pid = 0
        self._th = None

    # ---- 内部读一个完整包（先读头，再读变长长度，再读 body）
    def _recv_packet(self):
        head = self._recv(1)
        if not head:
            return None, None
        mult, val, i = 1, 0, 0
        while True:
            b = self._recv(1)
            if not b:
                return None, None
            val += (b[0] & 0x7F) * mult
            mult *= 128
            i += 1
            if not (b[0] & 0x80):
                break
            if i > 4:
                return None, None
        body = self._recv(val) if val else b""
        return head[0], body

    def _recv(self, n):
        buf = b""
        while len(buf) < n:
            try:
                chunk = self.sock.recv(n - len(buf))
            except Exception:
                return b""
            if not chunk:
                return b""
            buf += chunk
        return buf

    def connect(self):
        self.sock = socket.create_connection((self.host, self.port), timeout=10)
        self.sock.settimeout(None)

        flags = 0x02                      # clean session
        if self.user:
            flags |= 0x80
        if self.pwd:
            flags |= 0x40
        vh = _mstr("MQTT") + bytes([4, flags]) + struct.pack("!H", 60)
        payload = _mstr(self.cid) + _mstr(self.user) + _mstr(self.pwd)
        pkt = b"\x10" + _enc_len(len(vh) + len(payload)) + vh + payload
        self.sock.sendall(pkt)

        typ, body = self._recv_packet()
        if typ != 0x20 or not body or len(body) < 2:
            self.sock.close()
            raise IOError("CONNACK 异常（typ=%s）" % typ)
        rc = body[1]
        if rc != 0:
            self.sock.close()
            reasons = {1: "协议版本不支持", 2: "clientID 非法", 3: "服务不可用",
                       4: "用户名或密码错误", 5: "未授权"}
            raise IOError("鉴权失败 rc=%d（%s）" % (rc, reasons.get(rc, "未知")))

        self.alive = True
        self._th = threading.Thread(target=self._reader, daemon=True)
        self._th.start()

    def _reader(self):
        """后台收包线程：只负责把服务器发来的东西读掉，避免缓冲区堆积。"""
        while self.alive:
            try:
                typ, _ = self._recv_packet()
                if typ is None:
                    break
            except Exception:
                break
        self.alive = False

    def publish(self, topic, payload, qos=1):
        if not self.alive:
            return False
        body = _mstr(topic)
        if qos:
            self.pid = (self.pid % 65535) + 1
            body += struct.pack("!H", self.pid)
        body += payload
        try:
            self.sock.sendall(bytes([0x30 | (qos << 1)]) + _enc_len(len(body)) + body)
            return True
        except Exception:
            self.alive = False
            return False

    def ping(self):
        if not self.alive:
            return False
        try:
            self.sock.sendall(b"\xc0\x00")
            return True
        except Exception:
            self.alive = False
            return False

    def close(self):
        self.alive = False
        try:
            self.sock.sendall(b"\xe0\x00")
        except Exception:
            pass
        try:
            self.sock.close()
        except Exception:
            pass


# ---------------------------------------------------------------- 换算

def clamp(name, value):
    lo, hi = LIMITS[name]
    return lo if value < lo else (hi if value > hi else value)


def to_params(data, with_presence=True):
    temp = clamp("temp", round(float(data.get("temp", 0)) / 1000.0, 1))
    hum = clamp("humidity", int(round(float(data.get("humidity", 0)) / 1000.0)))
    smoke = clamp("smoke", int(round(float(data.get("smoke", 0)) / 1000.0)))

    params = {
        "temp": {"value": temp},
        "humidity": {"value": hum},
        "smoke": {"value": smoke},
    }
    if not with_presence:
        return params

    # ★ 雷达人体存在：遥测里是 1000/0（网关乘过 1000），这里折回 0/1。
    #   缺失时按 0（无人）处理 —— 宁可少报有人，也不要凭空报"有人"，
    #   否则屏幕/云端会和现场对不上，答辩时最难解释的就是这种。
    try:
        raw_pres = float(data.get("presence", 0) or 0)
    except (TypeError, ValueError):
        raw_pres = 0.0
    params["presence"] = {"value": clamp("presence", 1 if raw_pres >= 500 else 0)}
    return params


def build_payload(params):
    return json.dumps({
        "id": str(int(time.time() * 1000) % 100000000),
        "version": "1.0",
        "params": params,
    }, ensure_ascii=False).encode("utf-8")


# ---------------------------------------------------------------- 本地订阅

def local_reader(conf, q_box):
    """后台线程：订阅本地 broker，把最新一帧遥测塞进队列。"""
    cmd = [MOSQ_SUB, "-h", conf["local_host"], "-p", str(conf["local_port"]),
           "-t", "warehouse/telemetry", "-v"]
    while True:
        try:
            p = subprocess.Popen(cmd, stdout=subprocess.PIPE,
                                 stderr=subprocess.DEVNULL, bufsize=0)
        except Exception as e:
            print("[ERR] 起不来 mosquitto_sub: %s" % e)
            time.sleep(5)
            continue

        for raw in iter(p.stdout.readline, b""):
            line = raw.decode("utf-8", "replace").rstrip("\r\n")
            if not line.startswith("warehouse/telemetry"):
                continue
            try:
                data = json.loads(line.split(" ", 1)[1]).get("data", {})
            except Exception:
                continue
            try:
                q_box.put_nowait(data)
            except queue.Full:
                try:
                    q_box.get_nowait()
                    q_box.put_nowait(data)
                except Exception:
                    pass
        time.sleep(3)


# ---------------------------------------------------------------- 主流程

def main():
    single_instance()

    print("=" * 58)
    print(" OneNET 桥接 v2（常连接）  本地 MQTT -> 中国移动 OneNET")
    print("=" * 58)

    conf = load_conf()
    et = int(time.time()) + 30 * 24 * 3600
    token = gen_token(conf["pid"], conf["dev"], conf["key"], et, conf["scope"])

    shown = ("%s****%s" % (conf["key"][:4], conf["key"][-4:])
             if len(conf["key"]) > 8 else "****")
    print(" 产品ID   : %s" % conf["pid"])
    print(" 设备名称 : %s" % conf["dev"])
    print(" 密钥     : %s  (%s)" % (
        shown, "设备密钥" if conf["scope"] == "device" else "产品AccessKey"))
    print(" 有效期至 : %s" % time.strftime("%Y-%m-%d %H:%M", time.localtime(et)))
    print(" 上报周期 : %s 秒（长连接 + 30 秒心跳）" % conf["interval"])
    with_presence = (str(conf.get("presence", "1")).strip() != "0")
    print(" 雷达 presence : %s" % ("上报" if with_presence else "不上报（conf 里 presence=0）"))
    print("-" * 58)

    topic = "$sys/%s/%s/thing/property/post" % (conf["pid"], conf["dev"])
    interval = float(conf["interval"])

    q_box = queue.Queue(maxsize=1)
    threading.Thread(target=local_reader, args=(conf, q_box), daemon=True).start()

    mqtt = None
    last_pub = 0.0
    last_ping = 0.0
    ok_count = 0
    err_count = 0

    while True:
        try:
            if mqtt is None or not mqtt.alive:
                if mqtt is not None:
                    mqtt.close()
                print("[..] 连接 OneNET %s:%d" % (ONENET_HOST, ONENET_PORT))
                mqtt = Mqtt(conf["dev"], conf["pid"], token)
                try:
                    mqtt.connect()
                    print("[OK] 已连接，开始上报")
                    last_ping = time.time()
                except Exception as e:
                    print("[ERR] 连接失败: %s" % e)
                    mqtt = None
                    time.sleep(5)
                    continue

            now = time.time()

            if now - last_ping >= 30:
                mqtt.ping()
                last_ping = now

            if now - last_pub >= interval:
                try:
                    data = q_box.get(timeout=0.5)
                except queue.Empty:
                    data = None

                if data is not None:
                    params = to_params(data, with_presence)
                    if mqtt.publish(topic, build_payload(params), qos=1):
                        ok_count += 1
                        last_pub = now
                        if with_presence:
                            print("[OK ] #%d  temp=%.1fC  hum=%d%%  smoke=%d  radar=%s" % (
                                ok_count,
                                params["temp"]["value"],
                                params["humidity"]["value"],
                                params["smoke"]["value"],
                                "有人" if params["presence"]["value"] == 1 else "无人"))
                        else:
                            print("[OK ] #%d  temp=%.1fC  hum=%d%%  smoke=%d" % (
                                ok_count,
                                params["temp"]["value"],
                                params["humidity"]["value"],
                                params["smoke"]["value"]))
                    else:
                        err_count += 1
                        print("[ERR] 发送失败，准备重连")
                        mqtt.alive = False

            time.sleep(0.2)

        except KeyboardInterrupt:
            print("\n[--] 手动停止")
            if mqtt:
                mqtt.close()
            break
        except Exception as e:
            print("[WARN] %s" % e)
            time.sleep(2)


if __name__ == "__main__":
    main()
