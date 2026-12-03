/**
 * controller.h - 温度控制器:恒温模式 + 回流曲线。
 *
 * ===================== 输出定义 =====================
 *
 * 输出是占空比千分数(0..1000),直接喂给 heater_set_duty()。
 * 这与开源版的 0..255 PWM 计数是不同量纲,所以它的 KP/KI/KD
 * 数值一个都不能套用(见 docs/上游参考.md)。
 *
 * ===================== 增益怎么来的 =====================
 *
 * 热参数(68×70mm、2mm 铝板、200W):
 *
 *   热容 C ≈ 23 J/K
 *   由「200W 稳态 250°C」反推 Rth ≈ 1.125 K/W
 *   时间常数 τ = C·Rth ≈ 26 s
 *
 * 按 λ 整定(λ = τ/3,内模法):
 *
 *   Kp ≈ 1/(λ·增益系数) → 用占空比输出时 Kp ≈ 0.013 /°C
 *   也就是 1°C 误差给 1.3% 占空比
 *   Ti ≈ τ ≈ 26 s
 *
 * 这些是**模型估计**,实际整定要靠实测。所以增益写成可调参数,
 * 并把"阶跃响应"做成可测的形式(见 tests/test_controller.py 的
 * 闭环仿真)。
 *
 * ===================== 为什么必须有抗积分饱和 =====================
 *
 * 加热只能加热不能制冷,所以输出饱和在 0 或 1000 是常态(升温时
 * 顶到 1000,保温时接近 0)。如果积分项在饱和期间继续累加,温度
 * 到达设定值后积分已经巨大,输出会保持满功率很久 —— 造成大幅
 * 超调,在 250°C 上冲过 265°C 就会触发安全切断。
 *
 * 处理方式是**条件积分**:输出已饱和且误差方向会加深饱和时,
 * 停止积分。这是标准做法,不是补丁。
 *
 * ===================== 回流曲线 =====================
 *
 * 四段(与开源版结构相同,数值待实测):
 *
 *   1. 预热升温  25 → 140°C  按 1.0 °C/s 斜坡
 *   2. 预热保温  140°C       90 s
 *   3. 回流升温  140 → 265°C 按 1.5 °C/s 斜坡
 *   4. 回流保温  265°C       60 s
 *
 * 关键改进:**设定值斜坡跟随实际温度**。开源版的写法是每秒无条件
 * 把设定值加 3°C,不管实际温度跟不跟得上。功率不足时设定值会一路
 * 跑到目标而实际温度远远落后,积分项累积成巨大 windup。
 *
 * 本实现:实际温度落后设定值超过 RAMP_LAG_MAX_DC 时暂停推进设定值,
 * 等实际温度跟上。这样"进度"反映真实状态,不会假性完成。
 */
#ifndef CONTROLLER_H
#define CONTROLLER_H

#include <stdint.h>
#include <stdbool.h>

/** 工作模式。 */
typedef enum {
    CTRL_MODE_IDLE = 0,       /**< 空闲,不加热 */
    CTRL_MODE_CONSTANT,       /**< 恒温:稳在设定值 */
    CTRL_MODE_REFLOW,         /**< 回流:跑完整曲线 */
    CTRL_MODE_COUNT
} ctrl_mode_t;

/** 回流阶段。 */
typedef enum {
    REFLOW_STAGE_PREHEAT_RAMP = 0,  /**< 预热升温 */
    REFLOW_STAGE_PREHEAT_SOAK,      /**< 预热保温 */
    REFLOW_STAGE_REFLOW_RAMP,       /**< 回流升温 */
    REFLOW_STAGE_REFLOW_SOAK,       /**< 回流保温 */
    REFLOW_STAGE_DONE,              /**< 完成 */
    REFLOW_STAGE_COUNT
} reflow_stage_t;

/** 回流曲线参数。全部温度单位 0.1°C。 */
typedef struct {
    int16_t  preheat_temp_dc;     /**< 预热目标,默认 1400 */
    uint32_t preheat_soak_ms;     /**< 预热保温时长,默认 90000 */
    int16_t  reflow_temp_dc;      /**< 回流峰值,默认 2650 */
    uint32_t reflow_soak_ms;      /**< 回流保温时长,默认 60000 */
    uint16_t preheat_rate_dc_s;   /**< 预热升速率,0.1°C/s,默认 10 */
    uint16_t reflow_rate_dc_s;    /**< 回流升速率,0.1°C/s,默认 15 */
} reflow_profile_t;

/** PID 参数。输出为占空比千分数。 */
typedef struct {
    int32_t kp_q10;    /**< Kp × 1024。默认 13 ≈ 0.0127 /°C */
    int32_t ki_q10;    /**< Ki × 1024。每采样周期的积分增益 */
    int32_t kd_q10;    /**< Kd × 1024。默认 0,热系统不需要微分 */
    int32_t i_max;     /**< 积分项限幅(千分数),默认 400 */
} pid_gains_t;

/** 控制器状态。 */
typedef struct {
    ctrl_mode_t     mode;
    reflow_stage_t  stage;
    int16_t         setpoint_dc;      /**< 当前设定值(斜坡输出) */
    int16_t         target_dc;        /**< 恒温模式的目标 / 回流峰值 */
    int32_t         output;           /**< 当前占空比千分数输出 */
    int32_t         integral;         /**< 积分累积量(千分数) */
    int16_t         last_temp_dc;     /**< 上次温度,用于微分 */
    uint32_t        stage_start_ms;   /**< 当前阶段起始时刻 */
    uint32_t        last_update_ms;   /**< 上次控制周期时刻 */
    bool            stage_timer_running; /**< 保温阶段计时是否已启动 */
    uint8_t         progress_pct;     /**< 回流进度 0..100,给 UI 用 */
    reflow_profile_t profile;
    pid_gains_t     gains;
} ctrl_state_t;

/** 用默认参数初始化。 */
void ctrl_init(ctrl_state_t *c);

/** 进入恒温模式,目标温度(会被钳到安全范围)。 */
void ctrl_start_constant(ctrl_state_t *c, int16_t target_dc, uint32_t now_ms);

/** 启动回流曲线。 */
void ctrl_start_reflow(ctrl_state_t *c, uint32_t now_ms);

/** 停止加热,回到空闲。 */
void ctrl_stop(ctrl_state_t *c);

/**
 * 执行一个控制周期。建议 1 Hz(与热时间常数 τ≈26s 匹配)。
 *
 * 调用频率不能太慢:恒温模式的积分作用依赖固定周期,周期变化会让
 * 等效积分增益漂移。1 Hz 时 26s 的时间常数被切成 26 份,够细。
 *
 * temp_dc 是当前温度,allow_heat 是安全层给出的放行位。allow_heat
 * 为 false 时输出强制为 0,且积分项被冻结 —— 不让积分在禁止期
 * 继续累积。
 *
 * 返回本次的占空比千分数(0..1000)。调用方负责把它交给
 * heater_set_duty(),并自己再检查一次安全层。
 */
int32_t ctrl_update(ctrl_state_t *c, uint32_t now_ms,
                    int16_t temp_dc, bool allow_heat);

/** 回流是否已完成。 */
bool ctrl_reflow_done(const ctrl_state_t *c);

/** 阶段名,给 UI 显示。 */
const char *ctrl_stage_name(reflow_stage_t s);

/** 模式名,给 UI 显示。 */
const char *ctrl_mode_name(ctrl_mode_t m);

/** 默认回流曲线。 */
reflow_profile_t ctrl_default_profile(void);

/** 默认 PID 增益。 */
pid_gains_t ctrl_default_gains(void);

#endif /* CONTROLLER_H */
