#!/usr/bin/env python3
"""加热台板 bring-up 探针：通过 fwb 协议读引脚 / 试 LED / 试风扇 PWM。

用法:
    ./.venv/bin/python probe_board.py --ble 33:0B:01:2D:57:59
    ./.venv/bin/python probe_board.py --ble ... --watch 10   # 10 秒内只打印变化
"""
from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path

sys.path.insert(0, "/home/lin/stm32f103c8t6-OTA-tool")
from fwb_tool import protocol as P          # noqa: E402
from fwb_tool.device import Device         # noqa: E402

CANDIDATES = ["PA0", "PA1", "PA2", "PA3", "PB3", "PB4", "PB5", "PB0"]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--ble", required=True)
    ap.add_argument("--watch", type=float, default=0.0, help="秒数：只打印变化")
    ap.add_argument("--fan", action="store_true", help="顺带试一下 PB0 风扇 PWM")
    args = ap.parse_args()

    with Device.open_ble(args.ble) as dev:
        print("已连接")

        # 所有候选脚设成输入 + 内部上拉（开关/编码器另一端接地，闭合即读到 0）
        for name in CANDIDATES:
            port, pin = P.parse_pin(name)
            try:
                dev.request_ok(P.APP_GPIO_CONFIG,
                               bytes([port, pin, P.GPIO_MODE_IN, P.GPIO_PULL_UP]))
            except Exception as e:                      # noqa: BLE001
                print(f"  {name} 配置失败: {e}")
        print("候选脚已设为 输入+上拉")

        def readall():
            out = {}
            for name in CANDIDATES:
                port, pin = P.parse_pin(name)
                f = dev.request_ok(P.APP_GPIO_READ, bytes([port, pin]))
                out[name] = f.payload[1]
            return out

        if args.watch > 0:
            print(f"\n看着终端，动一下编码器/拨轮开关，监视 {args.watch:.0f} 秒 ...")
            prev = None
            t0 = time.monotonic()
            while time.monotonic() - t0 < args.watch:
                cur = readall()
                if cur != prev:
                    line = "  ".join(f"{k}={v}" for k, v in cur.items())
                    print(f"[{time.monotonic()-t0:5.2f}s] {line}")
                    prev = cur
                time.sleep(0.15)
        else:
            cur = readall()
            print("\n当前电平（1=高/断开，0=低/闭合到地）:")
            for k, v in cur.items():
                print(f"  {k} = {v}")

        # LED：亮 -> 灭 -> 亮，肉眼可辨
        print("\nLED 测试: on / off / on")
        dev.request_ok(P.APP_SET_IO, bytes([1, 0, 0]))
        time.sleep(0.5)
        dev.request_ok(P.APP_SET_IO, bytes([0, 0, 0]))
        time.sleep(0.5)
        dev.request_ok(P.APP_SET_IO, bytes([1, 0, 0]))
        time.sleep(0.5)

        if args.fan:
            # ch6 = TIM3_CH3 = PB0（风扇）
            print("\n风扇 PWM: ch6 20kHz 50% 跑 3 秒")
            payload = bytes([6]) + (20000).to_bytes(4, "big") + (500).to_bytes(2, "big")
            dev.request_ok(P.APP_PWM_SET, payload)
            time.sleep(3.0)
            dev.request_ok(P.APP_PWM_STOP, bytes([6]))
            print("风扇 PWM 已停")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
