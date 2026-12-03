/* STM32F103C8T6 加热台 —— HSE 8MHz 晶振验证固件
 *
 * 目的：验证 Y1(8MHz)+C8/C9(20pF) 是否起振、是否锁得住 PLL、实际频率偏差多少。
 *
 * 测频原理：
 *   TIM3 配成 PSC=0xFFFF、ARR=0xFFFF 的自由计数器，永不重置。
 *   它的计数时钟 = APB1 定时器时钟 = SYSCLK（本固件切到 PLL 后为 72MHz）。
 *   所以 TIM3 理论频率 = 72MHz / 65536 = 1098.63 Hz，回绕周期 59.65 秒。
 *   主机用 openocd 读 TIM3_CNT，隔 N 秒再读，用墙钟算：
 *       实测频率 = ΔCNT / Δt
 *   若 HSE 是准的 8MHz，实测应 ≈ 1098.6 Hz；偏差直接反映 HSE 频率偏差。
 *
 * 结果同时写进 0x20001000 起的固定 RAM 区，主机直接读，不依赖串口。
 *
 * LED（PC13，低电平点亮）：
 *   HSE+PLL 全好 -> 1Hz 闪
 *   HSE 起振但 PLL 失败 -> 5Hz 快闪
 *   HSE 不起振 -> 常亮
 */
#include <stdint.h>

#define RCC_BASE      0x40021000UL
#define FLASH_BASE    0x40022000UL
#define GPIOA_BASE    0x40010800UL
#define GPIOC_BASE    0x40011000UL
#define USART1_BASE   0x40013800UL
#define TIM3_BASE     0x40000400UL

#define RCC_CR        (*(volatile uint32_t *)(RCC_BASE + 0x00))
#define RCC_CFGR      (*(volatile uint32_t *)(RCC_BASE + 0x04))
#define RCC_APB2ENR   (*(volatile uint32_t *)(RCC_BASE + 0x18))
#define RCC_APB1ENR   (*(volatile uint32_t *)(RCC_BASE + 0x1C))

#define FLASH_ACR     (*(volatile uint32_t *)(FLASH_BASE + 0x00))

#define GPIOA_CRH     (*(volatile uint32_t *)(GPIOA_BASE + 0x04))
#define GPIOC_CRH     (*(volatile uint32_t *)(GPIOC_BASE + 0x04))
#define GPIOC_BSRR    (*(volatile uint32_t *)(GPIOC_BASE + 0x10))

#define USART1_SR     (*(volatile uint32_t *)(USART1_BASE + 0x00))
#define USART1_DR     (*(volatile uint32_t *)(USART1_BASE + 0x04))
#define USART1_BRR    (*(volatile uint32_t *)(USART1_BASE + 0x08))
#define USART1_CR1    (*(volatile uint32_t *)(USART1_BASE + 0x0C))

#define TIM3_CR1      (*(volatile uint32_t *)(TIM3_BASE + 0x00))
#define TIM3_EGR      (*(volatile uint32_t *)(TIM3_BASE + 0x14))
#define TIM3_CNT      (*(volatile uint32_t *)(TIM3_BASE + 0x24))
#define TIM3_PSC      (*(volatile uint32_t *)(TIM3_BASE + 0x28))
#define TIM3_ARR      (*(volatile uint32_t *)(TIM3_BASE + 0x2C))

#define SYST_CSR      (*(volatile uint32_t *)0xE000E010UL)
#define SYST_RVR      (*(volatile uint32_t *)0xE000E014UL)
#define SYST_CVR      (*(volatile uint32_t *)0xE000E018UL)

#define CR_HSION       (1U << 0)
#define CR_HSEON       (1U << 16)
#define CR_HSERDY      (1U << 17)
#define CR_PLLON       (1U << 24)
#define CR_PLLRDY      (1U << 25)

#define CFGR_SW_PLL    (2U << 0)
#define CFGR_SWS_MASK  (3U << 2)
#define CFGR_SWS_PLL   (2U << 2)
#define CFGR_PPRE1_DIV2 (4U << 8)
#define CFGR_PLLSRC_HSE (1U << 16)
#define CFGR_PLLMUL9   (7U << 18)

#define USART_SR_TXE   (1U << 7)

/* 结果区（主机 openocd 直接读） */
#define HSE_FLAGS     (*(volatile uint32_t *)0x20001000)
#define HSE_WAIT_LOOP (*(volatile uint32_t *)0x20001004)
#define HSE_RCC_CR    (*(volatile uint32_t *)0x20001008)
#define HSE_RCC_CFGR  (*(volatile uint32_t *)0x2000100C)
#define HSE_TIM_PSC   (*(volatile uint32_t *)0x20001010)
#define HSE_MAGIC     (*(volatile uint32_t *)0x20001014)
#define HSE_SYSCLK_HZ (*(volatile uint32_t *)0x20001018)
#define HSE_TICK_HZ   (*(volatile uint32_t *)0x2000101C)

#define FLAG_HSE_RDY     (1U << 0)
#define FLAG_PLL_RDY     (1U << 1)
#define FLAG_SYSCLK_PLL  (1U << 2)
#define FLAG_HSE_TIMEOUT (1U << 3)
#define MAGIC_HSE        0x48455354UL   /* "HEST" */

static volatile uint32_t ms_ticks;
static uint32_t sysclk_hz = 8000000UL;

void SysTick_Handler(void)
{
    ms_ticks++;
}

/* HSI/HSE 都可用，SysTick 按 sysclk 配 1ms */
static void systick_init(void)
{
    SYST_RVR = (sysclk_hz / 1000UL) - 1UL;
    SYST_CVR = 0;
    SYST_CSR = (1U << 2) | (1U << 1) | (1U << 0);
}

static void delay_ms(uint32_t ms)
{
    uint32_t start = ms_ticks;
    uint32_t guard = 0;
    while ((ms_ticks - start) < ms) {
        if (++guard > 20000000UL) {       /* 中断万一没来也不至于死等 */
            break;
        }
    }
}

static void uart_init(uint32_t pclk2_hz)
{
    uint32_t crh = GPIOA_CRH;
    crh &= ~(0xFUL << 4);
    crh |=  (0xBUL << 4);
    GPIOA_CRH = crh;

    USART1_BRR = (pclk2_hz + 115200UL / 2) / 115200UL;
    USART1_CR1 = (1U << 3) | (1U << 13);
}

static void uart_putc(char c)
{
    uint32_t guard = 0;
    while (!(USART1_SR & USART_SR_TXE)) {
        if (++guard > 2000000UL) return;
    }
    USART1_DR = (uint8_t)c;
}

static void uart_puts(const char *s)
{
    while (*s) uart_putc(*s++);
}

static void uart_putu(uint32_t v)
{
    char buf[11];
    int i = 0;
    if (v == 0) { uart_putc('0'); return; }
    while (v && i < 10) { buf[i++] = (char)('0' + (v % 10)); v /= 10; }
    while (i--) uart_putc(buf[i]);
}

/* TIM3：PSC=0xFFFF, ARR=0xFFFF, 自由计数，用于主机侧测频 */
static void tim3_probe_init(void)
{
    RCC_APB1ENR |= (1U << 1);        /* TIM3EN */
    TIM3_PSC = 0xFFFFUL;
    TIM3_ARR = 0xFFFFUL;
    TIM3_EGR = 1U;
    TIM3_CNT = 0;
    TIM3_CR1 = 1U;
    HSE_TIM_PSC = TIM3_PSC;
    /* 理论 tick 频率 = sysclk / 65536 */
    HSE_TICK_HZ = sysclk_hz / 65536UL;
}

int main(void)
{
    HSE_FLAGS = 0;                   /* 必须先清，RAM 上电是随机值 */
    HSE_WAIT_LOOP = 0;
    HSE_MAGIC = MAGIC_HSE;

    /* GPIO + PC13 复位先灭灯 */
    RCC_APB2ENR |= (1U << 2) | (1U << 4) | (1U << 14);
    GPIOC_BSRR = (1U << 13);
    {
        uint32_t crh = GPIOC_CRH;
        crh &= ~(0xFUL << 20);
        crh |=  (0x2UL << 20);
        GPIOC_CRH = crh;
    }

    /* 1. 开 HSE 并限时等 HSERDY */
    RCC_CR |= CR_HSEON;
    uint32_t n = 0;
    while (!(RCC_CR & CR_HSERDY) && n < 2000000UL) n++;
    HSE_WAIT_LOOP = n;

    if (RCC_CR & CR_HSERDY) {
        HSE_FLAGS |= FLAG_HSE_RDY;

        /* 2. PLL: HSE 8MHz x9 = 72MHz, APB1/2 = 36MHz, 定时器 x2 = 72MHz */
        FLASH_ACR = (1U << 4) | 2U;
        RCC_CFGR = CFGR_PPRE1_DIV2 | CFGR_PLLSRC_HSE | CFGR_PLLMUL9;
        RCC_CR |= CR_PLLON;

        n = 0;
        while (!(RCC_CR & CR_PLLRDY) && n < 2000000UL) n++;

        if (RCC_CR & CR_PLLRDY) {
            HSE_FLAGS |= FLAG_PLL_RDY;

            uint32_t cfgr = RCC_CFGR;
            cfgr = (cfgr & ~3UL) | CFGR_SW_PLL;
            RCC_CFGR = cfgr;

            n = 0;
            while (((RCC_CFGR & CFGR_SWS_MASK) != CFGR_SWS_PLL) && n < 2000000UL) n++;
            if ((RCC_CFGR & CFGR_SWS_MASK) == CFGR_SWS_PLL) {
                HSE_FLAGS |= FLAG_SYSCLK_PLL;
                sysclk_hz = 72000000UL;
            }
        }
    } else {
        HSE_FLAGS |= FLAG_HSE_TIMEOUT;
    }

    HSE_RCC_CR = RCC_CR;
    HSE_RCC_CFGR = RCC_CFGR;
    HSE_SYSCLK_HZ = sysclk_hz;

    /* 3. 先把中断打开，再配 SysTick / 定时器 / 串口 */
    __asm volatile ("cpsie i");
    systick_init();
    tim3_probe_init();
    uart_init(sysclk_hz);

    uart_puts("\r\n=== HSE TEST ===\r\n");
    uart_puts((HSE_FLAGS & FLAG_HSE_RDY) ? "HSE START: OK\r\n" : "HSE START: FAIL\r\n");
    uart_puts((HSE_FLAGS & FLAG_PLL_RDY) ? "PLL LOCK : OK\r\n" : "PLL LOCK : FAIL\r\n");
    uart_puts("SYSCLK = ");
    uart_putu(sysclk_hz);
    uart_puts(" Hz\r\n");

    uint32_t cnt = 0;

    if (!(HSE_FLAGS & FLAG_HSE_RDY)) {
        GPIOC_BSRR = (1U << (13 + 16));            /* 常亮 = 晶振没起振 */
        for (;;) {
            delay_ms(500);
            uart_puts("HSE FAIL\r\n");
        }
    }

    if (!(HSE_FLAGS & FLAG_PLL_RDY)) {
        for (;;) {                                  /* 5Hz 快闪 = PLL 锁不住 */
            GPIOC_BSRR = (1U << (13 + 16));
            delay_ms(100);
            GPIOC_BSRR = (1U << 13);
            delay_ms(100);
            if (++cnt % 5 == 0) uart_puts("HSE OK / PLL FAIL\r\n");
        }
    }

    for (;;) {                                      /* 1Hz = 全部正常 */
        GPIOC_BSRR = (1U << (13 + 16));
        delay_ms(500);
        GPIOC_BSRR = (1U << 13);
        delay_ms(500);
        if (++cnt % 2 == 0) uart_puts("HSE OK 72MHz\r\n");
    }
}
