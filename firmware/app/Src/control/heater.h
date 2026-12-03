/**
 * heater.h - 可控硅加热控制:时间比例(burst)模式。
 *
 * ===================== 为什么只能做 burst 不能做相位 =====================
 *
 * MOC3041 是**过零触发**光耦:它内部检测市电过零点,只在过零附近才允许
 * 可控硅导通。导通角被硬件钉死在 0°,无法用调相方式调功率。
 *
 * 所以唯一的控制手段是:在一个窗口内让 N 个半周期导通、其余关断。
 *
 *   50 Hz → 半周期 10 ms
 *   1 秒窗口 = 100 个半周期 → 功率分辨率 1%
 *   200 W 加热片 → 最小可控功率 2 W
 *
 * PA8 上跑高频 PWM 没有任何意义 —— 每个过零点才决定一次通断,
 * 在两个过零点之间翻转 PA8 只是让触发器落空。
 *
 * ===================== 没有过零反馈,所以靠软件定时 =====================
 *
 * 本板没有把市电过零信号送回 MCU(网表可查:U4 的 pin1 直接接 +5V,
 * pin2 经 R16 到 Q5,pin4/pin6 接可控硅与 RC 吸收,没有任何一路进 ADC
 * 或 GPIO)。所以半周期节拍必须由软件定时器自行维持。
 *
 * 这带来一个必须正视的后果:**软件节拍与市电相位会缓慢漂移**。
 * 漂移速率取决于 MCU 晶振(标称 ±20 ppm,即每天 ±1.7 秒)与市电频率
 * 偏差(电网允许 ±0.2 Hz,即 4000 ppm)。后者远大于前者。
 *
 * 漂移的实际影响:如果 PA8 的高电平窗口恰好跨过过零点的一部分落在
 * "已经导通"的半周期之后,那个半周期就白给。最坏情况下,一个 5 ms
 * 的短脉冲可能整段落在可控硅已经锁存的半周期内,既不导通也不影响
 * 下一个半周期。
 *
 * 处理方式不是"消除漂移"(做不到),而是让脉冲宽度足够:
 *   - 一个半周期 10 ms,PA8 在该半周期内保持高电平 9 ms,
 *     留 1 ms 余量吸收漂移与中断延迟
 *   - 于是"白给"只会发生在相位差接近 5 ms 的极端情况,
 *     且平均功率误差被长期均摊,不会累积
 *
 * 这个设计的上限是:实际功率与设定值的偏差在长期平均下 <1%,
 * 单个窗口可能有几 % 的抖动。对热时间常数 26 s 的系统完全够用。
 */
#ifndef HEATER_H
#define HEATER_H

#include <stdint.h>
#include <stdbool.h>

/** 半周期长度(ms)。50 Hz 市电。60 Hz 改为 8。 */
#define HEATER_HALF_CYCLE_MS   10u

/** 控制窗口内的半周期数。100 个 = 1 秒,分辨率 1%。 */
#define HEATER_WINDOW_HALVES   100u

/** 窗口长度(ms)。 */
#define HEATER_WINDOW_MS       (HEATER_WINDOW_HALVES * HEATER_HALF_CYCLE_MS)

/** 占空比满刻度。用千分数,便于 PID 用整数输出。 */
#define HEATER_DUTY_MAX        1000u

/**
 * 硬件层:必须是纯的"引脚动作",不含任何策略。
 *
 * 单独抽出来是为了让时间比例算法能在 PC 上验证,不必模拟寄存器。
 * 真实实现见 heater_hw.c。
 */
typedef struct {
    void (*pin_on)(void);      /**< PA8 拉高:允许可控硅导通 */
    void (*pin_off)(void);     /**< PA8 拉低:禁止导通 */
    uint32_t (*now_ms)(void);  /**< 单调毫秒计数 */
} heater_hw_t;

/**
 * 加热器运行时状态。全部字段只读给上层看,不直接改。
 */
typedef struct {
    uint32_t duty_permille;   /**< 设定占空比,0..HEATER_DUTY_MAX */
    uint32_t window_index;    /**< 当前窗口内已过的半周期数 */
    /**
     * 本窗口**理论上**应导通的半周期数,取整后的值,只供诊断显示。
     *
     * 它不是限流机制 —— 真正的分配由 acc 累加器负责,它携带小数
     * 余量跨窗口,长期均值精确。拿 on_halves 去截断 acc 的触发
     * 会截掉小数部分:duty=333‰ 时每窗口少 0.3 拍(实测 -2.8%),
     * duty=10‰ 时更会因为脉冲恰在窗口末拍而被完全压掉。
     */
    uint32_t on_halves;
    uint32_t fired_halves;    /**< 本窗口实际已触发的半周期数 */
    uint32_t acc;             /**< Bresenham 累加器,决定本拍是否导通 */
    uint32_t window_start_ms; /**< 本窗口起始时刻 */
    uint32_t half_start_ms;   /**< 当前半周期起始时刻 */
    bool     enabled;         /**< 总开关。false 时引脚强制为低 */
    bool     pin_is_on;       /**< 引脚当前电平,仅诊断用 */
    uint32_t windows_done;    /**< 完成的窗口数,诊断用 */
    uint32_t halves_missed;   /**< 因节拍延迟而漏掉的半周期数,诊断用 */
} heater_state_t;

typedef struct {
    heater_hw_t    hw;
    heater_state_t st;
} heater_t;

/** 初始化。引脚立刻置为关断态。 */
void heater_init(heater_t *h, const heater_hw_t *hw);

/**
 * 设置占空比,0..HEATER_DUTY_MAX。超出范围被钳位。
 *
 * 立即生效:下一个窗口按新值执行,当前窗口不中途改变 ——
 * 中途改变会让一个窗口内的导通分布不均,对过零触发的负载没有好处。
 */
void heater_set_duty(heater_t *h, uint32_t permille);

/**
 * 周期调用(建议每 1 ms 一次,或至少每 2 ms)。
 *
 * 推进半周期节拍,在每个半周期的起点决定这一拍是否导通。
 * 调用间隔超过一个半周期会漏拍,漏掉的拍记为 halves_missed,
 * 且**不会补偿** —— 宁可少加热也不能多加热。
 */
void heater_tick(heater_t *h);

/**
 * 立即关断,并停止后续所有触发。
 *
 * 这是安全路径:超温、NTC 故障、任何不确定状态都调用它。
 * 关断后要重新加热必须显式调用 heater_enable()。
 */
void heater_disable(heater_t *h);

/** 重新允许加热。占空比保持上次设定值。 */
void heater_enable(heater_t *h);

/** 本窗口实际达到的占空比千分数,诊断用。 */
uint32_t heater_actual_permille(const heater_t *h);

/* ================= 硬件绑定(仅固件侧,主机测试不链接) ================= */

/**
 * 把 PA8 配成推挽输出并置低。
 *
 * 与 main.c 里的 heater_pin_force_off() 是同一个引脚、同一件事。
 * 保留两处是有意的:main 的那一份必须最早执行(先于 UI 和 ADC 初始化),
 * 而 heater 模块无法保证被调用的时机。两者都置低,不会互相干扰。
 */
void heater_hw_gpio_init(void);

/** 返回绑定到 PA8 与 g_ticks 的函数指针集合。 */
heater_hw_t heater_hw_default(void);

#endif /* HEATER_H */
