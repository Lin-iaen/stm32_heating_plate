#!/usr/bin/env python3
"""EC11 解码器仿真:把"丢步"和"按键不灵"分开定量。

为什么先仿真再动硬件:板上焊了 100nF 到地(C9/C10/C11),很容易一口
咬定是电容的锅。但先算数:

  内部上拉 ~40k,100nF -> tau = 4ms,到 95% 需 12ms。
  手转 3~5 格/秒,每格 4 个跳变 -> 相邻跳变间隔 50~83ms >> 12ms。

12ms 远小于 50ms,所以"电容把边沿拖慢到丢步"这个解释,在正常转速
下站不住。要丢步得另有原因。

这个仿真直接编译真实的 ec11.c,逐毫秒喂波形,把三件事分开量:

  A. 理想波形下解码对不对(排除算法根本性错误)
  B. 触点抖动下丢多少步(这是"跳格"的候选原因)
  C. 按键要按多久才认(这是"按键不灵敏"的直接度量)

再单独看 RC 的影响:100nF 对下降沿几乎无滤波(触点低阻放电),
只拖慢上升沿 —— 所以它滤不掉真正造成丢步的那个方向的毛刺。

    python3 tests/test_ec11_decode.py
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
APP = ROOT / "firmware" / "app" / "Src"
LIB = APP / "Lib"
INPUT = LIB   # 编码器解码已归入 Lib 层

HARNESS = r"""
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "lib_ec11.h"

static int      g_fail;
static EC11_State g_s;

/* 每毫秒喂一帧 —— 与真实固件的 1ms ISR 调用频率一致。 */
static void feed(uint8_t ab, uint8_t pressed)
{
    ec11_sample_1ms(&g_s, (uint8_t)(ab & 3u), pressed ? 1u : 0u);
}

/* 让输入稳定保持 ms 毫秒 */
static void hold(uint8_t ab, uint8_t pressed, int ms)
{
    for (int i = 0; i < ms; ++i) feed(ab, pressed);
}

/*
 * 正转一格:3 -> 1 -> 0 -> 2 -> 3(CLK 领先 DT)。
 * 反转一格:3 -> 2 -> 0 -> 1 -> 3。
 * bounce 表示每个跳变处插入几次反相抖动。
 */
static const uint8_t k_cw[4]  = {3u, 1u, 0u, 2u};
static const uint8_t k_ccw[4] = {3u, 2u, 0u, 1u};

static void turn_one(int dir, int bounce)
{
    const uint8_t *seq = (dir > 0) ? k_cw : k_ccw;

    /*
     * 从 index 1 开始喂:ec11_init(&g_s, 3, 0) 已经把状态放在 3,
     * 也就是 seq[0]。再把 seq[0] 喂一遍等于原地重复,不产生跳变。
     *
     * 这一点很关键 —— 之前从 index 0 开始,每格少喂一个跳变,
     * 10 格只出 9 格,看起来像"解码器丢步",实际是仿真自己的
     * 波形少了一边。
     */
    for (int i = 1; i < 4; ++i) {
        uint8_t target = seq[i];
        if (bounce > 0) {
            /* 只用"变化的那一位"回弹到旧电平,才是真实触点抖动;
             * 两位一起翻是斜跳,解码器按设计会丢弃整格。 */
            uint8_t prev = seq[i - 1];
            uint8_t bit  = (uint8_t)(target ^ prev);   /* 只翻这一位 */
            for (int b = 0; b < bounce; ++b)
                feed((uint8_t)((b & 1) ? prev : target), 0u);
            (void)bit;
        }
        feed(target, 0u);
    }
    /* 回到 detent(3)才算走完一格 */
    if (bounce > 0) {
        for (int b = 0; b < bounce; ++b) feed((uint8_t)((b & 1) ? 2u : 3u), 0u);
    }
    feed(3u, 0u);
}

/* ---------- A. 理想波形:解码正确性 ---------- */
static void test_ideal(void)
{
    printf("=== A. 理想波形(无抖动)===\n");

    ec11_init(&g_s, 3u, 0u);
    for (int i = 0; i < 10; ++i) turn_one(+1, 0);
    printf("  A1 正转 10 格: 实得 %+4d  %s\n", (int)g_s.pending,
           (g_s.pending == 10) ? "OK" : "<-- 丢步");
    if (g_s.pending != 10) g_fail++;

    ec11_init(&g_s, 3u, 0u);
    for (int i = 0; i < 10; ++i) turn_one(-1, 0);
    printf("  A2 反转 10 格: 实得 %+4d  %s\n", (int)g_s.pending,
           (g_s.pending == -10) ? "OK" : "<-- 丢步");
    if (g_s.pending != -10) g_fail++;

    ec11_init(&g_s, 3u, 0u);
    for (int i = 0; i < 4; ++i) { turn_one(+1, 0); turn_one(-1, 0); }
    printf("  A3 来回 4 圈 : 实得 %+4d  %s\n", (int)g_s.pending,
           (g_s.pending == 0) ? "OK" : "<-- 计数偏移");
    if (g_s.pending != 0) g_fail++;
}

/* ---------- B. 触点抖动:丢步定量 ---------- */
static void test_bounce(void)
{
    printf("=== B. 触点抖动(双向毛刺)===\n");
    for (int bounce = 0; bounce <= 4; ++bounce) {
        ec11_init(&g_s, 3u, 0u);
        for (int i = 0; i < 10; ++i) turn_one(+1, bounce);
        printf("  B  抖动 %dms/跳变, 正转 10 格: 实得 %+4d (丢 %d)%s\n",
               bounce, (int)g_s.pending, 10 - (int)g_s.pending,
               (g_s.pending == 10) ? "" : "  <-- 丢步");
        if (g_s.pending != 10) g_fail++;
    }

    /*
     * 100nF 只拖慢上升沿:触点闭合(拉到地)是低阻放电,瞬间完成;
     * 断开后靠 40k 上拉缓慢回升。所以真正会被采到的是"低电平
     * 方向的毛刺"。这里只在 target 为低的那一步插毛刺来近似。
     */
    printf("=== B2 单侧毛刺(近似 100nF 滤波后的效果)===\n");
    for (int bounce = 1; bounce <= 3; ++bounce) {
        ec11_init(&g_s, 3u, 0u);
        for (int i = 0; i < 10; ++i) {
            for (int k = 1; k < 4; ++k) {
                uint8_t target = k_cw[k];
                uint8_t prev   = k_cw[k - 1];
                for (int b = 0; b < bounce; ++b)
                    feed((uint8_t)((b & 1) ? prev : target), 0u);
                feed(target, 0u);
            }
            for (int b = 0; b < bounce; ++b)
                feed((uint8_t)((b & 1) ? 2u : 3u), 0u);
            feed(3u, 0u);
        }
        printf("  B2 毛刺 %dms, 正转 10 格: 实得 %+4d (丢 %d)%s\n",
               bounce, (int)g_s.pending, 10 - (int)g_s.pending,
               (g_s.pending == 10) ? "" : "  <-- 丢步");
        if (g_s.pending != 10) g_fail++;
    }
}

/* ---------- C. 按键:按住多久才认 ---------- */
static void test_press(void)
{
    printf("=== C. 按键识别(按住时长扫描)===\n");
    for (int ms = 5; ms <= 40; ms += 5) {
        ec11_init(&g_s, 3u, 0u);
        hold(3u, 1u, ms);
        int ok = (int)g_s.switch_stable;
        hold(3u, 0u, 60);
        printf("  C  按住 %2dms: 识别=%s%s\n", ms, ok ? "是" : "否",
               ok ? "" : "  <-- 漏按");
        if (!ok) g_fail++;
    }

    printf("=== C2 带抖动(按下/松开各 2ms 毛刺)===\n");
    for (int ms = 10; ms <= 50; ms += 10) {
        ec11_init(&g_s, 3u, 0u);
        for (int b = 0; b < 2; ++b) feed(3u, (uint8_t)(b & 1));
        hold(3u, 1u, ms);
        int ok = (int)g_s.switch_stable;
        for (int b = 0; b < 2; ++b) feed(3u, (uint8_t)((b & 1) ^ 1u));
        hold(3u, 0u, 60);
        printf("  C2 按住 %2dms: 识别=%s%s\n", ms, ok ? "是" : "否",
               ok ? "" : "  <-- 漏按");
        if (!ok) g_fail++;
    }
}

/* ---------- D. 极限:无间隔连转 ---------- */
static void test_fast(void)
{
    printf("=== D. 极限:每跳变只保持 1ms(远超手速)===\n");
    ec11_init(&g_s, 3u, 0u);
    for (int i = 0; i < 10; ++i) turn_one(+1, 0);
    printf("  10 格无间隔: 实得 %+4d\n", (int)g_s.pending);
}

int main(void)
{
    test_ideal();
    test_bounce();
    test_press();
    test_fast();
    printf(g_fail == 0 ? "\n全部通过\n" : "\n失败 %d 项\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
"""


def build(td: Path) -> Path:
    src = td / "harness.c"
    src.write_text(HARNESS, encoding="utf-8")
    exe = td / "ec11_test"
    cmd = [
        "gcc", "-std=c11", "-O1", "-Wall", "-Wextra",
        "-I", str(INPUT),
        str(src), str(LIB / "lib_ec11.c"),
        "-o", str(exe),
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        print("编译失败:", file=sys.stderr)
        print(proc.stderr[:4000], file=sys.stderr)
        sys.exit(1)
    return exe


def main() -> int:
    with tempfile.TemporaryDirectory() as td:
        exe = build(Path(td))
        proc = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)

    print(proc.stdout)
    if proc.returncode not in (0, 1):
        print(proc.stderr[:2000], file=sys.stderr)
    return proc.returncode if proc.returncode in (0, 1) else 1


if __name__ == "__main__":
    sys.exit(main())
