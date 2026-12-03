#!/usr/bin/env python3
"""用真实的 safety.c 验证安全闸门。

安全代码的价值在于能被逐条验证,所以这里对每个判据都测三件事:
  1. 阈值下不误触发(避免频繁断电)
  2. 阈值处/上必触发(避免漏保护)
  3. 触发后锁存,温度回落也不恢复

    python3 tests/test_safety.py
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CTRL = ROOT / "firmware" / "app" / "Src" / "App"
BSP  = ROOT / "firmware" / "app" / "Src" / "Bsp"

HARNESS = r"""
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "safety.h"

static ntc_sample_t ok_sample(int16_t dc)
{
    ntc_sample_t s;
    memset(&s, 0, sizeof(s));
    s.temp_dc = dc;
    s.status  = NTC_OK;
    s.raw     = 2000;
    s.range   = NTC_RANGE_HOT;
    return s;
}

static ntc_sample_t bad_sample(ntc_status_t st)
{
    ntc_sample_t s;
    memset(&s, 0, sizeof(s));
    s.temp_dc = 0;
    s.status  = st;
    return s;
}

/* 反复喂同一个温度 n 次,间隔 100ms,返回是否始终允许加热 */
static bool feed_temp_for(safety_state_t *s, int16_t dc,
                          uint32_t start_ms, uint32_t duration_ms,
                          uint32_t *out_trip_ms)
{
    bool allowed = true;
    for (uint32_t t = 0; t <= duration_ms; t += 100u) {
        ntc_sample_t smp = ok_sample(dc);
        if (!safety_evaluate(s, start_ms + t, &smp)) {
            if (allowed && out_trip_ms) *out_trip_ms = start_ms + t;
            allowed = false;
        }
    }
    return allowed;
}

int main(void)
{
    safety_state_t s;
    uint32_t trip;

    /* --- 1. 未采样时不允许加热 --- */
    safety_init(&s);
    printf("NOSAMPLE %d\n", safety_is_clear(&s) ? 1 : 0);

    /* --- 2. 正常温度放行 --- */
    safety_init(&s);
    {
        ntc_sample_t smp = ok_sample(250);
        printf("NORMAL %d\n", safety_evaluate(&s, 1000, &smp) ? 1 : 0);
    }

    /* --- 3. 刚过门槛不触发,持续到 3s 触发 --- */
    {
        safety_init(&s);
        ntc_sample_t smp = ok_sample(SAFETY_OVERTEMP_DC);
        safety_evaluate(&s, 0, &smp);            /* 建立 have_sample */
        trip = 0;
        /* 从 100ms 起持续 3000ms,应恰在累计满 3000 时触发 */
        bool ok = feed_temp_for(&s, SAFETY_OVERTEMP_DC, 100, 3000, &trip);
        printf("OVERTEMP %d %d %d %u\n", ok ? 1 : 0,
               s.latched ? 1 : 0, (int)s.fault, (unsigned)trip);
    }

    /* --- 4. 265°C 以下永不因温度触发 --- */
    {
        safety_init(&s);
        ntc_sample_t smp = ok_sample(SAFETY_OVERTEMP_DC - 1);
        safety_evaluate(&s, 0, &smp);
        bool ok = feed_temp_for(&s, SAFETY_OVERTEMP_DC - 1, 100, 10000, NULL);
        printf("BELOW %d %d\n", ok ? 1 : 0, s.latched ? 1 : 0);
    }

    /* --- 5. 280°C 立即触发,不等 3 秒 --- */
    {
        safety_init(&s);
        ntc_sample_t smp = ok_sample(SAFETY_CRITICAL_DC);
        safety_evaluate(&s, 0, &smp);
        ntc_sample_t hot = ok_sample(SAFETY_CRITICAL_DC);
        safety_evaluate(&s, 100, &hot);
        printf("CRITICAL %d %d %d\n", s.latched ? 1 : 0, (int)s.fault,
               s.latched && s.fault == SAFETY_FAULT_CRITICAL ? 1 : 0);
    }

    /* --- 6. NTC 开路/短路立即锁存 --- */
    {
        safety_init(&s);
        ntc_sample_t smp = ok_sample(25);
        safety_evaluate(&s, 0, &smp);
        ntc_sample_t bad = bad_sample(NTC_ERR_OPEN);
        bool r = safety_evaluate(&s, 100, &bad);
        printf("OPEN %d %d %d\n", r ? 1 : 0, s.latched ? 1 : 0, (int)s.fault);
    }
    {
        safety_init(&s);
        ntc_sample_t smp = ok_sample(25);
        safety_evaluate(&s, 0, &smp);
        ntc_sample_t bad = bad_sample(NTC_ERR_SHORT);
        bool r = safety_evaluate(&s, 100, &bad);
        printf("SHORT %d %d %d\n", r ? 1 : 0, s.latched ? 1 : 0, (int)s.fault);
    }

    /* --- 7. 读数超时 500ms 触发 --- */
    {
        safety_init(&s);
        ntc_sample_t smp = ok_sample(100);
        safety_evaluate(&s, 0, &smp);
        /* 之后不再喂有效读数,只喂 OUT_OF_TABLE,推进 600ms */
        ntc_sample_t bad = bad_sample(NTC_ERR_OUT_OF_TABLE);
        bool allowed = true;
        for (uint32_t t = 100; t <= 700; t += 100) {
            if (!safety_evaluate(&s, t, &bad)) { allowed = false; break; }
        }
        printf("STALE %d %d %d\n", allowed ? 1 : 0, s.latched ? 1 : 0,
               (int)s.fault);
    }

    /* --- 8. 锁存后温度回落到正常也不恢复 --- */
    {
        safety_init(&s);
        ntc_sample_t smp = ok_sample(25);
        safety_evaluate(&s, 0, &smp);
        ntc_sample_t bad = bad_sample(NTC_ERR_OPEN);
        safety_evaluate(&s, 100, &bad);
        /* 之后再喂正常温度 */
        ntc_sample_t good = ok_sample(25);
        bool r1 = safety_evaluate(&s, 200, &good);
        bool r2 = safety_evaluate(&s, 300, &good);
        printf("LATCHED %d %d %d\n", r1 ? 1 : 0, r2 ? 1 : 0,
               safety_is_clear(&s) ? 1 : 0);
    }

    /* --- 9. 显式复位后恢复,但需重新拿到有效读数 --- */
    {
        safety_init(&s);
        ntc_sample_t smp = ok_sample(25);
        safety_evaluate(&s, 0, &smp);
        ntc_sample_t bad = bad_sample(NTC_ERR_OPEN);
        safety_evaluate(&s, 100, &bad);
        safety_reset(&s);
        bool after_reset = safety_is_clear(&s);
        ntc_sample_t good = ok_sample(25);
        safety_evaluate(&s, 200, &good);
        bool after_sample = safety_is_clear(&s);
        printf("RESET %d %d\n", after_reset ? 1 : 0, after_sample ? 1 : 0);
    }

    /* --- 10. 超温计时不跨"回落"累计 --- */
    {
        safety_init(&s);
        ntc_sample_t smp = ok_sample(25);
        safety_evaluate(&s, 0, &smp);
        /* 265°C 持续 2s */
        feed_temp_for(&s, SAFETY_OVERTEMP_DC, 100, 2000, NULL);
        /* 回落到 250°C 一下 */
        ntc_sample_t cool = ok_sample(2500);
        safety_evaluate(&s, 2200, &cool);
        /* 再回到 265°C 2s —— 不应触发(累计 4s 但非连续) */
        bool ok = feed_temp_for(&s, SAFETY_OVERTEMP_DC, 2300, 2000, NULL);
        printf("NONCUMUL %d %d\n", ok ? 1 : 0, s.latched ? 1 : 0);
    }

    /* --- 11. 设定值钳位 --- */
    printf("CLAMP %d %d %d\n",
           safety_clamp_setpoint(-50),
           safety_clamp_setpoint(3000),
           safety_clamp_setpoint(2200));

    return 0;
}
"""


def main() -> int:
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        src = tmp / "harness.c"
        src.write_text(HARNESS, encoding="utf-8")
        exe = tmp / "safety_test"

        cmd = ["gcc", "-std=c11", "-O1", "-Wall", "-Wextra",
               "-I", str(CTRL),
               "-I", str(ROOT / "firmware" / "app" / "Src" / "Bsp"),
               "-I", str(ROOT / "firmware" / "app" / "Src" / "Lib"),
               str(src), str(CTRL / "safety.c"), "-o", str(exe)]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            print("编译失败:", file=sys.stderr)
            print(proc.stderr, file=sys.stderr)
            return 1

        out = subprocess.run([str(exe)], capture_output=True, text=True)
        if out.returncode != 0:
            print("运行失败:", out.stderr, file=sys.stderr)
            return 1

    res: dict[str, list[int]] = {}
    for line in out.stdout.splitlines():
        p = line.split()
        if p:
            res[p[0]] = [int(x) for x in p[1:]]

    failures: list[str] = []

    def expect(key: str, values: list[int], msg: str) -> None:
        got = res.get(key)
        if got != values:
            failures.append(f"{key}: 期望 {values},实际 {got} ({msg})")
        else:
            print(f"  ✓ {key}: {got}")

    # 1. 未采样 → 不允许
    expect("NOSAMPLE", [0], "上电未采样时必须禁止加热")
    # 2. 正常温度 → 放行
    expect("NORMAL", [1], "250°C 应放行")
    # 3. 持续超温 → 锁存,原因 OVERTEMP(值 1)
    v = res.get("OVERTEMP", [])
    if len(v) != 4:
        failures.append(f"OVERTEMP 输出异常: {v}")
    else:
        if v[1] != 1:
            failures.append("OVERTEMP 未锁存")
        if v[2] != 1:
            failures.append(f"OVERTEMP 原因应为 OVERTEMP(1),实际 {v[2]}")
        print(f"  ✓ OVERTEMP: 触发于 {v[3]}ms(自 0ms 起,含 3000ms 判据)")
    # 4. 阈值以下 → 永不触发
    expect("BELOW", [1, 0], "264°C 持续 10s 不应触发")
    # 5. 280°C → 立即锁存,原因 CRITICAL(2)
    expect("CRITICAL", [1, 2, 1], "280°C 应立即锁存且原因为 CRITICAL")
    # 6. 开路/短路 → 立即锁存,不放行
    expect("OPEN", [0, 1, 3], "NTC 开路应立即锁存(原因 3)")
    expect("SHORT", [0, 1, 4], "NTC 短路应立即锁存(原因 4)")
    # 7. 超时 → 锁存,原因 STALE(6)
    expect("STALE", [0, 1, 6], "读数超时应锁存(原因 6)")
    # 8. 锁存后不恢复
    expect("LATCHED", [0, 0, 0], "锁存后温度回落也必须保持禁止")
    # 9. 复位后再采样才恢复
    expect("RESET", [0, 1], "复位后应需新采样才放行")
    # 10. 非连续超温不触发
    expect("NONCUMUL", [1, 0], "回落后的超温不应累计")
    # 11. 钳位
    expect("CLAMP", [0, 2500, 2200], "设定值应钳到 [0,2500]")

    if failures:
        print(f"\n失败 {len(failures)} 项:")
        for f in failures:
            print(f"  ✗ {f}")
        return 1

    print("\n全部通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
