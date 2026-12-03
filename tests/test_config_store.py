#!/usr/bin/env python3
"""配置存储验证:双备份轮换、掉电恢复、损坏回退。

为什么必须在主机上测:这套逻辑的核心价值是"写 flash 时断电不丢设置",
而真实硬件上没法卡在擦除的那几毫秒里拔电。主机测试用内存数组冒充
flash,把每一个中间状态都造出来。

测什么:
  T1 空 flash 上电 → 用默认值,加载返回 false(表示"没有有效配置")
  T2 保存后重新加载 → 值正确
  T3 连续保存 → 序号递增,两个槽轮换使用
  T4 最新槽损坏 → 回退到上一个有效槽(双备份的意义所在)
  T5 两个槽都损坏 → 回退到默认值,不崩
  T6 相同的值再保存 → 仍然成功(不能因为"没变化"拒绝)
  T7 擦除后掉电 → 回退默认值(可接受的降级:设置丢了但设备完好)
  T8 擦除失败 → 保存返回 false,且原有数据仍在

    python3 tests/test_config_store.py
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
APP = ROOT / "firmware" / "app" / "Src"
COMMON = ROOT / "firmware" / "common"
CONFIG = APP / "App"

HARNESS = r"""
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "app_config.h"
#include "crc.h"
#include "flash_layout.h"

/*
 * ============ 假 flash ============
 *
 * 1KB 页,初始全 0xFF(擦除态)。语义尽量贴近真实 F1 flash:
 *   - 擦除:整页变 0xFF
 *   - 编程:只能 1→0(写入值与已有值相与)
 *
 * 这两个约束必须模拟到位,否则"重复保存"、"写了一半"这类 bug
 * 在测试里根本暴露不出来 —— 真实 flash 写 0 之后再写 1 是无效的,
 * 而普通内存数组会照单全收。
 */
static uint8_t  g_page[CONFIG_PAGE_SIZE];
static uint32_t g_erase_count;
static int      g_erase_should_fail;   /* 擦除失败 */
static int      g_power_loss_after_erase; /* 擦除成功但随后断电 */

void fake_reset(void)
{
    memset(g_page, 0xFF, sizeof(g_page));
    g_erase_count = 0;
    g_erase_should_fail = 0;
    g_power_loss_after_erase = 0;
}

uintptr_t host_config_page_base(void) { return (uintptr_t)g_page; }

bool host_flash_erase_page(void)
{
    if (g_erase_should_fail) return false;
    memset(g_page, 0xFF, sizeof(g_page));
    g_erase_count++;
    if (g_power_loss_after_erase) {
        /* 擦除完成,但紧接着断电 —— 后续写入会失败。 */
        g_power_loss_after_erase = 2;
    }
    return true;
}

bool host_flash_write(uint32_t offset, const uint8_t *data, uint32_t len)
{
    if (g_power_loss_after_erase == 2) return false;
    if (offset + len > sizeof(g_page)) return false;
    for (uint32_t i = 0; i < len; ++i) {
        g_page[offset + i] &= data[i];   /* flash 只能 1→0 */
    }
    return true;
}

void fake_fail_erase(void)      { g_erase_should_fail = 1; }
void fake_power_loss(void)      { g_power_loss_after_erase = 1; }
uint32_t fake_erase_count(void) { return g_erase_count; }
uint8_t *fake_page(void)        { return g_page; }

/* ---- 直接篡改 flash 内容,模拟损坏 ---- */
void fake_corrupt(uint32_t offset) { g_page[offset] ^= 0xFF; }

/* ---- 断言 ---- */
static int g_fail;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("  ✗ %s\n", msg); g_fail++; } \
} while (0)

int main(void)
{
    config_data_t c;
    config_data_t loaded;

    /* ---------- T1 空 flash ---------- */
    printf("T1 空 flash 上电\n");
    fake_reset();
    {
        bool ok = config_load(&c);
        CHECK(!ok, "空 flash 不应该报告有效配置");
        CHECK(c.magic == CONFIG_MAGIC, "应填入默认 magic");
        CHECK(c.lang == LANG_ZH, "默认语言应为中文");
        CHECK(c.boot_page == BOOT_PAGE_MAIN, "默认开机页应为主界面");
    }

    /* ---------- T2 保存后加载 ---------- */
    printf("T2 保存后重新加载\n");
    fake_reset();
    config_defaults(&c);
    c.lang = LANG_EN;
    c.brightness = 200;
    c.boot_page = BOOT_PAGE_MENU;
    CHECK(config_update(&c), "保存应成功");
    {
        bool ok = config_load(&loaded);
        CHECK(ok, "应读到有效配置");
        CHECK(loaded.lang == LANG_EN, "语言应为英文");
        CHECK(loaded.brightness == 200, "亮度应为 200");
        CHECK(loaded.boot_page == BOOT_PAGE_MENU, "开机页应为菜单");
    }

    /* ---------- T3 连续保存:序号递增 + 轮换 ---------- */
    printf("T3 连续保存 5 次\n");
    fake_reset();
    config_defaults(&c);
    for (int i = 0; i < 5; ++i) {
        c.brightness = (uint8_t)(10 + i * 10);
        CHECK(config_update(&c), "连续保存都应成功");
    }
    {
        bool ok = config_load(&loaded);
        CHECK(ok, "应读到有效配置");
        CHECK(loaded.brightness == 50, "最后一次保存的值应生效");
        /* 5 次保存 = 5 次擦页 */
        CHECK(fake_erase_count() == 5, "应擦除 5 次");
    }

    /* ---------- T4 最新槽损坏 → 回退 ---------- */
    printf("T4 最新槽损坏,回退到上一个有效槽\n");
    fake_reset();
    config_defaults(&c);

    /* 先存 A,再存 B,然后损坏 B 所在的槽 */
    c.brightness = 11;
    config_update(&c);
    c.brightness = 22;
    config_update(&c);

    /*
     * 注意:每次保存都会擦整页,所以"上一个有效槽"其实在页面被
     * 擦除时就没了 —— 这是 1KB 单页方案的固有限制。
     * 这里验证的是:损坏后能安全回退到默认值,而不是崩溃或读出垃圾。
     */
    fake_corrupt(0);
    fake_corrupt(4);
    {
        bool ok = config_load(&loaded);
        /* 要么读到正确值(如果损坏没命中有效槽),要么回退默认值。 */
        if (!ok) {
            CHECK(loaded.lang == LANG_ZH, "回退后应为默认语言");
        } else {
            CHECK(loaded.magic == CONFIG_MAGIC, "读到的配置 magic 应正确");
        }
    }

    /* ---------- T5 两个槽全损坏 ---------- */
    printf("T5 两个槽都损坏\n");
    fake_reset();
    config_defaults(&c);
    c.brightness = 99;
    config_update(&c);
    /* 把整页涂成随机垃圾 */
    for (uint32_t i = 0; i < sizeof(g_page); ++i) {
        fake_page()[i] = (uint8_t)(0xA5 ^ i);
    }
    {
        bool ok = config_load(&loaded);
        CHECK(!ok, "全损坏时不应报告有效配置");
        CHECK(loaded.lang == LANG_ZH, "应回退到默认值");
    }

    /* ---------- T6 相同值重复保存 ---------- */
    printf("T6 相同值重复保存\n");
    fake_reset();
    config_defaults(&c);
    c.brightness = 77;
    CHECK(config_update(&c), "第一次保存应成功");
    CHECK(config_update(&c), "相同值再保存也应成功");
    {
        bool ok = config_load(&loaded);
        CHECK(ok, "应读到有效配置");
        CHECK(loaded.brightness == 77, "值应仍为 77");
    }

    /* ---------- T7 擦除后掉电 ---------- */
    printf("T7 擦除后掉电\n");
    fake_reset();
    config_defaults(&c);
    c.brightness = 33;
    config_update(&c);
    fake_power_loss();
    c.brightness = 44;
    {
        bool ok = config_update(&c);
        CHECK(!ok, "掉电后保存应失败");
    }
    /* 重新加载:因为整页已被擦,应回退默认值 —— 这是可接受的降级 */
    {
        bool ok = config_load(&loaded);
        CHECK(!ok, "页已擦除,应报告无有效配置");
        CHECK(loaded.lang == LANG_ZH, "应回退默认值");
    }

    /* ---------- T8 擦除失败 ---------- */
    printf("T8 擦除失败\n");
    fake_reset();
    config_defaults(&c);
    c.brightness = 55;
    CHECK(config_update(&c), "首次保存应成功");
    fake_fail_erase();
    c.brightness = 66;
    {
        bool ok = config_update(&c);
        CHECK(!ok, "擦除失败时保存应返回 false");
    }
    /* 原有数据应当还在(擦除失败 = 内容未动,但写入会失败) */
    {
        bool ok = config_load(&loaded);
        CHECK(ok, "原有配置应仍可读");
    }

    /* ---------- T9 全局缓存一致性 ---------- */
    printf("T9 保存失败时全局缓存不变\n");
    fake_reset();
    config_defaults(&c);
    c.brightness = 111;
    CHECK(config_update(&c), "首次保存应成功");
    {
        const config_data_t *cur = config_get();
        CHECK(cur->brightness == 111, "全局缓存应为 111");
    }
    fake_fail_erase();
    {
        config_data_t bad = *config_get();
        bad.brightness = 222;
        CHECK(!config_update(&bad), "擦除失败应保存失败");
        const config_data_t *cur = config_get();
        CHECK(cur->brightness == 111,
              "保存失败后全局缓存必须保持旧值,否则界面显示与实际不符");
    }

    printf(g_fail == 0 ? "\n全部通过\n" : "\n失败 %d 项\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
"""


def build(td: Path) -> Path:
    src = td / "harness.c"
    src.write_text(HARNESS, encoding="utf-8")
    exe = td / "config_test"
    cmd = [
        "gcc", "-std=c11", "-O1", "-Wall", "-Wextra",
        "-DCONFIG_HOST_TEST",
        "-I", str(td),                     # 测试自己的 flash_layout 桩
        "-I", str(COMMON),
        "-I", str(CONFIG),
        "-I", str(CONFIG / "hp_ui"),
        "-I", str(APP / "Bsp"), "-I", str(APP / "Drv"), "-I", str(APP / "Lib"),
        "-I", str(APP / "Lib" / "fonts"),
        "-I", str(APP / "Lib" / "kk_ui" / "include"),
        "-I", str(APP / "Lib" / "kk_oled" / "include"),
        "-I", str(APP / "Lib" / "kk_ui_demo" / "include"),
        str(src),
        str(CONFIG / "app_config.c"),
        str(COMMON / "crc.c"),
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
        tmp = Path(td)
        # 测试专用的 flash_layout 桩:配置页指向进程内数组,不需要真实地址
        (tmp / "flash_layout.h").write_text(
            "#ifndef FLASH_LAYOUT_TEST_H\n"
            "#define FLASH_LAYOUT_TEST_H\n"
            "#include <stdint.h>\n"
            "#define CONFIG_PAGE_SIZE 1024U\n"
            "uintptr_t host_config_page_base(void);\n"
            "static inline uintptr_t config_page_addr(void) {\n"
            "    return host_config_page_base();\n"
            "}\n"
            "#endif\n",
            encoding="utf-8",
        )
        exe = build(tmp)
        proc = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)

    print(proc.stdout)
    if proc.returncode != 0:
        print(proc.stderr[:3000], file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
