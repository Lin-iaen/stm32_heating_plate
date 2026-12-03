/**
 * drv_uart1.c - USART1 寄存器级驱动。设计依据见 drv_uart1.h。
 *
 * 本文件是全项目**唯一**允许触碰 USART1 寄存器的地方。App 层想发字节
 * 就调 drv_uart1_putc(),想收字节就调 drv_uart1_read()。
 */
#include "drv_uart1.h"

#include "stm32f1_reg.h"

/*
 * 板级时钟:72 MHz APB2,USART1 挂在 APB2 上不分频。
 * 72e6 / 115200 = 625,整数,误差 0。
 */
#define PCLK2_HZ 72000000u

/* ---------------- 接收环形缓冲 ---------------- */

static volatile uint8_t  s_ring[DRV_UART1_RX_RING];
static volatile uint16_t s_ring_head;   /* ISR 写 */
static volatile uint16_t s_ring_tail;   /* 主循环读 */
static volatile uint32_t s_ring_ovf;

/* ---------------- 接收中断 ---------------- */

/*
 * 函数名必须是 USART1_IRQHandler:启动文件里是 weak 符号,这里定义
 * 一个同名的强符号就会覆盖它。名字写错不会报错 —— 中断仍跳到
 * Default_Handler 死循环,表现为"一收数据就卡死"。这类错误很难
 * 从现象反推,所以名字必须与启动文件逐字一致。
 *
 * 中断里只做两件事:读 DR、塞环形缓冲。解析在主循环做。
 */
void USART1_IRQHandler(void)
{
    uint32_t sr = USART1->SR;

    /*
     * 溢出处理:ORE 置位时 RXNE 也会被清,必须"读 SR 再读 DR"才能
     * 清掉 ORE。只读 DR 不清 ORE 的话,后续字节会一直丢。
     */
    if (sr & (USART_SR_ORE | USART_SR_RXNE)) {
        uint8_t b = (uint8_t)(USART1->DR & 0xFFu);
        if (sr & USART_SR_ORE) {
            s_ring_ovf++;
            return;     /* 这一字节内容已不可信,丢弃 */
        }
        {
            uint16_t next = (uint16_t)((s_ring_head + 1u) % DRV_UART1_RX_RING);
            if (next != s_ring_tail) {
                s_ring[s_ring_head] = b;
                s_ring_head = next;
            } else {
                s_ring_ovf++;   /* 缓冲满,丢新字节 */
            }
        }
    }
}

/* ---------------- 对外接口 ---------------- */

void drv_uart1_init(void)
{
    /*
     * ============ 这里的顺序刻意与 bootloader 逐行对齐 ============
     *
     * 见 drv_uart1.h 的说明:app 只能收到 0xAA 乱码那次,根因就是
     * 初始化顺序与残留标志。所以这里不做重排。
     */
    RCC->APB2ENR |= RCC_APB2ENR_IOPAEN | RCC_APB2ENR_USART1EN;

    /*
     * PA9 = 复用推挽 50MHz(CNF=10, MODE=11 → nibble 0xB)
     * PA10 = 浮空输入   (CNF=01, MODE=00 → nibble 0x4)
     *
     * 网表里 BT_RX / BT_TX 是**从蓝牙模块视角**命名的:
     * BT_RX 接 MCU 的 TX(PA9),BT_TX 接 MCU 的 RX(PA10)。
     * 接反了不损坏,只是完全收不到数据。
     *
     * PA9/PA10 在 CRH 的位 4..11;heater 的 PA8 用位 0..3。
     * 都是读-改-写,互不覆盖,顺序无关。
     */
    {
        uint32_t crh = GPIOA->CRH;
        crh &= ~((0xFu << 4) | (0xFu << 8));
        crh |=  (0xBu << 4);
        crh |=  (0x4u << 8);
        GPIOA->CRH = crh;
    }

    /* 先关掉 USART,改配置期间不让它工作 */
    USART1->CR1 = 0;
    USART1->CR2 = 0;
    USART1->CR3 = 0;

    /*
     * 清掉残留标志。
     *
     * RXNE/ORE/IDLE 不会因为软件复位而清零。从 bootloader 跳过来时,
     * 那边刚收完最后一帧 OTA 命令,标志很可能还带着。带着脏标志使能
     * 中断,ISR 会立刻读到假字节,破坏第一帧同步。清除序列是
     * "读 SR,再读 DR"(F1 参考手册要求)。
     */
    (void)USART1->SR;
    (void)USART1->DR;

    USART1->BRR = PCLK2_HZ / DRV_UART1_BAUD;

    s_ring_head = 0u;
    s_ring_tail = 0u;

    USART1->CR1 = USART_CR1_UE | USART_CR1_TE | USART_CR1_RE | USART_CR1_RXNEIE;
    NVIC_EnableIRQ(USART1_IRQn);
}

bool drv_uart1_read(uint8_t *out)
{
    if (s_ring_tail == s_ring_head) return false;
    *out = s_ring[s_ring_tail];
    s_ring_tail = (uint16_t)((s_ring_tail + 1u) % DRV_UART1_RX_RING);
    return true;
}

void drv_uart1_putc(uint8_t c)
{
    /* 等 TXE(发送数据寄存器空)再写。
     * guard 是防死锁:发送器没使能或时钟没开时 SR 永远不置 TXE,
     * 没有 guard 就会卡在这里且看门狗也救不回(喂狗在别的路径)。 */
    uint32_t guard = 200000u;
    while ((USART1->SR & USART_SR_TXE) == 0u) {
        if (--guard == 0u) return;
    }
    USART1->DR = c;
}

uint32_t drv_uart1_overflow_count(void)
{
    return s_ring_ovf;
}
