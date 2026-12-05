/**
 * bsp_fan.c - 风扇的板级硬件绑定:PB0。
 *
 * 只有开关两个状态,理由见 bsp_fan.h。
 */
#include "bsp_fan.h"

#include "stm32f1_reg.h"

/* PB0 在 CRL 里对应位 0..3(每个引脚 4 位) */
#define FAN_PIN        0u
#define FAN_PIN_SHIFT  (FAN_PIN * 4u)

static bool s_on = false;

void bsp_fan_init(void)
{
    RCC->APB2ENR |= RCC_APB2ENR_IOPBEN;

    /* 先置低再配引脚:即使配置中途被打断,也不会留下高电平让风扇
     * 在复位态意外启动。顺序与 heater_pin_force_off() 一致。 */
    GPIOB->BRR = (1u << FAN_PIN);

    {
        uint32_t crl = GPIOB->CRL;
        crl &= ~(0xFu << FAN_PIN_SHIFT);
        crl |=  (0x2u << FAN_PIN_SHIFT);   /* 推挽输出 2MHz */
        GPIOB->CRL = crl;
    }

    s_on = false;
}

void bsp_fan_set(bool on)
{
    /*
     * 依赖 main() 已经调过 bsp_fan_init(),不在这里补初始化。
     *
     * 之前这里有一段"首次开时补配引脚"的逻辑,是错的:它只在
     * !s_on && on 的路径上补,于是"未 init 就先 set(false) 再
     * set(true)"仍然漏配。靠状态位推断"是否初始化过"本身不可靠,
     * 正确做法是让初始化成为 main 里一个明确的步骤 —— 这也是
     * heater / ntc 等其它 Bsp 模块的做法。
     */
    if (on) GPIOB->BSRR = (1u << FAN_PIN);
    else    GPIOB->BRR  = (1u << FAN_PIN);

    s_on = on;
}

bool bsp_fan_is_on(void)
{
    return s_on;
}
