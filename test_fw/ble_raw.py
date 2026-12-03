#!/usr/bin/env python3
"""打印蓝牙透传链路上收到的原始 ASCII，不解析二进制帧。

`fwb monitor` 只解码协议帧，所以固件在开机/每 5 秒打印的纯文本报告
（I2C 扫描、CCR/TRISE、UI 指标）会被整段丢弃。这个脚本直接把 notify
回调里的字节转成可读文本，用来读那类报告。

用法:
    ../.venv/bin/python ble_raw.py [秒数]

环境变量 BLE_ADDR 覆盖默认地址。
"""
import asyncio
import os
import sys

sys.path.insert(0, "/home/lin/stm32f103c8t6-OTA-tool")
from fwb_tool.transport import BleTransport  # noqa: E402


async def main() -> int:
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 15.0
    address = os.environ.get("BLE_ADDR", "33:0B:01:2D:57:59")
    chunks: list[bytes] = []

    def on_rx(data: bytes) -> None:
        chunks.append(bytes(data))

    transport = BleTransport(address, on_rx=on_rx)
    transport.open()
    print(transport.describe(), flush=True)
    try:
        await asyncio.sleep(seconds)
    finally:
        transport.close()

    raw = b"".join(chunks)
    printable = sum(1 for b in raw if 9 <= b < 127 or b in (10, 13))
    print(f"--- 收到 {len(raw)} 字节，其中可打印 {printable} ---", flush=True)

    text = bytearray()
    for byte in raw:
        if byte in (10, 13) or 9 <= byte < 127:
            text.append(byte)
        else:
            text.extend(b"\\x%02X" % byte)
    sys.stdout.write(text.decode("ascii"))
    print()
    return 0


if __name__ == "__main__":
    raise SystemExit(asyncio.run(main()))
