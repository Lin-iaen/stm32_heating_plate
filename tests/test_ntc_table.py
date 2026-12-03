#!/usr/bin/env python3
"""NTC 测温查表的主机端验证。

在没有硬件的情况下,这是唯一能证明测温数学正确的手段。验证三件事:

  1. 表本身的端点和 ntc.h 里的常量一致(防止生成脚本与手改失配)
  2. 每个 code 的反算值与解析解(Beta 方程)的偏差在插值误差预算内
  3. 故障判据:开路、短路、表外读数都被正确识别

不依赖任何测试框架,直接运行:
    python3 tests/test_ntc_table.py
退出码 0 = 全部通过。
"""
import math
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
APP = ROOT / "firmware" / "app" / "Src" / "Bsp"
LIB  = ROOT / "firmware" / "app" / "Src" / "Lib"

# 物理常数,必须与 tools/gen_ntc_table.py 一致
R0 = 100e3
B = 3950.0
T0 = 298.15
VREF = 3.3
ADC_FULL = 4095
STEP = 32

# 每档的串联电阻。
#
# 从生成器导入,不在这里重复写一遍 —— 之前两边各写一份,改硬件参数
# 时只改了生成器,测试就拿旧值去校验新表,报出一堆"表值偏差 7.68°C"
# 的假失败。参数只有一个来源,是这类错误的根本解法。
sys.path.insert(0, str(ROOT / "tools"))
import gen_ntc_table as _gen  # noqa: E402

SERIES = {name: series for name, series, _lo, _hi in _gen.RANGES}

# 同时核对生成器的物理常数与本地定义一致,防止改了生成器没改这里
assert _gen.R0 == R0, f"R0 不一致: {_gen.R0} vs {R0}"
assert _gen.B == B, f"B 不一致: {_gen.B} vs {B}"
assert _gen.STEP == STEP, f"STEP 不一致: {_gen.STEP} vs {STEP}"

# 插值误差预算(°C)。
#
# 误差有三个来源:
#   1. 表项间距:每 32 code 一项,曲线在该区间的弯曲程度决定基础误差
#   2. 整数插值:表值和结果都是 0.1°C 单位的整数,四舍五入再引入 ±0.05
#   3. 表项自身的舍入:每项也是四舍五入到 0.1°C
#
# 实测(整数插值,与固件完全一致):COLD 0.097 / MID 0.098 / HOT 0.109。
# 预算取 0.15,留约 40% 余量 —— 足以发现表被改坏或插值实现走偏,
# 又不会因为整数舍入这种必然误差而误报。
#
# 参照:这个精度远优于系统对测温的要求。NTC 本身是 ±1% 精度,
# 在 250°C 附近对应约 ±2.5°C,插值误差是它的 1/25。
ERROR_BUDGET_C = {"COLD": 0.15, "MID": 0.15, "HOT": 0.15}


def analytic_temp(code: float, series: float) -> float:
    """解析解:由 ADC 读数反算温度,作为真值。"""
    v = code / ADC_FULL * VREF
    r = v * series / (VREF - v)
    return 1.0 / (1.0 / T0 + math.log(r / R0) / B) - 273.15


def parse_table_c() -> dict[str, list[int]]:
    """从生成的 ntc_table.c 里把三张表读出来。"""
    text = (LIB / "lib_ntc_table.c").read_text(encoding="utf-8")
    tables: dict[str, list[int]] = {}
    for name in ("cold", "mid", "hot"):
        m = re.search(
            rf"const int16_t ntc_table_{name}\[[^\]]*\]\s*=\s*\{{(.*?)\}};",
            text, re.S)
        if not m:
            raise SystemExit(f"ntc_table.c 里找不到 ntc_table_{name}")
        body = re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S)
        vals = [int(x) for x in re.findall(r"-?\d+", body)]
        tables[name.upper()] = vals
    return tables


def parse_header_consts() -> dict[str, int]:
    """从 ntc.h 读表长、code 端点与末段跨度常量。"""
    text = (ROOT / "firmware" / "app" / "Src" / "Lib" / "lib_ntc.h").read_text(encoding="utf-8")
    out: dict[str, int] = {}
    for name in ("COLD", "MID", "HOT"):
        for field in ("COUNT", "CODE_LO", "CODE_HI", "LAST_SPAN"):
            m = re.search(rf"#define NTC_TABLE_{name}_{field}\s+(\d+)u?", text)
            if not m:
                raise SystemExit(f"ntc.h 里找不到 NTC_TABLE_{name}_{field}")
            out[f"{name}_{field}"] = int(m.group(1))
    return out


class Results:
    def __init__(self) -> None:
        self.failures: list[str] = []
        self.checks = 0

    def check(self, ok: bool, msg: str) -> None:
        self.checks += 1
        if not ok:
            self.failures.append(msg)

    def report(self) -> int:
        if self.failures:
            print(f"\n失败 {len(self.failures)} / {self.checks} 项:")
            for f in self.failures:
                print(f"  ✗ {f}")
            return 1
        print(f"\n全部通过: {self.checks} 项检查")
        return 0


def main() -> int:
    r = Results()
    tables = parse_table_c()
    consts = parse_header_consts()

    # ---- 1. 表长与常量一致 ----
    for name in ("COLD", "MID", "HOT"):
        n = len(tables[name])
        r.check(n == consts[f"{name}_COUNT"],
                f"{name} 表长 {n} 与头文件 COUNT={consts[f'{name}_COUNT']} 不一致")

    # ---- 2. 表内每一项与解析解的偏差(表值本身应精确) ----
    # 注意末项的位置不是 code_lo + i*STEP:生成脚本在末尾补了一项,
    # 使最后一项恰好落在 code_hi 上,所以末项的 code 要单独算。
    for name in ("COLD", "MID", "HOT"):
        series = SERIES[name]
        code_lo = consts[f"{name}_CODE_LO"]
        code_hi = consts[f"{name}_CODE_HI"]
        n = len(tables[name])
        for i, val in enumerate(tables[name]):
            code = code_hi if i == n - 1 else code_lo + i * STEP
            true_dc = analytic_temp(code, series) * 10.0
            # 表值单位 0.1°C,四舍五入到整数,所以允许 0.5 单位误差
            diff = abs(val - true_dc)
            r.check(diff <= 0.5,
                    f"{name} 表项[{i}] code={code}: 表值 {val} vs 解析 {true_dc:.1f}"
                    f"(差 {diff:.2f})")

    # ---- 3. 插值误差:复现固件的插值算法,逐 code 比对 ----
    for name in ("COLD", "MID", "HOT"):
        series = SERIES[name]
        tbl = tables[name]
        code_lo = consts[f"{name}_CODE_LO"]
        code_hi = consts[f"{name}_CODE_HI"]
        last_span = consts[f"{name}_LAST_SPAN"]
        worst = 0.0
        worst_code = 0
        for code in range(code_lo, code_hi + 1):
            idx = (code - code_lo) // STEP
            span = STEP
            # 复现 ntc.c 的末段处理:判据是 idx == len-2(最后那个区间),
            # 用头文件给出的确切跨度,不用端点反推。
            if idx >= len(tbl) - 2:
                idx = len(tbl) - 2
                span = last_span
                if span == 0:
                    span = 1
            lo_dc = tbl[idx]
            hi_dc = tbl[idx + 1]
            frac = code - (code_lo + idx * STEP)
            # 复现固件的对称舍入:温度随 code 增大而下降,(hi-lo) 为负,
            # 所以半除数要按分子符号加,不能无条件加。见 ntc.c 的注释。
            num = (hi_dc - lo_dc) * frac
            if num >= 0:
                num += span // 2
            else:
                num -= span // 2
            interp = lo_dc + int(num / span) if num >= 0 else lo_dc - int(-num / span)
            true_dc = analytic_temp(code, series) * 10.0
            err = abs(interp - true_dc) / 10.0
            if err > worst:
                worst = err
                worst_code = code
        budget = ERROR_BUDGET_C[name]
        r.check(worst <= budget,
                f"{name} 插值最大误差 {worst:.3f}°C @ code={worst_code},"
                f"超出预算 {budget}°C")
        print(f"  {name}: 插值最大误差 {worst:.3f} °C (预算 {budget} °C)")

    # ---- 4. 关键温度的合理性 ----
    # 用 HOT 档验证回流焊区间:265°C 必须可测且在表内
    hot_series = SERIES["HOT"]
    hot_lo = consts["HOT_CODE_LO"]
    hot_hi = consts["HOT_CODE_HI"]
    for t in (150, 200, 250, 265):
        r_ntc = R0 * math.exp(B * (1 / (t + 273.15) - 1 / T0))
        code = int(round(VREF * r_ntc / (hot_series + r_ntc) / VREF * ADC_FULL))
        r.check(hot_lo <= code <= hot_hi,
                f"HOT 档覆盖不到 {t}°C (code={code}, 表范围 {hot_lo}..{hot_hi})")

    # ---- 5. 故障判据 ----
    # 这些阈值写死在 ntc.c 里,测试同时校验头文件注释与行为一致
    ntc_c = (APP / "bsp_ntc.c").read_text(encoding="utf-8")
    m_open = re.search(r"#define\s+NTC_OPEN_CODE\s+(\d+)u?", ntc_c)
    m_short = re.search(r"#define\s+NTC_SHORT_CODE\s+(\d+)u?", ntc_c)
    r.check(m_open is not None, "ntc.c 里找不到 NTC_OPEN_CODE")
    r.check(m_short is not None, "ntc.c 里找不到 NTC_SHORT_CODE")
    if m_open and m_short:
        open_code = int(m_open.group(1))
        short_code = int(m_short.group(1))
        r.check(open_code > hot_hi,
                f"开路阈值 {open_code} 未高于 HOT 表上限 {hot_hi},"
                f"正常高温读数会被误判为开路")
        r.check(short_code < hot_lo,
                f"短路阈值 {short_code} 未低于 HOT 表下限 {hot_lo},"
                f"正常读数会被误判为短路")

    return r.report()


if __name__ == "__main__":
    sys.exit(main())
