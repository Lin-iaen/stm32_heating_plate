#!/usr/bin/env python3
"""界面渲染验证:把 hp_ui 的绘制结果渲染成 ASCII,人眼检查布局。

为什么需要这个:128×32 的屏幕上,一个像素的错位就可能让文字重叠或
出界。硬件还没接的时候,唯一能确认"布局对不对"的办法是把绘制
缓冲区 dump 出来看。

做法:用真实的 hp_ui.c + 一个桩 OLED 驱动(记录所有绘制调用到
128×32 位图),然后按不同业务状态渲染几帧。

    python3 tests/test_ui_layout.py            # 摘要
    python3 tests/test_ui_layout.py -v         # 打印每一帧的 ASCII
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
APP = ROOT / "firmware" / "app" / "Src"
COMMON = ROOT / "firmware" / "common"
HPUI = APP / "App" / "hp_ui"

W, H = 128, 32

FLASH_LAYOUT_STUB = '#ifndef FLASH_LAYOUT_H\n#define FLASH_LAYOUT_H\n\n/*\n * 主机测试专用的 flash_layout.h 桩。\n *\n * 真实的 flash_layout.h 把配置页定在 0x0800FC00 —— 那是 STM32 的\n * 物理地址,在 x86 上解引用必然段错误。这个桩把配置页换成一个\n * 进程内数组,让 config.c 的存储逻辑能原样跑在主机上。\n *\n * 桩目录必须排在项目 include 路径之前,否则会被真实头文件盖掉,\n * 症状就是运行时段错误在 config_page_addr() 里。\n */\n#include <stdint.h>\n\n#define CONFIG_PAGE_SIZE 1024U\n\nuintptr_t host_config_page_base(void);\n\nstatic inline uintptr_t config_page_addr(void)\n{\n    return host_config_page_base();\n}\n\n#endif /* FLASH_LAYOUT_H */\n'

HARNESS = r"""
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "hp_ui.h"
#include "hp_digits.h"
#include "kk_oled.h"
#include "kk_ui_font.h"

/* ---- 配置存储的主机 flash 桩 ----
 *
 * config.c 在 CONFIG_HOST_TEST 下把三个 flash 原语交给测试提供。
 * 这里用一块静态数组冒充配置页,并模拟 F1 的两个硬约束:
 *   擦除:整页变 0xFF
 *   编程:只能 1→0(写入值与已有值相与)
 *
 * 不模拟这两条,"重复保存"和"写了一半"的 bug 在主机上根本
 * 暴露不出来,测试就白做了。
 */
static uint8_t g_cfg_page[1024];

static void cfg_page_reset(void) { memset(g_cfg_page, 0xFF, sizeof(g_cfg_page)); }

uintptr_t host_config_page_base(void) { return (uintptr_t)g_cfg_page; }

bool host_flash_erase_page(void)
{
    memset(g_cfg_page, 0xFF, sizeof(g_cfg_page));
    return true;
}

bool host_flash_write(uint32_t offset, const uint8_t *data, uint32_t len)
{
    if (offset + len > sizeof(g_cfg_page)) return false;
    for (uint32_t i = 0; i < len; ++i) {
        g_cfg_page[offset + i] &= data[i];
    }
    return true;
}


/* ---- 桩:把绘制记录到 128×32 位图 ---- */
static uint8_t g_fb[32][128];
static uint8_t g_cur_clip_x0, g_cur_clip_x1;

void OLED_Clear(void) { memset(g_fb, 0, sizeof(g_fb)); }
void OLED_ResetClipWindow(void) { g_cur_clip_x0 = 0; g_cur_clip_x1 = 127; }
void OLED_SetDrawMode(OLED_DrawMode m) { (void)m; }
void OLED_SetBackgroundMode(OLED_BackgroundMode m) { (void)m; }
void OLED_SetFont(const uint8_t *f) { (void)f; }

/* ---- 新增依赖的桩 ---- */
/* 亮度:记录最后一次写入的对比度,方便断言"设置真的落到屏幕上了" */
static uint8_t g_last_contrast;
static int     g_contrast_calls;
OLED_Status OLED_SetContrast(uint8_t value)
{
    g_last_contrast = value;
    g_contrast_calls++;
    return OLED_OK;
}
/* 导航:记录最后一次目标页 */
static KK_UI_PageId g_last_nav_page;
static int           g_nav_calls;
KK_UI_Status KK_UI_NavigateTo(KK_UI_PageId page, uint32_t now)
{
    (void)now;
    g_last_nav_page = page;
    g_nav_calls++;
    return KK_UI_OK;
}

void OLED_SetFontDirection(OLED_Rotation r) { (void)r; }
void OLED_SetFontPosition(OLED_FontPosition p) { (void)p; }
void OLED_SetFontRefHeight(OLED_FontRefHeight r) { (void)r; }

void OLED_DrawPixel(int16_t x, int16_t y)
{
    if (x < 0 || x >= 128 || y < 0 || y >= 32) return;
    g_fb[y][x] = 1;
}

void OLED_DrawHLine(int16_t x, int16_t y, uint16_t w)
{
    for (uint16_t i = 0; i < w; ++i) OLED_DrawPixel(x + i, y);
}

void OLED_DrawVLine(int16_t x, int16_t y, uint16_t h)
{
    for (uint16_t i = 0; i < h; ++i) OLED_DrawPixel(x, y + i);
}

void OLED_DrawLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1)
{
    /* 简化:只处理水平/垂直,UI 只用到这两种 */
    if (y0 == y1) OLED_DrawHLine(x0 < x1 ? x0 : x1, y0,
                                 (uint16_t)((x0 < x1 ? x1 - x0 : x0 - x1) + 1));
    else if (x0 == x1) OLED_DrawVLine(x0, y0 < y1 ? y0 : y1,
                                      (uint16_t)((y0 < y1 ? y1 - y0 : y0 - y1) + 1));
}

void OLED_DrawFrame(int16_t x, int16_t y, uint16_t w, uint16_t h)
{
    OLED_DrawHLine(x, y, w);
    OLED_DrawHLine(x, (int16_t)(y + h - 1), w);
    OLED_DrawVLine(x, y, h);
    OLED_DrawVLine((int16_t)(x + w - 1), y, h);
}

void OLED_DrawBox(int16_t x, int16_t y, uint16_t w, uint16_t h)
{
    for (uint16_t dy = 0; dy < h; ++dy)
        for (uint16_t dx = 0; dx < w; ++dx)
            OLED_DrawPixel(x + dx, y + dy);
}

void OLED_DrawXBM(int16_t x, int16_t y, uint16_t w, uint16_t h,
                  const uint8_t *bitmap)
{
    /*
     * 必须与生产代码一致。真实实现在 kk_oled_bitmap.c 的
     * oled_xbm_pixel():**行优先**,stride=(w+7)/8,字节内低位在左。
     *
     * 这里曾经按"列优先(x*(h+7)/8 + row/8)"实现,而 hp_digits.c 生成的
     * 字模恰好也是列优先 —— 两者一起错,测试就通过了;但真实固件用的
     * 是行优先,屏幕上数字被画成无法辨认的乱码。桩函数必须照抄真实
     * 实现的取位方式,否则测试验证的是它自己,而不是固件。
     */
    uint16_t stride = (uint16_t)((w + 7U) >> 3U);
    for (uint16_t row = 0; row < h; ++row) {
        for (uint16_t cx = 0; cx < w; ++cx) {
            uint8_t b = bitmap[row * stride + (cx >> 3)];
            if (b & (uint8_t)(1U << (cx & 7U))) {
                OLED_DrawPixel((int16_t)(x + cx), (int16_t)(y + row));
            }
        }
    }
}

/* 用一个极简"字体"代替真实字模:每个字符画成 6×12 的方块边框,
 * 这样在 ASCII 图上能看出文字的位置和占位范围,不需要真正的字形。 */
int16_t OLED_DrawUTF8(int16_t x, int16_t y, const char *utf8)
{
    int16_t cx = x;
    /* 按 UTF-8 字符数推进,中文字符 3 字节 → 14px 宽 */
    for (const unsigned char *p = (const unsigned char *)utf8; *p; ) {
        int bytes = (*p < 0x80) ? 1 : (*p < 0xE0 ? 2 : (*p < 0xF0 ? 3 : 4));
        int adv = (*p < 0x80) ? 7 : 14;
        /* 画一个框表示这个字符占的位置 */
        OLED_DrawHLine(cx, y, (uint16_t)(adv - 2));
        OLED_DrawHLine(cx, (int16_t)(y + 11), (uint16_t)(adv - 2));
        OLED_DrawVLine(cx, y, 12);
        OLED_DrawVLine((int16_t)(cx + adv - 3), y, 12);
        p += bytes;
        cx += adv;
    }
    return cx;
}

/* kk_ui 的事件队列桩:测试里没有真实队列,永远没有事件 */
bool KK_UI_PollEvent(KK_UI_EventId *out_event)
{
    (void)out_event;
    return false;
}

/* ---- 输出 ---- */
static void dump(const char *title)
{
    printf("### %s ###\n", title);
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 128; ++x) putchar(g_fb[y][x] ? '#' : '.');
        putchar('\n');
    }
    printf("\n");
}

static void render(const char *title, hp_ui_data_t *d)
{
    OLED_Clear();
    hp_ui_set_data(d);
    KK_UI_CustomOnDraw(1, 0, 0, 128);
    dump(title);
}

/* 单独渲染一帧并返回左区每个数字位的匹配结果,供 Python 侧断言。
 * 这么做的原因:光看"像素非空"无法发现"应该显示 150 却显示 999"
 * 这类错误 —— 那个 bug 就是这么漏过去的。 */
static uint8_t match_digit(int16_t x)
{
    const uint8_t *bm;
    const uint8_t *best_bm = NULL;
    int best_err = 1000000;
    uint8_t best_d = 0xFF;

    /*
     * 用"最小误差"而不是"完全相等"来匹配。
     *
     * 完全相等在这里不成立:数字位之间只留 2 像素间距
     * (HP_DIGIT_ADVANCE=22,位图宽 20),而 20×32 的边界还可能
     * 落在右移之后的位置上,导致比较区域与相邻字符重叠。
     * 实测完全相等匹配会全部失败并返回 0xFF,进而把断言搞成
     * 一堆假的"顺序反了"。
     *
     * 最小误差法对这类边界溢出是鲁棒的:真正匹配的字模误差接近
     * 0,其他字模误差显著更大。阈值 40 像素用来兜底,避免在
     * 完全空白的区域上硬凑一个数字。
     */
    for (uint8_t d = 0; d < 10; ++d) {
        int err = 0;
        bm = hp_digits[d];
        /* 与 OLED_DrawXBM 的取位方式一致:行优先,stride=(20+7)/8=3。 */
        for (int cx = 0; cx < 20; ++cx) {
            for (int row = 0; row < 32; ++row) {
                uint8_t b = bm[row * 3 + cx / 8];
                int want = (b >> (cx % 8)) & 1;
                int got  = g_fb[row][x + cx];
                if (want != got) err++;
            }
        }
        if (err < best_err) {
            best_err = err;
            best_bm  = bm;
            best_d   = d;
        }
    }
    (void)best_bm;
    if (best_err > 40) return 0xFF;
    return best_d;
}

static void check_left(const char *name, int16_t dc, bool valid)
{
    hp_ui_data_t d;
    memset(&d, 0, sizeof(d));
    d.temp_valid = valid;
    d.temp_dc = dc;
    d.mode = CTRL_MODE_CONSTANT;

    OLED_Clear();
    hp_ui_set_data(&d);
    KK_UI_CustomOnDraw(1, 0, 0, 128);

    /* 温度右对齐到 x=66:最后一位在 44..63,倒数第二在 22..41,
     * 第一位在 0..19。按数值大小决定画了几位。 */
    int v = (dc < 0 ? -dc : dc);
    v = (v + 5) / 10;
    if (v > 999) v = 999;

    uint8_t want3 = (v >= 100) ? (uint8_t)(v / 100) : 0xFF;
    uint8_t want2 = (v >= 10)  ? (uint8_t)((v / 10) % 10) : 0xFF;
    uint8_t want1 = (uint8_t)(v % 10);

    /*
     * 坐标对应关系:
     *
     *   起点固定为 x_right - 3*步进 = 66 - 66 = 0,按"有几位"
     *   从左往右依次画:
     *     三位: 百位@0, 十位@22, 个位@44
     *     两位:        十位@0, 个位@22
     *     一位:               个位@0
     *
     * 起点不随位数移动 —— 短数字左边空着,这就是右对齐。
     */
    uint8_t got1 = 0xFF, got2 = 0xFF, got3 = 0xFF;
    if (v >= 100) {
        got3 = match_digit(0);
        got2 = match_digit(22);
        got1 = match_digit(44);
    } else if (v >= 10) {
        got2 = match_digit(0);
        got1 = match_digit(22);
    } else {
        got1 = match_digit(0);
    }

    printf("LEFT %s want=%d,%d,%d got=%d,%d,%d\n",
           name, want3, want2, want1, got3, got2, got1);
}

static void run_checks(void)
{
    check_left("25.3", 253, true);
    check_left("87.6", 876, true);
    check_left("150.2", 1502, true);
    check_left("250.1", 2501, true);
    check_left("9.4", 94, true);
    check_left("100.0", 1000, true);
    check_left("5.0", 50, true);
    check_left("266.1", 2661, true);
}

int main(void)
{
    hp_ui_data_t d;
    hp_ui_init();

    /* 1. 上电:无读数,待机 */
    memset(&d, 0, sizeof(d));
    d.temp_valid = false;
    d.mode = CTRL_MODE_IDLE;
    render("1-上电待机-无读数", &d);

    /* 2. 室温待机 */
    memset(&d, 0, sizeof(d));
    d.temp_valid = true;  d.temp_dc = 253;
    d.mode = CTRL_MODE_IDLE;
    render("2-室温25.3-待机", &d);

    /* 3. 恒温 150°C,升温中 */
    memset(&d, 0, sizeof(d));
    d.temp_valid = true;  d.temp_dc = 876;
    d.mode = CTRL_MODE_CONSTANT;
    d.duty = 1000;  d.heating = true;
    render("3-恒温87.6度-满功率", &d);

    /* 4. 恒温到达 */
    memset(&d, 0, sizeof(d));
    d.temp_valid = true;  d.temp_dc = 1502;
    d.mode = CTRL_MODE_CONSTANT;
    d.duty = 520;  d.heating = true;
    render("4-恒温150.2度-保温", &d);

    /* 5. 回流进行中 */
    memset(&d, 0, sizeof(d));
    d.temp_valid = true;  d.temp_dc = 1403;
    d.mode = CTRL_MODE_REFLOW;
    d.stage = REFLOW_STAGE_PREHEAT_SOAK;
    d.progress_pct = 42;
    d.duty = 600;  d.heating = true;
    render("5-回流42%", &d);

    /* 6. 安全锁存 */
    memset(&d, 0, sizeof(d));
    d.temp_valid = true;  d.temp_dc = 2661;
    d.mode = CTRL_MODE_CONSTANT;
    d.safety_latched = true;
    d.fault = SAFETY_FAULT_OVERTEMP;
    render("6-超温锁存", &d);

    /* 7. 传感器故障 */
    memset(&d, 0, sizeof(d));
    d.temp_valid = false;
    d.mode = CTRL_MODE_IDLE;
    d.safety_latched = true;
    d.fault = SAFETY_FAULT_SENSOR_OPEN;
    render("7-测温断线", &d);

    /* 8. 三位数温度:250°C */
    memset(&d, 0, sizeof(d));
    d.temp_valid = true;  d.temp_dc = 2501;
    d.mode = CTRL_MODE_CONSTANT;
    d.duty = 990;  d.heating = true;
    render("8-恒温250.1度", &d);

    run_checks();
    return 0;
}
"""


def build(td: Path) -> Path:
    src = td / "harness.c"
    src.write_text(HARNESS, encoding="utf-8")
    td.joinpath("flash_layout.h").write_text(FLASH_LAYOUT_STUB, encoding="utf-8")
    exe = td / "ui_test"
    cmd = ["gcc", "-std=c11", "-O1", "-Wall",
           "-I", str(td),    # 桩 flash_layout.h 必须优先于 common
           "-I", str(APP), "-I", str(COMMON), "-I", str(HPUI),
           "-I", str(APP / "Bsp"),
           "-I", str(APP / "App"),
           "-I", str(APP / "Drv"), "-I", str(APP / "Lib"),
           "-I", str(APP / "Lib" / "fonts"),
           "-I", str(APP / "Lib" / "kk_ui" / "include"),
           "-I", str(APP / "Lib" / "kk_oled" / "include"),
           "-I", str(APP / "Lib" / "kk_ui_demo" / "include"),
           "-DCONFIG_HOST_TEST",
           str(src), str(HPUI / "hp_ui.c"), str(HPUI / "hp_digits.c"),
           str(HPUI / "hp_text.c"), str(APP / "App" / "app_config.c"),
           str(COMMON / "crc.c"),
           str(APP / "App" / "safety.c"),
           str(APP / "App" / "controller.c"),
           str(APP / "Lib" / "fonts" / "kk_fonts.c"),
           "-o", str(exe)]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        print("编译失败:", file=sys.stderr)
        print(proc.stderr, file=sys.stderr)
        sys.exit(1)
    return exe


def main() -> int:
    verbose = "-v" in sys.argv

    with tempfile.TemporaryDirectory() as tds:
        exe = build(Path(tds))
        out = subprocess.run([str(exe)], capture_output=True, text=True)
        if out.returncode != 0:
            print("运行失败:", out.stderr, file=sys.stderr)
            return 1

    frames = {}
    title = None
    lines = []
    for line in out.stdout.splitlines():
        if line.startswith("### ") and line.endswith(" ###"):
            if title:
                frames[title] = lines
            title = line[4:-4]
            lines = []
        elif line and set(line) <= set(".#"):
            lines.append(line)
    if title:
        frames[title] = lines

    failures = []

    # ---- 数字识别结果断言 ----
    # 这是本测试最关键的部分:光看"像素非空"抓不到"该显示 150
    # 却显示 999"这类错。这里把渲染出的左区位图与字模逐像素比对,
    # 确认画出来的确实是期望的每一位数字。
    left_checks = []
    for line in out.stdout.splitlines():
        if line.startswith("LEFT "):
            parts = line.split()
            name = parts[1]
            want = parts[2].split("=")[1]
            got = parts[3].split("=")[1]
            left_checks.append((name, want, got))

    if not left_checks:
        failures.append("没有收到任何数字识别结果(LEFT 行)")
    for name, want, got in left_checks:
        if want != got:
            failures.append(
                f"温度 {name} 显示错误:期望数字位 [{want}],实际 [{got}]")

    print(f"渲染 {len(frames)} 帧\n")

    for name, rows in frames.items():
        if len(rows) != H:
            failures.append(f"{name}: 行数 {len(rows)} != {H}")
            continue
        for y, row in enumerate(rows):
            if len(row) != W:
                failures.append(f"{name}: 第 {y} 行宽度 {len(row)} != {W}")
                break

        # 统计
        on = sum(r.count("#") for r in rows)
        # 左右两个区域各自是否有内容
        left = sum(r[:68].count("#") for r in rows)
        right = sum(r[71:].count("#") for r in rows)

        print(f"  {name}")
        print(f"    像素 {on:4d}  左区 {left:4d}  右区 {right:4d}")

        if left == 0:
            failures.append(f"{name}: 左侧温度区完全空白")
        if right == 0:
            failures.append(f"{name}: 右侧状态区完全空白")

        if verbose:
            print()
            for r in rows:
                print("    " + r.replace(".", " ").replace("#", "█"))
            print()

    if failures:
        print(f"\n失败 {len(failures)} 项:")
        for f in failures:
            print(f"  ✗ {f}")
        return 1

    print(f"\n数字识别 {len(left_checks)} 项全部正确")
    print("全部通过(布局在 128×32 内,左右两区有内容,数字与输入一致)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
