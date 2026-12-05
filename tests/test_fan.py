#!/usr/bin/env python3
"""用真实的 bsp_fan.c 验证风扇开关的板级行为。

验证五件事:
  1. 上电默认关:bsp_fan_init() 之后 PB0 必须是低 —— 风扇接 +5V 独立
     供电,开机自启会让人在不知情时听到风扇转
  2. init 会配好引脚方向:PB0 必须是推挽输出,不能停在复位后的浮空输入
  3. 开/关确实写到 PB0,且**只**碰 PB0 这一位(同端口其它引脚不能被动)
  4. is_on() 与实际写出的电平一致 —— main 的 fan_poll 靠它判断要不要写
  5. 幂等:重复 set 不改变状态;运行中再 init 应回到关

寄存器是假的,测的是"写了哪个寄存器的哪一位",不是时序。

做法与 tests/test_ota_entry.py 相同:在临时目录里放一个假的
stm32f1_reg.h,并把它的 -I 排在最前面,让 bsp_fan.c 包含到假的那份。

关于 BSRR/BRR:真芯片上它们是"写 1 生效、写 0 无影响",不能读回。
这里把它们当普通字段,直接检查 bsp_fan.c **写进去的值** —— 这比模拟
ODR 副作用更直接,也能发现"写错位"或"多写了别的位"。

    python3 tests/test_fan.py
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BSP = ROOT / "firmware" / "app" / "Src" / "Bsp"

# bsp_fan.c 只用到 GPIOB->CRL/BSRR/BRR 与 RCC->APB2ENR。
SHIM_REG_H = r"""
#ifndef STM32F1_REG_H
#define STM32F1_REG_H
#include <stdint.h>

typedef struct {
    volatile uint32_t CRL;
    volatile uint32_t CRH;
    volatile uint32_t IDR;
    volatile uint32_t ODR;
    volatile uint32_t BSRR;
    volatile uint32_t BRR;
    volatile uint32_t LCKR;
} GPIO_Stub;

typedef struct { volatile uint32_t APB2ENR; } RCC_Stub;

extern GPIO_Stub g_gpiob;
extern RCC_Stub  g_rcc;

#define GPIOB  (&g_gpiob)
#define RCC    (&g_rcc)

#define RCC_APB2ENR_IOPBEN (1U << 3)

#endif
"""

HARNESS = r"""
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include "bsp_fan.h"
#include "stm32f1_reg.h"

GPIO_Stub g_gpiob;
RCC_Stub  g_rcc;

#include "bsp_fan.c"

#define PB0 (1u << 0)

int main(void)
{
    int fail = 0;

    /* ---- 1. 上电默认关 ---- */
    g_gpiob.CRL  = 0x44444444u;   /* 复位值:全浮空输入 */
    g_gpiob.BSRR = 0;
    g_gpiob.BRR  = 0;
    g_rcc.APB2ENR = 0;

    bsp_fan_init();

    if (g_gpiob.BRR != PB0) {
        printf("FAIL: init 应写 BRR=0x1 把 PB0 拉低,实际 0x%X\n",
               (unsigned)g_gpiob.BRR);
        fail++;
    }
    if (bsp_fan_is_on()) {
        printf("FAIL: init 后 is_on() 应为 false\n"); fail++;
    }
    if (!(g_rcc.APB2ENR & RCC_APB2ENR_IOPBEN)) {
        printf("FAIL: init 应使能 GPIOB 时钟\n"); fail++;
    }

    /* ---- 2. 引脚方向必须是推挽输出 2MHz(nibble = 0x2) ---- */
    {
        uint32_t nib = g_gpiob.CRL & 0xFu;
        if (nib != 0x2u) {
            printf("FAIL: PB0 CRL nibble=0x%X, 期望 0x2(推挽 2MHz)\n",
                   (unsigned)nib);
            fail++;
        }
    }
    /* init 只应改 PB0 那一个 nibble,PA1/PA2/PA3 等同端口引脚不能被动。
     * bsp_fan.c 用的是"读-改-写",所以这里验证它确实只清了目标 nibble。 */
    if ((g_gpiob.CRL & 0xFFFFFFF0u) != (0x44444444u & 0xFFFFFFF0u)) {
        printf("FAIL: init 改动了 PB0 以外的 CRL 位: 0x%X\n",
               (unsigned)g_gpiob.CRL);
        fail++;
    }

    /* ---- 3. 开/关写到 PB0,且只写这一位 ---- */
    {
        uint32_t crl_before = g_gpiob.CRL;
        g_gpiob.BSRR = 0;
        g_gpiob.BRR  = 0;

        bsp_fan_set(true);
        if (g_gpiob.BSRR != PB0) {
            printf("FAIL: set(true) 应写 BSRR=0x1,实际 0x%X\n",
                   (unsigned)g_gpiob.BSRR);
            fail++;
        }
        if (g_gpiob.BRR != 0) {
            printf("FAIL: set(true) 不应同时写 BRR,实际 0x%X\n",
                   (unsigned)g_gpiob.BRR);
            fail++;
        }
        if (g_gpiob.CRL != crl_before) {
            printf("FAIL: set() 不应改 CRL\n"); fail++;
        }

        g_gpiob.BSRR = 0;
        g_gpiob.BRR  = 0;
        bsp_fan_set(false);
        if (g_gpiob.BRR != PB0) {
            printf("FAIL: set(false) 应写 BRR=0x1,实际 0x%X\n",
                   (unsigned)g_gpiob.BRR);
            fail++;
        }
        if (g_gpiob.BSRR != 0) {
            printf("FAIL: set(false) 不应同时写 BSRR,实际 0x%X\n",
                   (unsigned)g_gpiob.BSRR);
            fail++;
        }
    }

    /* ---- 4. is_on 与最后一次写操作一致 ---- */
    bsp_fan_set(true);
    if (!bsp_fan_is_on()) {
        printf("FAIL: set(true) 后 is_on() 应为 true\n"); fail++;
    }
    bsp_fan_set(false);
    if (bsp_fan_is_on()) {
        printf("FAIL: set(false) 后 is_on() 应为 false\n"); fail++;
    }

    /* ---- 5. 幂等 ---- */
    bsp_fan_set(true);
    bsp_fan_set(true);
    if (!bsp_fan_is_on()) {
        printf("FAIL: 重复 set(true) 状态错乱\n"); fail++;
    }
    bsp_fan_init();              /* 运行中再 init 应回到关 */
    if (bsp_fan_is_on()) {
        printf("FAIL: 运行中 init 应把风扇关掉\n"); fail++;
    }

    if (fail == 0) printf("全部通过\n");
    return fail ? 1 : 0;
}
"""


def main() -> int:
    with tempfile.TemporaryDirectory() as td:
        td = Path(td)
        (td / "stm32f1_reg.h").write_text(SHIM_REG_H, encoding="utf-8")
        src = td / "fan_test.c"
        src.write_text(HARNESS, encoding="utf-8")
        exe = td / "fan_test"

        # 临时目录的 -I 必须排在最前,让假的 stm32f1_reg.h 优先被包含。
        cmd = [
            "gcc", "-std=c11", "-O1", "-Wall", "-Wextra",
            "-Wno-unused-parameter",
            "-I", str(td),
            "-I", str(BSP),
            str(src), "-o", str(exe),
        ]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            print("编译失败:", file=sys.stderr)
            print(proc.stderr[:4000], file=sys.stderr)
            return 1

        run = subprocess.run([str(exe)], capture_output=True, text=True)
        print(run.stdout, end="")
        if run.stderr:
            print(run.stderr, file=sys.stderr)
        return run.returncode


if __name__ == "__main__":
    sys.exit(main())
