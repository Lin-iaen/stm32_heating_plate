/**
 * drv_uart1.h - USART1 寄存器级驱动(PA9 = TX,PA10 = RX)。
 *
 * ===================== 为什么单独一层 =====================
 *
 * 这个文件里只有"读/写 USART1 的寄存器"这一件事:开时钟、配 GPIO、
 * 设波特率、开中断、中断里把字节搬进环形缓冲、发送时等 TXE。
 *
 * 它不认识帧、不认识 CRC、不认识命令码。那些在 App/uart_proto.c。
 *
 * 这样拆的直接收益是:App 层是**可主机测试**的 —— tests/test_ota_entry.py
 * 能把真实解析器编译到 PC 上跑,因为它不再拉扯任何寄存器。拆分之前
 * 一到测试就要伪造 USART 寄存器行为,写出来的桩会在 RXNE 上死循环
 * (DR 是普通内存,读多少次都还置位),真正的 bug 反而测不到。
 *
 * ===================== 初始化顺序是被硬件钉死的 =====================
 *
 * drv_uart1_init() 的语句顺序刻意与 bootloader 的 bl_usart1_init 逐行
 * 对齐,不做任何"更优雅"的重排:
 *
 *   开时钟 → 配 GPIO → CR1/CR2/CR3 清零 → 读 SR 再读 DR 清残留标志
 *   → 写 BRR → 最后一次性使能 → 开 NVIC
 *
 * 实测教训:app 与 bootloader 用同一个 BLE 模块、同一个波特率,
 * bootloader 能正常 OTA,app 却只收到 0xAA 乱码,最后发现差异就在
 * 初始化顺序与残留标志的清理上。任何一步看起来多余,都是用一次
 * 调试换来的。
 */
#ifndef DRV_UART1_H
#define DRV_UART1_H

#include <stdbool.h>
#include <stdint.h>

/** 波特率。与 bootloader 一致,换速率要两边同时改。 */
#define DRV_UART1_BAUD 115200u

/**
 * 接收环形缓冲大小。
 *
 * 主循环最坏阻塞约 20 ms(OLED 整帧 I2C),115200 下约 230 字节。
 * 512 留一倍余量。溢出时丢新字节并计数,而不是覆盖旧数据 ——
 * 覆盖会让帧错位,丢新字节至少能保证帧边界的真假可辨。
 */
#define DRV_UART1_RX_RING 512u

/**
 * 配置 PA9/PA10 并把 USART1 拉到 115200 8N1,开 RXNE 中断。
 *
 * 必须是自上电后第一次触碰 USART1 的调用。重复调用会清空接收缓冲。
 */
void drv_uart1_init(void);

/**
 * 从接收环形缓冲取一个字节。
 *
 * @param out 取到的字节
 * @return true 表示取到;false 表示缓冲已空
 *
 * 这是驱动对上层唯一的数据出口。缓冲由中断填充,所以调用者可以在
 * 任意慢的循环里取,不会因为 OLED 传输阻塞而丢字节。
 */
bool drv_uart1_read(uint8_t *out);

/** 发送一个字节。等 TXE,带超时 guard —— 发送器没使能时不会死锁。 */
void drv_uart1_putc(uint8_t byte);

/** 环形缓冲因满或 ORE 溢出而丢弃的字节累计数(长期应为 0)。 */
uint32_t drv_uart1_overflow_count(void);

#endif /* DRV_UART1_H */
