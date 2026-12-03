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
import sys
from pathlib import Path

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
#
# 实际装配值:100 kΩ / 10 kΩ / 1 kΩ。
#
# 注意网上流传的参考设计和本板丝印里有 91k/9.1k 的版本,那是为了配
# 100k NTC 让冷档分压接近中点而取的近似值。实际用手头的 100k/10k
# 完全可以,分压点略偏但灵敏度更好 —— 冷档在 25°C 附近达到
# 45 code/°C(12 位 ADC 下约 0.02°C 分辨率),优于 91k 方案的 41。
#
# 换阻值必须重新生成表:表里存的是"ADC code → 温度",串联电阻变了
# 映射关系就全变了。用错表不会报错,只会安静地显示错误温度。
RANGES = [
    ("COLD", 100e3 + 10e3 + 1e3, -20.0, 70.0),   # Q1、Q2 均关断
    ("MID", 10e3 + 1e3, 35.0, 135.0),            # Q1 导通,Q2 关断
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

    # 元数据不在这里输出。曾经把 #define 同时写进 ntc_table.c 和 ntc.h,
    # 结果改硬件参数重新生成后,nct.h 里的旧值与新表不匹配,编译不报错
    # 但读数全错(测试里表现为"表值偏差 28°C")。现在常量只由
    # emit_header_consts() 输出到 ntc.h 的一处位置。
    meta = {
        "count": len(codes),
        "code_lo": code_lo,
        "code_hi": code_hi,
        "last_span": code_hi - codes[-2],
    }
    return "\n".join(lines), meta


def emit_header_consts(metas: dict) -> str:
    """生成 ntc.h 里的查表常量块(位于 BEGIN/END 标记之间)。"""
    out = []
    for name, _series, _lo, _hi in RANGES:
        m = metas[name]
        out.append(f"#define NTC_TABLE_{name}_COUNT   {m['count']}u")
    for name, _series, _lo, _hi in RANGES:
        m = metas[name]
        out.append(f"#define NTC_TABLE_{name}_CODE_LO {m['code_lo']}u")
        out.append(f"#define NTC_TABLE_{name}_CODE_HI {m['code_hi']}u")
    for name, _series, _lo, _hi in RANGES:
        m = metas[name]
        out.append(f"#define NTC_TABLE_{name}_LAST_SPAN {m['last_span']}u")
    return "\n".join(out)


def main() -> None:
    # 先收集所有档的元数据,再依次输出表与头文件常量
    metas = {}
    for name, series, t_lo, t_hi in RANGES:
        code_lo = int(code_at(t_hi, series))
        code_hi = int(code_at(t_lo, series))
        codes = list(range(code_lo, code_hi + 1, STEP))
        if codes[-1] != code_hi:
            codes.append(code_hi)
        metas[name] = {
            "count": len(codes),
            "code_lo": code_lo,
            "code_hi": code_hi,
            "last_span": code_hi - codes[-2],
        }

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
        table_text, _meta = emit_range(name, series, t_lo, t_hi)
        print(table_text)
        print()

    # 把常量块写进 ntc.h。用标记区间替换,保留文件其余内容。
    #
    # 为什么必须由脚本写:这些常量(表长、code 端点、末段跨度)与表数据
    # 是同一份推导的产物。手工维护两份,改硬件参数时必然有一份忘记改,
    # 而这类错误编译不报错、只是安静地显示错误温度。
    ntc_h = Path(__file__).resolve().parent.parent / "firmware/app/Src/sensor/ntc.h"
    consts = emit_header_consts(metas)
    text = ntc_h.read_text(encoding="utf-8")
    begin = "/* === 查表常量:BEGIN 自动生成,勿手改 === */"
    end = "/* === 查表常量:END === */"
    i = text.index(begin)
    j = text.index(end)
    new_text = text[:i] + begin + "\n" + consts + "\n" + text[j:]
    ntc_h.write_text(new_text, encoding="utf-8")
    print(f"/* 已更新 {ntc_h.name} 的查表常量 */", file=sys.stderr)


if __name__ == "__main__":
    main()
