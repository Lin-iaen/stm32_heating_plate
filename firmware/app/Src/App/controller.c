/**
 * controller.c - 恒温与回流控制。设计依据见 controller.h。
 *
 * 输出单位是占空比千分数(0..1000),粒度对应 1 秒窗口内的 100 个半周期。
 * 所以 1 个千分点 = 1 个半周期 = 10ms 导通 = 2W。
 */
#include "controller.h"
#include "safety.h"

#include <stddef.h>

/* 控制周期。与 ctrl_update 的调用间隔一致,用于把增益换算成"每次更新"。 */
#define CTRL_PERIOD_MS 1000u

/*
 * 斜坡跟随的允许滞后。
 *
 * 实际温度落后设定值超过这个量就暂停推进设定值。取 30°C:
 * 升温阶段正常滞后约 5~15°C(热惯性决定),30°C 留一倍余量,
 * 只有在功率真的不足时才会触发。
 */
#define RAMP_LAG_MAX_DC 300   /* 30.0 °C */

/* 回流升温段的滞后容忍更大:这一段速率高,滞后天然更大。 */
#define RAMP_LAG_REFLOW_DC 400   /* 40.0 °C */

void ctrl_init(ctrl_state_t *c)
{
    if (c == NULL) return;
    c->mode                = CTRL_MODE_IDLE;
    c->stage               = REFLOW_STAGE_DONE;
    c->setpoint_dc         = 0;
    c->target_dc           = 0;
    c->output              = 0;
    c->integral            = 0;
    c->last_temp_dc        = 0;
    c->stage_start_ms      = 0u;
    c->last_update_ms      = 0u;
    c->stage_timer_running = false;
    c->progress_pct        = 0u;
    c->profile             = ctrl_default_profile();
    c->gains               = ctrl_default_gains();
}

reflow_profile_t ctrl_default_profile(void)
{
    reflow_profile_t p;
    /*
     * 数值来自开源项目的默认曲线,作为**占位**使用。
     * 实际曲线要用实测标定 —— 不同焊膏、不同板厚、不同功率都不同。
     * README 的进度表里如实标注为占位值。
     */
    p.preheat_temp_dc   = 1400;  /* 140.0 °C */
    p.preheat_soak_ms   = 90000u;
    /*
     * 峰值温度 250°C,不是常规的 265°C。
     *
     * 依据是功率上限算出来的,不是保守估计:按自洽热模型
     * (Rth=1.351 K/W,由「200W 稳 250°C」反解),各温度所需占空比:
     *
     *     200°C → 753‰    220°C → 850‰    250°C → 1000‰
     *     265°C → 1078‰   280°C → 1158‰   (超过满量程)
     *
     * 200W 的加热片在这个结构上最多稳到 250°C。把曲线峰值设成
     * 265°C 会让状态机永远等不到"到达峰值",回流阶段卡死或
     * 长时间满功率干烧 —— 后者更危险,因为安全切断阈值也在
     * 265°C,理论上永远触发不了。
     *
     * 无铅焊膏的回流峰值通常要求 245~260°C。250°C 偏低但可用,
     * 若要更高必须换更大功率的加热片。这个限制写在 README 里。
     */
    p.reflow_temp_dc    = 2500;  /* 250.0 °C,受 200W 功率上限约束 */
    p.reflow_soak_ms    = 60000u;
    p.preheat_rate_dc_s = 10u;   /* 1.0 °C/s */
    p.reflow_rate_dc_s  = 15u;   /* 1.5 °C/s */
    return p;
}

pid_gains_t ctrl_default_gains(void)
{
    pid_gains_t g;

    /*
     * 增益是按"比例带 + 积分时间"整定的,不照抄任何现成数值。
     *
     * 先看稳态需要多少输出。用自洽的热模型(Rth=1.351 K/W,
     * 由「200W 稳 250°C」反解)算各温度所需占空比:
     *
     *     140°C →  479‰      200°C →  753‰      250°C → 1000‰
     *
     * 也就是说工作点分布在 500~1000‰,而满量程只有 1000‰。
     * 这个事实决定了整定策略:比例项**必须**偏小,否则在 250°C
     * 附近一点点误差就把输出顶到饱和;稳态误差靠积分消掉。
     *
     * 比例带取 40°C:
     *   Kp = 1000‰ / 40°C = 25 ‰/°C  →  kp_q10 = 25 × 1024 = 25600
     *
     * 积分时间取 Ti = 40 s,比热时间常数(τ ≈ C·Rth ≈ 31 s)略大,
     * 保证不因为积分过快而振荡:
     *   Ki = Kp / Ti = 25 / 40 = 0.625 ‰/(°C·s)
     *      → ki_q10 = 0.625 × 1024 ≈ 640
     *
     * 为什么上一版的 Ki=410 不行:仿真里恒温 200°C 卡在 188°C。
     * 12°C 的稳态误差需要积分补上约 300‰,而 Ki=410 时每周期
     * 只能积 4 个千分点,要 75 秒才补上,再加上 i_max 截断,
     * 系统就停在了那个偏低的平衡点。Ki 提高到 640 后收敛正常。
     *
     * 微分项为 0:热系统惯性大(τ≈31s),温度信号本身平滑,
     * 微分只会放大 ADC 噪声。这是"不用"而不是"还没加"。
     */
    g.kp_q10 = 25600;     /* Kp = 25 ‰/°C,比例带 40°C */
    g.ki_q10 = 640;       /* Ki = 0.625 ‰/(°C·s),Ti = 40 s */
    g.kd_q10 = 0;         /* 热系统不用微分 */
    g.i_max  = 800;       /* 积分项限幅 ±800‰,覆盖 500~1000 的工作点 */
    return g;
}

void ctrl_start_constant(ctrl_state_t *c, int16_t target_dc, uint32_t now_ms)
{
    if (c == NULL) return;
    c->mode           = CTRL_MODE_CONSTANT;
    c->stage          = REFLOW_STAGE_DONE;
    c->target_dc      = safety_clamp_setpoint(target_dc);
    c->setpoint_dc    = c->target_dc;   /* 恒温模式没有斜坡 */
    c->integral       = 0;
    c->output         = 0;
    c->last_temp_dc   = 0;
    c->last_update_ms = now_ms;
    c->progress_pct   = 0u;
}

void ctrl_start_reflow(ctrl_state_t *c, uint32_t now_ms)
{
    if (c == NULL) return;
    c->mode                = CTRL_MODE_REFLOW;
    c->stage               = REFLOW_STAGE_PREHEAT_RAMP;
    c->setpoint_dc         = 0;
    c->target_dc           = c->profile.preheat_temp_dc;
    c->integral            = 0;
    c->output              = 0;
    c->last_temp_dc        = 0;
    c->stage_start_ms      = now_ms;
    c->last_update_ms      = now_ms;
    c->stage_timer_running = false;
    c->progress_pct        = 0u;
}

void ctrl_stop(ctrl_state_t *c)
{
    if (c == NULL) return;
    c->mode         = CTRL_MODE_IDLE;
    c->stage        = REFLOW_STAGE_DONE;
    c->output       = 0;
    c->integral     = 0;
    c->setpoint_dc  = 0;
    c->progress_pct = 0u;
}

/**
 * 推进设定值斜坡。返回新的设定值。
 *
 * 核心是"跟随实际温度":实际落后太多就停,不追。这样进度条永远
 * 反映真实状态,不会出现"进度 80% 但温度还在 120°C"的假象。
 */
static int16_t ramp_toward(int16_t current, int16_t target,
                           uint16_t rate_dc_s, uint32_t elapsed_ms,
                           int16_t actual_dc, int16_t lag_max_dc)
{
    int32_t step;
    int16_t next;

    if (current >= target) return target;

    /* 实际温度落后设定值超过阈值:暂停推进,等温度跟上。
     * 注意比较的是"设定值 - 实际",不是"目标 - 实际"。 */
    if ((int16_t)(current - actual_dc) >= lag_max_dc) {
        return current;
    }

    /* 速率 × 时间。rate 单位 0.1°C/s,elapsed 单位 ms。
     * step = rate * elapsed / 1000,结果仍是 0.1°C。 */
    step = ((int32_t)rate_dc_s * (int32_t)elapsed_ms) / 1000;

    /* 每周期至少推进 1 个最小单位,否则 elapsed 很小时永远不动。 */
    if (step < 1) step = 1;

    next = (int16_t)(current + step);
    if (next > target) next = target;
    return next;
}

int32_t ctrl_update(ctrl_state_t *c, uint32_t now_ms,
                    int16_t temp_dc, bool allow_heat)
{
    int32_t error;
    int32_t p_term;
    int32_t d_term;
    int32_t out;
    uint32_t dt_ms;
    int16_t lag_max;

    if (c == NULL) return 0;

    dt_ms = now_ms - c->last_update_ms;
    c->last_update_ms = now_ms;

    /* 首次调用或时间回绕:不积分,只更新状态。 */
    if (dt_ms == 0u || dt_ms > 5000u) {
        dt_ms = CTRL_PERIOD_MS;
        c->last_temp_dc = temp_dc;
        return c->output;
    }

    /* ---------------- 空闲模式:输出恒 0 ---------------- */
    if (c->mode == CTRL_MODE_IDLE) {
        c->output = 0;
        c->integral = 0;
        c->last_temp_dc = temp_dc;
        return 0;
    }

    /* ---------------- 安全层否决:立即断,冻结积分 ---------------- */
    if (!allow_heat) {
        c->output = 0;
        /* 冻结而不是清零:清零会在故障恢复后从零重新积分,
         * 导致恢复初期功率严重不足。冻结保持"原来的工作点",
         * 但不再增长 —— 这样恢复后能平滑接上。 */
        c->last_temp_dc = temp_dc;
        return 0;
    }

    /* ---------------- 回流状态机推进 ---------------- */
    if (c->mode == CTRL_MODE_REFLOW) {
        uint32_t stage_elapsed = now_ms - c->stage_start_ms;

        switch (c->stage) {
        case REFLOW_STAGE_PREHEAT_RAMP:
            lag_max = RAMP_LAG_MAX_DC;
            c->setpoint_dc = ramp_toward(c->setpoint_dc,
                                         c->profile.preheat_temp_dc,
                                         c->profile.preheat_rate_dc_s,
                                         dt_ms, temp_dc, lag_max);
            c->target_dc = c->setpoint_dc;
            c->progress_pct = (uint8_t)((int32_t)c->setpoint_dc * 20
                                        / (c->profile.preheat_temp_dc > 0
                                           ? c->profile.preheat_temp_dc : 1));
            /* 到达预热温度:进入保温 */
            if (c->setpoint_dc >= c->profile.preheat_temp_dc) {
                c->stage = REFLOW_STAGE_PREHEAT_SOAK;
                c->stage_start_ms = now_ms;
                c->stage_timer_running = false;
            }
            break;

        case REFLOW_STAGE_PREHEAT_SOAK:
            /* 保温阶段设定值固定在预热温度 */
            c->setpoint_dc = c->profile.preheat_temp_dc;
            c->target_dc   = c->profile.preheat_temp_dc;
            /*
             * 计时从"实际温度也到达保温温度"开始,而不是从进入本阶段
             * 开始。否则如果实际温度还在 100°C 就开始计 90 秒,
             * 保温时间会被浪费在升温上,焊膏助焊剂活化不充分。
             */
            if (!c->stage_timer_running) {
                if (temp_dc >= (int16_t)(c->profile.preheat_temp_dc - 50)) {
                    c->stage_timer_running = true;
                    c->stage_start_ms = now_ms;
                }
            } else if (stage_elapsed >= c->profile.preheat_soak_ms) {
                c->stage = REFLOW_STAGE_REFLOW_RAMP;
                c->stage_start_ms = now_ms;
                c->stage_timer_running = false;
            }
            c->progress_pct = 25u;
            break;

        case REFLOW_STAGE_REFLOW_RAMP:
            lag_max = RAMP_LAG_REFLOW_DC;
            c->setpoint_dc = ramp_toward(c->setpoint_dc,
                                         c->profile.reflow_temp_dc,
                                         c->profile.reflow_rate_dc_s,
                                         dt_ms, temp_dc, lag_max);
            c->target_dc = c->setpoint_dc;
            {
                int32_t span = (int32_t)c->profile.reflow_temp_dc
                             - (int32_t)c->profile.preheat_temp_dc;
                int32_t done_ = (int32_t)c->setpoint_dc
                              - (int32_t)c->profile.preheat_temp_dc;
                if (span > 0) {
                    c->progress_pct = (uint8_t)(25 + done_ * 50 / span);
                } else {
                    c->progress_pct = 50u;
                }
            }
            if (c->setpoint_dc >= c->profile.reflow_temp_dc) {
                c->stage = REFLOW_STAGE_REFLOW_SOAK;
                c->stage_start_ms = now_ms;
                c->stage_timer_running = false;
            }
            break;

        case REFLOW_STAGE_REFLOW_SOAK:
            c->setpoint_dc = c->profile.reflow_temp_dc;
            c->target_dc   = c->profile.reflow_temp_dc;
            if (!c->stage_timer_running) {
                if (temp_dc >= (int16_t)(c->profile.reflow_temp_dc - 50)) {
                    c->stage_timer_running = true;
                    c->stage_start_ms = now_ms;
                }
            } else if (stage_elapsed >= c->profile.reflow_soak_ms) {
                c->stage = REFLOW_STAGE_DONE;
                c->stage_start_ms = now_ms;
            }
            c->progress_pct = 75u;
            break;

        case REFLOW_STAGE_DONE:
        default:
            /* 完成:设定值归零,靠自然冷却。不主动降温 ——
             * 没有风扇闭环,强行保持会浪费且无意义。 */
            c->setpoint_dc = 0;
            c->target_dc   = 0;
            c->progress_pct = 100u;
            c->output = 0;
            c->integral = 0;
            c->last_temp_dc = temp_dc;
            return 0;
        }
    } else {
        /* 恒温模式:设定值就是目标,不过斜坡。 */
        c->setpoint_dc = c->target_dc;
    }

    /* ---------------- PID ---------------- */

    error = (int32_t)c->setpoint_dc - (int32_t)temp_dc;

    /* 比例项:error × Kp,再按 1024 缩放。
     * 单位:error 是 0.1°C,Kp_q10 是 (千分数/°C)×1024。
     * 所以 out = error * Kp_q10 / 1024 / 10 …… 需要两次缩放。
     * 合并:out = error * Kp_q10 / 10240。 */
    p_term = (error * c->gains.kp_q10) / 10240;

    /* 微分项:对测量值求导而不是对误差求导,避免设定值跳变时
     * 产生微分冲击(derivative kick)。热系统里设定值斜坡已经平滑,
     * 这条主要是防御性写法。 */
    d_term = 0;
    if (c->gains.kd_q10 != 0 && dt_ms > 0u) {
        int32_t d_meas = (int32_t)temp_dc - (int32_t)c->last_temp_dc;
        /* d_meas 是每 dt_ms 的 0.1°C 变化量,换算到每秒 */
        int32_t rate = (d_meas * 1000) / (int32_t)dt_ms;
        /* Kd 作用在"温度上升速度"上,取负:升得快要减小输出 */
        d_term = -(rate * c->gains.kd_q10) / 10240;
    }

    /*
     * 积分项,带条件积分抗饱和。
     *
     * 判据必须用"不含积分项的输出"来判断饱和,不能用含积分的总值。
     *
     * 这一点很容易写错,而且现象很隐蔽:曾经写成 unsat = p_term +
     * d_term + integral,于是积分一旦积到某个正值,unsat 就永远
     * 大于 0、看起来没到底部;而当 p_term 很大时 unsat 又总是
     * 超过 1000,被判为"顶部饱和"而停止积分 —— 即使实际上
     * 输出还有余量。结果积分被永久冻结在很小的值,稳态误差
     * 消不掉(实测恒温 200°C 卡在 188°C,差 12°C)。
     *
     * 正确判据只看比例+微分部分:
     *   at_top    = (p + d) >= 1000  且误差仍为正 → 无余量,不积分
     *   at_bottom = (p + d) <= 0     且误差仍为负 → 无余量,不积分
     * 这样积分能正常爬到所需的工作点,饱和时又不会 windup。
     */
    {
        int32_t pd = p_term + d_term;
        bool at_top    = (pd >= (int32_t)1000);
        bool at_bottom = (pd <= 0);
        bool want_up   = (error > 0);

        if (!((at_top && want_up) || (at_bottom && !want_up))) {
            /* Ki 单位:(千分数/°C/s)×1024,乘 dt 秒数。
             * i_step = error(0.1°C) * ki_q10 / 10240 * dt_s */
            int32_t i_step = (error * c->gains.ki_q10 * (int32_t)dt_ms)
                             / (10240 * 1000);
            c->integral += i_step;
            if (c->integral > c->gains.i_max)  c->integral = c->gains.i_max;
            if (c->integral < -c->gains.i_max) c->integral = -c->gains.i_max;
        }
    }

    out = p_term + c->integral + d_term;

    /* 输出限幅。下限 0(不能制冷),上限 1000(满功率)。 */
    if (out < 0)    out = 0;
    if (out > 1000) out = 1000;

    c->output = out;
    c->last_temp_dc = temp_dc;
    return out;
}

bool ctrl_reflow_done(const ctrl_state_t *c)
{
    if (c == NULL) return true;
    return (c->mode == CTRL_MODE_IDLE) || (c->stage == REFLOW_STAGE_DONE);
}

const char *ctrl_stage_name(reflow_stage_t s)
{
    switch (s) {
    case REFLOW_STAGE_PREHEAT_RAMP: return "预热升温";
    case REFLOW_STAGE_PREHEAT_SOAK: return "预热保温";
    case REFLOW_STAGE_REFLOW_RAMP:  return "回流升温";
    case REFLOW_STAGE_REFLOW_SOAK:  return "回流保温";
    case REFLOW_STAGE_DONE:         return "完成";
    default:                        return "?";
    }
}

const char *ctrl_mode_name(ctrl_mode_t m)
{
    switch (m) {
    case CTRL_MODE_IDLE:     return "空闲";
    case CTRL_MODE_CONSTANT: return "恒温";
    case CTRL_MODE_REFLOW:   return "回流";
    default:                 return "?";
    }
}
