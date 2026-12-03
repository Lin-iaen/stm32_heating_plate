#!/usr/bin/env python3
"""验证 app 侧串口协议解析与 OTA 入口链路。

背景:第一版固件漏掉了 app 侧 OTA 入口,固件烧进去后无法再通过蓝牙
更新,只能拆机接 SWD 才救回来。bootloader 的防变砖设计本身是好的,
缺的是"app 主动置标志复位"这一环 —— 它是 OTA 链路的最后一环。

本测试编译**生产版的 uart_proto.c**,直接驱动它的纯解析接口
uart_proto_feed(),验证:

  1. 正常帧能解析,长度/命令正确
  2. CRC 错误帧被拒绝
  3. 帧前有垃圾字节、AA AA 55 这类前缀时能重新同步
  4. 长度为 0 的帧(边界情况)能解析
  5. 长度超限的帧被丢弃且不破坏后续帧
  6. split / 逐字节喂入同样正确(覆盖跨 poll 的连续性)

ot 层面另做静态检查:ota.c 的复位路径、main.c 是否真的接了串口。

    python3 tests/test_ota_entry.py
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
APP = ROOT / "firmware" / "app" / "Src"
COMMON = ROOT / "firmware" / "common"

# 桩:解析层不碰寄存器,但要链接 uart_proto.c 的其余部分(init/send),
# 所以仍需寄存器符号。这里让 TXE 常为 1,RXNE 常为 0 —— 解析测试走
# uart_proto_feed(),不经过 poll,所以桩不需要真的排队字节。
SHIM_REG_H = r"""
#ifndef STM32F1_REG_H
#define STM32F1_REG_H
#include <stdint.h>

typedef struct {
    volatile uint32_t SR;
    volatile uint32_t DR;
    volatile uint32_t BRR;
    volatile uint32_t CR1;
    volatile uint32_t CR2;
    volatile uint32_t CR3;
} USART_Stub;

typedef struct { volatile uint32_t CRH; } GPIO_Stub;
typedef struct { volatile uint32_t APB2ENR; } RCC_Stub;

extern USART_Stub g_usart;
extern GPIO_Stub  g_gpioa;
extern RCC_Stub   g_rcc;

#define USART1  (&g_usart)
#define GPIOA   (&g_gpioa)
#define RCC     (&g_rcc)

#define USART_SR_RXNE (1U << 5)
#define USART_SR_TXE  (1U << 7)
#define USART_CR1_UE  (1U << 13)
#define USART_CR1_TE  (1U << 3)
#define USART_CR1_RE  (1U << 2)
#define RCC_APB2ENR_IOPAEN   (1U << 2)
#define RCC_APB2ENR_USART1EN (1U << 14)
#define USART_SR_ORE  (1U << 3)
#define USART_CR1_RXNEIE (1U << 5)

#define USART1_IRQn 37
#define NVIC_EnableIRQ(irq)  ((void)(irq))
#define NVIC_SystemReset()   ((void)0)

#endif
"""

HARNESS = r"""
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "stm32f1_reg.h"
#include "protocol.h"
#include "crc.h"
#include "uart_proto.h"

USART_Stub g_usart;
GPIO_Stub  g_gpioa;
RCC_Stub   g_rcc;

/*
 * 驱动层桩。
 *
 * 解析器现在完全不碰寄存器(寄存器操作在 Drv/drv_uart1.c),所以这里
 * 只需要提供三个符号,环 形缓冲用内存数组冒充。这正是分层的收益:
 * App 层可以在 PC 上编译,测试直接驱动真实的解析状态机。
 */
bool drv_uart1_read(uint8_t *out) { (void)out; return false; }
void drv_uart1_putc(uint8_t c) { (void)c; }
uint32_t drv_uart1_overflow_count(void) { return 0u; }
void drv_uart1_init(void) { }
void drv_system_reset(void) { }

/* ---- OTA 桩 ---- */
static uint32_t g_ota_calls;
static uint32_t g_ota_last_len;
static uint32_t g_ota_max = 51u * 1024u;

void hp_ota_request(void) { g_ota_calls++; }
bool hp_ota_handle_start(uint32_t total_len)
{
    g_ota_calls++;
    g_ota_last_len = total_len;
    if (total_len == 0u || total_len > g_ota_max) return false;
    return true;
}
uint32_t hp_ota_max_image_size(void) { return g_ota_max; }

/* ---- 帧构造 ---- */
static int build(uint8_t *out, uint8_t cmd, const uint8_t *pl, uint16_t len)
{
    static uint8_t crcbuf[1100];
    uint16_t crc;
    uint16_t i;
    int n = 0;

    crcbuf[0] = cmd;
    crcbuf[1] = (uint8_t)(len >> 8);
    crcbuf[2] = (uint8_t)(len & 0xFFu);
    for (i = 0; i < len; ++i) crcbuf[3u + i] = pl[i];
    crc = crc16_modbus(crcbuf, (uint32_t)(3u + len));

    out[n++] = PROTO_SOF0;
    out[n++] = PROTO_SOF1;
    for (i = 0; i < (uint16_t)(3u + len); ++i) out[n++] = crcbuf[i];
    out[n++] = (uint8_t)(crc >> 8);
    out[n++] = (uint8_t)(crc & 0xFFu);
    return n;
}

/* 逐字节喂入,返回凑齐的帧数;最后一帧写入 *last */
static int feed_bytes(const uint8_t *d, int n, uart_proto_frame_t *last)
{
    int frames = 0;
    for (int i = 0; i < n; ++i) {
        if (uart_proto_feed(d[i]) == UART_EV_FRAME) {
            frames++;
            if (last) *last = *uart_proto_last_frame();
        }
    }
    return frames;
}

static uint32_t be32(uint32_t v)
{
    return ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8) |
           ((v >> 8) & 0xFF00u) | ((v >> 24) & 0xFFu);
}

int main(void)
{
    int fails = 0;
    uint8_t frame[1200];
    int n;
    uart_proto_frame_t f;

    g_usart.SR = USART_SR_TXE;   /* 发送侧常就绪,RXNE=0 */

    /* ---- 1. 正常帧:命令与负载 ---- */
    uart_proto_reset();
    {
        uint8_t pl[4] = {0x00, 0x00, 0x87, 0x74};   /* 34676 大端 */
        n = build(frame, APP_OTA_START, pl, 4);
        memset(&f, 0, sizeof(f));
        int got = feed_bytes(frame, n, &f);
        printf("T1 正常帧: frames=%d cmd=0x%02X len=%u\n",
               got, f.cmd, (unsigned)f.len);
        if (got != 1) { printf("  FAIL 应解析出 1 帧\n"); fails++; }
        if (f.cmd != APP_OTA_START) { printf("  FAIL 命令错\n"); fails++; }
        if (f.len != 4u) { printf("  FAIL 长度错\n"); fails++; }
        if (!f.payload || memcmp(f.payload, pl, 4) != 0) {
            printf("  FAIL 负载错\n"); fails++;
        }
    }

    /* ---- 2. CRC 错误:必须拒绝 ---- */
    uart_proto_reset();
    {
        uint32_t before = uart_proto_stats()->crc_errors;
        n = build(frame, APP_PING, NULL, 0);
        frame[n - 1] ^= 0xFFu;
        int got = feed_bytes(frame, n, &f);
        uint32_t after = uart_proto_stats()->crc_errors;
        printf("T2 坏CRC: frames=%d crc_errors +=%u\n",
               got, (unsigned)(after - before));
        if (got != 0) { printf("  FAIL 坏 CRC 竟被接受\n"); fails++; }
        if (after == before) { printf("  FAIL 没计数\n"); fails++; }
    }

    /* ---- 3. 垃圾前缀(不含 AA 55 相邻)后能重新同步 ---- */
    uart_proto_reset();
    {
        uint8_t dirty[1200];
        int k = 0;
        /* 关键:垃圾里不能有 "AA 后紧跟 55",否则那本身就是一个
         * 合法的帧起始(协议没有转义机制),解析器会在那里同步,
         * 随后把真帧的 SOF 当成 CMD 吃掉。那是协议的固有行为,
         * 不是 bug;测"重新同步"必须用不含该模式的垃圾。 */
        dirty[k++] = 0x00;
        dirty[k++] = 0x12;
        dirty[k++] = 0xAA;      /* 假 SOF0,后跟 0x99 而非 0x55 */
        dirty[k++] = 0x99;
        dirty[k++] = 0x34;
        n = build(frame, APP_PING, NULL, 0);
        memcpy(&dirty[k], frame, (size_t)n);
        int got = feed_bytes(dirty, k + n, &f);
        printf("T3 垃圾前缀: frames=%d\n", got);
        if (got < 1) { printf("  FAIL 没能重新同步\n"); fails++; }
    }

    /* ---- 4. 假 SOF1(AA AA 55)之后,下一帧必须能恢复 ---- */
    uart_proto_reset();
    {
        /*
         * "AA AA 55" 是常见的伪帧起始:AA→等SOF1,第二个AA 仍等SOF1,
         * 55 被当成 SOF1 → 误同步进入帧头。随后真帧的 AA 55 被当作
         * CMD/LEN_H,长度 0x55xx 超限 → 丢弃复位。
         *
         * 所以这一帧注定丢失(协议无转义,无法避免)。要验证的是
         * **不会永久卡死**:紧跟其后的完整帧必须正常解析出来。
         */
        uint8_t d[1200];
        int k = 0;
        d[k++] = 0xAA;
        d[k++] = 0xAA;
        d[k++] = 0x55;
        n = build(frame, APP_PING, NULL, 0);
        memcpy(&d[k], frame, (size_t)n);
        int got1 = feed_bytes(d, k + n, &f);

        /* 再喂一整帧,应该恢复 */
        int got2 = feed_bytes(frame, n, &f);
        printf("T4 假SOF1后恢复: 首帧frames=%d 次帧frames=%d\n",
               got1, got2);
        if (got2 != 1) { printf("  FAIL 假 SOF1 后没恢复\n"); fails++; }
    }

    /* ---- 5. len=0 的帧 ---- */
    uart_proto_reset();
    {
        n = build(frame, APP_PING, NULL, 0);
        int got = feed_bytes(frame, n, &f);
        printf("T5 零长帧: frames=%d len=%u\n", got, (unsigned)f.len);
        if (got != 1 || f.len != 0u) { printf("  FAIL\n"); fails++; }
    }

    /* ---- 6. 超限长度被丢弃,后续帧仍能解析 ---- */
    uart_proto_reset();
    {
        uint32_t before = uart_proto_stats()->len_errors;
        /* 手工构造 LEN = 2000 (> 1024) 的帧头 */
        uint8_t bad[5] = {0xAA, 0x55, 0x13, 0x07, 0xD0};
        int got1 = feed_bytes(bad, 5, &f);
        uint32_t after = uart_proto_stats()->len_errors;
        n = build(frame, APP_PING, NULL, 0);
        int got2 = feed_bytes(frame, n, &f);
        printf("T6 超限帧: got1=%d len_errors +=%u 后续frames=%d\n",
               got1, (unsigned)(after - before), got2);
        if (got1 != 0) { printf("  FAIL 超限帧被接受\n"); fails++; }
        if (after == before) { printf("  FAIL 没计数\n"); fails++; }
        if (got2 != 1) { printf("  FAIL 超限帧破坏了同步\n"); fails++; }
    }

    /* ---- 7. 负载边界:1024 字节满载 ---- */
    uart_proto_reset();
    {
        static uint8_t big[1024];
        for (int i = 0; i < 1024; ++i) big[i] = (uint8_t)i;
        n = build(frame, 0x20, big, 1024);
        int got = feed_bytes(frame, n, &f);
        printf("T7 满载: frames=%d len=%u\n", got, (unsigned)f.len);
        if (got != 1 || f.len != 1024u) { printf("  FAIL\n"); fails++; }
        if (f.payload && memcmp(f.payload, big, 1024) != 0) {
            printf("  FAIL 负载内容错\n"); fails++;
        }
    }

    /* ---- 8. 半帧中断后复位,不残留状态 ---- */
    uart_proto_reset();
    {
        n = build(frame, APP_PING, NULL, 0);
        feed_bytes(frame, n / 2, NULL);       /* 只喂一半 */
        uart_proto_reset();
        int got = feed_bytes(frame, n, &f);   /* 重新喂完整帧 */
        printf("T8 半帧后复位: frames=%d\n", got);
        if (got != 1) { printf("  FAIL 残留状态干扰\n"); fails++; }
    }

    printf("\n%s\n", fails ? "有失败" : "全部通过");
    return fails ? 1 : 0;
}
"""


def static_checks() -> list:
    """ota.c 的复位路径与 main.c 的接线(主机上跑不了 NVIC_SystemReset)。"""
    fails = []
    ota_c = (APP / "App" / "app_ota.c").read_text(encoding="utf-8")
    for need, why in [
        ("OTA_MAGIC", "写 bootloader 认的标志"),
        ("drv_bkp_set_flag", "把标志交给 BKP 驱动写入"),
        ("drv_system_reset", "复位进 bootloader"),
    ]:
        if need not in ota_c:
            fails.append(f"ota.c 缺少 {need}({why})")

    # 备份域寄存器操作已下沉到 Drv/drv_bkp.c。断言要跟着代码走,
    # 否则这次分层会把护栏变成"检查一个已经不存在的实现"。
    bkp_c = (APP / "Drv" / "drv_bkp.c").read_text(encoding="utf-8")
    for need, why in [
        ("PWR_CR_DBP", "解除备份域写保护"),
        ("RCC_APB1ENR_BKPEN", "使能 BKP 时钟"),
        ("BKP->DR1", "写 bootloader 认的标志寄存器"),
        ("NVIC_SystemReset", "硬件复位"),
    ]:
        if need not in bkp_c:
            fails.append(f"drv_bkp.c 缺少 {need}({why})")

    main_c = (APP / "Main" / "main.c").read_text(encoding="utf-8")
    if "uart_proto_init" not in main_c:
        fails.append("main.c 没有初始化串口 —— OTA 入口不存在")
    if "uart_proto_poll" not in main_c:
        fails.append("main.c 没有轮询串口 —— 收到命令也不会处理")

    up_c = (APP / "App" / "uart_proto.c").read_text(encoding="utf-8")
    if "APP_OTA_START" not in up_c:
        fails.append("uart_proto.c 不认识 APP_OTA_START")
    if "uart_proto_feed" not in up_c:
        fails.append("uart_proto.c 没有可测试的纯解析接口")

    # ---- 回归:应答帧的 CMD 必须带 0x80 ----
    #
    # 这个 bug 在硬件上花了很久才定位:设备明明处理了命令
    # (SWD 上能看到 frames_ok 增长),主机却一律超时。原因是应答
    # 缺了最高位,fwb 的解析器要求 (cmd & 0x80) 才认。
    # 两边都是合法帧、合法 CRC,所以只能靠对照协议发现。
    # 注意不能只搜 "cmd | 0x80":注释里也写着这句话,会把检查变成
    # 永远通过。这里匹配代码里的实际写法 "cmd | 0x80u)"。
    if "cmd | 0x80u)" not in up_c:
        fails.append("uart_proto.c 的应答 CMD 没有置 0x80 位 —— "
                     "主机会认为不是应答而超时")

    # ---- 回归:必须显式清 CR2/CR3 ----
    #
    # 少了这两行,从 bootloader 跳过来时残留的停止位配置会让接收
    # 全部变成 0xAA 乱码。寄存器操作现在在 Drv/drv_uart1.c。
    uart_drv = (APP / "Drv" / "drv_uart1.c").read_text(encoding="utf-8")
    if "CR2 = 0" not in uart_drv or "CR3 = 0" not in uart_drv:
        fails.append("drv_uart1.c 没有显式清 CR2/CR3")

    # ---- 回归:初始化顺序必须与 bootloader 一致 ----
    #
    # 顺序:开时钟 → 配 GPIO → CR1/CR2/CR3 清零 → 读 SR 再读 DR
    # → 写 BRR → 使能 → NVIC。任何重排都可能让接收变成 0xAA 乱码。
    order = ["RCC->APB2ENR", "GPIOA->CRH", "USART1->CR1 = 0",
             "(void)USART1->SR", "USART1->BRR", "USART1_IRQn"]
    pos = [uart_drv.find(tok) for tok in order]
    if any(p < 0 for p in pos) or pos != sorted(pos):
        fails.append("drv_uart1.c 的 USART1 初始化顺序被改变了 —— "
                     "bootloader 验证过的顺序不能重排")

    # ---- 回归:必须有发送静默延时 ----
    if "UART_TX_SETTLE_MS" not in up_c:
        fails.append("uart_proto.c 没有发送前静默延时(VG6328A 需要)")

    return fails


def main() -> int:
    fails = static_checks()

    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        shim = tmp / "shim"
        shim.mkdir()
        (shim / "stm32f1_reg.h").write_text(SHIM_REG_H, encoding="utf-8")
        (tmp / "harness.c").write_text(HARNESS, encoding="utf-8")
        exe = tmp / "ota_test"

        cmd = ["gcc", "-std=c11", "-O1", "-Wall", "-Wextra",
               "-I", str(shim),
               "-I", str(COMMON), "-I", str(APP), "-I", str(APP / "App"),
               "-I", str(APP / "Drv"), "-I", str(APP / "Lib"),
               "-I", str(APP / "Lib" / "kk_ui" / "include"),
               "-I", str(APP / "Lib" / "kk_oled" / "include"),
               "-I", str(APP / "Lib" / "kk_ui_demo" / "include"),
               str(tmp / "harness.c"),
               str(APP / "App" / "uart_proto.c"),
               str(COMMON / "crc.c"),
               "-o", str(exe)]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            print("编译失败:", file=sys.stderr)
            print(proc.stderr[:4000], file=sys.stderr)
            return 1

        out = subprocess.run([str(exe)], capture_output=True, text=True,
                             timeout=30)

    print(out.stdout)
    if out.returncode != 0:
        fails.append("协议解析测试有失败项")

    if fails:
        print(f"失败 {len(fails)} 项:", file=sys.stderr)
        for f in fails:
            print(f"  ✗ {f}", file=sys.stderr)
        return 1

    print("全部通过:串口协议解析正确,OTA 入口链路完整")
    return 0


if __name__ == "__main__":
    sys.exit(main())
