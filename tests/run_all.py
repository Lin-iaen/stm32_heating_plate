#!/usr/bin/env python3
"""跑全部主机端测试。

这些测试的价值在于:**没有硬件也能验证核心逻辑**。
测温数学、加热分配、安全判据、控制闭环 —— 四块最容易出错也最
难靠肉眼检查的部分,全部可以用真实 C 源码在主机上跑。

用法:
    python3 tests/run_all.py          # 全部
    python3 tests/run_all.py heater   # 只跑名字含 heater 的
"""
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TESTS = ROOT / "tests"

# 每次跑之前清掉字节码缓存。
#
# 为什么必须做:测试脚本会 import tools/ 下的生成器来共享参数,而
# import 走 __pycache__。改动脚本后如果 .pyc 仍有效(时间戳精度、
# 文件系统时钟等场合),Python 会加载旧代码 —— 于是**测试拿旧逻辑
# 去判断新代码**,结果是"改坏了却依然全部通过"。这种假通过比直接
# 报错危险得多,所以在源头把它消掉。
for _cache in (TESTS / "__pycache__", ROOT / "tools" / "__pycache__"):
    if _cache.is_dir():
        import shutil
        shutil.rmtree(_cache, ignore_errors=True)

# 顺序按依赖排列:测温 → 加热 → 安全 → 闭环
SUITE = [
    ("test_ntc_table.py",   "NTC 查表:表数据与插值公式"),
    ("test_ntc_c_unit.py",  "NTC 固件代码:逐 code 扫真实源码"),
    ("test_heater.py",      "加热分配:精度与均匀性"),
    ("test_fan.py",         "风机开关:默认关、只碰 PB0、幂等"),
    ("test_safety.py",      "安全闸门:每条判据的边界"),
    ("test_closed_loop.py", "闭环仿真:热模型 + 真实控制器"),
    ("test_ota_entry.py",   "OTA 入口:串口协议解析 + 复位链路"),
    ("test_config_store.py", "配置存储:双备份轮换 + 掉电恢复"),
    ("test_font_coverage.py", "字体覆盖:界面每个字都要有字形"),
    ("test_ui_config.py",   "界面配置:kk_ui 能否接受 App（黑屏排查）"),
    ("test_ui_layout.py",   "界面布局:渲染成位图 + 数字识别"),
    ("test_digits_generated.py", "数字字模:入库文件必须等于生成脚本输出"),
    ("test_ec11_decode.py", "编码器解码:方向、抖动与按键消抖"),
]


def main() -> int:
    pattern = sys.argv[1] if len(sys.argv) > 1 else ""
    failures = []
    total_time = 0.0

    for fname, desc in SUITE:
        if pattern and pattern not in fname:
            continue
        print(f"\n=== {fname} — {desc} ===")
        t0 = time.time()
        proc = subprocess.run(
            [sys.executable, str(TESTS / fname)],
            capture_output=True, text=True)
        elapsed = time.time() - t0
        total_time += elapsed

        # 只显示每个测试的结论行,细节在各测试自己的输出里
        tail = [l for l in proc.stdout.splitlines()
                if l.strip() and ("全部通过" in l or "失败" in l
                                  or l.startswith("  ✓") is False and
                                  l.startswith("  ") and "✓" in l)]
        for line in proc.stdout.splitlines():
            if "全部通过" in line or "失败" in line:
                print(line)
        if proc.returncode != 0:
            failures.append(fname)
            print(proc.stdout[-2000:])
            if proc.stderr:
                print(proc.stderr[-1000:])
        print(f"({elapsed:.1f}s)")

    print(f"\n{'=' * 60}")
    if failures:
        print(f"失败 {len(failures)} 个: {', '.join(failures)}")
        return 1
    print(f"全部通过,总耗时 {total_time:.1f}s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
