#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
仓储环境监测 · AI 分析脚本（PC 侧）

作用：订阅 MQTT 的 warehouse/telemetry -> 取最新一条 -> 调大模型 ->
      控制台打印中文结论 +（可选）发布到 warehouse/ai

依赖：只用 Python 标准库 + 本机 mosquitto 命令行工具，不需要 pip install。

支持的平台（都走 OpenAI 兼容格式，代码完全一样，只是地址和模型名不同）：
  豆包（火山方舟）  --provider doubao   默认，用你现有的 ark- Key
  DeepSeek         --provider deepseek  以后想换再填 sk- Key

用法：
  1) 接板子跑：      python ai_analysis.py --broker 192.168.137.1 --port 1884
  2) 不接板子验嘴：  python ai_analysis.py --once --demo --no-publish
  3) 完全离线：      python ai_analysis.py --once --demo --offline

Key 的三种放法（优先级从高到低）：
  --key 参数 / 环境变量 DOUBAO_API_KEY 或 DEEPSEEK_API_KEY / 同目录 api_key.txt
"""

import argparse
import json
import os
import subprocess
import sys
import time
import urllib.request
import urllib.error

PROVIDERS = {
    "doubao": {
        "url": "https://ark.cn-beijing.volces.com/api/v3/chat/completions",
        "model": "doubao-seed-2-1-lite-260915",
        "env": "DOUBAO_API_KEY",
        "prefix": "ark-",
    },
    "bailian": {
        # 阿里云百炼
        # ★ 2026-12-09 改两处：
        #   1) 地址换回公共 dashscope（ws-xxxx 那个是「业务空间的 API Host」，
        #      本身不额外收费，但公共地址更通用、换空间也不用改代码）
        #   2) 模型换成 glm-5.4 —— 它在免费额度表里（1M token，已开启）；
        #      qwen-plus 不在表里，按量计费，会把账户扣到欠费。
        "url": "https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions",
        "model": "glm-5.4",
        "env": "DASHSCOPE_API_KEY",
        "prefix": "sk-",
    },
    "deepseek": {
        "url": "https://api.deepseek.com/chat/completions",
        "model": "deepseek-chat",
        "env": "DEEPSEEK_API_KEY",
        "prefix": "sk-",
    },
}


def parse_args():
    ap = argparse.ArgumentParser()
    ap.add_argument("--provider", default="doubao", choices=list(PROVIDERS.keys()))
    ap.add_argument("--broker", default="192.168.137.1")
    ap.add_argument("--port", type=int, default=1884)
    ap.add_argument("--topic", default="warehouse/telemetry")
    ap.add_argument("--out-topic", default="warehouse/ai")
    ap.add_argument("--key", default="", help="API Key（不填则自动找）")
    ap.add_argument("--model", default="", help="覆盖模型名")
    ap.add_argument("--interval", type=int, default=30, help="最短分析间隔（秒）")
    ap.add_argument("--once", action="store_true", help="只分析一次就退出")
    ap.add_argument("--demo", action="store_true", help="用内置假数据")
    ap.add_argument("--offline", action="store_true", help="完全不调接口，只用本地规则")
    ap.add_argument("--no-publish", action="store_true", help="不把结果发回 MQTT")
    return ap.parse_args()


def load_key(args):
    if args.key.strip():
        return args.key.strip()

    cfg = PROVIDERS[args.provider]
    env = os.environ.get(cfg["env"], "").strip()
    if env:
        return env

    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "api_key.txt")
    if os.path.exists(path):
        with open(path, "r", encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if not line or line.startswith("#"):
                    continue
                if line.startswith(cfg["prefix"]):
                    return line
    return ""


def milli_to_float(v, nd=1):
    try:
        return round(float(v) / 1000.0, nd)
    except (TypeError, ValueError):
        return None


def normalize(payload):
    data = payload.get("data", payload)
    return {
        "temp": milli_to_float(data.get("temp")),
        "humidity": milli_to_float(data.get("humidity"), 0),
        "smoke": milli_to_float(data.get("smoke"), 0),
        "presence": milli_to_float(data.get("presence"), 0),
        "fault": milli_to_float(data.get("fault"), 0),
        "status": data.get("status"),
    }


def describe(d):
    t = "未知" if d["temp"] is None else "%.1f 摄氏度" % d["temp"]
    h = "未知" if d["humidity"] is None else "%d%%" % int(d["humidity"])
    smoke = "有烟" if (d["smoke"] or 0) >= 0.5 else "无烟"
    who = "有人" if (d["presence"] or 0) >= 0.5 else "无人"
    fault = "无" if not d["fault"] else "故障码 %d" % int(d["fault"])
    # REG_STATUS bit2 = 告警（锁存，需人工复位）。有它就说明红灯和蜂鸣器在响，
    # 哪怕烟雾已经散了也要说清楚 —— 否则模型会以为一切正常。
    try:
        sts = int(d.get("status") or 0)
    except (TypeError, ValueError):
        sts = 0
    alarm = "告警中" if (sts & 0x0004) else "未告警"
    return ("仓库当前环境：温度 %s，湿度 %s，烟雾状态：%s，人员检测：%s，"
            "设备故障：%s，系统告警：%s。"
            % (t, h, smoke, who, fault, alarm))


# ★★ 本系统【真实存在】的执行器清单 ★★
#
# 为什么要把这段塞进提示词：
#   之前模型不知道系统能做什么，于是给出"开启加湿设备""启用除湿""复核温控设备"
#   这类建议 —— 而这块板子上只有蜂鸣器和两颗指示灯，那些设备一台都没有。
#   屏幕上的建议和板子能做的事对不上，答辩时会被直接问穿。
SYSTEM_CAPS = (
    "【本系统的实际构成】传感器：DHT22 温湿度、MQ-2 烟雾、LD2410C 人体雷达。"
    "执行器：只有红色告警灯、绿色在场指示灯、蜂鸣器这三样；"
    "没有接空调、加湿器、除湿机、排风扇、喷淋、门磁、水浸等任何设备。"
)


def rule_based(d):
    smoke = (d["smoke"] or 0) >= 0.5
    temp = d["temp"] if d["temp"] is not None else 25.0
    hum = d["humidity"] if d["humidity"] is not None else 50.0
    fault = d["fault"] or 0

    if smoke:
        level = "危险"
        advice = "检测到烟雾浓度异常，请立即派人到现场排查火源与可燃物堆放情况，开窗通风并切断非必要电源；确认安全后按屏上「恢复原状」解除。"
    elif temp >= 30.0:
        level = "关注"
        advice = "库内温度偏高，建议开窗通风散热，检查货物是否靠近热源，并加密人工测温记录。"
    elif hum >= 75.0:
        level = "关注"
        advice = "湿度偏高，建议开窗通风并检查墙体与地面有无渗水，对纸箱与金属件做离地防潮处理。"
    elif fault:
        level = "关注"
        advice = "存在传感器故障码 %d，请检查对应传感器接线与供电。" % int(fault)
    else:
        level = "正常"
        advice = "环境参数处于正常范围，保持现有通风与巡检频率即可。"

    return "【%s】%s\n处置建议：%s" % (level, describe(d), advice)


def ask_llm(key, d, args):
    cfg = PROVIDERS[args.provider]
    model = args.model or cfg["model"]

    prompt = (SYSTEM_CAPS + "\n" + describe(d) +
              "\n请以仓储安全管理员的身份，用不超过 120 字回答两点："
              "1) 当前环境是否正常，给出 正常/关注/危险 三个等级中的一个；"
              "2) 给出一条具体可执行的处置建议。"
              "★ 建议只能落在两类动作上："
              "（a）人工到现场能做的：开窗通风、断电、检查接线与热源、离地防潮、加密巡检记录；"
              "（b）按屏上现有按钮能做的：点「恢复原状」解除锁存告警。"
              "严禁建议启用空调、加湿器、除湿机、排风扇、喷淋等本系统未接入的设备，"
              "也不要建议调节库内温湿度这类系统做不到的事。"
              "必须只输出两行，第一行以【正常】【关注】或【危险】开头。")

    body = {
        "model": model,
        "messages": [
            {"role": "system",
             "content": "你是仓储环境安全监测系统的分析助手，回答简洁、口语化、可执行，"
                        "且严格遵守用户给出的设备范围限制，不臆造系统中不存在的设备。"},
            {"role": "user", "content": prompt},
        ],
        "temperature": 0.3,
        # ★ 2026-12-11 从 400 提到 1500 —— 这不是"多给点余量"，是修 bug。
        #   PROVIDERS 里的 glm-5.4 是【思考型】模型，回复前先生成一段
        #   reasoning，而 reasoning_tokens 和 content 共用同一个 max_tokens 配额。
        #   实测 max_tokens=400 时：
        #       completion_tokens=400, reasoning_tokens=400,
        #       finish_reason="length", content=""
        #   —— 配额被思考过程吃干，正文一个字都没吐出来。
        #   而 HTTP 是 200，不抛异常，analyze() 会当成"接口调用成功"，
        #   于是屏幕右栏拿到空字符串，日志里 [结论] 后面什么都不打印，
        #   只留下一条 "Zero length input" —— 查起来极其误导。
        #   实测 1500 时 reasoning≈750、正文≈100 字、finish_reason="stop"，稳定。
        #   另外 enable_thinking=False 走不通：glm-5.4 返回 HTTP 400
        #   "The value of the enable_thinking parameter is restricted to True."
        "max_tokens": 1500,
        "stream": False,
    }

    req = urllib.request.Request(
        cfg["url"],
        data=json.dumps(body).encode("utf-8"),
        headers={"Content-Type": "application/json",
                 "Authorization": "Bearer " + key},
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=60) as resp:
        data = json.loads(resp.read().decode("utf-8"))
    msg = data["choices"][0]["message"]
    text = (msg.get("content") or "").strip()

    # ★ 正文为空必须当成失败往上抛，不能 return "" 了事。
    #   思考型模型在 max_tokens 不够时，HTTP 照样 200、choices[0] 照样存在，
    #   只是 content 是空串、finish_reason 是 "length"。
    #   如果在这里静默返回空串，analyze() 会认为"接口成功"，
    #   不走 rule_based 兜底，屏幕右栏就空着 —— 而且日志里只有
    #   一行 "Zero length input"，根本看不出是配额被思考过程吃掉了。
    if not text:
        raise RuntimeError(
            "模型返回空正文（finish_reason=%s，completion_tokens=%s，"
            "reasoning_tokens=%s）—— 多半是 max_tokens 被思考过程吃光"
            % (data["choices"][0].get("finish_reason"),
               (data.get("usage") or {}).get("completion_tokens"),
               ((data.get("usage") or {}).get("completion_tokens_details") or {})
               .get("reasoning_tokens")))
    return text


def analyze(key, d, args):
    if args.offline or not key:
        return rule_based(d), "本地规则（未调接口）"
    try:
        return ask_llm(key, d, args), args.provider
    except urllib.error.HTTPError as e:
        detail = ""
        try:
            detail = e.read().decode("utf-8", "ignore")[:200]
        except Exception:
            pass
        return rule_based(d) + "\n（接口失败 HTTP %s %s，已用本地规则兜底）" % (e.code, detail), "本地规则"
    except Exception as e:
        return rule_based(d) + "\n（接口失败：%s，已用本地规则兜底）" % e, "本地规则"


def publish(topic, text, broker, port):
    """注意：Windows 下命令行参数按 ANSI(GBK) 编码传给子进程，中文会变乱码。
    所以这里不用 -m 传正文，改用 -s 从 stdin 灌 UTF-8 字节。

    ★ 2026-12-09 修的一个隐蔽 bug：
      原来这里写死 "mosquitto_pub"，而外层是 except Exception: pass。
      开机自启的 PATH 里没有 mosquitto 目录时，子进程直接抛
      FileNotFoundError → 被 pass 吃掉 → 结果是"分析一直在跑、日志里也有结论、
      但看板那块永远显示等待中"，而且一点报错都看不到（查了很久）。
      现在改成认绝对路径，并且失败要说出来。"""
    exe = r"C:\Program Files\mosquitto\mosquitto_pub.exe"
    if not os.path.exists(exe):
        exe = "mosquitto_pub"
    try:
        r = subprocess.run([exe, "-h", broker, "-p", str(port), "-t", topic, "-s"],
                           check=False, timeout=10,
                           input=text.encode("utf-8"),
                           stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        if r.returncode != 0:
            print("[警告] 发布到 %s 失败（退出码 %s）：%s"
                  % (topic, r.returncode,
                     (r.stderr or b"")[:120].decode("gbk", "replace")))
            sys.stdout.flush()
    except Exception as e:
        print("[警告] 发布到 %s 失败：%s（检查 mosquitto_pub 是否可用）" % (topic, e))
        sys.stdout.flush()


def handle(payload, key, args):
    d = normalize(payload)
    text, who = analyze(key, d, args)
    print("\n" + "=" * 62)
    print("[数据] " + describe(d))
    print("[来源] " + who)
    print("[结论]\n" + text)
    sys.stdout.flush()
    if not args.no_publish:
        publish(args.out_topic, text, args.broker, args.port)


def main():
    args = parse_args()
    key = load_key(args)
    if not key:
        print("[提示] 没找到 %s 的 Key，将只用本地规则输出" % args.provider)
    else:
        print("[配置] 平台=%s  模型=%s  Key=%s****%s"
              % (args.provider, args.model or PROVIDERS[args.provider]["model"],
                 key[:6], key[-4:]))

    if args.once:
        if not args.demo:
            print("--once 需要配合 --demo")
            return
        handle({"addr": 1, "data": {"temp": 28600, "humidity": 61000,
                                    "smoke": 1000, "presence": 1000, "fault": 0}}, key, args)
        return

    # ★ 不要直接写 "mosquitto_sub"：它只在系统 PATH 里有 mosquitto 时才能找到。
    #   从别的地方（比如某些终端、计划任务、VBS）拉起时 PATH 不含 mosquitto 目录，
    #   就会抛 FileNotFoundError [WinError 2] 然后整个进程退出。
    #   这里先认绝对路径，找不到再退回 PATH。
    sub_exe = r"C:\Program Files\mosquitto\mosquitto_sub.exe"
    if not os.path.exists(sub_exe):
        sub_exe = "mosquitto_sub"
    cmd = [sub_exe, "-h", args.broker, "-p", str(args.port), "-t", args.topic, "-v"]
    print("[启动] " + " ".join(cmd))
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True, bufsize=1)

    last, last_line = 0.0, ""
    try:
        for line in proc.stdout:
            line = line.strip()
            if not line:
                continue
            parts = line.split(" ", 1)
            if len(parts) != 2 or not parts[1].startswith("{"):
                continue
            try:
                payload = json.loads(parts[1])
            except json.JSONDecodeError:
                continue
            if payload.get("addr") not in (1, None):
                continue
            if parts[1] == last_line:
                continue
            now = time.time()
            if now - last < args.interval:
                continue
            last, last_line = now, parts[1]
            handle(payload, key, args)
    except KeyboardInterrupt:
        print("\n[退出] 手动中断")
    finally:
        try:
            proc.terminate()
        except Exception:
            pass


if __name__ == "__main__":
    main()
