/**
 * bsp_heater.c - heater_t 的板级硬件绑定:PA8。
 *
 * 全部内容就是三个函数指针的实现,加上一个"把引脚钉到安全态"的
 * 初始化函数,没有别的东西 —— 这样 heater.c 里的时间比例算法可以
 * 原样在 PC 上跑测试(tests/test_heater.py),不需要模拟任何寄存器。
 *
 * ============================ 电气路径 ============================
 *
 *   PA8 ──R15 10R── Q5(AO3400A, N-MOS) ── R16 180R ── U4(MOC3041) pin2
 *                                                       pin1 ── +5V
 *                                                       pin4/pin6 ── BT138
 *
 *   PA8 高 → Q5 导通 → MOC3041 的 LED 有电流 → 过零点触发 BT138 → 加热
 *   PA8 低 → Q5 关断 → 无 LED 电流 → 不触发
 *
 * R14(10K) 把 Q5 栅极下拉到地,所以 PA8 浮空时 Q5 一定关断。
 * 复位后的浮空输入状态因此天然是安全的。
 *
 * ============================ 为什么没有过零输入 ============================
 *
 * 网表里没有任何一路把市电相位送回 MCU:U4 的 pin1 直接接 +5V,
 * pin2 经 R16 到 Q5,pin4/pin6 接可控硅与 RC 吸收。所以软件无法知道
 * 当前处在半周期的哪个位置,只能按 10ms 节拍自行推进。
 *
 * 后果与应对见 heater.h 的说明:PA8 在一个半周期内保持高电平,
 * 而不是发一个窄脉冲 —— 窄脉冲若落在过零点之后就会被漏掉,
 * 保持高电平则只要这个半周期内任何时刻跨过过零点就会触发。
 */
#include "bsp_heater.h"

#include "stm32f1_reg.h"
#include "platform.h"

/* PA8 在 CRH 里对应位 0..3(每个引脚 4 位) */
#define HEATER_PIN        8u
#define HEATER_PIN_SHIFT  ((HEATER_PIN - 8u) * 4u)

/**
 * 把 PA8 配成推挽输出并置低。
 *
 * 这是全项目**唯一**碰 PA8 配置寄存器的地方。它必须在 UI、ADC、
 * 任何可能挂死的初始化之前执行 —— PA8 若停在输出高,可控硅会一直
 * 导通到烧红,而这是本项目唯一会造成火灾的失效模式。
 *
 * 不依赖 heater_t 已初始化,也不依赖时钟已开(自己开),所以任何
 * 时刻调用都安全,且可重复调用。
 */
void heater_pin_force_off(void)
{
    RCC->APB2ENR |= RCC_APB2ENR_IOPAEN;

    {
        uint32_t crh = GPIOA->CRH;
        crh &= ~(0xFu << HEATER_PIN_SHIFT);
        crh |=  (0x2u << HEATER_PIN_SHIFT);   /* 推挽输出 2MHz */
        GPIOA->CRH = crh;
    }

    /* 先置低再返回。调用方随后会用 heater_init() 再关一次,
     * 这里是双保险:任何忘记初始化的路径都不会留下高电平。 */
    GPIOA->BRR = (1u << HEATER_PIN);
}

static void hw_pin_on(void)
{
    GPIOA->BSRR = (1u << HEATER_PIN);
}

static void hw_pin_off(void)
{
    GPIOA->BRR = (1u << HEATER_PIN);
}

static uint32_t hw_now_ms(void)
{
    return g_ticks;
}

heater_hw_t heater_hw_default(void)
{
    heater_hw_t hw;
    hw.pin_on  = hw_pin_on;
    hw.pin_off = hw_pin_off;
    hw.now_ms  = hw_now_ms;
    return hw;
}
