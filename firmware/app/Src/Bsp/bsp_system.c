/**
 * bsp_system.c - 系统级板级初始化。设计依据见 bsp_system.h。
 *
 * 本文件集中了所有"开机就要对"的东西:时钟树、SysTick、看门狗、
 * 心跳、诊断输出、周期计数器。main.c 只负责按顺序调用它们。
 */
#include "bsp_system.h"

#include "stm32f1_reg.h"
#include "platform.h"
#include "bsp_display.h"
#include "flash_layout.h"

/* ================= 时钟与 SysTick ================= */

volatile uint32_t g_ticks = 0;   /* 开机毫秒数,SysTick 递增 */

static void clock_init_72mhz(void)
{
    /* HSE 8MHz -> PLL x9 = 72MHz。与 bootloader 用同一棵时钟树,这样两边
     * 的 UART 波特率完全一致 —— 波特率不一致曾是原项目 OTA 失败的根因。 */
    RCC->CFGR = RCC_CFGR_SW_HSI;
    while ((RCC->CFGR & (3u << 2)) != 0) { }

    RCC->CR &= ~RCC_CR_PLLON;
    RCC->CR |= RCC_CR_HSEON;
    {
        volatile uint32_t to = 2000000u;
        while (!(RCC->CR & RCC_CR_HSERDY) && --to) { }
    }

    if (RCC->CR & RCC_CR_HSERDY) {
        FLASH->ACR = FLASH_ACR_LATENCY_2 | FLASH_ACR_PRFTBE;
        uint32_t cfg = RCC_CFGR_PLLSRC_HSE | RCC_CFGR_PLLMUL9 |
                       RCC_CFGR_PPRE1_DIV2 | RCC_CFGR_PPRE2_DIV1 |
                       RCC_CFGR_HPRE_DIV1 | RCC_CFGR_ADCPRE_DIV6;
        /*
         * ADCPRE 设成 /6(PCLK2 72MHz / 6 = 12MHz),符合 F103 ADC 的
         * 14MHz 上限。
         *
         * 复位默认是 /2 = 36MHz,超规格 2.5 倍。虽然实测超规格时 ADC
         * 也不至于读错(真正的故障是触发方式,见 bsp_ntc.c 的
         * ntc_adc_once 注释),但没有理由让模拟外设长期跑在规格之外 ——
         * 超规格的后果可能是偏差、也可能是随温度漂移的不稳定,不好排查。
         *
         * 这里原先的注释说"不设 ADCPRE 更稳",那是错的:不设就是 /2,
         * 恰是超规格那一档。ADC 只在测温时用,100ms 采一次,12MHz
         * 完全够用。
         */
        RCC->CFGR = cfg;
        RCC->CR |= RCC_CR_PLLON;
        while (!(RCC->CR & RCC_CR_PLLRDY)) { }
        RCC->CFGR = cfg | RCC_CFGR_SW_PLL;
        while ((RCC->CFGR & (3u << 2)) != (2u << 2)) { }
    }
}

void bsp_system_clock_init(void)
{
    clock_init_72mhz();
    SCB->VTOR = APP_BASE;          /* 向量表搬到 app 镜像 */
    SysTick->LOAD = 72000u - 1u;   /* 72MHz / 1000 = 1ms */
    SysTick->VAL  = 0;
    SysTick->CTRL = 7u;            /* ENABLE | TICKINT | CLKSOURCE */
}

/**
 * 启动文件里有一句 bl SystemInit,所以这个符号必须存在。
 *
 * 它做的事全在 bsp_system_clock_init():配 72 MHz、搬向量表、起 1ms
 * SysTick。放在 Bsp 层是因为这些都是寄存器操作,而 main.c 的职责
 * 是编排模块、不是配时钟。
 */
void SystemInit(void)
{
    bsp_system_clock_init();
}

void SysTick_Handler(void)
{
    g_ticks++;
    ui_port_tick_1ms();   /* 1ms 采样编码器,不依赖主循环速度 */
}

/*
 * delay_ms / g_ticks 的声明在 Lib/platform.h 里 —— 那是 UI/OLED 层唯一
 * 允许借用的两个东西。实现放在这里,因为它们依赖 SysTick。
 */
void delay_ms(uint32_t ms)
{
    uint32_t start = g_ticks;
    while ((g_ticks - start) < ms) { }
}

/* ================= 看门狗 ================= */

/**
 * IWDG,约 1 秒超时。这不是可选项,见 main.c 文件头的安全说明。
 *
 * LSI 约 40kHz(数据手册 30~60kHz)。预分频 64 时计数频率约 625Hz,
 * 重装值 625 给出约 1 秒。LSI 误差可达 ±50%,所以实际超时在
 * 0.7~1.5 秒之间 —— 喂狗周期必须远小于 0.7 秒。
 */
#define IWDG_RELOAD 625u

void bsp_system_watchdog_start(void)
{
    /* 调试时冻结 IWDG,否则单步会被复位打断。仅在 SWD 核心停机时生效,
     * 正常运行不受影响。 */
    DBGMCU->CR |= DBGMCU_CR_IWDG_STOP;

    IWDG->KR = 0xCCCCu;   /* 启动;之后无法用软件关闭,只能等复位 */
    IWDG->KR = 0x5555u;   /* 允许写 PR/RLR */
    IWDG->PR = 4u;        /* /64 */
    IWDG->RLR = IWDG_RELOAD;
    (void)IWDG->SR;
    IWDG->KR = 0xAAAAu;   /* 立即重装,保证从满周期开始 */
}

void bsp_system_watchdog_feed(void)
{
    IWDG->KR = 0xAAAAu;
}

/* ================= 心跳 ================= */

void bsp_system_heartbeat(uint32_t now_ms)
{
    uint32_t t = now_ms % 2000u;
    if (t < 200u || (t >= 400u && t < 600u)) {
        GPIOC->BSRR = (1u << (13u + 16u));   /* 低 = 亮(共阳) */
    } else {
        GPIOC->BSRR = (1u << 13);
    }
}

/* ================= 诊断输出 ================= */

/*
 * 直接写 USART1 的 DR,不走 drv_uart1_putc():
 *
 * 诊断输出只在 bring-up 自检里用(那时还没进主循环),和二进制协议
 * 不会同时出现在链路上。但它确实碰了寄存器 —— 严格说这属于 Drv 的
 * 职责,不过为了一个开机才用一次的 printf 再开一层接口不值得,
 * 而把它留在这里可以让人一眼看到"这是调试旁路,不是业务路径"。
 */
static void con_putc(uint8_t c)
{
    uint32_t guard = 200000u;
    while ((USART1->SR & USART_SR_TXE) == 0u) {
        if (--guard == 0u) return;
    }
    USART1->DR = c;
}

void console_puts(const char *text)
{
    while (*text) con_putc((uint8_t)*text++);
}

void console_put_u32(uint32_t value)
{
    char buf[11];
    int i = 0;

    if (value == 0u) {
        con_putc('0');
        return;
    }
    while (value > 0u && i < (int)sizeof(buf)) {
        buf[i++] = (char)('0' + (value % 10u));
        value /= 10u;
    }
    while (i-- > 0) con_putc((uint8_t)buf[i]);
}

void console_put_hex8(uint8_t value)
{
    static const char hex[] = "0123456789ABCDEF";
    con_putc((uint8_t)hex[(value >> 4) & 0x0Fu]);
    con_putc((uint8_t)hex[value & 0x0Fu]);
}

/* ================= DWT 周期计数器 ================= */

/*
 * Cortex-M3 的 DWT 单元。寄存器定义本项目的 stm32f1_reg.h 里没有
 * (那份头文件只覆盖外设),在这里就地补上 —— 只有本文件需要。
 *
 *   DEMCR(0xE000EDFC) bit24 TRCENA   必须置 1 才能访问 DWT
 *   DWT_CTRL bit0      CYCCNTENA      使能周期计数
 *   DWT_CYCCNT        32 位自由运行计数,72MHz 下约 59.6 秒回绕
 *
 * 回绕的处理:使用方一律用"两次读数的差值",而 uint32_t 减法本身
 * 就对回绕安全,所以 59.6 秒这个限制不影响任何测量(单次测量远小于它)。
 */
#define DEMCR_ADDR      0xE000EDFCU
#define DWT_CTRL_ADDR   0xE0001000U
#define DWT_CYCCNT_ADDR 0xE0001004U

#define DEMCR_TRCENA    (1u << 24)
#define DWT_CTRL_CYCCNTENA (1u << 0)

void cycles_init(void)
{
    *(volatile uint32_t *)DEMCR_ADDR |= DEMCR_TRCENA;
    *(volatile uint32_t *)DWT_CTRL_ADDR |= DWT_CTRL_CYCCNTENA;
    /* 从 0 开始,让回归测试里的绝对读数也可读。 */
    *(volatile uint32_t *)DWT_CYCCNT_ADDR = 0u;
}

uint32_t cycles_now(void)
{
    return *(volatile uint32_t *)DWT_CYCCNT_ADDR;
}
