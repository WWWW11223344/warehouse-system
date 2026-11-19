#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""看板的极简 HTTP 服务（只用标准库）

用法：
    python tools/dashboard/serve.py                  # 127.0.0.1:8080
    python tools/dashboard/serve.py --port 8090
    python tools/dashboard/serve.py --api http://127.0.0.1:8080   # 转发网关的 HTTP API
    python tools/dashboard/serve.py --demo           # 强制用内置演示数据

它做两件事：
    ① 把本目录当静态根，提供 index.html
    ② 提供 /api/status：
         能连上网关的 HTTP API 就转发（source=gateway）
         连不上就退到内置演示数据（source=demo），看板照样能打开、能看趋势

为什么要"退到演示数据"：
    看板是给"网关还没跑起来"或"网关在板子上"的情况用的。
    没有兜底数据的话，前端一打开就是一片空白，连自己写没写对都看不出来。
"""

import argparse
import json
import math
import os
import sys
import time
import urllib.error
import urllib.request
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

try:
    sys.stdout.reconfigure(encoding="utf-8")
except Exception:
    pass

HERE = os.path.dirname(os.path.abspath(__file__))
START = time.time()
UPSTREAM = {"url": "http://127.0.0.1:8080", "path": "/api/status", "timeout": 1.0}
FORCE_DEMO = False


# =============================================================================
# 内置演示数据：用正弦波缓慢漂移，不要每次随机跳（那样看不出"数据在更新"）
# =============================================================================
def demo_status():
    t = time.time() - START

    def drift(center, amp, period):
        return center + amp * math.sin(2 * math.pi * t / period)

    temp1 = round(drift(27.5, 7.5, 60), 1)               # 20.0 ~ 35.0
    fan1 = 1 if temp1 > 30 else 0
    n1 = {
        "addr": 1, "name": "STM32 节点", "online": True,
        # 状态字要和实际状态自洽：bit0 采集有效，bit1 风扇开
        "status": 0x0001 | (0x0002 if fan1 else 0),
        "light": int(drift(1000, 900, 180)),
        "presence": 1 if int(t / 20) % 2 == 0 else 0,
        "temp_c": temp1,
        "humidity": int(drift(50, 20, 40)),
        "smoke": 0,
        "fan_on": fan1,
        "fault_code": 0,
        "alarm": 0,
    }
    n2 = {
        "addr": 2, "name": "WS231", "online": True,
        "fault_flag": 0,
        "temp_c": round(drift(23.5, 8.5, 90), 1),        # 15.0 ~ 32.0
        "humidity": int(drift(55, 15, 55)),
        "water": 0,
        "door": 1 if int(t / 30) % 2 == 0 else 0,
        "smoke": 0,
    }
    return {"ts": time.time(), "source": "demo", "nodes": [n1, n2]}


# =============================================================================
# 转发网关的 HTTP API
# =============================================================================
def upstream_status():
    url = UPSTREAM["url"].rstrip("/") + UPSTREAM["path"]
    req = urllib.request.Request(url, headers={"Accept": "application/json"})
    with urllib.request.urlopen(req, timeout=UPSTREAM["timeout"]) as resp:
        raw = resp.read().decode("utf-8", "replace")
    data = json.loads(raw)

    # 网关的 JSON 形状可能还在变，这里做两种兼容，认不出来就当失败
    if isinstance(data, dict) and isinstance(data.get("nodes"), list):
        nodes = data["nodes"]
    elif isinstance(data, list):
        nodes = data
    else:
        raise ValueError("上游 JSON 里没有 nodes 数组")

    return {"ts": data.get("ts", time.time()) if isinstance(data, dict) else time.time(),
            "source": "gateway", "nodes": nodes}


class Handler(SimpleHTTPRequestHandler):
    def __init__(self, *a, **kw):
        super().__init__(*a, directory=HERE, **kw)

    def do_GET(self):
        if self.path.split("?")[0] in ("/api/status", "/api/status/"):
            self.send_status()
            return
        super().do_GET()

    def send_status(self):
        if FORCE_DEMO:
            body, src = demo_status(), "demo（强制）"
        else:
            try:
                body, src = upstream_status(), "网关"
            except (urllib.error.URLError, ValueError, OSError, json.JSONDecodeError) as e:
                body, src = demo_status(), "演示数据（网关不可达：%s）" % type(e).__name__

        data = json.dumps(body, ensure_ascii=False).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)
        if not self.quiet:
            print("  /api/status -> %s" % src)

    def log_message(self, fmt, *args):
        if not self.quiet:
            sys.stderr.write("  %s - %s\n" % (self.address_string(), fmt % args))


def main():
    global FORCE_DEMO, UPSTREAM

    ap = argparse.ArgumentParser(description="仓储监控看板的极简 HTTP 服务")
    ap.add_argument("--host", default="127.0.0.1", help="监听地址，默认 127.0.0.1")
    ap.add_argument("--port", type=int, default=8080, help="监听端口，默认 8080")
    ap.add_argument("--api", default="http://127.0.0.1:8080",
                    help="上游网关 HTTP API 地址，默认 http://127.0.0.1:8080")
    ap.add_argument("--demo", action="store_true", help="强制使用内置演示数据")
    ap.add_argument("--quiet", action="store_true", help="不打印每个请求的日志")
    ap.add_argument("--open", action="store_true", help="启动后尝试用浏览器打开")
    args = ap.parse_args()

    UPSTREAM["url"] = args.api
    FORCE_DEMO = args.demo

    Handler.quiet = args.quiet

    try:
        httpd = ThreadingHTTPServer((args.host, args.port), Handler)
    except OSError as e:
        print("错误：监听 %s:%d 失败（%s）" % (args.host, args.port, e))
        print("      端口可能被占用了，换一个：python tools/dashboard/serve.py --port 8090")
        return 1

    url = "http://%s:%d/" % (args.host, args.port)
    print("========================================")
    print(" 仓储监控看板")
    print(" 页面  : %s" % url)
    print(" 接口  : %sapi/status" % url)
    print(" 数据源: %s" % ("内置演示数据（--demo）" if FORCE_DEMO
                          else "优先转发 %s，连不上就用演示数据" % args.api))
    print(" 停止  : Ctrl+C")
    print("========================================")

    if args.open:
        try:
            import webbrowser
            webbrowser.open(url)
        except Exception:
            pass

    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\n收到 Ctrl+C，正在关闭……")
    finally:
        httpd.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
