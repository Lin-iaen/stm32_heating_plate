/**
 * 加热台 app - STM32F103C8T6,寄存器级,无 HAL、无 RTOS。
 *
 * ============================ 安全第一原则 ============================
 *
 * 这块板子上电后唯一必须成立的不变式:
 *
 *     MCU 不在明确控制之下时,可控硅绝不导通。
 *
 * 通路是 PA8 -> R15(10R) -> Q5(AO3400A,N-MOS) -> R16(180R) -> MOC3041
 * -> BT138。PA8 复位后是浮空输入,R14(10K) 把 Q5 栅极拉到地,Q5 关断,
 * MOC3041 的 LED 没有电流,BT138 在过零点不触发 —— 这是安全态。
 *
 * 因此本文件遵守三条硬规则:
 *   1. IWDG 在任何可能挂死的初始化之前启动。
 *   2. PA8 在任何分支里都先被写成低,再考虑别的。
 *   3. 主循环每个出口都喂狗,且喂狗点紧挨着循环顶部 —— 任何一次
 *      迭代卡住超过约 1 秒,IWDG 复位把 PA8 拉回浮空,加热自动切断。
 *
 * 为什么 IWDG 不是可选项:PA8 若停在输出高,可控硅会一直导通到烧红。
 * 这是本项目唯一会造成火灾的失效模式,而 IWDG 是唯一能在固件跑飞后
 * 仍然生效的兜底 —— 因为它跑在独立的 LSI 时钟上。
 *
 * ============================ 分区与升级 ============================
 *
 *   Bootloader 12 KB @ 0x08000000   (BLE OTA,永久驻留)
 *   App        51 KB @ 0x08003000   (本文件)
 *   配置页      1 KB @ 0x0800FC00   (64KB 片;128KB 片自动后移)
 *
 * 升级路径:BKP_DR1 写 OTA_MAGIC 后复位 -> bootloader 进 DFU -> BLE 传输。
 */
#include <stdint.h>
#include <stddef.h>

#include "flash_layout.h"
#include "protocol.h"
#include "platform.h"
#include "bsp_system.h"
#include "bsp_display.h"
#include "bsp_ntc.h"
#include "bsp_heater.h"
#include "bsp_fan.h"
#include "heater.h"
#include "safety.h"
#include "controller.h"
#include "hp_ui.h"
#include "app_ota.h"
#include "uart_proto.h"

/* ================= 系统层 ================= */

/*
 * 时钟树、SysTick、IWDG、心跳、诊断输出全部在 Bsp/bsp_system.c 里。
 * 本文件只按顺序调用它们 —— 这就是 main.c 该做的事。
 *
 * SystemInit() 由启动文件在任何 C 代码之前调用,定义在 bsp_system.c;
 * 这里不重复定义。
 */

/* ================= 温度采集 ================= */

/*
 * 采样周期。
 *
 * 下限由热惯性决定:整机 τ ≈ 26 s,每 250 ms 采一次相当于把时间常数
 * 切成一百份,分辨率远超需要。上限由超温响应的要求决定:从 265°C
 * 硬切断到实际断电必须在 200 ms 内完成,而超温判据依赖最新读数,
 * 所以采样周期不能超过 200 ms,取 100 ms 留一倍余量。
 */
#define TEMP_SAMPLE_MS 100u

/* 最近一次有效读数,0.1°C。故障时保持上次值但置 s_temp_valid=0。 */
static int16_t  s_temp_dc    = 0;
static uint8_t  s_temp_valid = 0u;
static ntc_status_t s_ntc_status = NTC_ERR_OUT_OF_TABLE;

static void temp_poll(uint32_t now_ms)
{
    static uint32_t next_ms = 0u;
    ntc_sample_t s;

    if ((int32_t)(now_ms - next_ms) < 0) return;
    next_ms = now_ms + TEMP_SAMPLE_MS;

    s = ntc_read();
    s_ntc_status = s.status;
    if (s.status == NTC_OK) {
        s_temp_dc    = s.temp_dc;
        s_temp_valid = 1u;
    } else {
        /*
         * 读数故障时不清零 s_temp_dc,而是打上无效标记。
         * 理由:屏上显示 0°C 会让人误以为"凉了,可以摸",而实际可能
         * 正在加热;显示上次值加故障标记才是诚实的。是否加热由
         * 上层用 s_ntc_status 决定,不看这个温度值。
         */
        s_temp_valid = 0u;
    }
}

/* ================= 加热与安全 ================= */

static heater_t      s_heater;
static safety_state_t s_safety;
static ctrl_state_t   s_ctrl;

/*
 * 控制周期。1 Hz 与热时间常数(τ ≈ C·Rth ≈ 31 s)匹配:
 * 把 31 秒切成 31 份,足够细;再快没有好处,只会让整数积累误差放大。
 */
#define CTRL_PERIOD_MS 1000u

/*
 * 加热使能总开关。
 *
 * **当前为 0**:高压段(BT138、MOC3041、R16/R17/R18/R24、C18)未装配,
 * 也没有 220V 可用。打开它需要同时满足:
 *   - 高压段装配完成并检查过
 *   - NTC 三档实测通过(量程切换、断线检测都验证过)
 *   - 空载与轻载下用示波器确认过 PA8 波形与过零触发行为
 *
 * 这个开关是编译期的,不是运行期的运行时变量 —— 避免"忘了关"。
 */
#define HEATER_OUTPUT_ENABLED 0

/*
 * 风机状态下推。
 *
 * kk_ui 的 BOOL 菜单项由它**直接改写绑定变量**,不产生事件 —— 所以
 * 没有"风扇被打开了"这种回调可等,只能每轮轮询。这里只在状态变化时
 * 写寄存器,稳态下开销是一次布尔比较。
 *
 * 为什么不放在 ui_data_poll 里:那个函数有 100ms 节流(命令处理除外),
 * 而风机是用户能立刻看到结果的执行机构,延迟一帧没意义。
 *
 * 风机与加热器不同,**没有安全兜底**:风扇失控最多把东西吹凉,
 * 不会造成火灾,所以不需要像 PA8 那样做 force_off 或看门狗联动。
 */
static void fan_poll(void)
{
    static bool applied = false;
    bool want = hp_ui_fan_on();

    if (want != applied) {
        bsp_fan_set(want);
        applied = want;
    }
}

static void control_poll(uint32_t now_ms)
{
    static uint32_t next_ms = 0u;
    bool allow;
    int32_t duty;

    if ((int32_t)(now_ms - next_ms) < 0) return;
    next_ms = now_ms + CTRL_PERIOD_MS;

    /*
     * 顺序是有意的,不能调换:
     *
     *   安全层判定  →  控制器算占空比  →  加热器执行
     *
     * 控制器拿到的 allow_heat 来自安全层,而加热器的输出还要再过
     * 一次安全层 —— 两道检查。第二道防的是"控制器自己有 bug 但
     * 安全层已经否决"的情况,因为 safety_is_clear() 是纯读函数,
     * 再问一次不会改变状态。
     */
    {
        ntc_sample_t s;
        /* 重新构造一份采样交给安全层:temp_poll 里已经读过,
         * 这里用同一份数据。s_ntc_status 与 s_temp_dc 是一致的。 */
        s.temp_dc = s_temp_dc;
        s.status  = s_ntc_status;
        s.raw     = 0;
        s.range   = NTC_RANGE_COLD;
        allow = safety_evaluate(&s_safety, now_ms, &s);
    }

    duty = ctrl_update(&s_ctrl, now_ms, s_temp_dc, allow);

    /* 第二道检查:安全层否决时无论控制器给出什么都关断。
     * 注意这里用 s_safety 的当前状态,不是上面那次 evaluate 的返回值 ——
     * 如果 evaluate 刚刚触发了锁存,is_clear 已经是 false。 */
    if (!safety_is_clear(&s_safety)) {
        heater_disable(&s_heater);
        return;
    }

    if (HEATER_OUTPUT_ENABLED) {
        heater_set_duty(&s_heater, (uint32_t)(duty < 0 ? 0 : duty));
        heater_enable(&s_heater);
    } else {
        /* 编译期关闭时保持关断。占空比照常算出来供诊断,
         * 只是不下发到引脚 —— 这样上层逻辑可以完整跑通并被观测。 */
        heater_disable(&s_heater);
    }
}

static void heater_poll(uint32_t now_ms)
{
    (void)now_ms;
    heater_tick(&s_heater);
}

/* ================= 界面数据同步与命令处理 ================= */

/**
 * 把业务状态推给 UI,并处理 UI 发回的命令。
 *
 * 每 100ms 更新一次与温度同频:更快的更新对眼睛没有意义
 * (32 行屏上一位数字的变化已经足够显眼),只会白占 I2C 带宽 ——
 * 整屏 512 字节在 400kHz 下要 13ms,60ms 一帧的话占 22%。
 */
static void ui_data_poll(uint32_t now_ms)
{
    static uint32_t next_ms = 0u;
    hp_ui_data_t d;
    hp_ui_cmd_t  cmd;

    /* 命令处理不受 100ms 节流限制:用户按了"停止"要立刻响应。 */
    cmd = hp_ui_take_cmd();
    switch (cmd) {
    case HP_UI_CMD_START_CONSTANT:
        ctrl_start_constant(&s_ctrl, hp_ui_target_dc(), now_ms);
        break;
    case HP_UI_CMD_START_REFLOW:
        ctrl_start_reflow(&s_ctrl, now_ms);
        break;
    case HP_UI_CMD_STOP:
        ctrl_stop(&s_ctrl);
        heater_disable(&s_heater);
        break;
    case HP_UI_CMD_CLEAR_FAULT:
        /* 清除安全锁存。注意 safety_reset 会让 have_sample=false,
         * 必须等到下一次有效采样才重新放行 —— 这是有意的,
         * 防止故障仍在时被立刻放行加热。 */
        safety_reset(&s_safety);
        break;
    case HP_UI_CMD_NONE:
    default:
        break;
    }

    if ((int32_t)(now_ms - next_ms) < 0) return;
    next_ms = now_ms + 100u;

    d.temp_dc        = s_temp_dc;
    d.temp_valid     = s_temp_valid ? true : false;
    d.mode           = s_ctrl.mode;
    d.stage          = s_ctrl.stage;
    d.setpoint_dc    = s_ctrl.setpoint_dc;
    d.target_dc      = hp_ui_target_dc();
    d.duty           = s_ctrl.output;
    d.progress_pct   = s_ctrl.progress_pct;
    d.heating        = (s_ctrl.output > 0) ? true : false;
    d.safety_latched = s_safety.latched;
    d.fault          = s_safety.fault;
    hp_ui_set_data(&d);
}

int main(void)
{
    /*
     * 顺序是有意的,四者都不能调换:
     *   1. IWDG 先启动 —— 后面的初始化本身也可能挂死(I2C 从设备拉低总线
     *      是常见例子),那时还没有任何保护。
     *   2. PA8 立刻压到低 —— 在碰任何其它外设之前完成。
     *   3. 再初始化 UI 与传感器。它们失败不影响安全,只影响可观测性。
     *   4. 加热器最后初始化,且**默认不使能**。
     */
    bsp_system_watchdog_start();
    heater_pin_force_off();
    bsp_fan_init();           /* PB0 置低:风机默认停 */

    /*
     * 串口是 OTA 的入口,必须尽早就绪 —— 它不依赖任何其他外设,
     * 而且如果 app 的其它部分初始化失败(比如 OLED 挂了),
     * 只要串口还能收命令,设备就仍然可以 OTA 恢复。
     */
    uart_proto_init();

    {
        heater_hw_t hw = heater_hw_default();
        heater_init(&s_heater, &hw);
        /* 不调用 heater_enable():占空比为 0 且未使能,引脚恒低。
         * 使能条件见 HEATER_OUTPUT_ENABLED 的注释。 */
    }
    safety_init(&s_safety);
    ctrl_init(&s_ctrl);

    /*
     * UI 初始化。返回值只用于诊断:
     *   -1 I2C 初始化失败   -2 OLED 无应答   -3 UI 初始化失败
     * 任一失败都不阻止设备继续运行 —— 屏坏了设备仍然是安全的,
     * 而且加热功能将来可以在无屏状态下通过 BLE 操作。
     */
    if (ui_port_init() == 0) {
        /* 业务层构造页面与状态,再由 Bsp 接管绘制 —— 注入方向是
         * App → Bsp,而不是 Bsp 反过来引用 App。 */
        hp_ui_init();
        (void)ui_port_bind_app(hp_ui_app());
        ui_port_set_event_sink(hp_ui_process_events);
    }

    /* 传感器不在这里初始化:ntc_read() 首次调用时自己完成,
     * 这样即使 GPIO 初始化失败也只是返回故障码,不会让 main 卡住。 */

    for (;;) {
        bsp_system_watchdog_feed();

        uart_proto_poll();        /* 轮询 BLE 命令(OTA 入口) */
        temp_poll(g_ticks);       /* 每 100ms 读一次温度 */
        ui_data_poll(g_ticks);    /* 业务状态推给 UI,处理 UI 命令 */
        ui_port_step(g_ticks);    /* 采样输入,再画一帧 */
        fan_poll();               /* 菜单里的风机开关下推到 PB0 */
        control_poll(g_ticks);    /* 每 1s 跑一次安全判定与控制 */
        heater_poll(g_ticks);     /* 每 1ms 推进一次半周期节拍 */

        bsp_system_heartbeat(g_ticks);   /* PC13:每 2s 两次短闪 */
    }
}
