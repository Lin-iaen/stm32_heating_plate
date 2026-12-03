/**
 * safety.h - 安全闸门:加热的最后一道软件防线。
 *
 * ===================== 设计原则 =====================
 *
 * 这个模块的职责是"否决权",不是"控制"。它不产生任何加热指令,
 * 只判断当前是否允许加热,并在不允许时强制关断。
 *
 * 调用顺序必须是:
 *
 *     temp_poll()  →  safety_evaluate()  →  controller  →  heater
 *
 * 控制器算出的占空比无论多合理,都必须先过 safety。这样即使控制器
 * 有 bug(积分饱和、设定值错误、状态机卡死),安全层仍然守着上限。
 *
 * ===================== 为什么需要独立于控制器 =====================
 *
 * 用一个数字说明:如果只靠 PID 把温度稳在 250°C,那么当 NTC 脱落时
 * PID 读到的是"温度骤降"(实际是开路,读数顶满量程前会先跳变),
 * 于是把占空比推到 100%,加热全功率运行直到烧红。
 *
 * 所以安全判据**不能建立在温度读数之上**,必须看读数是否自洽。
 * 见下面各条判据的实现。
 *
 * ===================== 判据与响应时间 =====================
 *
 *   条件                     响应          动作
 *   温度 >= 265°C 持续 3s    3.1s          锁存关断
 *   温度 >= 280°C 立即        1 个采样周期  立即锁存
 *   NTC 开路/短路            <=200ms       立即锁存
 *   读数超时(>500ms 未更新)  500ms         立即锁存
 *
 * 265°C 与 280°C 两道阈值是有意的:瞬时噪声可能让单次读数跳到 270°C,
 * 3 秒持续判据把这类噪声滤掉;但如果真到了 280°C,说明不是噪声,
 * 不再等待直接切断。
 *
 * 为什么 265°C:加热片商家标称最高 250°C。留 15°C 余量覆盖测温误差
 * (NTC ±1%,250°C 附近约 ±2.5°C)与超调。
 *
 * ===================== 锁存 =====================
 *
 * 触发后必须锁存,不能用"温度回落就恢复"的逻辑 —— 温度回落可能正是
 * 因为断电,一旦恢复加热又会冲上去,形成振荡。锁存后只能:
 *   - 按设备复位键(断电重启)
 *   - 或通过 BLE 显式发安全复位命令
 *
 * 恒温与回流两种模式共用这一套判据,不因模式而异。
 */
#ifndef SAFETY_H
#define SAFETY_H

#include <stdint.h>
#include <stdbool.h>

#include "lib_ntc.h"

/** 软件设定上限:UI 不允许设到比这更高,留 15°C 余量到硬切断。 */
#define SAFETY_SETPOINT_MAX_DC   2500   /* 250.0 °C */

/** 持续超温阈值。 */
#define SAFETY_OVERTEMP_DC       2650   /* 265.0 °C */

/** 持续超温判定时间。 */
#define SAFETY_OVERTEMP_MS       3000u

/** 立即切断阈值,不等持续判据。 */
#define SAFETY_CRITICAL_DC       2800   /* 280.0 °C */

/** 读数超时。超过这个时间没有新读数就关断。 */
#define SAFETY_STALE_MS          500u

/** 触发原因,用于显示与诊断。 */
typedef enum {
    SAFETY_FAULT_NONE = 0,
    SAFETY_FAULT_OVERTEMP,      /**< 持续超温 */
    SAFETY_FAULT_CRITICAL,      /**< 立即超温 */
    SAFETY_FAULT_SENSOR_OPEN,   /**< NTC 开路 */
    SAFETY_FAULT_SENSOR_SHORT,  /**< NTC 短路 */
    SAFETY_FAULT_SENSOR_RANGE,  /**< 读数落在所有档的表外 */
    SAFETY_FAULT_STALE,         /**< 读数超时未更新 */
    SAFETY_FAULT_COUNT
} safety_fault_t;

typedef struct {
    bool           latched;       /**< 已锁存,必须显式复位 */
    safety_fault_t fault;         /**< 首次触发的原因 */
    uint32_t       fault_at_ms;   /**< 触发时刻 */
    uint32_t       overtemp_since_ms; /**< 本次持续超温的起始时刻 */
    bool           overtemp_active;   /**< 正在持续超温计时 */
    uint32_t       last_sample_ms;    /**< 上次有效采样时刻 */
    bool           have_sample;       /**< 是否收到过任何采样 */
} safety_state_t;

/** 复位到初始状态(未锁存)。上电调用。 */
void safety_init(safety_state_t *s);

/**
 * 喂入一次温度采样并判定。
 *
 * 每次采样后都必须调用。now_ms 是当前时刻,用来判断超时与持续时间。
 * 返回 true 表示当前允许加热。
 *
 * 已锁存时本函数不做任何改变 —— 锁存状态只能由 safety_reset() 解除。
 */
bool safety_evaluate(safety_state_t *s, uint32_t now_ms,
                     const ntc_sample_t *sample);

/**
 * 是否允许加热。只读,不改变状态。
 *
 * 与 safety_evaluate 的区别:evaluate 会更新状态并可能新触发锁存,
 * is_clear 只回答"现在能不能加热"。控制器每周期都该查这个。
 */
bool safety_is_clear(const safety_state_t *s);

/** 解除锁存。只应在确认故障已排除后调用。 */
void safety_reset(safety_state_t *s);

/** 故障名,用于显示。 */
const char *safety_fault_name(safety_fault_t f);

/**
 * 把设定值钳到允许范围内。UI 与控制器都必须经过它。
 *
 * 下限 0,上限 SAFETY_SETPOINT_MAX_DC。这是"不让用户设到危险值"
 * 的那一层,与上面的"超温切断"是两道独立的防线。
 */
int16_t safety_clamp_setpoint(int16_t setpoint_dc);

#endif /* SAFETY_H */
