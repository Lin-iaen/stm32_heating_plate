#!/usr/bin/env python3
"""用真实的 ntc.c 代码验证测温,而不是用 Python 复现它的算法。

为什么需要这个:test_ntc_table.py 校验的是表数据和插值公式的**数学**,
但它是 Python 复现的。复现和实际 C 代码可能不一致 —— 判据写错、
末段分支写错、整数舍入方向不同,Python 侧全都看不出来。

这个脚本把 ntc.c 的 ntc_raw_to_temp() 与 ntc_table.c 直接编进一个
本机可执行文件(替掉硬件相关的 stm32f1_reg.h 与 platform.h),
用真实代码逐 code 扫一遍,和解析解比对。

    python3 tests/test_ntc_c_unit.py

退出码 0 = 通过。
"""
import math
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
APP = ROOT / "firmware" / "app" / "Src" / "Bsp"
LIB  = ROOT / "firmware" / "app" / "Src" / "Lib"

R0, B, T0 = 100e3, 3950.0, 298.15
VREF, ADC_FULL = 3.3, 4095

# 串联电阻从生成器导入,不在各测试里各写一份。
#
# 之前 test_ntc_table.py 和本文件各硬编码了一套 91k/9.1k 的值,
# 改硬件参数时只改了生成器,两个测试就拿旧值去校验新表,
# 报出几千项"偏差 2.8°C"的假失败。参数只有一个来源。
sys.path.insert(0, str(ROOT / "tools"))
import gen_ntc_table as _gen  # noqa: E402

SERIES = {name: float(series) for name, series, _lo, _hi in _gen.RANGES}
RANGE_ENUM = {"COLD": 0, "MID": 1, "HOT": 2}

# 与固件一致的容差:整数插值 + 0.1°C 表值,实测最大 0.11°C
TOLERANCE_C = 0.15


def analytic_temp(code: float, series: float) -> float:
    v = code / ADC_FULL * VREF
    r = v * series / (VREF - v)
    return 1.0 / (1.0 / T0 + math.log(r / R0) / B) - 273.15


HARNESS = r"""
/* 测试夹具:把 ntc.c 的纯数学部分接到主机环境。
 * 只桩掉硬件相关的头文件,ntc.c 与 ntc_table.c 是真实源文件。 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>

#include "bsp_ntc.h"

int main(void)
{
    const char *names[3] = { "COLD", "MID", "HOT" };
    uint16_t lo, hi;
    int range;
    int failures = 0;
    int total = 0;

    for (range = 0; range < 3; ++range) {
        ntc_table_range((ntc_range_t)range, &lo, &hi);
        printf("RANGE %s %u %u\n", names[range], lo, hi);
        for (uint32_t code = 1; code <= 4095; ++code) {
            int16_t dc = 0;
            ntc_status_t st = ntc_raw_to_temp((ntc_range_t)range,
                                              (uint16_t)code, &dc);
            /* 只报告落在该档表内的成功读数,其余由 Python 侧判故障语义 */
            if (st == NTC_OK) {
                printf("OK %d %u %d\n", range, code, dc);
                total++;
            }
        }
    }
    printf("TOTAL %d\n", total);
    (void)failures;
    return 0;
}
"""


def build_stubs(tmp: Path) -> Path:
    """写最小的桩头文件,让 ntc.c 能脱离 MCU 编译。

    ntc.c 只用到了 stm32f1_reg.h 里的寄存器符号与 platform.h 的
    delay_ms()。这里把寄存器结构体定义成可写的普通内存,delay_ms 变空,
    这样 ntc_read() 也能编过 —— 虽然本测试只调用纯数学部分,
    但整个翻译单元必须能通过编译。
    """
    stub_inc = tmp / "stub"
    stub_inc.mkdir()

    (stub_inc / "platform.h").write_text(
        "#ifndef PLATFORM_H\n#define PLATFORM_H\n"
        "#include <stdint.h>\n"
        "static inline void delay_ms(uint32_t ms) { (void)ms; }\n"
        "#endif\n", encoding="utf-8")

    (stub_inc / "stm32f1_reg.h").write_text(
        "#ifndef STM32F1_REG_H\n#define STM32F1_REG_H\n"
        "#include <stdint.h>\n"
        "typedef struct { volatile uint32_t CRL,CRH,IDR,ODR,BSRR,BRR,LCKR; } GPIO_TypeDef;\n"
        "typedef struct { volatile uint32_t SR,CR1,CR2,SMPR1,SMPR2,JOFR1,JOFR2,JOFR3,JOFR4,HTR,LTR,SQR1,SQR2,SQR3,JSQR,JDR1,JDR2,JDR3,JDR4,DR; } ADC_TypeDef;\n"
        "typedef struct { volatile uint32_t CR,CFGR,CIR,APB2RSTR,APB1RSTR,AHBENR,APB2ENR,APB1ENR,BDCR,CSR; } RCC_TypeDef;\n"
        "extern GPIO_TypeDef  *const GPIOA_TEST;\n"
        "extern ADC_TypeDef   *const ADC1_TEST;\n"
        "extern RCC_TypeDef   *const RCC_TEST;\n"
        "#define GPIOA GPIOA_TEST\n"
        "#define ADC1  ADC1_TEST\n"
        "#define RCC   RCC_TEST\n"
        "#define RCC_APB2ENR_IOPAEN (1u<<2)\n"
        "#define RCC_APB2ENR_ADC1EN (1u<<9)\n"
        "#define ADC_CR2_ADON (1u<<0)\n"
        "#define ADC_CR2_CAL (1u<<2)\n"
        "#define ADC_CR2_RSTCAL (1u<<3)\n"
        "#define ADC_CR2_SWSTART (1u<<22)\n"
        "#define ADC_SR_EOC (1u<<1)\n"
        "#endif\n", encoding="utf-8")
    return stub_inc


def main() -> int:
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        stub_inc = build_stubs(tmp)

        harness = tmp / "harness.c"
        harness.write_text(HARNESS, encoding="utf-8")

        # RCC 也在 ntc.c 里被用到,补一个最小定义
        # 桩实现:提供三个寄存器块的落点。顺序是"先定义类型、再定义指针"。
        shim = tmp / "shim.c"
        shim.write_text(
            '#include <stdint.h>\n'
            'typedef struct { volatile uint32_t CRL,CRH,IDR,ODR,BSRR,BRR,LCKR; } GPIO_TypeDef;\n'
            'typedef struct { volatile uint32_t SR,CR1,CR2,SMPR1,SMPR2,JOFR1,JOFR2,JOFR3,JOFR4,HTR,LTR,SQR1,SQR2,SQR3,JSQR,JDR1,JDR2,JDR3,JDR4,DR; } ADC_TypeDef;\n'
            'typedef struct { volatile uint32_t CR,CFGR,CIR,APB2RSTR,APB1RSTR,AHBENR,APB2ENR,APB1ENR,BDCR,CSR; } RCC_TypeDef;\n'
            'static GPIO_TypeDef gpioa_storage;\n'
            'static ADC_TypeDef  adc1_storage;\n'
            'static RCC_TypeDef  rcc_storage;\n'
            'GPIO_TypeDef *const GPIOA_TEST = &gpioa_storage;\n'
            'ADC_TypeDef  *const ADC1_TEST  = &adc1_storage;\n'
            'RCC_TypeDef  *const RCC_TEST   = &rcc_storage;\n',
            encoding="utf-8")

        exe = tmp / "ntc_test"
        cmd = [
            "gcc", "-std=c11", "-O1", "-Wall", "-Wextra",
            "-I", str(stub_inc),
            "-I", str(APP),
            "-I", str(LIB),
            str(harness), str(APP / "bsp_ntc.c"), str(LIB / "lib_ntc_table.c"), str(shim),
            "-lm", "-o", str(exe),
        ]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            print("编译失败:", file=sys.stderr)
            print(proc.stderr, file=sys.stderr)
            return 1

        out = subprocess.run([str(exe)], capture_output=True, text=True)
        if out.returncode != 0:
            print("运行失败:", out.stderr, file=sys.stderr)
            return 1

    # ---- 解析并比对 ----
    rng_info: dict[int, tuple[int, int]] = {}
    failures: list[str] = []
    checked = 0
    worst = 0.0
    worst_at = ("", 0, 0.0)

    for line in out.stdout.splitlines():
        parts = line.split()
        if not parts:
            continue
        if parts[0] == "RANGE":
            rng_info[int(RANGE_ENUM[parts[1]])] = (int(parts[2]), int(parts[3]))
        elif parts[0] == "OK":
            rng = int(parts[1])
            code = int(parts[2])
            dc = int(parts[3])
            name = {v: k for k, v in RANGE_ENUM.items()}[rng]
            true_c = analytic_temp(code, SERIES[name])
            err = abs(dc / 10.0 - true_c)
            checked += 1
            if err > worst:
                worst = err
                worst_at = (name, code, dc / 10.0)
            if err > TOLERANCE_C:
                failures.append(
                    f"{name} code={code}: 固件给出 {dc/10.0:.1f}°C,"
                    f"解析 {true_c:.1f}°C,偏差 {err:.3f}°C")

    print(f"逐 code 扫描: {checked} 个读数参与比对")
    print(f"最大偏差: {worst:.3f} °C @ {worst_at[0]} code={worst_at[1]} "
          f"({worst_at[2]:.1f}°C),容差 {TOLERANCE_C} °C")

    # 每档都必须真的覆盖到读数
    for name, rng in RANGE_ENUM.items():
        if rng not in rng_info:
            failures.append(f"{name} 档没有产生任何成功读数")
            continue
        lo, hi = rng_info[rng]
        # HOT 档必须覆盖回流焊区间
        if name == "HOT":
            for t in (150.0, 200.0, 250.0, 265.0):
                r_ntc = R0 * math.exp(B * (1 / (t + 273.15) - 1 / T0))
                code = VREF * r_ntc / (SERIES["HOT"] + r_ntc) / VREF * ADC_FULL
                if not (lo <= code <= hi):
                    failures.append(
                        f"HOT 档 code 范围 {lo}..{hi} 覆盖不到 {t}°C "
                        f"(code={code:.0f})")

    if failures:
        print(f"\n失败 {len(failures)} 项:")
        for f in failures[:20]:
            print(f"  ✗ {f}")
        if len(failures) > 20:
            print(f"  ... 另有 {len(failures) - 20} 项")
        return 1

    print("\n全部通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
