# -*- coding: utf-8 -*-
"""把要显示在触摸屏上的中文内容渲染成 1bpp 位图。

【为什么要在电脑上渲染】
  GEC6818 那块屏的界面程序只有 5x7 的 ASCII 点阵字库（FONT[][5]），没有中文。
  想让它直接画中文，就得往板子上塞 HZK16 字库（260KB）再写一套
  UTF-8 -> GB2312 码位转换，工作量大、还容易出乱码。
  反过来做：电脑把字画成位图，板子只管 memcpy 上去。
  板子侧代码少一半，字体想换就换，永远不会乱码。

【位图格式】故意做得极笨，C 那边好解析：
    字节 0-3 : b"PNL1"
    字节 4-5 : 宽（小端 u16）
    字节 6-7 : 高（小端 u16）
    之后     : 每行 (宽+7)//8 字节，位序 MSB 优先，1 = 前景（点亮点）

【字号】18px 是试出来的：14/16px 在 1bpp 下笔画会糊，18px 清楚。
"""

import re
import struct

FONT_PATH = r"C:\Windows\Fonts\msyh.ttc"
FONT_SIZE = 18          # 正文字号
LINE_GAP = 1.55         # 行距 = 字号 * 1.55 ≈ 28px
THRESHOLD = 105         # 二值化阈值

MAGIC = b"PNL1"


def _font(size=None):
    from PIL import ImageFont
    return ImageFont.truetype(FONT_PATH, size or FONT_SIZE)


def _wrap(draw, text, font, max_w):
    """按像素宽度折行。中文没有空格，不能按词折，只能一个字符一个字符量。"""
    out = []
    for para in (text or "").split("\n"):
        cur = ""
        for ch in para:
            if draw.textlength(cur + ch, font=font) > max_w and cur:
                out.append(cur)
                cur = ch
            else:
                cur += ch
        out.append(cur)
    return out


def _render(lines, w, h):
    """lines: [(文本, 字号, 行间距倍数)]，按顺序往下排。
    返回 (w, h, 1bpp 字节)。"""
    from PIL import Image, ImageDraw

    ss = 2                                  # 2 倍超采样，缩回来时笔画才不会断
    big = Image.new("L", (w * ss, h * ss), 0)
    d = ImageDraw.Draw(big)

    y = 6 * ss
    for text, size, gap in lines:
        if y >= h * ss - 4:
            break
        if not text:
            y += int(FONT_SIZE * gap * ss * 0.5)
            continue
        f = _font(size * ss)
        # 二次折行：调用方给的宽可能比实际可用宽大
        for seg in _wrap(d, text, f, (w - 10) * ss):
            if y >= h * ss - 4:
                break
            d.text((5 * ss, y), seg, font=f, fill=255)
            y += int(size * gap * ss)

    small = big.resize((w, h), Image.LANCZOS)
    bw = small.point(lambda v: 255 if v > THRESHOLD else 0).convert("1")
    data = bw.tobytes()
    expect = ((w + 7) // 8) * h
    if len(data) < expect:                  # 理论上不会发生，防御一下
        data = data + b"\x00" * (expect - len(data))
    return w, h, data[:expect]


def _pack(w, h, data):
    return MAGIC + struct.pack("<HH", w, h) + data


def _clip(s, n):
    """屏幕就那么大，超长的答案必须截断，否则最后几行会被画到边界外看不见。
    截断处补一个省略号，让人知道后面还有话 —— 想看完可以去网页端问。"""
    s = _plain(s)
    return s if len(s) <= n else s[:n].rstrip() + "…"


def _plain(s):
    """模型有时会带 markdown（**加粗**、## 标题、- 列表），画在点阵屏上就是一堆
    星号和井号。这里统一洗成纯文本。"""
    s = (s or "").replace("\r", "")
    s = s.replace("**", "").replace("__", "").replace("##", "").replace("`", "")
    s = re.sub(r"^\s*[-*]\s+", "· ", s, flags=re.M)
    s = re.sub(r"\n{2,}", "\n", s)
    return s.strip()


def _flat(s, n):
    """把多行压成一行再截断 —— 给只有两三行位置的回答区用。"""
    return _clip(" ".join(_plain(s).split()), n)


# ---------------------------------------------------------------------------
# 两种面板
# ---------------------------------------------------------------------------

def ai_report(text, w, h):
    """主界面右侧那块：只放 AI 报告正文。框和标题由板子自己画。"""
    if not text:
        text = "AI 报告还没生成，等 30 秒…"
    return _pack(*_render([(text, FONT_SIZE, LINE_GAP)], w, h))


def chat_screen(summary, report, pairs, w, h):
    """AI 分析子界面：上面是信息 + 报告，下面是对话。

    summary : 一行实时数据摘要
    report  : AI 报告
    pairs   : [(问, 答), ...]，只显示最后两轮
    """
    lines = []
    if summary:
        lines.append(("[数据] " + summary, 16, 1.45))
        lines.append(("", 8, 0.4))
    lines.append(("[AI 报告]", 16, 1.45))
    lines.append((_flat(report, 76) or "报告还没生成…", FONT_SIZE, LINE_GAP))
    for q, a in (pairs or [])[-2:]:
        lines.append(("", 8, 0.4))
        lines.append(("你：" + _flat(q, 30), 16, 1.45))
        lines.append(("AI：" + _flat(a, 84), FONT_SIZE, LINE_GAP))
    return _pack(*_render(lines, w, h))


if __name__ == "__main__":
    # 自测：生成两张图，顺便存一份 PNG 方便用眼睛看
    from PIL import Image
    txt = ("【关注】温度31.5℃略高于仓储适宜范围，湿度51%正常，无烟雾、无设备故障，整体可控。\n"
           "建议：开启通风或降温设备，将库温降至30℃以下，并每小时复查一次温度变化。")
    b = ai_report(txt, 476, 320)
    print("ai  :", len(b), "字节, 头部", b[:8])
    w, h = struct.unpack("<HH", b[4:8])
    Image.frombytes("1", (w, h), b[8:]).save("out_ai.png")
    b2 = chat_screen("温度 31.5℃  湿度 51%  烟雾 正常  故障码 无",
                     txt, [("现在温度正常吗？", "目前 31.5℃，已超过 30℃ 阈值，建议通风。")],
                     784, 345)
    print("chat:", len(b2), "字节")
    w, h = struct.unpack("<HH", b2[4:8])
    Image.frombytes("1", (w, h), b2[8:]).save("out_chat.png")
    print("已生成 out_ai.png / out_chat.png")
