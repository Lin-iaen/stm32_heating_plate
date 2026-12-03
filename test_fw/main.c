/* STM32F103C8T6 加热台 —— 最小烧录自检固件
 *
 * 目的：证明"能烧进去 + 芯片能跑 + 引脚焊通了"。
 * 只碰两个外设：
 *   PC13 状态灯（D3 阴极接 PC13，阳极经 R4 1k 上拉到 +3V3，低电平点亮）
 *   PA9  USART1_TX 115200 8N1，每秒发一次 "STM32 OK"
 * 加热（PA8/MOC3041）与风扇（PB0）全程保持复位默认的浮空输入，不会动作。
 */
#include <stdint.h>

/* ---- 寄存器基址 ---- */
#define RCC_BASE      0x40021000UL
#define GPIOA_BASE    0x40010800UL
#define GPIOB_BASE    0x40010C00UL
#define GPIOC_BASE    0x40011000UL
#define USART1_BASE   0x40013800UL

#define RCC_APB2ENR   (*(volatile uint32_t *)(RCC_BASE + 0x18))
#define RCC_CR        (*(volatile uint32_t *)(RCC_BASE + 0x00))
#define RCC_CFGR      (*(volatile uint32_t *)(RCC_BASE + 0x04))

#define GPIOA_CRH     (*(volatile uint32_t *)(GPIOA_BASE + 0x04))
#define GPIOB_CRL     (*(volatile uint32_t *)(GPIOB_BASE + 0x00))
#define GPIOC_CRH     (*(volatile uint32_t *)(GPIOC_BASE + 0x04))
#define GPIOC_ODR     (*(volatile uint32_t *)(GPIOC_BASE + 0x0C))
#define GPIOC_BSRR    (*(volatile uint32_t *)(GPIOC_BASE + 0x10))

#define USART1_SR     (*(volatile uint32_t *)(USART1_BASE + 0x00))
#define USART1_DR     (*(volatile uint32_t *)(USART1_BASE + 0x04))
#define USART1_BRR    (*(volatile uint32_t *)(USART1_BASE + 0x08))
#define USART1_CR1    (*(volatile uint32_t *)(USART1_BASE + 0x0C))

#define USART_SR_TXE  (1U << 7)

/* SysTick（内核私有外设） */
#define SYST_CSR      (*(volatile uint32_t *)0xE000E010UL)
#define SYST_RVR      (*(volatile uint32_t *)0xE000E014UL)
#define SYST_CVR      (*(volatile uint32_t *)0xE000E018UL)

volatile uint32_t ms_ticks;

void SysTick_Handler(void)
{
    ms_ticks++;
}

static void delay_ms(uint32_t ms)
{
    /* 纯计数延时，不依赖任何中断。
     * HSI 8MHz 下内层约 1ms 一圈，具体值不影响"灯闪不闪"这个判断。 */
    while (ms--) {
        for (volatile uint32_t i = 0; i < 900; i++) {
            __asm volatile ("nop");
        }
    }
}

static void uart_init(void)
{
    /* PA9 = USART1_TX，复用推挽输出 50MHz */
    uint32_t crh = GPIOA_CRH;
    crh &= ~(0xFUL << 4);            /* 清 PA9 的 4 位配置 */
    crh |=  (0xBUL << 4);            /* MODE=11 (50MHz), CNF=10 (复用推挽) */
    GPIOA_CRH = crh;

    /* USART1 挂在 APB2，HSI 8MHz 直供，BRR = 8MHz / 115200 = 69.44 -> 69 (0x45) */
    USART1_BRR = 0x45;
    USART1_CR1 = (1U << 3) | (1U << 13);   /* TE | UE */
}

static void uart_putc(char c)
{
    uint32_t guard = 0;
    while (!(USART1_SR & USART_SR_TXE)) {
        if (++guard > 1000000UL) {
            return;                   /* 卡住也不死等，避免拖住心跳 */
        }
    }
    USART1_DR = (uint8_t)c;
}

static void uart_puts(const char *s)
{
    while (*s) {
        uart_putc(*s++);
    }
}

int main(void)
{
    /* 1. 打开 GPIO 与 USART1 的时钟（APB2 上的 IOPA/IOPB/IOPC/USART1） */
    RCC_APB2ENR |= (1U << 2) | (1U << 3) | (1U << 4) | (1U << 14);

    /* 2. PC13 配成通用推挽输出 2MHz，先输出高 = 灯灭（阳极 3V3，阴极 PC13） */
    GPIOC_BSRR = (1U << 13);
    uint32_t crh = GPIOC_CRH;
    crh &= ~(0xFUL << 20);            /* 清 PC13 的 4 位配置 */
    crh |=  (0x2UL << 20);            /* MODE=10 (2MHz), CNF=00 (推挽输出) */
    GPIOC_CRH = crh;

    /* 3. SysTick 只做参考，延时走纯计数，不依赖中断 */
    SYST_RVR = 8000 - 1;
    SYST_CVR = 0;
    SYST_CSR = (1U << 2) | (1U << 1) | (1U << 0);

    uart_init();

    /* 4. 上电报到：LED 快闪 3 次，串口发开机行 */
    for (int i = 0; i < 3; i++) {
        GPIOC_BSRR = (1U << (13 + 16));   /* 拉低 -> 灯亮 */
        delay_ms(80);
        GPIOC_BSRR = (1U << 13);          /* 拉高 -> 灯灭 */
        delay_ms(120);
    }
    uart_puts("STM32 OK\r\n");

    /* 5. 心跳：500ms 亮 / 500ms 灭，1 秒一个周期；每 2 秒发一行串口 */
    uint32_t n = 0;
    for (;;) {
        GPIOC_BSRR = (1U << (13 + 16));   /* 拉低 -> 灯亮 */
        delay_ms(500);
        GPIOC_BSRR = (1U << 13);          /* 拉高 -> 灯灭 */
        delay_ms(500);
        n++;
        if (n % 2 == 0) {
            uart_puts("STM32 OK\r\n");
        }
    }
}
