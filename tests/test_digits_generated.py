#!/usr/bin/env python3
"""hp_digits.c 必须与 tools/gen_digits.py 的输出逐字节一致。

为什么需要这个测试:

`test_ui_layout.py` 会渲染主界面并"识别"数字,但它是拿渲染结果去比对
**同一份字模**,两边共用同一个解码假设。于是只要绘制代码和解码方式
一致地错,测试就通过 —— 它验证的是自洽性,不是正确性。

这个 bug 真实发生过(2026-12-05):`gen_digits.py` 按列优先输出字模,
而 `OLED_DrawXBM()` 按行优先取位。两者不匹配,屏幕上两个数字被画成
无法辨认的乱码,而且 80 字节的数组会被按行优先读到 96 字节,越界读。
`test_ui_layout.py` 当时把 `OLED_DrawXBM` 换成了自己的列优先桩函数,
于是"桩 + 字模"一起错得一致,测试全绿,硬件上是坏的。

所以这里换一个**不依赖绘制代码**的判据:重新跑生成脚本,和入库文件
逐字节比较。它同时保证两件事:
  1. 字模格式就是生成脚本定义的那个格式(而脚本的格式与
     OLED_DrawXBM 的取位方式写在脚本注释里,由人审保证一致);
  2. 入库文件不是手改过的、也不是脚本改完后忘了重新生成的。

    python3 tests/test_digits_generated.py
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
GENERATOR = ROOT / "tools" / "gen_digits.py"
CHECKED_IN = ROOT / "firmware" / "app" / "Src" / "App" / "hp_ui" / "hp_digits.c"


def main() -> int:
    if not GENERATOR.exists():
        print(f"生成脚本不存在: {GENERATOR}", file=sys.stderr)
        return 1
    if not CHECKED_IN.exists():
        print(f"字模文件不存在: {CHECKED_IN}", file=sys.stderr)
        return 1

    proc = subprocess.run([sys.executable, str(GENERATOR)],
                          capture_output=True, text=True)
    if proc.returncode != 0:
        print("生成脚本运行失败:", file=sys.stderr)
        print(proc.stderr[:4000], file=sys.stderr)
        return 1

    generated = proc.stdout
    checked_in = CHECKED_IN.read_text(encoding="utf-8")

    if generated == checked_in:
        # 顺带报告每个字模的字节数,便于确认格式(20×32 行优先应为 96)。
        sizes = set()
        for line in generated.splitlines():
            if line.startswith("const uint8_t hp_digit_"):
                sizes.add(line.split("[")[1].split("]")[0])
        print(f"全部通过(hp_digits.c 与生成脚本一致,字模 {sorted(sizes)} 字节)")
        return 0

    # 逐行定位第一处差异,方便直接看到是格式变了还是忘了重新生成。
    g_lines = generated.splitlines()
    c_lines = checked_in.splitlines()
    print("失败:hp_digits.c 与 tools/gen_digits.py 的输出不一致", file=sys.stderr)
    print(f"  生成 {len(g_lines)} 行,入库 {len(c_lines)} 行", file=sys.stderr)
    for i in range(min(len(g_lines), len(c_lines))):
        if g_lines[i] != c_lines[i]:
            print(f"  首个差异在第 {i + 1} 行:", file=sys.stderr)
            print(f"    生成: {g_lines[i][:100]}", file=sys.stderr)
            print(f"    入库: {c_lines[i][:100]}", file=sys.stderr)
            break
    print("\n修复方式:python3 tools/gen_digits.py > "
          "firmware/app/Src/App/hp_ui/hp_digits.c", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
