#!/usr/bin/env python3
"""读取固件每 5 秒打印的 UI 指标，只输出关心的几行。

为什么需要它：`fwb monitor` 只解码二进制协议帧，固件用 ASCII 打印的
指标报告会被整段丢弃；而原始 notify 数据里文本和帧字节混在一起。
这里用正则从含不可打印字节的流里把 ASCII 行捞出来。

编码器计数器是"开机以来累计"，不是窗口增量 —— 转动发生在采集窗口之前、
之中或之后都会被计入，所以先转再读、边转边读都行。

用法:
    ./.venv/bin/python enc_metrics.py 15
"""
import asyncio
import os
import re
import sys

sys.path.insert(0, "/home/lin/stm32f103c8t6-OTA-tool")
from fwb_tool.transport import BleTransport  # noqa: E402

# 只保留这些前缀的行，其余（帧字节、遥测）丢弃。
WANTED = ("loop gap", "frame us", "key edges", "ec11:", "ui status")


def extract_lines(raw: bytes) -> list[str]:
    """从任意字节流里捞出可读的指标行。

    帧头 0xAA55 之后是二进制载荷，其中可能恰好含有换行或可打印字节，
    所以不能简单按行切分 —— 用正则只匹配以已知前缀开头的整行。
    """
    text = raw.decode("latin-1")
    out: list[str] = []
    for line in re.split(r"[\r\n]+", text):
        line = line.strip()
        if line and line.startswith(WANTED):
            out.append(line)
    return out


async def main() -> int:
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 15.0
    address = os.environ.get("BLE_ADDR", "33:0B:01:2D:57:59")

    chunks: list[bytes] = []
    transport = BleTransport(address, on_rx=lambda d: chunks.append(bytes(d)))
    transport.open()
    print(transport.describe(), file=sys.stderr, flush=True)
    try:
        await asyncio.sleep(seconds)
    finally:
        transport.close()

    lines = extract_lines(b"".join(chunks))
    if not lines:
        print("没有收到指标行。固件可能不是 APP_UI_METRICS=1 构建，"
              "或者报告窗口还没到（每 5 秒一次）。", file=sys.stderr)
        return 1

    # 只打印最后一份完整报告：前面的都是历史快照，累计值单调增，
    # 读最新的那一份就够。
    last_start = max((i for i, l in enumerate(lines)
                      if l.startswith("loop gap")), default=0)
    for line in lines[last_start:]:
        print(line)
    return 0


if __name__ == "__main__":
    raise SystemExit(asyncio.run(main()))
