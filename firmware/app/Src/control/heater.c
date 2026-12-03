/**
 * heater.c - 时间比例加热控制。设计说明见 heater.h。
 *
 * 算法本质是一个"分配器":把 duty 千分数换算成本窗口应导通的半周期数,
 * 然后尽量均匀地摊在窗口里,而不是先全开后全关。
 *
 * 为什么均匀摊开而不是"开头全开、后面全关":
 *   - 均匀分布让热惯性把功率波动平滑掉,温度纹波更小
 *   - 先全开会让加热片表面短时过热,虽然平均温度一样
 *   - 均匀分布也让"某个半周期因为节拍漏掉"的影响摊薄
 *
 * 分配用 Bresenham 累加器,不用浮点也不用每拍除法:
 *   每拍把 duty 累加进 acc,acc 满刻度就导通一拍并减掉满刻度。
 *   累加器**跨窗口保留余量**,保证长期平均功率精确等于设定值 ——
 *   否则像 duty=15‰ 这种"每窗口应导通 1.5 拍"的情况会被系统性截断。
 */
#include "heater.h"

#include <stddef.h>

static void heater_pin_off_safe(heater_t *h)
{
    if (h->hw.pin_off != NULL) {
        h->hw.pin_off();
    }
    h->st.pin_is_on = false;
}

void heater_init(heater_t *h, const heater_hw_t *hw)
{
    if (h == NULL) return;

    /* 先无条件关断,再接受任何配置。顺序不能反:
     * 万一 hw 里的 pin_off 是唯一的关断手段,它必须在其它字段
     * 被覆写之前就已经能生效。 */
    if (hw != NULL && hw->pin_off != NULL) {
        hw->pin_off();
    }

    if (hw != NULL) {
        h->hw = *hw;
    } else {
        h->hw.pin_on  = NULL;
        h->hw.pin_off = NULL;
        h->hw.now_ms  = NULL;
    }

    h->st.duty_permille   = 0u;
    h->st.window_index    = 0u;
    h->st.on_halves       = 0u;
    h->st.fired_halves    = 0u;
    h->st.acc             = 0u;
    h->st.window_start_ms = 0u;
    h->st.half_start_ms   = 0u;
    h->st.enabled         = false;
    h->st.windows_done    = 0u;
    h->st.halves_missed   = 0u;
    h->st.pin_is_on       = false;
}

void heater_set_duty(heater_t *h, uint32_t permille)
{
    if (h == NULL) return;

    if (permille > HEATER_DUTY_MAX) permille = HEATER_DUTY_MAX;
    h->st.duty_permille = permille;
    /* 仅用于诊断显示;限流由 acc 负责,见 heater.h 里 on_halves 的说明 */
    h->st.on_halves = (permille * HEATER_WINDOW_HALVES + HEATER_DUTY_MAX / 2u)
                      / HEATER_DUTY_MAX;
}

void heater_enable(heater_t *h)
{
    if (h == NULL) return;
    h->st.enabled = true;

    /*
     * 预置累加器到半个刻度。
     *
     * 从 0 起算有个副作用:低占空比时导通拍会被推到窗口末尾。比如
     * duty=10‰ 时每拍只累加 10,要第 100 拍才满 1000,于是每个窗口的
     * 唯一一次导通正好压在最后一拍(实测图样 000…001)。
     *
     * 这不影响长期平均功率,但会让功率在时间上集中在窗口尾部,
     * 与"窗口起点"绑定。窗口起点与市电相位无关(软件定时),所以
     * 后果是功率集中在某个固定的相位附近反复出现 —— 对加热片是
     * 周期性的热冲击,而且让"某个窗口漏拍"的影响全都落在同一点。
     *
     * 预置半个刻度后,低占空比的导通拍落在窗口中点附近,两侧对称,
     * 留出上下各半窗口的余量。这不是精度修正(精度已由跨窗口保留
     * 余量保证),而是分布修正。
     *
     * 只在 enable 时做,不能在窗口翻转时做 —— 那会破坏累加器跨窗口
     * 携带余量的性质,低占空比的长期平均功率会掉。
     */
    h->st.acc = HEATER_DUTY_MAX / 2u;
}

void heater_disable(heater_t *h)
{
    if (h == NULL) return;
    h->st.enabled = false;
    /* 立刻拉低,不等下一个 tick。安全路径不允许有任何延迟。 */
    heater_pin_off_safe(h);
    h->st.on_halves    = 0u;
    h->st.fired_halves = 0u;
    h->st.acc          = 0u;
}

uint32_t heater_actual_permille(const heater_t *h)
{
    if (h == NULL || HEATER_WINDOW_HALVES == 0u) return 0u;
    return (h->st.fired_halves * HEATER_DUTY_MAX) / HEATER_WINDOW_HALVES;
}

void heater_tick(heater_t *h)
{
    uint32_t now;
    uint32_t elapsed;
    uint32_t skipped;

    if (h == NULL || h->hw.now_ms == NULL) return;

    now = h->hw.now_ms();

    /* ---- 未使能:保持引脚低,并把节拍对齐到当前时刻 ---- */
    if (!h->st.enabled) {
        heater_pin_off_safe(h);
        h->st.half_start_ms   = now;
        h->st.window_start_ms = now;
        h->st.window_index    = 0u;
        h->st.fired_halves    = 0u;
        h->st.acc             = 0u;
        return;
    }

    /*
     * 先推进半周期,再推进窗口。
     *
     * 顺序不能反。曾经的写法是先判窗口、后判半周期,结果窗口边界
     * 那一拍被两头都跳过:窗口翻转时 half_start_ms 被重置到新的
     * window_start_ms,于是"已经累积到边界的那一拍"既不算进旧窗口
     * (旧窗口已结束),也不会被半周期分支处理(时间差归零)。
     *
     * 后果是每个窗口少算一拍。duty=10‰ 时,一个窗口正好需要 100 拍
     * 才能累加到满刻度并导通 1 拍;少一拍就永远差 10 个单位,
     * 于是**完全不导通** —— 20 个窗口实测 0 拍,理论应为 20 拍。
     * 低占空比下这不是精度问题,是加热彻底失效。
     */
    if ((now - h->st.half_start_ms) >= HEATER_HALF_CYCLE_MS) {
        /*
         * 一次 tick 最多结算一个半周期,多出来的记漏拍。
         *
         * 为什么不循环补齐:如果 tick 被长时间阻塞(比如 I2C 卡住),
         * 补齐会导致连续快速的通断,而当时间确实已过去时,那些
         * 半周期的相位是未知的 —— 盲目补触发可能让 PA8 在错误的
         * 相位持续为高。少加热是安全的,多加热不是。
         */
        skipped = (now - h->st.half_start_ms) / HEATER_HALF_CYCLE_MS;
        if (skipped > 1u) {
            h->st.halves_missed += skipped - 1u;
        }
        h->st.half_start_ms += skipped * HEATER_HALF_CYCLE_MS;

        h->st.window_index++;

        /*
         * 本拍是否导通:累加器(Bresenham)。
         *
         * 每拍把 duty 加进 acc,acc 满刻度就导通一拍并减掉满刻度。
         * 100 拍正好导通 round(duty*100/1000) 拍,导通间隔最大差一拍,
         * 即最优均匀分布。不需除法,每个半周期只有一次加法和一次比较。
         *
         * 曾经用 aim = round(idx*duty/MAX) 与 fired 比较,缺点是
         * 四舍五入让导通拍整体后移:duty=100‰ 时理论最优最长连续关断
         * 是 9 拍,那种写法给出 14 拍,功率在窗口内分布不均。
         */
        h->st.acc += h->st.duty_permille;
        if (h->st.acc >= HEATER_DUTY_MAX) {
            h->st.acc -= HEATER_DUTY_MAX;
            if (h->hw.pin_on != NULL) h->hw.pin_on();
            h->st.pin_is_on = true;
            h->st.fired_halves++;
        } else {
            heater_pin_off_safe(h);
        }
    }

    /*
     * 窗口推进。放在半周期之后,让边界那一拍已归属旧窗口。
     *
     * 累加器 acc 故意不清零 —— 它携带不足一拍的那部分余量,
     * 使长期平均功率精确。清零会使 duty=15‰ 这类情况永远只导通
     * 1 拍/窗口,实测功率只有设定值的 2/3。
     */
    elapsed = now - h->st.window_start_ms;
    if (elapsed >= HEATER_WINDOW_MS) {
        uint32_t advance = elapsed / HEATER_WINDOW_MS;
        h->st.window_start_ms += advance * HEATER_WINDOW_MS;
        h->st.window_index = 0u;
        h->st.fired_halves = 0u;
        h->st.windows_done += advance;
        h->st.on_halves = (h->st.duty_permille * HEATER_WINDOW_HALVES
                           + HEATER_DUTY_MAX / 2u) / HEATER_DUTY_MAX;
    }

    /*
     * 占空比为 0 时确保引脚为低。
     *
     * 这里**不能**用 fired_halves >= on_halves 作为关断条件。
     * 那个条件与累加器重复限流,会把小数部分的功率截掉:
     *
     *   duty=333‰ 时每窗口理论上应导通 33.3 拍,累加器正确地给出
     *   "两个窗口 67 拍"这样的长期平均;但 on_halves 取整成 33,
     *   一旦本窗口已导通 33 拍就立刻拉低,那个 0.3 拍永远拿不到。
     *   20 个窗口实测少 19 拍,即 -2.8% 功率。
     *
     * 低占空比下更糟:duty=10‰ 时 on_halves=1,而累加器要到窗口
     * 最后一拍才满刻度,于是脉冲刚拉高就被这个条件压回去 ——
     * 实测该窗口完全无输出,加热彻底失效。
     *
     * 累加器本身已经是正确的限流:它每窗口最多满刻度次数的触发,
     * 不会失控。所以只需处理 duty==0 这个明确的"应关断"状态。
     */
    if (h->st.pin_is_on && h->st.duty_permille == 0u) {
        heater_pin_off_safe(h);
    }
}
