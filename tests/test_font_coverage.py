#!/usr/bin/env python3
"""字体覆盖检查:界面用到的每个字,字体里必须真的有。

为什么需要这个测试:

屏幕上的"待机"实际只显示了"待" —— 不是布局问题,不是裁剪问题,
而是字体子集里没有"机"这个字形。缺字不报错、不崩溃,只是画出来
一片空白,所以肉眼看到的是"少了一个字",很容易误判成绘制 bug。

原先的字模是早期按当时的文案生成的子集,后来代码里新增文案却没人
回去重新生成字体。这类不一致**跨了两个文件**(文案在 .c,字模在
另一个 .c),编译器管不着,人工审查也容易漏,必须自动化。

做法:把生产代码里所有会显示到屏上的字符串收集起来(包括菜单项、
信息行、故障短名、绑定标题等一切最终进 OLED_DrawUTF8 的文本),
逐字到真实字体里查宽度。宽度为 0 说明字形不存在。

    python3 tests/test_font_coverage.py          # 检查
    python3 tests/test_font_coverage.py -v       # 打印每个字符串的检查结果
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
APP = ROOT / "firmware" / "app" / "Src"
HPUI = APP / "App" / "hp_ui"
FONTS_C = APP / "Lib" / "fonts" / "kk_fonts.c"
CHARSET = ROOT / "tools" / "font_charset.txt"

# 这些文件里的字符串会显示到屏上
DISPLAY_SOURCES = [
    HPUI / "hp_ui.c",
]

HARNESS = r"""
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <locale.h>
#include <wchar.h>

#include "kk_oled.h"
#include "kk_ui_font.h"

/*
 * 检查一个 UTF-8 字符串在当前字体下的覆盖情况。
 *
 * 逐字符查 OLED_GetUTF8Width:返回 0 表示这个码点在字体里没有字形。
 * 不能用整串宽度判断 —— 一个 5 字的中文串少 1 个字,总宽度仍然
 * 大于 0,只有逐字查询才能定位到具体缺哪个字。
 */
static int check_one(const char *s, int verbose)
{
    int missing = 0;
    mbstate_t st;
    memset(&st, 0, sizeof(st));
    const char *p = s;
    size_t left = strlen(s);

    while (left > 0) {
        wchar_t wc;
        size_t k = mbrtowc(&wc, p, left, &st);
        if (k == (size_t)-1 || k == (size_t)-2 || k == 0) {
            break;
        }
        char one[8];
        memset(one, 0, sizeof(one));
        if (k >= sizeof(one)) {
            break;
        }
        memcpy(one, p, k);
        if (OLED_GetUTF8Width(one) <= 0) {
            if (verbose) {
                printf("    缺字: [%s] (U+%04lX)\n", one, (unsigned long)wc);
            }
            missing++;
        }
        p += k;
        left -= k;
    }
    return missing;
}

int main(int argc, char **argv)
{
    int verbose = (argc > 1);

    setlocale(LC_ALL, "C.UTF-8");
    OLED_Init();

    /* 读入待检查的字符串:每行一个,由 Python 侧从源码收集。 */
    char line[4096];
    int total_strings = 0, bad_strings = 0, total_missing = 0;

    OLED_SetFont(kk_font_ui_body);
    while (fgets(line, sizeof(line), stdin) != NULL) {
        size_t n = strlen(line);
        while (n > 0 && (line[n-1] == '\n' || line[n-1] == '\r')) {
            line[--n] = '\0';
        }
        if (n == 0) continue;
        total_strings++;
        int m = check_one(line, verbose);
        if (m > 0) {
            bad_strings++;
            total_missing += m;
            printf("MISS %s\n", line);
        }
    }

    printf("SUMMARY %d %d %d\n", total_strings, bad_strings, total_missing);
    return bad_strings > 0 ? 1 : 0;
}
"""


def display_strings():
    """从生产源码里提取所有会显示到屏上的字符串字面量。

    提取策略:去掉注释后,抓所有含中文的字符串字面量。纯 ASCII 的
    也抓 —— 中英双语会用到,而且菜单项的英文标签同样需要字形。
    但排除文件名、格式说明这类明显不是界面的内容。
    """
    found = []
    seen = set()
    for path in DISPLAY_SOURCES:
        src = path.read_text(encoding="utf-8")
        # 去掉块注释和行注释,避免把注释里的示例文字当成界面文案
        src = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
        src = re.sub(r"//[^\n]*", "", src)
        for m in re.finditer(r'"((?:[^"\\]|\\.)*)"', src):
            s = m.group(1)
            if not s:
                continue
            # 排除明显不是界面文字的:头文件名、格式串、单字符控制
            if re.fullmatch(r"[\w./]+\.(h|c|py)", s):
                continue
            if s in seen:
                continue
            seen.add(s)
            found.append(s)
    return found


def build(td: Path) -> Path:
    src = td / "harness.c"
    src.write_text(HARNESS, encoding="utf-8")
    exe = td / "font_test"
    driver_stub = td / "drv_stub.c"
    driver_stub.write_text(DRIVER_STUB, encoding="utf-8")
    cmd = [
        "gcc", "-std=c11", "-O1", "-Wall",
        "-I", str(APP / "Lib" / "kk_oled" / "include"),
        "-I", str(APP / "Lib" / "kk_oled" / "driver"),
        "-I", str(APP / "Lib" / "kk_ui_demo" / "include"),
        "-I", str(APP / "Lib" / "fonts"), "-I", str(APP / "App" / "hp_ui"),
        "-DOLED_PANEL_WIDTH=128", "-DOLED_PANEL_HEIGHT=32",
        str(src), str(driver_stub),
        str(APP / "Lib" / "kk_oled" / "graphics" / "kk_oled.c"),
        str(APP / "Lib" / "kk_oled" / "graphics" / "kk_oled_draw.c"),
        str(APP / "Lib" / "kk_oled" / "graphics" / "kk_oled_font.c"),
        str(APP / "Lib" / "kk_oled" / "graphics" / "kk_oled_bitmap.c"),
        str(FONTS_C),
        "-o", str(exe),
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        print("编译失败:", file=sys.stderr)
        print(proc.stderr[:4000], file=sys.stderr)
        sys.exit(1)
    return exe


DRIVER_STUB = r"""
#include <stdint.h>
#include <stdbool.h>
#include "kk_oled_driver.h"
OLED_Status OLED_DriverInit(void) { return OLED_OK; }
bool OLED_DriverIsBusy(void) { return false; }
OLED_Status OLED_DriverWriteDMA(void) { return OLED_OK; }
OLED_Status OLED_DriverWriteIT(void) { return OLED_OK; }
OLED_Status OLED_DriverWriteBlocking(void) { return OLED_OK; }
OLED_Status OLED_DriverSetContrast(uint8_t v) { (void)v; return OLED_OK; }
OLED_Status OLED_DriverSetPowerSave(bool e) { (void)e; return OLED_OK; }
void OLED_DriverHandleMemTxComplete(void) {}
void OLED_DriverHandleError(void) {}
"""


def main() -> int:
    verbose = "-v" in sys.argv
    strings = display_strings()
    if not strings:
        print("没有收集到任何界面字符串 —— 提取逻辑可能失效了", file=sys.stderr)
        return 1

    with tempfile.TemporaryDirectory() as td:
        exe = build(Path(td))
        proc = subprocess.run(
            [str(exe)] + (["-v"] if verbose else []),
            input="\n".join(strings) + "\n",
            capture_output=True, text=True, timeout=60,
        )

    out = proc.stdout
    if verbose:
        print(out)

    summary = re.search(r"SUMMARY (\d+) (\d+) (\d+)", out)
    if not summary:
        print("测试程序没有输出汇总:", file=sys.stderr)
        print(out[-2000:], file=sys.stderr)
        return 1
    total, bad, missing = (int(g) for g in summary.groups())

    if bad > 0:
        print(f"失败:{bad} 个界面字符串包含字体里没有的字，共 {missing} 个缺字",
              file=sys.stderr)
        for line in out.splitlines():
            if line.startswith("MISS "):
                print(f"  ✗ {line[5:]}", file=sys.stderr)
        print("\n修复方式:把缺的字加入字符集后重新生成字体,"
              "步骤见 docs/界面与字体.md", file=sys.stderr)
        return 1

    print(f"全部通过({total} 个界面字符串，{missing} 个缺字)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
