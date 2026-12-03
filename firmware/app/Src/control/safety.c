/**
 * safety.c - 安全闸门实现。设计依据见 safety.h。
 *
 * 本文件刻意写得很"笨":没有状态机的优雅,没有可配置的阈值,
 * 每个判据都是一条独立的 if。安全代码的价值在于能被逐条读懂并
 * 独立验证,不在于结构漂亮。
 */
#include "safety.h"

#include <stddef.h>

void safety_init(safety_state_t *s)
{
    if (s == NULL) return;
    s->latched            = false;
    s->fault              = SAFETY_FAULT_NONE;
    s->fault_at_ms        = 0u;
    s->overtemp_since_ms  = 0u;
    s->overtemp_active    = false;
    s->last_sample_ms     = 0u;
    s->have_sample        = false;
}

static void safety_trip(safety_state_t *s, safety_fault_t f, uint32_t now_ms)
{
    /* 只记录首次触发的原因。后续再触发别的条件不覆盖 ——
     * 现场排查时第一个原因才是根因,后面的往往是它的后果。 */
    if (!s->latched) {
        s->fault       = f;
        s->fault_at_ms = now_ms;
    }
    s->latched = true;
}

bool safety_evaluate(safety_state_t *s, uint32_t now_ms,
                     const ntc_sample_t *sample)
{
    int16_t t;

    if (s == NULL) return false;

    /* 已锁存:不再改变任何状态,只回答"不允许"。 */
    if (s->latched) return false;

    if (sample == NULL) return safety_is_clear(s);

    /*
     * 传感器故障优先于一切温度判断。
     *
     * 这一条不能省:NTC 开路时读数会先跳变再顶到满量程,如果先按
     * 温度判据走,可能刚好读到一次"看起来正常"的值而放行加热。
     * 传感器已经不可信时,任何基于它的判断都不成立。
     */
    switch (sample->status) {
    case NTC_OK:
        break;
    case NTC_ERR_OPEN:
        safety_trip(s, SAFETY_FAULT_SENSOR_OPEN, now_ms);
        return false;
    case NTC_ERR_SHORT:
        safety_trip(s, SAFETY_FAULT_SENSOR_SHORT, now_ms);
        return false;
    case NTC_ERR_OUT_OF_TABLE:
    default:
        /* 落在所有量程之外。注意:刚上电、板子冷到 -30°C 以下也会
         * 落到这里,那是环境问题不是故障。所以判据不是"立刻锁存",
         * 而是靠下面的超时判据兜底 —— 连续 500ms 都读不到有效值
         * 才认定故障。这样冷启动不会误锁存,而真故障仍然在
         * 500ms 内切断。
         */
        break;
    }

    if (sample->status != NTC_OK) {
        /* 本轮没有有效读数,检查是否已超时。 */
        if (s->have_sample &&
            (now_ms - s->last_sample_ms) > SAFETY_STALE_MS) {
            safety_trip(s, SAFETY_FAULT_STALE, now_ms);
            return false;
        }
        return safety_is_clear(s);
    }

    s->last_sample_ms = now_ms;
    s->have_sample    = true;
    t = sample->temp_dc;

    /*
     * 立即切断:到了这个温度说明不是噪声。
     *
     * 用 >= 而不是 >:阈值就是不许越过的线,到达即触发。
     */
    if (t >= SAFETY_CRITICAL_DC) {
        safety_trip(s, SAFETY_FAULT_CRITICAL, now_ms);
        return false;
    }

    /*
     * 持续超温:265°C 保持 3 秒。
     *
     * 为什么需要两道阈值:单次读数可能因为干扰跳到 268°C,
     * 立即切断会频繁误动作(每次都要断电复位,不可接受)。
     * 但如果真到了 265°C 并稳住 3 秒,那就必须切断。
     *
     * 计时用"首次越过阈值的时刻"而不是累加,因为累加需要每次采样
     * 都调用本函数,漏一次就少算一拍;记录起始时刻则对调用间隔鲁棒。
     */
    if (t >= SAFETY_OVERTEMP_DC) {
        if (!s->overtemp_active) {
            s->overtemp_active   = true;
            s->overtemp_since_ms = now_ms;
        } else if ((now_ms - s->overtemp_since_ms) >= SAFETY_OVERTEMP_MS) {
            safety_trip(s, SAFETY_FAULT_OVERTEMP, now_ms);
            return false;
        }
    } else {
        /* 回落到阈值以下就清零计时。不允许"累计 3 秒"——
         * 那样在 264°C 附近抖动时会被无声累加,行为不可预测。 */
        s->overtemp_active = false;
    }

    return true;
}

bool safety_is_clear(const safety_state_t *s)
{
    if (s == NULL) return false;
    /* 额外检查"从未收到过采样":上电后到第一次采样之前不允许加热。
     * 这一条与 latched 独立,因为未采样时 latched 还是 false。 */
    if (!s->have_sample) return false;
    return !s->latched;
}

void safety_reset(safety_state_t *s)
{
    if (s == NULL) return;
    /*
     * 复位后清掉 have_sample,强迫等一次新读数才放行。
     *
     * 这一条是必需的:锁存往往由 NTC 开路/短路引起,而故障可能仍然
     * 存在。如果复位后立刻允许加热,控制器会在传感器仍然失效的情况下
     * 开始输出 —— 温度读数不可信时全功率加热,正是安全层要防的事。
     *
     * 清掉之后 safety_is_clear() 返回 false,直到下一次有效采样。
     * 代价是复位后最多等一个采样周期(100ms),可以接受。
     */
    s->latched           = false;
    s->fault             = SAFETY_FAULT_NONE;
    s->fault_at_ms       = 0u;
    s->overtemp_active   = false;
    s->overtemp_since_ms = 0u;
    s->have_sample       = false;
}

const char *safety_fault_name(safety_fault_t f)
{
    switch (f) {
    case SAFETY_FAULT_NONE:         return "none";
    case SAFETY_FAULT_OVERTEMP:     return "overtemp";
    case SAFETY_FAULT_CRITICAL:     return "critical";
    case SAFETY_FAULT_SENSOR_OPEN:  return "sensor-open";
    case SAFETY_FAULT_SENSOR_SHORT: return "sensor-short";
    case SAFETY_FAULT_SENSOR_RANGE: return "sensor-range";
    case SAFETY_FAULT_STALE:        return "stale";
    default:                        return "?";
    }
}

int16_t safety_clamp_setpoint(int16_t setpoint_dc)
{
    if (setpoint_dc < 0) return 0;
    if (setpoint_dc > SAFETY_SETPOINT_MAX_DC) return SAFETY_SETPOINT_MAX_DC;
    return setpoint_dc;
}
