/**
 * lib_heater_port.h - 加热器的硬件端口接口(纯抽象,无实现)。
 *
 * ===================== 为什么这个结构体在 Lib 里 =====================
 *
 * heater_hw_t 只有三个函数指针,没有任何策略、没有依赖。它的作用是
 * 把"引脚动作"和"时间比例算法"切开,好处很具体:算法能在 PC 上跑
 * 测试(tests/test_heater.py),不必模拟任何寄存器。
 *
 * 它原来定义在 heater.h(App 层)里,但**实现**在 bsp_heater.c(Bsp 层)。
 * 而分层方向是 Bsp 在 App 之下,于是 Bsp 为了拿到这个类型必须反过来
 * include App 的头文件 —— 一个纯粹为了类型声明而产生的反向依赖。
 *
 * 移到 Lib 之后两边都只是"向下引用":App 的 heater.h 引用它拿算法
 * 需要的接口,Bsp 的 bsp_heater.h 引用它做实现。谁也不需要回头看上面。
 */
#ifndef LIB_HEATER_PORT_H
#define LIB_HEATER_PORT_H

#include <stdint.h>

/**
 * 硬件层:必须是纯的"引脚动作",不含任何策略。
 *
 * 单独抽出来是为了让时间比例算法能在 PC 上验证,不必模拟寄存器。
 * 真实实现见 Bsp/bsp_heater.c。
 */
typedef struct {
    void (*pin_on)(void);      /**< PA8 拉高:允许可控硅导通 */
    void (*pin_off)(void);     /**< PA8 拉低:禁止导通 */
    uint32_t (*now_ms)(void);  /**< 单调毫秒计数 */
} heater_hw_t;

#endif /* LIB_HEATER_PORT_H */
