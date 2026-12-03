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

#include "stm32f1_reg.h"
#include "flash_layout.h"
#include "protocol.h"
#include "crc.h"
#include "platform.h"
#include "ui_port.h"
#include "sensor/ntc.h"
#include "control/heater.h"
#include "control/safety.h"
#include "control/controller.h"
#include "hp_ui.h"
#include "ota.h"
#include "uart_proto.h"

/* ================= 系统时钟与 SysTick ================= */

volatile uint32_t g_ticks = 0;   /* 开机毫秒数,SysTick 递增 */

static void clock_init_72mhz(void)
{
    /* HSE 8MHz -> PLL x9 = 72MHz。与 bootloader 用同一棵时钟树,这样两边
     * 的 UART 波特率完全一致 —— 波特率不一致曾是原项目 OTA 失败的根因。 */
    RCC->CFGR = RCC_CFGR_SW_HSI;
    while ((RCC->CFGR & (3u << 2)) != 0) { }

    RCC->CR &= ~RCC_CR_PLLON;
    RCC->CR |= RCC_CR_HSEON;
    {
        volatile uint32_t to = 2000000u;
        while (!(RCC->CR & RCC_CR_HSERDY) && --to) { }
    }

    if (RCC->CR & RCC_CR_HSERDY) {
        FLASH->ACR = FLASH_ACR_LATENCY_2 | FLASH_ACR_PRFTBE;
        uint32_t cfg = RCC_CFGR_PLLSRC_HSE | RCC_CFGR_PLLMUL9 |
                       RCC_CFGR_PPRE1_DIV2 | RCC_CFGR_PPRE2_DIV1 |
                       RCC_CFGR_HPRE_DIV1;
        /* 这里不设 ADCPRE:某些 F103 克隆片的 ADC 在分频后无法完成转换
         * (div4 不稳,div6/div8 直接挂死)。复位默认 div2 (=PCLK2/2 =
         * 36MHz) 可用,虽然超出正品 F103 的规格。 */
        RCC->CFGR = cfg;
        RCC->CR |= RCC_CR_PLLON;
        while (!(RCC->CR & RCC_CR_PLLRDY)) { }
        RCC->CFGR = cfg | RCC_CFGR_SW_PLL;
        while ((RCC->CFGR & (3u << 2)) != (2u << 2)) { }
    }
}

void SystemInit(void)
{
    clock_init_72mhz();
    SCB->VTOR = APP_BASE;          /* 向量表搬到 app 镜像 */
    SysTick->LOAD = 72000u - 1u;   /* 72MHz / 1000 = 1ms */
    SysTick->VAL  = 0;
    SysTick->CTRL = 7u;            /* ENABLE | TICKINT | CLKSOURCE */
}

void delay_ms(uint32_t ms)
{
    uint32_t start = g_ticks;
    while ((g_ticks - start) < ms) { }
}

void SysTick_Handler(void)
{
    g_ticks++;
    ui_port_tick_1ms();   /* 1ms 采样编码器,不依赖主循环速度 */
}

/* ================= 硬件看门狗 ================= */

/**
 * IWDG,约 1 秒超时。这不是可选项,见文件头的安全说明。
 *
 * LSI 约 40kHz(数据手册 30~60kHz)。预分频 64 时计数频率约 625Hz,
 * 重装值 625 给出约 1 秒。LSI 误差可达 ±50%,所以实际超时在
 * 0.7~1.5 秒之间 —— 喂狗周期必须远小于 0.7 秒。
 */
#define IWDG_RELOAD 625u

static void iwdg_start(void)
{
    /* 调试时冻结 IWDG,否则单步会被复位打断。仅在 SWD 核心停机时生效,
     * 正常运行不受影响。 */
    DBGMCU->CR |= DBGMCU_CR_IWDG_STOP;

    IWDG->KR = 0xCCCCu;   /* 启动;之后无法用软件关闭,只能等复位 */
    IWDG->KR = 0x5555u;   /* 允许写 PR/RLR */
    IWDG->PR = 4u;        /* /64 */
    IWDG->RLR = IWDG_RELOAD;
    (void)IWDG->SR;
    IWDG->KR = 0xAAAAu;   /* 立即重装,保证从满周期开始 */
}

void iwdg_feed(void)
{
    IWDG->KR = 0xAAAAu;
}

/* ================= PA8 加热安全锁 ================= */

/**
 * 把 PA8 钉在低电平。
 *
 * Q5 是 N-MOS:栅极低 = 关断 = MOC3041 无电流 = 可控硅不触发。
 * 所以低电平就是安全态,不存在"忘记初始化就默认开着"的可能。
 *
 * 放在这里而不是 heater 模块里,是因为它必须在 UI、ADC、任何可能
 * 挂死的初始化之前执行。业务层的 heater_init() 之后再接管这个引脚。
 */
static void heater_pin_force_off(void)
{
    RCC->APB2ENR |= RCC_APB2ENR_IOPAEN;

    uint32_t crh = GPIOA->CRH;
    crh &= ~(0xFu << 0);           /* PA8 = CRH 位 0..3 */
    crh |=  (0x2u << 0);           /* 推挽输出 2MHz */
    GPIOA->CRH = crh;
    GPIOA->BRR = (1u << 8);        /* PA8 = 低 = 加热关闭 */
}

/* ================= 主 ================= */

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
    iwdg_start();
    heater_pin_force_off();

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
    (void)ui_port_init();

    /* 传感器不在这里初始化:ntc_read() 首次调用时自己完成,
     * 这样即使 GPIO 初始化失败也只是返回故障码,不会让 main 卡住。 */

    for (;;) {
        iwdg_feed();

        uart_proto_poll();        /* 轮询 BLE 命令(OTA 入口) */
        temp_poll(g_ticks);       /* 每 100ms 读一次温度 */
        ui_data_poll(g_ticks);    /* 业务状态推给 UI,处理 UI 命令 */
        ui_port_step(g_ticks);    /* 采样输入,再画一帧 */
        control_poll(g_ticks);    /* 每 1s 跑一次安全判定与控制 */
        heater_poll(g_ticks);     /* 每 1ms 推进一次半周期节拍 */

        /*
         * PC13 心跳:每 2 秒两次短闪,与 bootloader 和诊断固件的节奏一致,
         * 便于"设备还活着"和"卡在启动里"这两种情况在肉眼上区分开。
         */
        {
            uint32_t t = g_ticks % 2000u;
            if (t < 200u || (t >= 400u && t < 600u)) {
                GPIOC->BSRR = (1u << (13u + 16u));   /* 低 = 亮(共阳) */
            } else {
                GPIOC->BSRR = (1u << 13);
            }
        }
    }
}
