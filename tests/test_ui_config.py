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
KKUI = APP / "kk_ui" / "src"

HARNESS = r"""
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "hp_ui.h"
#include "kk_ui.h"
#include "kk_oled.h"
#include "kk_ui_font.h"

/* ---- OLED 桩:只需要能接受绘制调用 ---- */
static uint8_t g_fb[32][128];
void OLED_Clear(void) { memset(g_fb, 0, sizeof(g_fb)); }
void OLED_ResetClipWindow(void) {}
void OLED_SetDrawMode(OLED_DrawMode m) { (void)m; }
void OLED_SetBackgroundMode(OLED_BackgroundMode m) { (void)m; }
void OLED_SetFont(const uint8_t *f) { (void)f; }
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
        exe = tmp / "cfg_test"

        # kk_ui 需要宏配置,从 Makefile 里取
        cmd = ["gcc", "-std=c11", "-O1", "-Wall",
               "-I", str(APP), "-I", str(APP / "hp_ui"),
               "-I", str(APP / "sensor"), "-I", str(APP / "control"),
               "-I", str(APP / "kk_ui" / "include"),
               "-I", str(APP / "kk_oled" / "include"),
               "-I", str(APP / "kk_ui_demo" / "include"),
               "-DKK_UI_SCREEN_WIDTH=128", "-DKK_UI_SCREEN_HEIGHT=32",
               "-DOLED_PANEL_WIDTH=128", "-DOLED_PANEL_HEIGHT=32",
               "-DKK_UI_REFRESH_MODE=0", "-DKK_UI_FRAME_INTERVAL_MS=60",
               str(src),
               str(APP / "hp_ui" / "hp_ui.c"),
               str(APP / "hp_ui" / "hp_digits.c"),
               str(APP / "control" / "safety.c"),
               str(APP / "control" / "controller.c"),
               str(APP / "kk_ui_demo" / "src" / "kk_ui_fonts.c"),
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
