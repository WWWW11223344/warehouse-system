#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
仓储环境监测 · 浏览器看板（PC 侧）

作用：订阅 MQTT 上 warehouse/# 的全部消息，在浏览器里实时展示。

用法：
    python web_dashboard.py
    然后浏览器打开 http://127.0.0.1:8899

依赖：只用 Python 标准库 + 本机 mosquitto 的 mosquitto_sub 命令行，不需要 pip install。

数据来源：
    warehouse/telemetry  板子 -> 传感器的 JSON（温度湿度烟雾状态位）
    warehouse/status     网关自身状态（在线数、MQTT 链路）
    warehouse/ai         AI 分析结论（只有 ai_analysis.py 带 --publish 跑时才发）
"""

import json
import os
import socket
import struct
import threading
import time
import socket
import subprocess
import urllib.error
import urllib.request
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs

# 触摸屏用的中文位图渲染（需要 Pillow；缺了也不影响看板本体）
try:
    import panel_render
    _HAS_PANEL = True
except Exception as _e:                     # noqa: BLE001
    _HAS_PANEL = False
    print("[提示] panel_render 不可用（%s），触摸屏面板接口会返回空位图" % _e)

MQTT_HOST = "127.0.0.1"
MQTT_PORT = 1884
HTTP_PORT = 8899
SUB_EXE = r"C:\Program Files\mosquitto\mosquitto_sub.exe"
MAX_POINTS = 180

_lock = threading.Lock()
_state = {
    "mqtt_ok": False,
    "last_msg_ts": 0,
    "temp": None,
    "humidity": None,
    "smoke": None,
    "status": None,
    "fault": None,
    # ★ 2026-12-11：原来的 "power"（功率输出）已经删掉。
    #   它绑的是遥测里的 fan 字段，可这块板子上根本没有风机，
    #   fan 恒为 0，卡片永远显示「未置位」—— 跟之前屏幕上
    #   "LIGHT 0 LX" 是同一类假数据，答辩时被问一句就露。
    #   现在换成雷达的人体存在（LD2410C）。
    "presence": None,
    "ts": 0,
    "gateway": None,
    "ai": "",
    "ai_ts": 0,
    "hist": deque(maxlen=MAX_POINTS),
    "count": 0,
}


def _set(**kw):
    with _lock:
        _state.update(kw)


# ---------------------------------------------------------------------------
# ★ 手动注入（答辩演示用）
#
#   为什么要这个东西：
#     现场要证明"温度越限 → 报警"这条链路，可传感器测的是环境温度，
#     想让它从 26℃ 升到 35℃ 得拿热风吹半天，答辩那几分钟根本来不及。
#     所以给看板加一组滑杆，直接把某几个读数覆盖掉。
#
#   只覆盖"显示"和"喂给大模型的上下文"，不动真实读数：
#     真实 MQTT 数据照常入库、照常画曲线，滑杆点"恢复"立刻回到真值。
#     这样既能把报警联动演出来，又不会把演示数据写进历史记录。
# ---------------------------------------------------------------------------
_SIM = {"temp": None, "humidity": None, "smoke": None}

# 阈值和固件 app_control.h 里的 APP_TEMP_ON_X10 / OFF_X10 一致
SIM_TEMP_THRESH = 30.0


def _eff():
    """取"生效值"：有手动注入就用注入的，否则用真实读数。
    返回 (温度, 湿度, 烟雾, 故障码, 状态位)。"""
    with _lock:
        t = _state["temp"]
        h = _state["humidity"]
        s = _state["smoke"]
        f = _state["fault"]
        st = _state["status"]

    if _SIM["temp"] is not None:
        t = _SIM["temp"]
        f = 1 if t >= SIM_TEMP_THRESH else 0
    if _SIM["humidity"] is not None:
        h = _SIM["humidity"]
    if _SIM["smoke"] is not None:
        s = _SIM["smoke"]
        if s == 1:
            f = 2
    return t, h, s, f, st


def _sim_on():
    return (_SIM["temp"] is not None
            or _SIM["humidity"] is not None
            or _SIM["smoke"] is not None)


# ---------------------------------------------------------------------------
# ★ 触摸屏面板（GEC6818 那块屏上来显示）
#
#   屏幕上的界面程序没有中文字库，所以中文只能由电脑渲成位图推过去。
#   板子那边只认 4 个编号（q=1..4），中文问句放在这里 ——
#   好处是板子的 C 代码里不用出现任何中文，也就不存在编码问题。
# ---------------------------------------------------------------------------
PRESET = {
    "1": "现在温度正常吗？需要怎么处理？",
    "2": "现在湿度怎么样？对货物有影响吗？",
    "3": "现在有没有报警或故障？",
    "4": "用一句话总结当前仓库的整体状态",
}

_CHAT = []          # [(问, 答), ...]，只留最近 4 轮


def _state_summary():
    """给触摸屏那行数据摘要用的短句。

    空格只留一个、故障码简写成故障 —— 屏幕右栏窄（400px），
    两个空格堆上去就容易折行，折在"故障"和"码"中间很难看。"""
    t, h, s, f, _st = _eff()
    return "温度%s℃ 湿度%s%% 烟雾%s 故障%s" % (
        "--" if t is None else ("%.1f" % t),
        "--" if h is None else ("%d" % int(h)),
        "正常" if s != 1 else "报警",
        "无" if not f else f,
    )


# ---------------------------------------------------------------------------
# ★ 触摸屏纯文本接口 /panel.txt（现在的正路）
#
#   板子上跑的是 GEC6818 的 warehouse_ui，它自带中文字库（stb_truetype +
#   simfang.ttf），能直接画 UTF-8 中文。所以电脑这边不用再把中文渲染成位图，
#   直接回纯文本 —— 板子收什么就画什么。
#
#   为什么要在电脑这边做"清洗"：
#     font.c 里的 utf8_to_ucs2() 只认 ASCII(1字节) 和 3 字节 UTF-8；
#     2 字节区（U+0080~U+07FF，比如 · ± ° 这类）会走进错误分支，
#     把后面整段字符带偏成乱码。所以这里先把 2 字节字符丢掉。
# ---------------------------------------------------------------------------
def _u8_safe(s):
    return "".join(ch for ch in (s or "") if ord(ch) < 0x80 or ord(ch) > 0x7FF)


def _clean(s):
    s = _u8_safe(s)
    for t in ("**", "###", "##", "#", "`", "|"):
        s = s.replace(t, "")
    return s.strip()


def _clip(s, n):
    s = _clean(s)
    if len(s) <= n:
        return s
    # ★ 先 rstrip 再拼省略号。
    #   不 rstrip 的话，如果第 n 个字符正好落在换行后，省略号会被单独
    #   顶到下一行 —— 屏幕上就是孤零零一个"…"，看着像程序出错。
    return s[: n - 1].rstrip() + "…"


def _enc_len(n):
    """MQTT 的 Remaining Length：7 位一组、低字节在前，最高位表示还有后续。"""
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


def _mqtt_publish(topic, payload, timeout=4.0):
    """最小 MQTT 3.1.1 发布：CONNECT -> PUBLISH(QoS0) -> DISCONNECT。

    【为什么不用 mosquitto_pub 子进程】
      实测过：同一条命令在 bash 里跑 mosquitto_pub 返回 0、消息也确实到了；
      但从看板进程（Start-Process 隐藏窗口启动、没有控制台）里用
      subprocess 拉它，退出码固定是 5（broker 连接被拒），stderr 还是空的。
      这种"换个父进程就变"的环境差异很难查、也不值得查 ——
      这条链路每次只发几十字节，自己拼包更可控，还省掉每次点击
      起一个进程的开销。

    只用 QoS0：控制命令丢了再点一次就行，不需要重传机制。
    """
    sock = socket.create_connection((MQTT_HOST, MQTT_PORT), timeout=timeout)
    try:
        # ---- CONNECT：clean session，无用户名密码（和本地 demo broker 一致）
        cid = "dash%d" % (int(time.time() * 1000) % 1000000)
        vh = _mstr("MQTT") + bytes([4, 0x02]) + struct.pack("!H", 60)
        pl = _mstr(cid)
        sock.sendall(b"\x10" + _enc_len(len(vh) + len(pl)) + vh + pl)

        # ---- 等 CONNACK：类型 1 字节 + 剩余长度 1 字节 + 标志/返回码 2 字节
        buf = b""
        while len(buf) < 4:
            chunk = sock.recv(4 - len(buf))
            if not chunk:
                raise IOError("等 CONNACK 时连接被关闭")
            buf += chunk
        if buf[0] != 0x20:
            raise IOError("CONNACK 类型异常(0x%02X)" % buf[0])
        if buf[3] != 0:
            raise IOError("broker 拒绝连接，返回码 %d" % buf[3])

        # ---- PUBLISH：QoS0 固定头 0x30，不带 packet id
        tb = topic.encode("utf-8")
        body = struct.pack("!H", len(tb)) + tb + payload.encode("utf-8")
        sock.sendall(b"\x30" + _enc_len(len(body)) + body)

        try:
            sock.sendall(b"\xe0\x00")      # DISCONNECT
        except Exception:
            pass
    finally:
        try:
            sock.close()
        except Exception:
            pass


def _publish_cmd(reg, value):
    """把一条寄存器写命令真下发到板子（走本地 broker 的 warehouse/cmd）。

    【为什么网页上要单独有这一组按钮】
      上面那块"手动注入"只改 _SIM 里的数字 —— 只影响网页显示，
      板子那边完全不知道，屏幕和红灯根本不会动。而它原来的标题写的是
      "看报警联动"，等于在骗人（用户实测就是这个反应：改了数据板子没反应）。

      真正能让板子动起来的路是：电脑 -> MQTT warehouse/cmd -> 板子网关
      -> Modbus 写寄存器 -> STM32。

    寄存器（见 firmware/src/protocol/reg_map.h）：
        9  REG_BUZZER_CMD   本板当"报警输出"用：写 1 -> 红灯 + 蜂鸣器 一起开
        10 REG_ALARM_RESET  写 1 -> 解除锁存告警（等于屏幕上的"恢复原状"）
    """
    # ★ 白名单放在这个函数里，而不是只放在 HTTP 路由里。
    #   理由是刚才实测踩到的：路由拦住了，可我直接调这个函数写 reg=5
    #   照样发出去了。reg=5 是 REG_SMOKE（只读镜像），写 1 会被下一帧
    #   真实遥测覆盖，这次没出事；但同一张表里还有 REG_FAN_CMD /
    #   REG_ALARM_RESET 这类会真动作的寄存器，万一以后有人复制这段代码
    #   去写别的，就是在没有任何保护的情况下往板子写。
    #   所以：任何调用路径（路由、定时任务、REPL）都必须过这道关。
    if int(reg) not in (9, 10):
        return False, "", "拒绝：只允许 reg=9(报警输出) / 10(恢复原状)"

    payload = json.dumps({
        "command_id": int(time.time() * 1000) % 100000000,
        "device_addr": 1,
        "reg": int(reg),
        "value": int(value),
    }, ensure_ascii=False)
    try:
        _mqtt_publish("warehouse/cmd", payload)
        return True, payload, ""
    except Exception as e:
        return False, payload, str(e)


def _parse_telemetry(d):
    """{"ts":..,"addr":1,"data":{"status":..,"temp":..,...}}"""
    data = d.get("data") or {}
    temp = data.get("temp")
    hum = data.get("humidity")
    t = float(temp) / 1000.0 if isinstance(temp, (int, float)) else None
    h = float(hum) / 1000.0 if isinstance(hum, (int, float)) else None
    st = data.get("status")

    # ★ 雷达人体存在。注意单位和别的字段不一样：
    #   网关 device_manager.c 里 presence 是 GW_FIELD_U16、milli_per_unit=1000，
    #   所以线路上来的是 1000(有人) / 0(无人)，不是 0/1。
    #   这里必须自己折回去 —— 直接把 1000 显示到网页上，会写成「1000」。
    #   用 >=500 判断而不是 ==1000，是为了将来万一改放大倍数也不用跟着改。
    pres = data.get("presence")
    p = None
    if isinstance(pres, (int, float)):
        p = 1 if pres >= 500 else 0

    now = time.time()

    with _lock:
        _state["temp"] = t
        _state["humidity"] = h
        _state["smoke"] = data.get("smoke")
        _state["status"] = st
        _state["fault"] = data.get("fault")
        _state["presence"] = p
        _state["ts"] = d.get("ts") or 0
        _state["last_msg_ts"] = now
        _state["count"] += 1
        _state["hist"].append({"t": now, "v": t})


def _decode(raw):
    """mosquitto_sub 吐的是原始字节。有的发布端（比如 Windows 上的
    mosquitto_pub -m 中文）发出来是 GBK，所以先试 UTF-8，失败再退 GBK。"""
    try:
        return raw.decode("utf-8")
    except UnicodeDecodeError:
        return raw.decode("gbk", "replace")


def _dispatch(topic, payload):
    try:
        if topic.endswith("/telemetry"):
            _parse_telemetry(json.loads(payload))
        elif topic.endswith("/status"):
            _set(gateway=json.loads(payload), last_msg_ts=time.time())
        elif topic.endswith("/ai"):
            _set(ai=payload[:1500], ai_ts=time.time(), last_msg_ts=time.time())
    except Exception:
        pass


def collector():
    """注意：mosquitto_sub -v 是一条消息打印成 "topic payload" 一行，
    但 payload 里如果有换行（AI 结论就是多行的），会被拆成好几行输出，
    后面那些行没有 topic 前缀。所以这里要做续行拼接，否则只能拿到第一行。"""
    cmd = [SUB_EXE, "-h", MQTT_HOST, "-p", str(MQTT_PORT), "-t", "warehouse/#", "-v"]
    while True:
        try:
            p = subprocess.Popen(
                cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, bufsize=0,
            )
            _set(mqtt_ok=True)

            cur_topic = None
            cur_lines = []

            def flush():
                if cur_topic is not None and cur_lines:
                    _dispatch(cur_topic, "\n".join(cur_lines))

            for raw in iter(p.stdout.readline, b""):
                line = _decode(raw).rstrip("\r\n")
                if not line.strip():
                    if cur_topic is not None:
                        cur_lines.append("")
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
        _set(mqtt_ok=False)
        time.sleep(3)


# ---------------------------------------------------------------- AI 对话

# ★ 接入地址（2026-12-09 改）
#
#   原来用的是「模型部署」生成的专属域名 ws-xxxx.maas.aliyuncs.com。
#   那个是按【独占实例时长】计价的，免费额度不覆盖 —— 哪怕模型有 1M 免费
#   token，实例只要在跑就一点点扣钱，最后把账户扣成 -0.01 元欠费，
#   于是所有 API 一律返回 Arrearage，连免费额度也用不了。
#
#   公共的 dashscope 兼容地址是按 token 计费的，才吃免费额度。
#   所以默认换成这个；要换回来或换别家，写 llm_conf.txt 即可，不用改代码。
LLM_URL = "https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions"
LLM_MODEL = "glm-5.4"

# 免费额度是按【单个模型】发的。qwen-plus 不在额度表里 → 每次调用都按量计费，
# 之前账户被扣到 -0.01 元欠费就是这么来的。
# 所以按「有免费额度 → 可能要花钱」的顺序排：前面调不通才往后走，
# 花钱的模型一律压到最后。
# 模型名和额度以 百炼控制台 → 费用额度 → 免费额度 表里的为准。
LLM_CANDIDATES = ["glm-5.4", "qwen4-max", "kimi-k3.1-pro", "qwen-plus", "qwen-max"]

_model_ok = ""
_key_cache = ""


def _llm_conf():
    """有 llm_conf.txt 就覆盖地址和模型，不用改代码：
         url=https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions
         model=qwen-plus
    """
    global LLM_URL, LLM_MODEL
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "llm_conf.txt")
    try:
        with open(path, "r", encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if line.startswith("url="):
                    LLM_URL = line[4:].strip()
                elif line.startswith("model="):
                    LLM_MODEL = line[6:].strip()
    except Exception:
        pass


def _llm_key():
    """从 api_key.txt 里挑 sk- 开头的那行（百炼）。找到就缓存，不用每次读文件。"""
    global _key_cache
    if _key_cache:
        return _key_cache
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "api_key.txt")
    try:
        with open(path, "r", encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if line.startswith("sk-"):
                    _key_cache = line
                    return line
    except Exception:
        pass
    return ""


def _snapshot_text():
    """把当前实时数据拼成一句话塞进 system prompt。
    不塞的话模型不知道"现在多少度"，问它只能瞎猜。"""
    t, h, s, f, st = _eff()

    parts = []
    parts.append("温度 %.1f 摄氏度" % t if t is not None else "温度未知")
    parts.append("湿度 %d%%" % int(h) if h is not None else "湿度未知")
    parts.append("烟雾%s" % ("报警" if s == 1 else "正常"))
    # 雷达也告诉模型。它是本系统唯一的"现场有没有人"信息，
    # 模型不知道的话，建议里会写"安排人员前往"——可人就在仓库里。
    with _lock:
        p = _state["presence"]
    parts.append("雷达%s" % ("检测到有人" if p == 1 else ("未检测到人" if p == 0 else "数据未知")))
    parts.append("故障码%s" % ("无" if not f else " %s" % f))
    parts.append("状态位%s" % ("未知" if st is None else " %s" % st))
    tail = "（其中部分读数是演示用的手动注入值）" if _sim_on() else ""
    return "当前仓库实时数据：" + "，".join(parts) + "。" + tail


def _call_llm(key, msgs, model):
    """调一次。失败就抛出去，由上层决定换模型还是报错。"""
    # ★ max_tokens 给 1500，不是 600：
    #   glm-5.4 是思考型模型，会先吐一大段 reasoning_content（实测 900+ 字）
    #   再吐正文。600 的时候，问题稍复杂一点思考就把额度吃光，
    #   正文直接空字符串 —— 触摸屏上就是"答："后面没字，看着像坏了。
    body = {"model": model, "messages": msgs,
            "temperature": 0.5, "max_tokens": 1500, "stream": False}
    req = urllib.request.Request(
        LLM_URL,
        data=json.dumps(body).encode("utf-8"),
        headers={"Content-Type": "application/json",
                 "Authorization": "Bearer " + key},
        method="POST")
    with urllib.request.urlopen(req, timeout=60) as resp:
        data = json.loads(resp.read().decode("utf-8"))
    ch  = data["choices"][0]
    msg = ch.get("message") or {}
    txt = (msg.get("content") or "").strip()
    if not txt:
        # 正文空 = 思考把额度用完了（或模型抽风）。抛出去让上层换模型，
        # 绝不能把空字符串一路返回到屏幕上。
        raise RuntimeError("模型返回空正文（finish_reason=%s，思考把额度用完了）"
                           % ch.get("finish_reason"))
    return txt


def answer(q, hist):
    """回答一句提问。任何异常都转成一句中文说明返回，不让界面转圈卡死。"""
    global _model_ok

    if not q:
        return "请先输入问题。", "本地"

    key = _llm_key()
    if not key:
        return ("没找到 API Key（api_key.txt 里没有 sk- 开头的行），暂时无法对话。",
                "本地")

    msgs = [{"role": "system",
             "content": ("你是仓储环境监测系统里的 AI 助手，熟悉温湿度、烟雾、"
                         "Modbus、MQTT 和嵌入式这些话题。" + _snapshot_text() +
                         "回答要简洁、口语化、能落地，一般不超过 150 字。")}]

    # 只带最近 6 轮，太长既慢又费 token
    for m in (hist or [])[-6:]:
        role = m.get("role")
        content = (m.get("content") or "")[:2000]
        if role in ("user", "assistant") and content:
            msgs.append({"role": role, "content": content})
    msgs.append({"role": "user", "content": q})

    # 上次调通的模型排最前；没有就往候选里挨个试
    order = []
    for m in ([_model_ok] if _model_ok else []) + [LLM_MODEL] + LLM_CANDIDATES:
        if m and m not in order:
            order.append(m)

    last = "未知错误"
    for m in order:
        try:
            txt = _call_llm(key, msgs, m)
            _model_ok = m
            return txt, m
        except urllib.error.HTTPError as e:
            detail = ""
            try:
                detail = e.read().decode("utf-8", "ignore")[:300]
            except Exception:
                pass
            last = "HTTP %s %s" % (e.code, detail)
            # ★ 账号级错误（欠费 / 鉴权失败）换模型也没用，直接告诉用户，
            #   别让他以为是在挨个模型试额度。
            if ("Arrearage" in detail or "Access denied" in detail
                    or e.code in (401, 403)):
                tip = ("账号层面被拒，换模型也没用。\n"
                       "· 欠费：阿里云「费用与成本」把钱结清"
                       "（你当前可用额度 -0.01 元）\n"
                       "· 或者：别用 ws-xxxx.maas 那个专属部署地址，"
                       "改回公共 dashscope 地址（改 llm_conf.txt 的 url=）\n\n"
                       "原始报错：") + last
                return tip, "错误"
            continue
        except Exception as e:
            last = str(e)
            continue

    return "接口失败：" + last, "错误"


PAGE = r"""<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>仓储环境监测 · 实时看板</title>
<style>
  :root{
    --bg:#0d1117; --panel:#161b22; --line:#2a323d; --txt:#e8e0d8;
    --dim:#8892a0; --cyan:#4fa3b8; --green:#4a8c6a; --amber:#b8873a; --red:#c0504d;
  }
  *{box-sizing:border-box;margin:0;padding:0}
  body{background:var(--bg);color:var(--txt);font:14px/1.5 -apple-system,"Segoe UI","Microsoft YaHei",sans-serif;
       padding:18px 20px 40px}
  header{display:flex;align-items:center;gap:14px;flex-wrap:wrap;margin-bottom:16px}
  h1{font-size:17px;font-weight:600;letter-spacing:.5px}
  .dot{width:9px;height:9px;border-radius:50%;background:#555;display:inline-block;margin-right:6px}
  .dot.on{background:var(--green);box-shadow:0 0 8px var(--green)}
  .dot.off{background:var(--red)}
  .meta{margin-left:auto;color:var(--dim);font-size:12px;display:flex;gap:16px}
  .grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(158px,1fr));gap:12px;margin-bottom:14px}
  .card{background:var(--panel);border:1px solid var(--line);border-radius:8px;padding:14px 16px}
  .card .k{color:var(--dim);font-size:12px;letter-spacing:.6px;margin-bottom:8px}
  .card .v{font-size:26px;font-weight:600;font-variant-numeric:tabular-nums}
  .card .u{font-size:13px;color:var(--dim);margin-left:4px;font-weight:400}
  .wide{background:var(--panel);border:1px solid var(--line);border-radius:8px;padding:14px 16px;margin-bottom:14px}
  .wide h2{font-size:13px;font-weight:600;color:var(--cyan);letter-spacing:.6px;margin-bottom:12px}
  canvas{width:100%;height:200px;display:block}
  pre{white-space:pre-wrap;color:#cfd6e0;font:13px/1.7 inherit}
  .bad{color:var(--amber)} .good{color:var(--green)} .danger{color:var(--red)}
  footer{color:var(--dim);font-size:12px;margin-top:18px}
  .chatlog{max-height:280px;overflow-y:auto;margin-bottom:10px;padding-right:4px}
  .chatlog:empty::before{content:"问它任何关于当前环境的问题，例如：现在温度正常吗？";color:#5a6472;font-size:13px}
  .msg{margin-bottom:12px}
  .msg .who{font-size:11px;color:var(--dim);letter-spacing:.5px;margin-bottom:3px}
  .msg .txt{white-space:pre-wrap;word-break:break-word;font:13px/1.7 inherit;color:#cfd6e0}
  .msg.me .txt{color:#9fc7d4}
  .askbox{display:flex;gap:8px}
  .askbox input{flex:1;background:#0f141a;border:1px solid var(--line);border-radius:6px;
                color:var(--txt);padding:10px 12px;font:13px inherit;outline:none}
  .askbox input:focus{border-color:var(--cyan)}
  .askbox button{background:var(--cyan);border:0;color:#08131a;font-weight:600;
                 padding:0 20px;border-radius:6px;cursor:pointer;font-size:13px}
  .askbox button:disabled{opacity:.5;cursor:default}
  /* ---- 手动注入面板 ---- */
  .simrow{display:flex;align-items:center;gap:10px;margin:9px 0;flex-wrap:wrap}
  .simrow .k2{width:44px;color:var(--dim);font-size:13px}
  .simrow input[type=range]{flex:1;min-width:220px;accent-color:#4fa3b8}
  .simrow b{min-width:52px;text-align:right;font-size:14px;color:#e8e0d8}
  .simrow .u2{color:#8892a0;font-size:12px}
  .simrow button{background:#1d2733;border:1px solid var(--line);color:var(--txt);
                 padding:8px 14px;border-radius:6px;cursor:pointer;font-size:13px}
  .simrow button:hover{border-color:var(--cyan)}
  .simrow button.hot{background:#5a2f1f;border-color:#8a4a2a}
  .simflag{color:var(--amber);font-size:12px}
  /* h2 里那句小字备注。不能复用 .u2 —— 那条规则是按 .simrow .u2 写的，
     h2 里套不上，会变成正常字号的粗体，把标题撑得很乱。 */
  h2 .h2note{font-weight:400;font-size:12px;color:#8892a0;letter-spacing:0}
</style>
</head>
<body>
<header>
  <h1>仓储环境监测 · 实时看板</h1>
  <span id="mqtt" style="font-size:12px;color:#8892a0"><span class="dot" id="mqd"></span><span id="mqt">连接中</span></span>
  <div class="meta">
    <span>报文 <b id="cnt">0</b></span>
    <span>更新 <b id="upd">--</b></span>
  </div>
</header>

<div class="grid">
  <div class="card"><div class="k">温度</div><div class="v" id="temp">--<span class="u">°C</span></div></div>
  <div class="card"><div class="k">湿度</div><div class="v" id="hum">--<span class="u">%RH</span></div></div>
  <div class="card"><div class="k">烟雾</div><div class="v" id="smoke">--</div></div>
  <div class="card"><div class="k">人体存在</div><div class="v" id="pres">--</div></div>
  <div class="card"><div class="k">故障码</div><div class="v" id="fault">--</div></div>
  <div class="card"><div class="k">状态位</div><div class="v" id="status">--</div></div>
</div>

<div class="wide">
  <h2>温度趋势（最近 180 点）</h2>
  <canvas id="chart"></canvas>
</div>

<div class="wide">
  <h2>AI 分析结论（自动，每 30 秒一次）</h2>
  <pre id="ai">等待 AI 分析…（需要 ai_analysis.py 带 --publish 运行）</pre>
</div>

<div class="wide">
  <h2>网页演示注入 <span class="h2note">（只改这个页面上的数字，板子不会动 —— 用来演示阈值判定和 AI 建议）</span></h2>
  <div class="simrow">
    <span class="k2">温度</span>
    <input id="s_t" type="range" min="15" max="45" step="0.5" value="25"
           oninput="document.getElementById('sv_t').textContent=Number(this.value).toFixed(1)">
    <b id="sv_t">25.0</b><span class="u2">℃</span>
    <button onclick="sim('temp')">注入</button>
  </div>
  <div class="simrow">
    <span class="k2">湿度</span>
    <input id="s_h" type="range" min="10" max="100" step="1" value="50"
           oninput="document.getElementById('sv_h').textContent=this.value">
    <b id="sv_h">50</b><span class="u2">%RH</span>
    <button onclick="sim('hum')">注入</button>
  </div>
  <div class="simrow">
    <button class="hot" onclick="simHot()">一键超温 35℃</button>
    <button class="hot" onclick="sim('smoke')">烟雾报警</button>
    <button onclick="simClear()">恢复真实读数</button>
    <span id="simflag" class="simflag"></span>
  </div>
</div>

<div class="wide">
  <h2>板子联动 <span class="h2note">（真下发 MQTT，板子的红灯、蜂鸣器和屏幕会立刻响应）</span></h2>
  <div class="simrow">
    <button class="hot" onclick="boardcmd(9)">板子报警</button>
    <button onclick="boardcmd(10)">板子解除</button>
    <span id="cmdflag" class="simflag"></span>
  </div>
  <p style="margin:8px 0 0;font-size:12px;color:#6b7684;line-height:1.7">
    走的是 <code>warehouse/cmd</code> → 板子网关 → Modbus 写寄存器 → STM32，
    和屏幕上按「报警开 / 恢复原状」走同一条逻辑。<br>
    「板子报警」= 寄存器 9 写 1：红灯亮 + 蜂鸣器响 + 状态位置 ALARM 位（页面「状态位」会变成 5）。<br>
    「板子解除」= 寄存器 10 写 1：等同屏幕上按「恢复原状」，状态位回到 1。
  </p>
</div>

<div class="wide">
  <h2>AI 对话（可以追问，它知道当前实时数据）</h2>
  <div id="chatlog" class="chatlog"></div>
  <div class="askbox">
    <input id="q" placeholder="例如：现在温度正常吗？  湿度偏高该开什么设备？"
           onkeydown="if(event.key==='Enter'){ask()}">
    <button id="send" onclick="ask()">发送</button>
  </div>
</div>

<footer>数据源 MQTT warehouse/# · 板子 → 网关 → 电脑 1884</footer>

<script>
const $ = id => document.getElementById(id);
let hist = [];

function fmtTemp(v){ return v==null ? '--' : v.toFixed(1); }

function draw(){
  const c = $('chart'), dpr = window.devicePixelRatio || 1;
  const W = c.clientWidth, H = c.clientHeight;
  c.width = W*dpr; c.height = H*dpr;
  const g = c.getContext('2d'); g.scale(dpr,dpr);
  g.clearRect(0,0,W,H);

  const pad = {l:40,r:10,t:10,b:20};
  const vals = hist.map(p=>p.v).filter(v=>v!=null);
  if(vals.length<2){
    g.fillStyle='#5a6472'; g.font='13px sans-serif';
    g.fillText('等待数据…', pad.l, H/2);
    return;
  }
  let lo = Math.min(...vals), hi = Math.max(...vals);
  if(hi-lo < 1){ const m=(hi+lo)/2; lo=m-0.5; hi=m+0.5; }
  const pad2 = (hi-lo)*0.15; lo-=pad2; hi+=pad2;

  g.strokeStyle='#2a323d'; g.lineWidth=1;
  g.fillStyle='#8892a0'; g.font='11px sans-serif';
  for(let i=0;i<=4;i++){
    const y = pad.t + (H-pad.t-pad.b)*i/4;
    g.beginPath(); g.moveTo(pad.l,y); g.lineTo(W-pad.r,y); g.stroke();
    const v = hi - (hi-lo)*i/4;
    g.fillText(v.toFixed(1)+'°', 4, y+4);
  }
  // 30 度参考线
  if(30>lo && 30<hi){
    const y = pad.t + (H-pad.t-pad.b)*(hi-30)/(hi-lo);
    g.strokeStyle='#b8873a'; g.setLineDash([5,4]); g.beginPath();
    g.moveTo(pad.l,y); g.lineTo(W-pad.r,y); g.stroke(); g.setLineDash([]);
  }

  const n = hist.length;
  const X = i => pad.l + (W-pad.l-pad.r)*i/Math.max(1,n-1);
  const Y = v => pad.t + (H-pad.t-pad.b)*(hi-v)/(hi-lo);

  const grad = g.createLinearGradient(0,pad.t,0,H-pad.b);
  grad.addColorStop(0,'rgba(79,163,184,0.35)');
  grad.addColorStop(1,'rgba(79,163,184,0.02)');

  g.beginPath();
  let started=false;
  hist.forEach((p,i)=>{
    if(p.v==null) return;
    if(!started){ g.moveTo(X(i),Y(p.v)); started=true; }
    else g.lineTo(X(i),Y(p.v));
  });
  if(!started) return;
  const lastIdx = hist.length-1;
  g.lineTo(X(lastIdx), H-pad.b); g.lineTo(X(0), H-pad.b); g.closePath();
  g.fillStyle=grad; g.fill();

  g.beginPath(); started=false;
  hist.forEach((p,i)=>{
    if(p.v==null) return;
    if(!started){ g.moveTo(X(i),Y(p.v)); started=true; }
    else g.lineTo(X(i),Y(p.v));
  });
  g.strokeStyle='#4fa3b8'; g.lineWidth=2; g.stroke();

  const last = hist[hist.length-1];
  if(last && last.v!=null){
    g.beginPath(); g.arc(X(lastIdx),Y(last.v),3.5,0,Math.PI*2);
    g.fillStyle='#4fa3b8'; g.fill();
  }
}

async function tick(){
  try{
    const r = await fetch('/api/state', {cache:'no-store'});
    const s = await r.json();

    $('mqd').className = 'dot ' + (s.mqtt_ok ? 'on':'off');
    $('mqt').textContent = s.mqtt_ok ? 'MQTT 已连接' : 'MQTT 断开';
    $('cnt').textContent = s.count;
    $('upd').textContent = s.age==null ? '--' : (s.age<1.5 ? '刚刚' : s.age.toFixed(0)+' 秒前');

    $('temp').innerHTML = fmtTemp(s.temp) + '<span class="u">°C</span>';
    $('temp').className = 'v ' + (s.temp!=null && s.temp>=30 ? 'bad' : '');
    $('hum').innerHTML = (s.humidity==null?'--':s.humidity.toFixed(0)) + '<span class="u">%RH</span>';
    $('smoke').textContent = s.smoke==null?'--':(s.smoke===1?'报警':'正常');
    $('smoke').className = 'v ' + (s.smoke===1?'danger':'');
    /* 雷达人体存在（LD2410C）：1 有人 / 0 无人 / null 还没收到数据 */
    $('pres').textContent = s.presence==null?'--':(s.presence?'有人':'无人');
    $('pres').className = 'v ' + (s.presence?'good':'');
    $('fault').textContent = s.fault==null?'--':(s.fault===0?'无':'代码 '+s.fault);
    $('fault').className = 'v ' + (s.fault>0?'bad':'');
    $('status').textContent = s.status==null?'--':s.status;

    /* 手动注入提示：哪些读数是覆盖过的 */
    const sm = s.sim || {};
    const pp = [];
    if(sm.temp!=null)     pp.push('温度 '+Number(sm.temp).toFixed(1)+'℃');
    if(sm.humidity!=null) pp.push('湿度 '+sm.humidity+'%');
    if(sm.smoke!=null)    pp.push('烟雾 '+sm.smoke);
    const sf = $('simflag');
    if(sf) sf.textContent = pp.length ? ('· 注入中：'+pp.join(' / ')) : '';

    if(s.ai) $('ai').textContent = s.ai;
    hist = s.hist || [];
    draw();
  }catch(e){}
}
setInterval(tick, 1000); tick();
window.addEventListener('resize', draw);

/* ---------------- AI 对话 ---------------- */
const MSGS = [];
let BUSY = false;

function renderChat(){
  const box = $('chatlog');
  box.textContent = '';
  MSGS.forEach(m=>{
    const d = document.createElement('div');
    d.className = 'msg' + (m.role === 'user' ? ' me' : '');
    const who = document.createElement('div');
    who.className = 'who';
    who.textContent = m.role === 'user' ? '你' : ('AI' + (m.src ? ' · ' + m.src : ''));
    const tx = document.createElement('div');
    tx.className = 'txt';
    tx.textContent = m.content;
    d.appendChild(who);
    d.appendChild(tx);
    box.appendChild(d);
  });
  box.scrollTop = box.scrollHeight;
}

async function ask(){
  const el = $('q');
  const q = el.value.trim();
  if(!q || BUSY) return;

  BUSY = true;
  $('send').disabled = true;
  el.value = '';

  /* 本轮提问之前的历史才发给模型，否则和最后追加的 user 重复 */
  const hist = MSGS.filter(m=>!m.pending).slice(0, MSGS.filter(m=>!m.pending).length);

  MSGS.push({role:'user', content:q});
  MSGS.push({role:'assistant', content:'思考中…', pending:true});
  renderChat();

  let r;
  try{
    const resp = await fetch('/api/ask', {
      method:'POST',
      headers:{'Content-Type':'application/json'},
      body: JSON.stringify({q:q, hist:hist})
    });
    r = await resp.json();
  }catch(e){
    r = {a:'请求失败：' + e, src:'错误'};
  }

  MSGS.pop();
  MSGS.push({role:'assistant', content:r.a || '(空回答)', src:r.src});
  renderChat();

  BUSY = false;
  $('send').disabled = false;
  el.focus();
}

/* ---------------- 手动注入（演示用，不改真实读数） ---------------- */
async function sim(kind){
  const body = {};
  if(kind==='temp')  body.temp = Number($('s_t').value);
  if(kind==='hum')   body.humidity = Number($('s_h').value);
  if(kind==='smoke') body.smoke = 1;
  await postSim(body);
}
async function simHot(){   await postSim({temp:35, smoke:1}); }
async function simClear(){ await postSim({clear:true}); }

/* 真下发到板子。reg 9 = 报警输出（红灯+蜂鸣器），reg 10 = 恢复原状。 */
async function boardcmd(reg){
  const el = $('cmdflag');
  el.textContent = '下发中…';
  try{
    const r = await fetch('/api/cmd', {
      method:'POST',
      headers:{'Content-Type':'application/json'},
      body: JSON.stringify({reg:reg, value:1})
    });
    const j = await r.json();
    if(j.ok){
      el.textContent = (reg===9 ? '已下发：板子报警' : '已下发：恢复原状')
                     + '  ·  ' + j.payload;
    }else{
      el.textContent = '下发失败：' + (j.err || '未知原因');
    }
  }catch(e){
    el.textContent = '下发失败：' + e;
  }
  /* 命令要经过网关再写进 STM32，状态位大概 1~4 秒后才在遥测里更新，
     这里主动催一次刷新，不用等下一个 1 秒周期。 */
  setTimeout(tick, 1500);
  setTimeout(tick, 3500);
}

async function postSim(body){
  try{
    await fetch('/api/sim', {
      method:'POST',
      headers:{'Content-Type':'application/json'},
      body: JSON.stringify(body)
    });
  }catch(e){}
  tick();
}
</script>
</body>
</html>
"""


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_POST(self):
        path = urlparse(self.path).path
        try:
            n = int(self.headers.get("Content-Length") or 0)
            req = json.loads(self.rfile.read(n).decode("utf-8") or "{}")
        except Exception:
            req = {}

        if path == "/api/sim":
            # {"temp":35} / {"smoke":1} / {"clear":true}
            try:
                if req.get("clear"):
                    for k in _SIM:
                        _SIM[k] = None
                else:
                    for k in ("temp", "humidity", "smoke"):
                        if k in req:
                            v = req[k]
                            if v is None:
                                _SIM[k] = None
                            elif k == "smoke":
                                _SIM[k] = int(v)
                            else:
                                _SIM[k] = float(v)
            except (TypeError, ValueError):
                pass
            body = json.dumps({"ok": True, "sim": _SIM,
                               "eff": dict(zip(("temp", "humidity", "smoke",
                                                "fault", "status"), _eff()))},
                              ensure_ascii=False).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return

        # ---- 真下发到板子：报警输出 / 恢复原状 ----
        # 只放行 reg 9 和 10，其它一律拒绝（见 _publish_cmd 里的说明）。
        if path == "/api/cmd":
            try:
                reg = int(req.get("reg"))
            except (TypeError, ValueError):
                reg = 0
            if reg not in (9, 10):
                body = json.dumps({"ok": False, "err": "只允许 reg=9(报警) / 10(恢复)"},
                                  ensure_ascii=False).encode("utf-8")
                self.send_response(400)
                self.send_header("Content-Type", "application/json; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            ok, payload, err = _publish_cmd(reg, 1)
            body = json.dumps({"ok": ok, "payload": payload, "err": err},
                              ensure_ascii=False).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return

        if path != "/api/ask":
            self.send_error(404)
            return

        a, src = answer((req.get("q") or "").strip(), req.get("hist"))
        body = json.dumps({"a": a, "src": src}, ensure_ascii=False).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    # ---- 触摸屏纯文本接口（板子带中文字库，直接推 UTF-8 文本）----
    #
    #   k=ai            主界面右栏 / AI 界面上面那块：状态 + 最新 AI 报告
    #   k=chat&q=1..4   AI 界面下面的对话：问预设问题，回一问一答
    #   k=chat&reset=1  清空对话
    #
    #   返回格式就是给人看的纯文本，板子不解析，只负责换行显示。
    def _panel_txt(self):
        qs = parse_qs(urlparse(self.path).query)
        kind = (qs.get("k") or ["ai"])[0]
        try:
            if kind == "chat":
                if (qs.get("reset") or [""])[0]:
                    del _CHAT[:]
                    txt = "对话已清空。\n点下面的按钮提问。"
                else:
                    qi = (qs.get("q") or [""])[0]
                    q = PRESET.get(qi)
                    if q is None:
                        txt = "点下面的按钮提问：\n温度 / 湿度 / 报警 / 总结"
                    else:
                        hist = []
                        for ua, aa in _CHAT[-2:]:
                            hist.append({"role": "user", "content": ua})
                            hist.append({"role": "assistant", "content": aa})
                        print("[面板] 提问：%s" % q)
                        a, _src = answer(q, hist)
                        _CHAT.append((q, a))
                        del _CHAT[:-4]
                        txt = "问：%s\n答：%s" % (q, _clip(a, 240))
            else:
                with _lock:
                    report = _state["ai"] or ""
                    ts = _state["ai_ts"] or 0
                head = "状态：" + _state_summary() + "\n"
                if not report.strip():
                    txt = head + "报告：AI 分析还没出结果。\n" \
                                "ai_analysis.py 每 30 秒生成一次，稍等片刻。"
                else:
                    age = int(time.time() - ts) if ts else -1
                    txt = head + "报告（%d 秒前）：\n%s" % (
                        max(0, age), _clip(report, 220))
        except Exception as e:                      # noqa: BLE001
            txt = "取数出错：%s" % e

        body = txt.encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    # ---- 触摸屏面板（旧接口）：返回 1bpp 位图 ----
    #   已被 /panel.txt 取代，留着只是为了旧版二进制还能用。
    def _panel(self):
        qs = parse_qs(urlparse(self.path).query)
        kind = (qs.get("k") or ["ai"])[0]
        try:
            w = max(80, min(1024, int((qs.get("w") or ["476"])[0])))
            h = max(40, min(1024, int((qs.get("h") or ["320"])[0])))
        except (TypeError, ValueError):
            w, h = 476, 320

        try:
            if not _HAS_PANEL:
                raise RuntimeError("panel_render 没加载起来")
            with _lock:
                report = _state["ai"] or ""

            if kind == "chat":
                if (qs.get("reset") or [""])[0]:
                    del _CHAT[:]
                qi = (qs.get("q") or [""])[0]
                if qi in PRESET:
                    q = PRESET[qi]
                    hist = []
                    for ua, aa in _CHAT[-3:]:
                        hist.append({"role": "user", "content": ua})
                        hist.append({"role": "assistant", "content": aa})
                    print("[面板] 提问：%s" % q)
                    a, _src = answer(q, hist)
                    _CHAT.append((q, a))
                    del _CHAT[:-4]
                body = panel_render.chat_screen(_state_summary(), report, _CHAT, w, h)
            else:
                body = panel_render.ai_report(report, w, h)
        except Exception as e:                      # noqa: BLE001
            print("[面板] 渲染失败:", e)
            body = (b"PNL1" + struct.pack("<HH", w, h)
                    + b"\x00" * (((w + 7) // 8) * h))

        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        path = urlparse(self.path).path

        if path == "/panel.txt":
            self._panel_txt()
            return

        if path == "/panel.bin":
            self._panel()
            return

        if path == "/api/state":
            t, h, s, f, st = _eff()          # ★ 手动注入在这里生效
            with _lock:
                now = time.time()
                last = _state["last_msg_ts"]
                payload = {
                    "mqtt_ok": _state["mqtt_ok"],
                    "count": _state["count"],
                    "temp": t,
                    "humidity": h,
                    "smoke": s,
                    "presence": _state["presence"],
                    "fault": f,
                    "status": st,
                    "ts": _state["ts"],
                    "ai": _state["ai"],
                    "age": (now - last) if last else None,
                    "hist": list(_state["hist"]),
                    "sim": dict(_SIM),
                }
            body = json.dumps(payload).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return

        body = PAGE.encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def _lan_urls(port):
    """列出本机所有非回环 IPv4，拼成手机能直接打开的网址。
    服务绑的是 0.0.0.0，所以同 WiFi 的手机用下面这几个地址都能进来。
    """
    ips = []
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            ip = info[4][0]
            if not ip.startswith("127.") and ip not in ips:
                ips.append(ip)
    except Exception:                       # noqa: BLE001
        pass
    if not ips:
        try:                                # 兜底：连一下外网拿默认出口 IP
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.connect(("8.8.8.8", 80))
            ips = [s.getsockname()[0]]
            s.close()
        except Exception:                   # noqa: BLE001
            pass
    return ["http://%s:%d" % (ip, port) for ip in ips]


def main():
    _llm_conf()
    t = threading.Thread(target=collector, daemon=True)
    t.start()
    srv = ThreadingHTTPServer(("0.0.0.0", HTTP_PORT), Handler)
    print("=" * 58)
    print(" 仓储环境监测 · 浏览器看板")
    print("=" * 58)
    print(" 本机打开： http://127.0.0.1:%d" % HTTP_PORT)
    for _u in _lan_urls(HTTP_PORT):
        print(" 手机打开： %s   （手机连同一 WiFi 即可）" % _u)
    print(" 订阅： mqtt://%s:%d  warehouse/#" % (MQTT_HOST, MQTT_PORT))
    print(" Ctrl+C 退出")
    print("=" * 58)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        print("\n已退出")


if __name__ == "__main__":
    main()
