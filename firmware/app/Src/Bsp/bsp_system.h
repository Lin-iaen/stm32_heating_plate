/**
 * bsp_system.h - 系统级板级初始化:时钟、SysTick、看门狗、心跳与诊断输出。
 *
 * ===================== 为什么这些不在 main.c 里 =====================
 *
 * main.c 的职责应该是"按顺序编排各模块",而不是自己写 RCC 的 PLL 配置。
 * 拆开的直接理由有三个:
 *
 *   1. 时钟树的寄存器序列有 12 处写,混在 main() 旁边时没人看得出
 *      哪几行是"必须这个顺序"、哪几行可以挪。单独成文件才能把它们
 *      和注释放一起。
 *   2. IWDG 是安全兜底,它的启动时机和喂狗函数是本模块的不变式,
 *      散在 main.c 里容易被后来的改动破坏(比如把喂狗挪到某个可能
 *      阻塞的调用之后)。
 *   3. console_* / cycles_* 原本只有声明没有实现,打开自检或 metrics
 *      就链接失败。放在这里正好补齐,因为它们本质都是"系统级"服务。
 *
 * ===================== 启动顺序的不变式 =====================
 *
 *   bsp_system_clock_init()   由 SystemInit() 调用,在任何 C 代码之前
 *   bsp_system_watchdog_start() 必须早于任何可能挂死的初始化
 *
 * 见 main() 里的注释:顺序是有意的,不能调换。
 */
#ifndef BSP_SYSTEM_H
#define BSP_SYSTEM_H

#include <stdint.h>

/**
 * 配置 72 MHz 时钟(HSE 8 MHz × 9)并把向量表搬到 app 镜像,
 * 同时启动 1 ms SysTick。
 *
 * 只能由启动文件调用的 SystemInit() 调用一次。与 bootloader 用同一棵
 * 时钟树 —— 波特率不一致曾是原项目 OTA 失败的根因。
 */
void bsp_system_clock_init(void);

/** 置 PA8 之外的最低安全态:启动 IWDG(~1 s)并立即重装。 */
void bsp_system_watchdog_start(void);

/** 喂狗。必须在主循环每个出口都调用。 */
void bsp_system_watchdog_feed(void);

/**
 * PC13 心跳:每 2 秒两次短闪,与 bootloader 和诊断固件的节奏一致,
 * 便于"设备还活着"和"卡在启动里"这两种情况在肉眼上区分开。
 */
void bsp_system_heartbeat(uint32_t now_ms);

/* ================= 诊断输出(仅自检 / metrics 用) ================= */

/**
 * Raw ASCII on the console UART (USART1).
 *
 * 只在 bring-up 自检里用,那时还没有任何主机会话;二进制协议帧仍然
 * 只由 uart_proto_send() 产生,两者不会混在一条链路上同时说话。
 */
void console_puts(const char *text);

/** Unsigned decimal, for the bring-up report. */
void console_put_u32(uint32_t value);

/** Two-digit uppercase hex, for the I2C address scan. */
void console_put_hex8(uint8_t value);

/* ================= 周期计数器(DWT) ================= */

/*
 * 用 DWT->CYCCNT(72 MHz 核心时钟)而不是 g_ticks:一整帧 I2C 传输
 * 约 24 ms,1 ms 的 tick 分辨率会给每次读数带来 ±4% 误差;CYCCNT
 * 是 13.9 ns,把这个误差变成噪声。
 */
void     cycles_init(void);
uint32_t cycles_now(void);

#endif /* BSP_SYSTEM_H */
