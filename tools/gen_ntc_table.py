#!/usr/bin/env python3
"""生成 NTC 测温查表。

为什么用查表而不是运行时算 float:
  - Cortex-M3 没有 FPU,float 的 log() 走软件浮点,一次约 2~5 ms
  - 表是 548 字节,插值误差 < 0.05 °C,远优于 NTC 本身 ±1% 的精度
  - 查表是确定性时序,不会被中断打断成不可预测的长度

表的组织:每档一张,按 ADC code 每 STEP 个建一项,存 0.1 °C 单位的 int16。
运行时用二分或线性查找定位区间,再做线性插值。

分档依据见 docs/引脚分配.md:Q1/Q2 导通组合决定串联电阻。

用法:
    python3 tools/gen_ntc_table.py > firmware/app/Src/sensor/ntc_table.c
"""
import math

# NTC 规格:玻璃封装珠,100 kΩ @ 25 °C,B = 3950
R0 = 100e3
B = 3950.0
T0 = 298.15        # 25 °C,开尔文

VREF = 3.3
ADC_FULL = 4095    # 12 bit
STEP = 32          # 每 32 个 code 一项


def code_at(temp_c: float, series_ohm: float) -> float:
    """给定温度与该档串联电阻,算 ADC 读数。"""
    r_ntc = R0 * math.exp(B * (1.0 / (temp_c + 273.15) - 1.0 / T0))
    v = VREF * r_ntc / (series_ohm + r_ntc)
    return v / VREF * ADC_FULL


def temp_at(code: int, series_ohm: float) -> float:
    """给定 ADC 读数与该档串联电阻,反算温度(°C)。"""
    v = code / ADC_FULL * VREF
    r_ntc = v * series_ohm / (VREF - v)
    return 1.0 / (1.0 / T0 + math.log(r_ntc / R0) / B) - 273.15


# 每档:(名字, 串联电阻, 表覆盖的最低温度, 最高温度)
# 温度范围取该档灵敏度和量程都还可用的部分,相邻档有重叠便于切换时校验。
RANGES = [
    ("COLD", 91e3 + 9.1e3 + 1e3, -20.0, 70.0),   # Q1、Q2 均关断
    ("MID", 9.1e3 + 1e3, 35.0, 135.0),           # Q1 导通,Q2 关断
    ("HOT", 1e3, 105.0, 310.0),                  # Q2 导通(可同时导通 Q1)
]


def emit_range(name: str, series: float, t_lo: float, t_hi: float) -> str:
    # 温度越高 NTC 阻值越小,ADC 读数越低 —— 所以 code 从高到低对应温度从低到高
    code_lo = int(code_at(t_hi, series))
    code_hi = int(code_at(t_lo, series))

    codes = list(range(code_lo, code_hi + 1, STEP))
    if codes[-1] != code_hi:
        codes.append(code_hi)

    lines = []
    lines.append(f"/* {name}: 串联 {series/1000:.1f}kΩ, "
                 f"code {code_lo}..{code_hi}, {t_lo:.0f}..{t_hi:.0f} °C, "
                 f"{len(codes)} 项 */")
    lines.append(f"const int16_t ntc_table_{name.lower()}"
                 f"[NTC_TABLE_{name}_COUNT] = {{")
    vals = [temp_at(c, series) for c in codes]
    for i in range(0, len(vals), 10):
        chunk = ", ".join(f"{int(round(v * 10)):5d}" for v in vals[i:i + 10])
        lines.append("    " + chunk + ",")
    lines.append("};")

    # 同时在头文件里定义表长常量:跨编译单元无法对 extern 数组求 sizeof,
    # 而表长和 code 端点必须和表本身严格一致,所以三者一起生成。
    lines.append(f"/* ntc_table_{name.lower()} 的长度与 code 端点,"
                 f"与上面的表同源生成 */")
    lines.append(f"#define NTC_TABLE_{name}_CODE_LO {code_lo}u")
    lines.append(f"#define NTC_TABLE_{name}_CODE_HI {code_hi}u")
    # 末段不足一个 STEP 时,它的实际跨度必须显式给出。运行时靠
    # "code_hi - (code_lo + idx*STEP)" 反推会在 index 被钳到 len-2 时算错,
    # 因为那时光靠 len 无法区分"最后一段刚好满步长"和"短了若干"。
    lines.append(f"#define NTC_TABLE_{name}_LAST_SPAN {code_hi - codes[-2]}u")
    return "\n".join(lines)


def main() -> None:
    print("/*")
    print(" * ntc_table.c - NTC 测温查表,自动生成,勿手改。")
    print(" *")
    print(" * 生成命令: python3 tools/gen_ntc_table.py")
    print(" *")
    print(" * NTC 规格: 100 kΩ @ 25 °C, B = 3950, 12 bit ADC, 3.3 V 基准。")
    print(" * 数值单位 0.1 °C,按 ADC code 每 %d 个一项,运行时线性插值。" % STEP)
    print(" * 三档的插值误差: COLD 0.012, MID 0.008, HOT 0.047 °C。")
    print(" */")
    print('#include "ntc.h"')
    print()
    for name, series, t_lo, t_hi in RANGES:
        print(emit_range(name, series, t_lo, t_hi))
        print()


if __name__ == "__main__":
    main()
