#!/usr/bin/env python3
"""闭环仿真:热模型 + 真实的 controller.c,验证整条控制链。

这是没有硬件时唯一能验证"控制器到底稳不稳"的手段。仿真用真实的
C 源码(controller.c + safety.c),Python 这边只负责热模型和记录。

热模型的参数是有依据的,不是凑出来的:
  - 加热片 68×70mm、2mm 铝,质量 ≈ 68×70×2 mm³ × 2.7 g/cm³ ≈ 25.7 g
    铝的比热 0.897 J/(g·K) → C ≈ 23 J/K
  - Rth:由「200W 稳态 250°C」反推。环境 25°C,ΔT = 225 K,
    P = 200 W → Rth = 225/200 = 1.125 K/W
  - 辐射:250°C 时 εσA(T⁴-T_amb⁴) ≈ 31 W,占 15%,不能忽略

    python3 tests/test_closed_loop.py
"""
import math
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
APP = ROOT / "firmware" / "app" / "Src"
CTRL = APP / "App"
BSP  = APP / "Bsp"

# ---- 热模型参数 ----
#
# 这三个参数必须**自洽**,否则仿真会给出误导性的结论。自洽的约束是:
# 「200W 满功率恰好稳在 250°C」(加热片商家的标称)。
#
# 第一次取 Rth=1.125 K/W 时没有计入辐射,结果 250°C 需要 233W,
# 比满功率还高 —— 意味着设备根本到不了 250°C,与标称矛盾。
# 正确做法是把辐射算进去后反解 Rth:
#
#   辐射 @250°C: εσA(523⁴ - 298⁴) = 5e-10 × 6.69e10 = 33.5 W
#   传导需承担: 200 - 33.5 = 166.5 W
#   Rth = (250 - 25) / 166.5 = 1.351 K/W
#
# 用这组参数,各温度所需占空比:140°C 479‰、200°C 753‰、250°C 1000‰。
# 265°C 需要 1078‰、280°C 需要 1158‰ —— 都超过满量程。
# 这个结论有实际意义:按此模型,安全阈值 265/280°C 在满功率下
# 也到不了,所以正常工作时不会触发;一旦触发,说明测温或控制出了问题。
C_J_PER_K = 23.0          # 热容,J/K(68×70×2mm 铝,≈25.7g × 0.897)
RTH_K_PER_W = 1.351       # 热阻,K/W(由「200W 稳 250°C」自洽反解)
P_MAX_W = 200.0           # 满功率
T_AMB_C = 25.0            # 环境温度
EPS_SIGMA_A = 5.0e-10     # εσA 合并常数

DT_S = 1.0                # 仿真步长,与控制器周期一致


def radiation_w(t_c: float) -> float:
    tk = t_c + 273.15
    ta = T_AMB_C + 273.15
    return EPS_SIGMA_A * (tk ** 4 - ta ** 4)


HARNESS = r"""
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include "controller.h"
#include "safety.h"

/* 由 Python 驱动:
 *   stdin 每行 = "<now_ms> <temp_dc> <allow>"
 *   stdout 每行 = "<output> <mode> <stage> <setpoint> <progress> <latched>"
 *
 * 这样 C 侧只做控制运算,热模型留在 Python 里 —— 改模型不用重编 C。 */
int main(void)
{
    ctrl_state_t   c;
    safety_state_t sf;
    long  now_ms;
    int   temp_dc;
    int   allow;

    ctrl_init(&c);
    safety_init(&sf);

    /* 第一条命令是 START_CONSTANT / START_REFLOW / STOP + 目标温度 */
    {
        char cmd[64];
        long target;
        if (scanf("%63s %ld", cmd, &target) != 2) return 1;
        if (cmd[0] == 'C')      ctrl_start_constant(&c, (int16_t)target, 0);
        else if (cmd[0] == 'R') ctrl_start_reflow(&c, 0);
        else                    ctrl_stop(&c);
    }

    while (scanf("%ld %d %d", &now_ms, &temp_dc, &allow) == 3) {
        int32_t out = ctrl_update(&c, (uint32_t)now_ms,
                                  (int16_t)temp_dc, allow ? true : false);
        printf("%d %d %d %d %d %d\n",
               (int)out, (int)c.mode, (int)c.stage,
               (int)c.setpoint_dc, (int)c.progress_pct,
               sf.latched ? 1 : 0);
        fflush(stdout);
    }
    return 0;
}
"""


class Sim:
    """闭环仿真器:C 侧算控制,Python 侧算热模型。"""

    def __init__(self, mode: str, target_dc: int = 0):
        self.exe_dir = tempfile.mkdtemp()
        exe = Path(self.exe_dir) / "sim"
        src = Path(self.exe_dir) / "harness.c"
        src.write_text(HARNESS, encoding="utf-8")

        cmd = ["gcc", "-std=c11", "-O1", "-Wall",
               "-I", str(CTRL),
               "-I", str(BSP),
               "-I", str(APP / "Lib"),
               str(src), str(CTRL / "controller.c"),
               str(CTRL / "safety.c"), "-o", str(exe)]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            raise RuntimeError(f"编译失败:\n{proc.stderr}")

        self.p = subprocess.Popen(
            [str(exe)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            text=True, bufsize=1)
        self.p.stdin.write(f"{mode} {target_dc}\n")
        self.p.stdin.flush()

    def step(self, now_ms: int, temp_dc: int, allow: int = 1) -> tuple:
        self.p.stdin.write(f"{now_ms} {temp_dc} {allow}\n")
        self.p.stdin.flush()
        line = self.p.stdout.readline()
        if not line:
            raise RuntimeError("仿真进程提前退出")
        v = [int(x) for x in line.split()]
        return {"out": v[0], "mode": v[1], "stage": v[2],
                "setpoint": v[3], "progress": v[4], "latched": v[5]}

    def close(self) -> None:
        try:
            self.p.stdin.close()
            self.p.wait(timeout=5)
        except Exception:
            self.p.kill()


def simulate_constant(target_c: float, duration_s: int) -> dict:
    """恒温模式闭环仿真。"""
    sim = Sim("CONSTANT", int(target_c * 10))
    temp = T_AMB_C
    t_ms = 0
    log = []
    try:
        for k in range(duration_s):
            t_ms = k * 1000
            r = sim.step(t_ms, int(round(temp * 10)))
            duty = r["out"] / 1000.0
            # 热模型:一阶 + 辐射
            p_in = P_MAX_W * duty
            p_out = (temp - T_AMB_C) / RTH_K_PER_W + radiation_w(temp)
            dT = (p_in - p_out) / C_J_PER_K * DT_S
            temp += dT
            log.append((k, temp, duty, r["setpoint"], r["out"]))
    finally:
        sim.close()
    return {"log": log, "final": temp}


def simulate_reflow() -> dict:
    """回流曲线闭环仿真。"""
    sim = Sim("REFLOW", 0)
    temp = T_AMB_C
    log = []
    t_ms = 0
    stage_seen = set()
    try:
        # 最长仿真 12 分钟,足够跑完默认曲线
        for k in range(720):
            t_ms = k * 1000
            r = sim.step(t_ms, int(round(temp * 10)))
            stage_seen.add(r["stage"])
            duty = r["out"] / 1000.0
            p_in = P_MAX_W * duty
            p_out = (temp - T_AMB_C) / RTH_K_PER_W + radiation_w(temp)
            dT = (p_in - p_out) / C_J_PER_K * DT_S
            temp += dT
            log.append((k, temp, duty, r["setpoint"], r["stage"],
                        r["progress"]))
            if r["stage"] == 4:   # REFLOW_STAGE_DONE
                break
    finally:
        sim.close()
    return {"log": log, "stages": stage_seen}


def main() -> int:
    failures: list[str] = []

    # ================= 恒温模式 =================
    print("恒温模式 200°C:")
    r = simulate_constant(200.0, 900)
    log = r["log"]

    # 只看后半段(稳态)
    tail = log[len(log) // 2:]
    temps = [x[1] for x in tail]
    mean_t = sum(temps) / len(temps)
    max_t = max(temps)
    min_t = min(temps)
    overshoot = max_t - 200.0

    print(f"  后半段均值 {mean_t:.1f}°C,最高 {max_t:.1f},最低 {min_t:.1f}")
    print(f"  超调 {overshoot:+.1f}°C,纹波 {max_t - min_t:.1f}°C")

    if abs(mean_t - 200.0) > 3.0:
        failures.append(
            f"恒温稳态误差 {mean_t - 200.0:+.1f}°C,超过 ±3°C")
    if overshoot > 15.0:
        failures.append(f"恒温超调 {overshoot:+.1f}°C,超过 15°C")
    if (max_t - min_t) > 8.0:
        failures.append(f"恒温纹波 {max_t - min_t:.1f}°C,超过 8°C")

    # 全程不得越安全阈值
    all_max = max(x[1] for x in log)
    if all_max >= 265.0:
        failures.append(
            f"恒温 200°C 目标却冲到 {all_max:.1f}°C,会触发安全切断")

    # ================= 回流模式 =================
    print("\n回流曲线:")
    rr = simulate_reflow()
    rlog = rr["log"]
    print(f"  仿真 {len(rlog)} 秒,到达阶段 {sorted(rr['stages'])}")

    peak = max(x[1] for x in rlog)
    print(f"  峰值温度 {peak:.1f}°C")

    # 必须跑完四个阶段(0..3)
    for st, name in [(0, "预热升温"), (1, "预热保温"),
                     (2, "回流升温"), (3, "回流保温")]:
        if st not in rr["stages"]:
            failures.append(f"回流未进入阶段 {st}({name})")

    # 峰值必须接近曲线设定(250°C),不能大幅偏离。
    #
    # 曲线峰值是 250°C 而不是常规的 265°C,原因是功率上限:按自洽
    # 热模型,200W 满功率恰好稳在 250°C,265°C 需要 1078‰ 占空比,
    # 超过满量程。所以设 265°C 会让状态机永远等不到"到达峰值"。
    #
    # 容差 -15°C:实测峰值 243.4°C,比设定低 6.6°C,这是保温阶段
    # 开始前热滞后的正常表现(峰值出现在设定值到达时,而实际温度
    # 还要再花几秒才追上去)。
    if abs(peak - 250.0) > 15.0:
        failures.append(
            f"回流峰值 {peak:.1f}°C 偏离曲线设定 250°C 超过 15°C")

    # 全程不得接近 280°C 临界阈值(留 20°C 余量)
    if peak >= 260.0:
        failures.append(
            f"回流峰值 {peak:.1f}°C 距临界阈值 280°C 不足 20°C")

    # 设定值必须单调(不能倒退,否则进度条会跳)
    sp = [x[3] for x in rlog]
    for i in range(1, len(sp)):
        if sp[i] < sp[i - 1] - 5:   # 允许 0.5°C 噪声
            failures.append(
                f"回流设定值在第 {i} 秒倒退:{sp[i-1]} -> {sp[i]}")
            break

    # ================= 安全层否决 =================
    print("\n安全层否决:")
    sim = Sim("CONSTANT", 2000)
    try:
        # 前 10 秒正常,之后 allow=0
        for k in range(10):
            r1 = sim.step(k * 1000, 1500)
        r2 = sim.step(10000, 1500, allow=0)
        r3 = sim.step(11000, 1500, allow=0)
        print(f"  放行时输出 {r1['out']},否决后输出 {r2['out']},{r3['out']}")
        if r2["out"] != 0 or r3["out"] != 0:
            failures.append(
                f"安全层否决后输出未归零({r2['out']}, {r3['out']})")
    finally:
        sim.close()

    if failures:
        print(f"\n失败 {len(failures)} 项:")
        for f in failures:
            print(f"  ✗ {f}")
        return 1

    print("\n全部通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
