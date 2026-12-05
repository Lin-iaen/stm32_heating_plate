#!/usr/bin/env python3
"""生成主界面用的大号数字字模(20×32,XBM 格式,列优先)。

原版用 20×32 位图显示温度数字,本项目用同样的尺寸复刻那个视觉效果。
XBM 的位序是"字节内低位在左",这与 SSD1306 的页寻址一致,
OLED_DrawXBM() 直接接受这种格式。

为什么要自己生成而不是找现成字体:20×32 是原版的具体尺寸,
换别的字号会让界面看起来完全不一样。而且这个尺寸在 128×32 上
正好放 3 位数字(3×20 + 间距)。不追求字形美观,只要求
32 行高度下笔画足够粗、在小屏上一眼能读。

    python3 tools/gen_digits.py > firmware/app/Src/hp_ui/hp_digits.c
"""
import sys

W, H = 20, 32

# 5×7 点阵字形放大到 20×32:每个原始点放大到 3×4 像素,
# 留 2 像素边距。这样笔画粗细均匀,在该尺寸下清晰。
GLYPHS = {
    "0": ["01110",
          "10001",
          "10001",
          "10001",
          "10001",
          "10001",
          "01110"],
    "1": ["00100",
          "01100",
          "00100",
          "00100",
          "00100",
          "00100",
          "01110"],
    "2": ["01110",
          "10001",
          "00001",
          "00010",
          "00100",
          "01000",
          "11111"],
    "3": ["11111",
          "00010",
          "00100",
          "00010",
          "00001",
          "10001",
          "01110"],
    "4": ["00010",
          "00110",
          "01010",
          "10010",
          "11111",
          "00010",
          "00010"],
    "5": ["11111",
          "10000",
          "11110",
          "00001",
          "00001",
          "10001",
          "01110"],
    "6": ["00110",
          "01000",
          "10000",
          "11110",
          "10001",
          "10001",
          "01110"],
    "7": ["11111",
          "00001",
          "00010",
          "00100",
          "01000",
          "01000",
          "01000"],
    "8": ["01110",
          "10001",
          "10001",
          "01110",
          "10001",
          "10001",
          "01110"],
    "9": ["01110",
          "10001",
          "10001",
          "01111",
          "00001",
          "00010",
          "01100"],
}

# 度符号(小,放在温度数字后):一个 8×8 的圈,占 12×32 的右上方。
DEGREE = ["0110",
          "1001",
          "1001",
          "0110"]


def to_bitmap(rows: list[str]) -> list[int]:
    """把字符行(rows[y][x])转成 XBM 列优先字节。

    放大倍数写死成 3×4,不是算出来的。
    按 "可用空间 / 字形点数" 去算会得到 2×4 —— 因为 5 点宽的字形
    除以 20 得 4,再给边距就只剩 2。那样笔画横 2 竖 4,比例失调,
    在小屏上看起来又瘦又高。

    5×7 的字形按 3×4 放大占 15×28,在 20×32 里居中后四周各有
    2 像素余量,笔画 3 像素粗。实测这样在 128×32 的屏上
    一眼就能读出来。
    """
    glyph_h = len(rows)
    glyph_w = len(rows[0])
    scale_x, scale_y = 3, 4

    off_x = (W - glyph_w * scale_x) // 2
    off_y = (H - glyph_h * scale_y) // 2

    pixels = [[0] * W for _ in range(H)]
    for gy, row in enumerate(rows):
        for gx, ch in enumerate(row):
            if ch != "1":
                continue
            for dy in range(scale_y):
                for dx in range(scale_x):
                    py = off_y + gy * scale_y + dy
                    px = off_x + gx * scale_x + dx
                    if 0 <= py < H and 0 <= px < W:
                        pixels[py][px] = 1

    # XBM 行优先:每行 (W+7)//8 字节,字节内低位在左。
    #
    # 必须与 OLED_DrawXBM() 的实现一致 —— 它按
    #   stride = (width + 7) / 8
    #   index  = y * stride + (x >> 3)
    # 取位。20 宽时 stride = 3,所以每个字模 32*3 = 96 字节。
    #
    # 这里曾经输出的是"列优先(每列 (H+7)//8 字节,共 20*4 = 80 字节)",
    # 注释还写着"与 SSD1306 页寻址一致,可由 OLED_DrawXBM() 直接绘制"——
    # 但那个假设是错的:OLED_DrawXBM 读的是行优先。后果是屏幕上两个
    # 数字被画成无法辨认的乱码,而且 80 字节的数组会被按行优先读到
    # 96 字节,越界读进下一张字模。
    stride = (W + 7) // 8
    out = []
    for y in range(H):
        for byte_i in range(stride):
            b = 0
            for bit in range(8):
                x = byte_i * 8 + bit
                if x < W and pixels[y][x]:
                    b |= (1 << bit)
            out.append(b)
    return out


def emit(name: str, data: list[int]) -> str:
    lines = [f"const uint8_t {name}[{len(data)}] = {{"]
    for i in range(0, len(data), 16):
        chunk = ", ".join(f"0x{b:02X}" for b in data[i:i + 16])
        lines.append("    " + chunk + ",")
    lines.append("};")
    return "\n".join(lines)


def main() -> None:
    print("/*")
    print(" * hp_digits.c - 主界面大号数字字模,自动生成,勿手改。")
    print(" *")
    print(" * 生成命令: python3 tools/gen_digits.py")
    print(" *")
    print(f" * 尺寸 {W}×{H} XBM(行优先,字节内低位在左),")
    print(" * 格式与 OLED_DrawXBM() 一致:stride=(W+7)/8,index=y*stride+(x>>3)。")
    print(" *")
    print(" * 尺寸选 20×32 是照原版界面的度量,不是随便取的:")
    print(" * 128 宽放 3 位数字(3×22=66)后还剩 60 像素给状态区,")
    print(" * 正好放两行 14px 文字。")
    print(" */")
    print('#include "hp_digits.h"')
    print()
    for ch in "0123456789":
        data = to_bitmap(GLYPHS[ch])
        print(emit(f"hp_digit_{ch}", data))
        print()
    print("/* 数字位图的索引表:下标 0..9 对应字符 '0'..'9' */")
    print("const uint8_t *const hp_digits[10] = {")
    print("    " + ", ".join(f"hp_digit_{c}" for c in "0123456789"),
          "};")


if __name__ == "__main__":
    main()
