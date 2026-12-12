#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
仓储环境监测 · 云端同步（阿里云 OSS）

作用：订阅本地 MQTT(warehouse/#)，每 N 秒把这段时间的遥测和 AI 结论打成一份 JSON，
      用 HTTPS 直接 PUT 到阿里云 OSS。数据就真的躺在阿里云上了，控制台能看到。

为什么用 OSS 而不是 IoT 平台：
    阿里云 IoT 平台 2025-02-01 起对账号停止新购，开不通。
    板子也没有 TLS 能力（网关代码只有 mosquitto_username_pw_set，没有 mosquitto_tls_set）。
    OSS 可以开通、有免费额度、签名简单，用标准库就能实现，不用 pip install。

配置：同目录 oss_conf.txt，四行，顺序固定：
    第 1 行  AccessKeyId
    第 2 行  AccessKeySecret
    第 3 行  Endpoint        形如 oss-cn-beijing.aliyuncs.com
    第 4 行  Bucket          桶名，形如 warehouse-data-xxxx

用法：
    python cloud_oss.py                 # 常驻，每 30 秒传一次
    python cloud_oss.py --interval 10   # 每 10 秒
    python cloud_oss.py --once          # 只传一次就退出（用于验证配置）

安全提醒：
    AccessKey 权限很大。建议在 RAM 控制台建一个子用户，只授予该 Bucket 的读写权限，
    不要直接用主账号的 AccessKey。答辩结束后把这个 AK 删掉。
"""

import argparse
import base64
import hashlib
import hmac
import json
import os
import subprocess
import sys
import threading
import time
import urllib.request
import urllib.error

HERE = os.path.dirname(os.path.abspath(__file__))
MQTT_HOST = "127.0.0.1"
MQTT_PORT = 1884
SUB_EXE = r"C:\Program Files\mosquitto\mosquitto_sub.exe"

_lock = threading.Lock()
_buf = []
_ai_text = ""
_last = {"temp": None, "humidity": None, "smoke": None, "status": None, "power": None, "fault": None}


def load_conf():
    path = os.path.join(HERE, "oss_conf.txt")
    if not os.path.exists(path):
        raise SystemExit(
            "缺 oss_conf.txt。\n"
            "在同目录建一个，四行分别是：\n"
            "  AccessKeyId\n  AccessKeySecret\n  Endpoint(oss-cn-beijing.aliyuncs.com)\n  Bucket"
        )
    rows = []
    for line in open(path, "r", encoding="utf-8"):
        s = line.strip()
        if s and not s.startswith("#"):
            rows.append(s)
    if len(rows) < 4:
        raise SystemExit("oss_conf.txt 需要 4 行有效内容，现在只有 %d 行" % len(rows))
    return rows[0], rows[1], rows[2], rows[3]


def _decode(raw):
    try:
        return raw.decode("utf-8")
    except UnicodeDecodeError:
        return raw.decode("gbk", "replace")


def collector():
    cmd = [SUB_EXE, "-h", MQTT_HOST, "-p", str(MQTT_PORT), "-t", "warehouse/#", "-v"]
    while True:
        try:
            p = subprocess.Popen(cmd, stdout=subprocess.PIPE,
                                 stderr=subprocess.DEVNULL, bufsize=0)
            cur_topic, cur_lines = None, []

            def flush():
                global _ai_text
                if cur_topic is None or not cur_lines:
                    return
                payload = "\n".join(cur_lines)
                try:
                    if cur_topic.endswith("/telemetry"):
                        d = json.loads(payload)
                        data = d.get("data") or {}
                        with _lock:
                            _last["temp"] = round(float(data.get("temp")) / 1000.0, 1)
                            _last["humidity"] = round(float(data.get("humidity")) / 1000.0, 1)
                            _last["smoke"] = data.get("smoke")
                            _last["status"] = data.get("status")
                            _last["fault"] = data.get("fault")
                            _last["power"] = 1 if (data.get("fan") or 0) > 0 else 0
                            _buf.append({
                                "ts": d.get("ts"),
                                "temp": _last["temp"],
                                "humidity": _last["humidity"],
                                "smoke": _last["smoke"],
                                "status": _last["status"],
                                "power": _last["power"],
                                "fault": _last["fault"],
                            })
                            if len(_buf) > 2000:
                                del _buf[:len(_buf) - 2000]
                    elif cur_topic.endswith("/ai"):
                        _ai_text = payload[:1500]
                except Exception:
                    pass

            for raw in iter(p.stdout.readline, b""):
                line = _decode(raw).rstrip("\r\n")
                if not line.strip():
                    continue
                if line.startswith("warehouse/"):
                    flush()
                    parts = line.split(" ", 1)
                    cur_topic = parts[0]
                    cur_lines = [parts[1] if len(parts) > 1 else ""]
                elif cur_topic is not None:
                    cur_lines.append(line)
            flush()
            p.wait()
        except Exception:
            pass
        time.sleep(3)


def oss_put(ak_id, ak_secret, endpoint, bucket, obj_key, body_bytes):
    """阿里云 OSS V1 签名（PUT Object）"""
    content_type = "application/json; charset=utf-8"
    date = time.strftime("%a, %d %b %Y %H:%M:%S GMT", time.gmtime())

    string_to_sign = "PUT\n\n%s\n%s\n/%s/%s" % (content_type, date, bucket, obj_key)
    sig = base64.b64encode(
        hmac.new(ak_secret.encode("utf-8"), string_to_sign.encode("utf-8"),
                 hashlib.sha1).digest()
    ).decode()

    url = "https://%s.%s/%s" % (bucket, endpoint, obj_key)
    req = urllib.request.Request(url, data=body_bytes, method="PUT")
    req.add_header("Date", date)
    req.add_header("Content-Type", content_type)
    req.add_header("Authorization", "OSS %s:%s" % (ak_id, sig))
    req.add_header("Content-Length", str(len(body_bytes)))

    with urllib.request.urlopen(req, timeout=30) as r:
        return r.status


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--interval", type=int, default=30, help="每几秒上报一次")
    ap.add_argument("--once", action="store_true", help="只上报一次")
    ap.add_argument("--prefix", default="warehouse", help="OSS 上的目录前缀")
    args = ap.parse_args()

    ak_id, ak_secret, endpoint, bucket = load_conf()
    print("=" * 60)
    print(" 云端同步 -> 阿里云 OSS")
    print("=" * 60)
    print(" Endpoint : %s" % endpoint)
    print(" Bucket   : %s" % bucket)
    print(" AK       : %s****%s" % (ak_id[:6], ak_id[-4:]))
    print(" 间隔     : %s 秒" % args.interval)
    print("=" * 60)

    if not args.once:
        threading.Thread(target=collector, daemon=True).start()
        time.sleep(2)
    else:
        threading.Thread(target=collector, daemon=True).start()
        time.sleep(6)

    while True:
        time.sleep(args.interval)
        with _lock:
            rows = list(_buf)
            _buf.clear()
            ai = _ai_text

        if not rows and not args.once:
            continue
        if not rows and args.once:
            rows = [dict(_last)]

        now = time.localtime()
        stamp = time.strftime("%Y%m%d/%H%M%S", now)
        obj_key = "%s/%s.json" % (args.prefix, stamp)

        doc = {
            "gateway": "GEC6818",
            "uploaded_at": time.strftime("%Y-%m-%d %H:%M:%S", now),
            "count": len(rows),
            "points": rows,
            "ai_analysis": ai,
        }
        body = json.dumps(doc, ensure_ascii=False, indent=1).encode("utf-8")

        try:
            code = oss_put(ak_id, ak_secret, endpoint, bucket, obj_key, body)
            print("[%s] %s -> HTTP %s  %d 条 %d 字节" %
                  (time.strftime("%H:%M:%S"), obj_key, code, len(rows), len(body)))
        except urllib.error.HTTPError as e:
            detail = ""
            try:
                detail = e.read().decode("utf-8", "ignore")[:300]
            except Exception:
                pass
            print("[%s] 上传失败 HTTP %s %s" % (time.strftime("%H:%M:%S"), e.code, detail))
        except Exception as e:
            print("[%s] 上传失败 %s: %s" % (time.strftime("%H:%M:%S"), type(e).__name__, e))

        if args.once:
            break


if __name__ == "__main__":
    main()
