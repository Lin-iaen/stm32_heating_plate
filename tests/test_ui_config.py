#!/usr/bin/env python3
"""验证 kk_ui 能接受 hp_ui 的 App 配置。

为什么需要这个测试:kk_ui 的配置校验在失败时**没有任何输出** ——
KK_UI_Init() 只是返回错误码,屏幕全黑。这个错误在硬件上表现为
"烧完固件屏幕不亮",排查要花很久(实际花了三轮:home 页为空、
菜单项 ref 超出 route_count、页面类型指错)。

把校验搬到主机上跑,同样的错误 0.1 秒就能发现。

    python3 tests/test_ui_config.py
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
APP = ROOT / "firmware" / "app" / "Src"
COMMON = ROOT / "firmware" / "common"
KKUI = APP / "Lib" / "kk_ui" / "src"

FLASH_LAYOUT_STUB = '#ifndef FLASH_LAYOUT_H\n#define FLASH_LAYOUT_H\n\n/*\n * 主机测试专用的 flash_layout.h 桩。\n *\n * 真实的 flash_layout.h 把配置页定在 0x0800FC00 —— 那是 STM32 的\n * 物理地址,在 x86 上解引用必然段错误。这个桩把配置页换成一个\n * 进程内数组,让 config.c 的存储逻辑能原样跑在主机上。\n *\n * 桩目录必须排在项目 include 路径之前,否则会被真实头文件盖掉,\n * 症状就是运行时段错误在 config_page_addr() 里。\n */\n#include <stdint.h>\n\n#define CONFIG_PAGE_SIZE 1024U\n\nuintptr_t host_config_page_base(void);\n\nstatic inline uintptr_t config_page_addr(void)\n{\n    return host_config_page_base();\n}\n\n#endif /* FLASH_LAYOUT_H */\n'

HARNESS = r"""
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "hp_ui.h"
#include "kk_ui.h"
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


/* ---- OLED 桩:只需要能接受绘制调用 ---- */
static uint8_t g_fb[32][128];
void OLED_Clear(void) { memset(g_fb, 0, sizeof(g_fb)); }
void OLED_ResetClipWindow(void) {}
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

void OLED_SetFontDirection(OLED_Rotation r) { (void)r; }
void OLED_SetFontPosition(OLED_FontPosition p) { (void)p; }
void OLED_SetFontRefHeight(OLED_FontRefHeight r) { (void)r; }
void OLED_DrawPixel(int16_t x, int16_t y)
{
    if (x >= 0 && x < 128 && y >= 0 && y < 32) g_fb[y][x] = 1;
}
void OLED_DrawHLine(int16_t x, int16_t y, uint16_t w)
{ for (uint16_t i = 0; i < w; ++i) OLED_DrawPixel(x + i, y); }
void OLED_DrawVLine(int16_t x, int16_t y, uint16_t h)
{ for (uint16_t i = 0; i < h; ++i) OLED_DrawPixel(x, y + i); }
void OLED_DrawLine(int16_t a, int16_t b, int16_t c, int16_t d)
{ (void)a; (void)b; (void)c; (void)d; }
void OLED_DrawFrame(int16_t a, int16_t b, uint16_t c, uint16_t d)
{ (void)a; (void)b; (void)c; (void)d; }
void OLED_DrawBox(int16_t x, int16_t y, uint16_t w, uint16_t h)
{
    for (uint16_t dy = 0; dy < h; ++dy)
        for (uint16_t dx = 0; dx < w; ++dx)
            OLED_DrawPixel(x + dx, y + dy);
}
void OLED_DrawXBM(int16_t x, int16_t y, uint16_t w, uint16_t h,
                  const uint8_t *bm)
{
    for (uint16_t cx = 0; cx < w; ++cx)
        for (uint16_t row = 0; row < h; ++row) {
            if (bm[cx * ((h + 7) / 8) + row / 8] & (1 << (row % 8)))
                OLED_DrawPixel(x + cx, y + row);
        }
}
void OLED_DrawCircle(int16_t x, int16_t y, uint16_t r)
{ (void)x; (void)y; (void)r; }
void OLED_DrawDisc(int16_t x, int16_t y, uint16_t r)
{ (void)x; (void)y; (void)r; }
void OLED_DrawRBox(int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t r)
{ (void)r; OLED_DrawBox(x, y, w, h); }
int16_t OLED_DrawUTF8(int16_t x, int16_t y, const char *s)
{
    (void)y;
    int16_t cx = x;
    for (const unsigned char *p = (const unsigned char *)s; *p; ) {
        int bytes = (*p < 0x80) ? 1 : (*p < 0xE0 ? 2 : (*p < 0xF0 ? 3 : 4));
        cx = (int16_t)(cx + ((*p < 0x80) ? 7 : 14));
        p += bytes;
    }
    return cx;
}

void OLED_DrawRFrame(int16_t x, int16_t y, uint16_t w, uint16_t h,
                     uint16_t r)
{ (void)r; OLED_DrawFrame(x, y, w, h); }
void OLED_SetClipWindow(int16_t x, int16_t y, uint16_t w, uint16_t h)
{ (void)x; (void)y; (void)w; (void)h; }
uint16_t OLED_GetUTF8Width(const char *s)
{
    uint16_t wdt = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; ) {
        int bytes = (*p < 0x80) ? 1 : (*p < 0xE0 ? 2 : (*p < 0xF0 ? 3 : 4));
        wdt = (uint16_t)(wdt + ((*p < 0x80) ? 7 : 14));
        p += bytes;
    }
    return wdt;
}
void OLED_SetCursor(int16_t x, int16_t y) { (void)x; (void)y; }
void OLED_Refresh(void) {}
OLED_Status OLED_Update(void) { return OLED_OK; }
OLED_Status OLED_UpdateDMA(void) { return OLED_OK; }
OLED_Status OLED_UpdateIT(void) { return OLED_OK; }
OLED_Status OLED_GetLastStatus(void) { return OLED_OK; }
bool OLED_IsBusy(void) { return false; }
uint16_t OLED_GetWidth(void) { return 128; }
uint16_t OLED_GetHeight(void) { return 32; }
int16_t OLED_GetFontAscent(void) { return 11; }
int16_t OLED_GetFontDescent(void) { return 3; }

int main(void)
{
    const KK_UI_App *app;
    KK_UI_Status st;
    KK_UI_ErrorInfo err;

    hp_ui_init();
    app = hp_ui_app();

    /* 先打印关键配置,便于人工核对 */
    printf("routes=%u root=%u home=%u menu=%u info=%u custom=%u\n",
           (unsigned)app->route_count, (unsigned)app->root_page,
           (unsigned)app->home_page_count, (unsigned)app->menu_page_count,
           (unsigned)app->info_page_count, (unsigned)app->custom_page_count);
    printf("int_bindings=%u bool_bindings=%u\n",
           (unsigned)app->int_binding_count,
           (unsigned)app->bool_binding_count);
    printf("PTR routes=%p home=%p menu=%p info=%p\n",
           (void *)app->routes, (void *)app->home_pages,
           (void *)app->menu_pages, (void *)app->info_pages);
    printf("FONT home=%p title=%p body=%p\n",
           (void *)app->fonts.home_font, (void *)app->fonts.title_font,
           (void *)app->fonts.body_font);
    printf("TEXT ret=%p cancel=%p confirm=%p on=%p off=%p title=%p\n",
           (void *)app->texts.return_text, (void *)app->texts.cancel_text,
           (void *)app->texts.confirm_text, (void *)app->texts.on_text,
           (void *)app->texts.off_text, (void *)app->texts.message_title);

    st = KK_UI_Init(app);
    printf("INIT %d\n", (int)st);

    if (st != KK_UI_OK) {
        /* 取出错误详情:page 和 index 指出是哪一项配置有问题 */
        if (KK_UI_PollError(&err)) {
            printf("ERR code=%d page=%u index=%u\n",
                   (int)err.code, (unsigned)err.page, (unsigned)err.index);
        }
        return 1;
    }

    /*
     * 断言开机时亮度真的落到了 OLED 上。
     *
     * 这一条是为了防"设置存了但没人用"的 bug:brightness 字段曾经
     * 完整走完 load/save,却没有任何地方调 OLED_SetContrast,屏幕
     * 亮度永远不变。只查 flash 内容查不出这个 —— 必须查调用。
     */
    printf("CONTRAST calls=%d value=%u\n",
           g_contrast_calls, (unsigned)g_last_contrast);
    if (g_contrast_calls == 0) {
        printf("亮度设置没有被应用到 OLED —— 存了但没用\n");
        return 1;
    }

    /* 校验通过后,再确认首帧能画出来(不崩溃、有内容) */
    {
        hp_ui_data_t d;
        memset(&d, 0, sizeof(d));
        d.temp_valid = true;
        d.temp_dc = 1502;
        d.mode = CTRL_MODE_CONSTANT;
        hp_ui_set_data(&d);
        /* 用公开接口推进一帧:KK_UI_DrawScene 是内部函数 */
        {
            KK_UI_Input in;
            memset(&in, 0, sizeof(in));
            (void)KK_UI_Update(0u, in);
        }
        int on = 0;
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 128; ++x)
                on += g_fb[y][x];
        printf("FRAME %d\n", on);
    }

    return 0;
}
"""


def main() -> int:
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        src = tmp / "harness.c"
        src.write_text(HARNESS, encoding="utf-8")
        # 桩头文件必须真的落盘在这个目录,-I 才有意义
        (tmp / "flash_layout.h").write_text(FLASH_LAYOUT_STUB, encoding="utf-8")
        exe = tmp / "cfg_test"

        # kk_ui 需要宏配置,从 Makefile 里取
        cmd = ["gcc", "-std=c11", "-O1", "-Wall",
               "-I", str(tmp),   # 桩 flash_layout.h 必须优先于 common
               "-I", str(APP), "-I", str(COMMON), "-I", str(APP / "App" / "hp_ui"),
               "-I", str(APP / "Bsp"), "-I", str(APP / "App"),
               "-I", str(APP / "App"),
           "-I", str(APP / "Lib" / "fonts"), "-I", str(APP / "Drv"), "-I", str(APP / "Lib"),
               "-I", str(APP / "Lib" / "kk_ui" / "include"),
               "-I", str(APP / "Lib" / "kk_oled" / "include"),
               "-I", str(APP / "Lib" / "kk_ui_demo" / "include"),
               "-DCONFIG_HOST_TEST", "-DKK_UI_SCREEN_WIDTH=128", "-DKK_UI_SCREEN_HEIGHT=32",
               "-DOLED_PANEL_WIDTH=128", "-DOLED_PANEL_HEIGHT=32",
               "-DKK_UI_REFRESH_MODE=0", "-DKK_UI_FRAME_INTERVAL_MS=60",
               str(src),
               str(APP / "App" / "hp_ui" / "hp_ui.c"),
               str(APP / "App" / "hp_ui" / "hp_text.c"),
               str(APP / "App" / "app_config.c"),
               str(COMMON / "crc.c"),
               str(APP / "App" / "hp_ui" / "hp_digits.c"),
               str(APP / "App" / "safety.c"),
               str(APP / "App" / "controller.c"),
               str(APP / "Lib" / "fonts" / "kk_fonts.c"),
               str(KKUI / "kk_ui.c"), str(KKUI / "kk_ui_anim.c"),
               str(KKUI / "kk_ui_dialog.c"), str(KKUI / "kk_ui_draw.c"),
               str(KKUI / "kk_ui_home.c"), str(KKUI / "kk_ui_menu.c"),
               str(KKUI / "kk_ui_nav.c"), str(KKUI / "kk_ui_page.c"),
               "-o", str(exe)]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            print("编译失败:", file=sys.stderr)
            print(proc.stderr[:3000], file=sys.stderr)
            return 1

        out = subprocess.run([str(exe)], capture_output=True, text=True)

    print(out.stdout)
    if out.returncode != 0:
        print("配置校验失败 —— KK_UI_Init() 返回错误,真机上会黑屏",
              file=sys.stderr)
        if out.stderr:
            print(out.stderr[:1000], file=sys.stderr)
        return 1

    # 解析帧像素数,确认绘制真的产生了内容
    frame = None
    for line in out.stdout.splitlines():
        if line.startswith("FRAME "):
            frame = int(line.split()[1])

    if frame is None or frame == 0:
        print("首帧没有任何像素 —— 界面绘制路径有问题", file=sys.stderr)
        return 1

    print(f"全部通过:配置被 kk_ui 接受,首帧渲染 {frame} 个像素")
    return 0


if __name__ == "__main__":
    sys.exit(main())
