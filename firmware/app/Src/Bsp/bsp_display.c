/**
 * bsp_display.c - EC11/legacy-key sampling, display bring-up and kk_ui frame pump.
 *
 * Order of operations matters in three places and each one is commented at
 * the site: key priority (OK before UP/DOWN), the UI call order
 * (AppUpdate -> Update -> ProcessEvents) and the I2C address/offset selection.
 */
#include "bsp_display.h"

#include "drv_i2c1.h"
#include "kk_oled.h"
#include "kk_oled_driver.h"
#include "kk_ui_font.h"
#include "platform.h"
#include "stm32f1_reg.h"
#include "lib_ec11.h"

#include <string.h>

#ifndef OLED_I2C_ADDR7
#define OLED_I2C_ADDR7 0x3DU
#endif

/*
 * Input pin group.
 *
 *   A = the heating-plate PCB (SW2, Alps EC11L1525G01):
 *         A phase = PA2, B phase = PA1, push switch = PA3, common C/D = GND.
 *   B = the original workbench wiring:
 *         CLK = PB5, DT = PB4, SW = PB3.
 *
 * Two facts made this a build option rather than a source edit:
 *   - PA1/PA2/PA3 are NOT JTAG pins, so group A needs no SWJ_CFG remap and
 *     must not do one (it would be cargo cult, not a fix).
 *   - PB3/PB4 ARE JTAG pins (JTDO/NJTRST); group B cannot work without it.
 *
 * All six candidate pins live in CRL (pins 0..7 on both ports), so the
 * configuration code below is port-independent and only the port pointer and
 * the nibble indices differ. The #error keeps that true if someone names a
 * pin >= 8.
 */
#ifndef APP_INPUT_GPIO_A
#define APP_INPUT_GPIO_A 0
#endif
#ifndef EC11_CLK_PIN
#define EC11_CLK_PIN 5u
#endif
#ifndef EC11_DT_PIN
#define EC11_DT_PIN 4u
#endif
#ifndef EC11_SW_PIN
#define EC11_SW_PIN 3u
#endif

#if (EC11_CLK_PIN > 7u) || (EC11_DT_PIN > 7u) || (EC11_SW_PIN > 7u)
#error "EC11 pins must be 0..7: this file only writes CRL, not CRH"
#endif
#if (EC11_CLK_PIN == EC11_DT_PIN) || (EC11_CLK_PIN == EC11_SW_PIN) || \
    (EC11_DT_PIN == EC11_SW_PIN)
#error "EC11 CLK/DT/SW must be three distinct pins"
#endif

#if APP_INPUT_GPIO_A
#define INPUT_GPIO      GPIOA
#define INPUT_GPIO_EN   RCC_APB2ENR_IOPAEN
#else
#define INPUT_GPIO      GPIOB
#define INPUT_GPIO_EN   RCC_APB2ENR_IOPBEN
#endif

/** Key pins, all active low with the internal pull-up enabled. */
#define KEY_UP_PIN   EC11_CLK_PIN
#define KEY_DOWN_PIN EC11_DT_PIN
#define KEY_OK_PIN   EC11_SW_PIN

#ifndef APP_INPUT_EC11
#define APP_INPUT_EC11 1
#endif
#if APP_INPUT_EC11
static volatile EC11_State s_encoder;
static volatile uint8_t s_input_initialized;
#endif

/*
 * Encoder diagnostics live ABOVE the 1 ms sampling function because that
 * function is their only writer for the edge counter. They are plain uint32
 * counters touched from the SysTick ISR: no read-modify-write hazard for the
 * foreground because it only ever reads them, and a torn 32-bit read cannot
 * happen on Cortex-M3 for an aligned word.
 */
#if APP_UI_METRICS && APP_INPUT_EC11
static volatile uint32_t m_enc_edges = 0u;  /* raw A/B transitions, from the ISR */
static volatile uint8_t  m_enc_prev_ab = 0u;
static uint32_t          m_enc_steps = 0u;  /* detents emitted, from foreground */
#endif

/* 1 ms sampling is independent of the blocking OLED transfer. There is no
 * I2C/UART work here. SysTick also runs during the BLE reply settle delay. */
void ui_port_tick_1ms(void)
{
#if APP_INPUT_EC11
    if (s_input_initialized) {
        uint32_t idr = INPUT_GPIO->IDR;
        uint8_t ab = (uint8_t)((((idr >> KEY_UP_PIN) & 1u) << 1u) |
                              ((idr >> KEY_DOWN_PIN) & 1u));
#if APP_UI_METRICS
        /* Raw edges are counted here, not in the foreground: the UI blocks for
         * ~24 ms per frame at 400 kHz, so a foreground sample would miss most
         * of them. This counter answers "do the contacts move at all". */
        if (ab != m_enc_prev_ab) {
            m_enc_edges++;
            m_enc_prev_ab = ab;
        }
#endif
        ec11_sample_1ms(&s_encoder, ab,
                       (idr & (1u << KEY_OK_PIN)) == 0u);
    }
#endif
}

static bool s_ready = false;

/*
 * 事件出口:每帧画完后调用一次,由上层注册。
 *
 * 为什么用回调而不是直接调业务函数:本文件在 Bsp 层,业务 UI 在 App
 * 层。Bsp 若直接 include App 的头,依赖方向就反了,App 层也就再也
 * 无法单独编译 —— 而 App 层能脱离硬件编译正是分层的主要收益。
 */
static void (*s_event_sink)(void) = 0;
static bool s_selftest_drawn = false;
static KK_UI_Status s_last_status = KK_UI_OK;
static uint32_t s_last_recover_ms = 0u;

/*
 * Acceptance measurements (see the task card V7 and the frame-budget figure).
 *
 *  - loop gap: interval between two ui_port_step() calls. This is the real
 *    upper bound on key-detection latency: a press held longer than one gap
 *    cannot be missed. It is what V7 actually needs to know.
 *  - frame time: cycles spent inside KK_UI_Update() when it actually pushed a
 *    frame. Measured with DWT->CYCCNT, not the 1 ms tick.
 *  - key edges: raw transitions per key (0 -> pressed). If you press 20 times
 *    and this says 20, no press was lost. Counted per pin now that OK has its
 *    own line, so a stuck OK can be told apart from a bouncey direction key.
 *  - encoder: BOTH the raw A/B edge count and the decoded detent count. The
 *    pair is what localises a fault: edges=0 means the pins never move (wiring
 *    or a dead contact); edges>0 but steps=0 means the decoder sees motion it
 *    refuses to count (wrong EC11_STEPS, or edges too slow to reach a level);
 *    both nonzero but the UI dead means the mapping, not the input.
 */
#if APP_UI_METRICS
static uint32_t m_gap_min = 0xFFFFFFFFu, m_gap_max = 0u, m_gap_sum = 0u, m_gap_n = 0u;
static uint32_t m_frm_max = 0u, m_frm_sum = 0u, m_frm_n = 0u;
static uint32_t m_key_up = 0u, m_key_down = 0u, m_key_ok = 0u;
static uint8_t  m_prev_keys = 0u;
static uint32_t m_last_step_ms = 0u;
static bool     m_step_seen = false;
#endif

/**
 * PB3/PB4/PB5 as input with pull-up. On F103 an input-with-pull-up is CNF=10,
 * MODE=00 (nibble 0x8) plus ODR=1 for the pin.
 *
 * PB3 (JTDO) and PB4 (NJTRST) belong to the JTAG port after reset: while JTAG
 * is enabled those pins are owned by the debug port and writes to CRL have no
 * effect on them. The remap below is therefore mandatory, not cosmetic -
 * without it the OK and DOWN keys silently never work, which looks exactly
 * like a broken switch or a bad dupont wire. SWJ_CFG = 010 disables JTAG-DP
 * and keeps SW-DP alive, and SWD is the only way to flash this board by wire.
 */
static void keys_init(void)
{
    uint32_t crl;

    RCC->APB2ENR |= RCC_APB2ENR_AFIOEN | INPUT_GPIO_EN;

#if !APP_INPUT_GPIO_A
    /*
     * Group B only. PB3 (JTDO) and PB4 (NJTRST) belong to the JTAG port after
     * reset: while JTAG is enabled those pins are owned by the debug port and
     * writes to CRL have no effect on them. Without this remap the OK and DOWN
     * keys silently never work, which looks exactly like a broken switch.
     * SWJ_CFG = 010 disables JTAG-DP and keeps SW-DP alive, and SWD is the only
     * way to flash this board by wire.
     *
     * Group A (PA1/PA2/PA3) has no JTAG function, so the remap is skipped
     * rather than applied "for safety": it would only cost the debugger its
     * JTAG pins for nothing.
     */
    AFIO->MAPR = (AFIO->MAPR & ~AFIO_MAPR_SWJ_MASK) | AFIO_MAPR_SWJ_NOJTAG;
#endif

    /*
     * Input with pull-up: CNF=10, MODE=00 (nibble 0x8) plus ODR=1 for the pin.
     *
     * The 0x8 written to ODR is load-bearing on the heating-plate PCB: PA1/
     * PA2/PA3 each carry a 100 nF to ground (C10/C11/C9) and no external
     * pull-up, so the internal ~40 k pull-up is the only thing that returns
     * the pin high after the contact opens. That gives tau ~ 4 ms, i.e. an
     * edge that needs ~12 ms to reach 95 % - slower than an EC11 can turn at
     * speed. Fitting 4.7 k to 3V3 on each of the three pins drops tau to
     * ~470 us and makes 1 ms sampling solid; until then fast rotation will
     * drop steps and that is a wiring limit, not a decoder bug.
     */
    crl = INPUT_GPIO->CRL;
    crl &= ~((0xFu << (KEY_UP_PIN * 4u)) | (0xFu << (KEY_DOWN_PIN * 4u)) |
             (0xFu << (KEY_OK_PIN * 4u)));
    crl |=  ((0x8u << (KEY_UP_PIN * 4u)) | (0x8u << (KEY_DOWN_PIN * 4u)) |
             (0x8u << (KEY_OK_PIN * 4u)));
    INPUT_GPIO->CRL = crl;
    INPUT_GPIO->BSRR = (1u << KEY_UP_PIN) | (1u << KEY_DOWN_PIN) |
                       (1u << KEY_OK_PIN);   /* ODR=1: pull-up */
#if APP_INPUT_EC11
    {
        uint32_t idr = INPUT_GPIO->IDR;
        uint8_t ab = (uint8_t)((((idr >> KEY_UP_PIN) & 1u) << 1u) |
                              ((idr >> KEY_DOWN_PIN) & 1u));
        ec11_init(&s_encoder, ab, (idr & (1u << KEY_OK_PIN)) == 0u);
#if APP_UI_METRICS
        /* Seed from the real idle state. Starting at 0 would count one phantom
         * edge on the first ISR pass, since an idle EC11 reads 11 (=3), not 00. */
        m_enc_prev_ab = ab;
#endif
        s_input_initialized = 1u;
    }
#endif
}

/** Drain decoded EC11 steps and read the debounced push switch. The library
 * consumes encoder_delta directly (positive=DOWN), not synthetic UP/DOWN key
 * holds, so stopping the wheel cannot trigger key-repeat. INPUT=keys keeps
 * the legacy active-low three-key mapping and its contradictory-key rule. */
static KK_UI_Input read_keys(void)
{
    KK_UI_Input input;
#if APP_INPUT_EC11
    uint32_t primask;
    /* Atomic snapshot/drain: never lose a step arriving between the read and
     * clear. Restore the caller's interrupt state rather than always enable. */
    __asm volatile ("mrs %0, primask\ncpsid i" : "=r"(primask) :: "memory");
    input.encoder_delta = s_encoder.pending;
    s_encoder.pending = 0;
    input.keys = s_encoder.switch_stable ? (uint8_t)KK_UI_KEY_OK : 0u;
    __asm volatile ("msr primask, %0" :: "r"(primask) : "memory");
    return input;
#else
    uint32_t idr = INPUT_GPIO->IDR;
    uint8_t up = ((idr & (1u << KEY_UP_PIN)) == 0u) ? 1u : 0u;
    uint8_t down = ((idr & (1u << KEY_DOWN_PIN)) == 0u) ? 1u : 0u;
    uint8_t ok = ((idr & (1u << KEY_OK_PIN)) == 0u) ? 1u : 0u;

    input.keys = 0u;
    input.encoder_delta = 0;

    if (ok) {
        input.keys |= (uint8_t)KK_UI_KEY_OK;
    }
    if (up && down) {
        /* Contradictory: ignore the direction, keep OK. */
    } else if (up) {
        input.keys |= (uint8_t)KK_UI_KEY_UP;
    } else if (down) {
        input.keys |= (uint8_t)KK_UI_KEY_DOWN;
    }
    return input;
#endif
}

#if defined(APP_OLED_SELFTEST) && (APP_OLED_SELFTEST == 1)
/**
 * Full-screen white. Written page by page because the controller is in page
 * addressing mode: one page address, then 128 data bytes.
 * This is the step-1 bring-up frame; it deliberately does not use kk_oled.
 */
static int panel_fill_white(void)
{
    static uint8_t ones[OLED_PHYSICAL_WIDTH];
    uint8_t page;

    memset(ones, 0xFF, sizeof(ones));

    for (page = 0u; page < OLED_PHYSICAL_PAGES; ++page) {
        uint8_t command[3] = {
            (uint8_t)(0xB0u | page),
            (uint8_t)(OLED_COLUMN_OFFSET & 0x0Fu),
            (uint8_t)(0x10u | (OLED_COLUMN_OFFSET >> 4u))
        };
        if (i2c1_write_mem((uint8_t)OLED_I2C_ADDR7, 0x00u, command,
                           sizeof(command)) != I2C1_OK) {
            return -1;
        }
        if (i2c1_write_mem((uint8_t)OLED_I2C_ADDR7, 0x40u, ones,
                           sizeof(ones)) != I2C1_OK) {
            return -1;
        }
    }
    return 0;
}
#endif /* APP_OLED_SELFTEST == 1 */

int ui_port_init(void)
{
    keys_init();

    if (i2c1_init(36000000u, 400000u) != I2C1_OK) {
        return -1;
    }

    if (OLED_Init() != OLED_OK) {
        return -2;
    }

    s_last_recover_ms = g_ticks;
    return 0;
}

int ui_port_bind_app(const KK_UI_App *app)
{
    /*
     * 调用顺序是 kk_ui 明确要求的:OLED 先就绪,再初始化应用状态,
     * 最后才能把 App 交给导航框架 —— 后者会立即读 App 里的页面表
     * 并绘制第一帧。
     *
     * 这个函数刻意由上层(main.c)调用,而不是让本文件自己去调
     * hp_ui_init():Bsp 在 App 之下,如果 Bsp 直接引用 App 的头,
     * 依赖方向就反了 —— App 层也就再也无法单独编译测试。
     */
    if (KK_UI_Init(app) != KK_UI_OK) {
        return -3;
    }
    s_ready = true;
    return 0;
}

void ui_port_set_event_sink(void (*sink)(void))
{
    s_event_sink = sink;
}

bool ui_port_ready(void)
{
    return s_ready;
}

void ui_port_step(uint32_t now_ms)
{
    KK_UI_Input input;

    if (!s_ready) {
        return;
    }

    /*
     * Self-healing: kk_ui latches display faults (kk_ui_latch_display) and
     * then refuses to draw until KK_UI_RecoverDisplay() is called. Without
     * this, an OLED that browns out once would leave the panel frozen for the
     * rest of the uptime while the console kept answering PROTO_OK. Retry at
     * most every 500 ms so a permanently dead panel costs one I2C timeout per
     * half second, not one per loop pass.
     */
    if (s_last_status == KK_UI_DISPLAY_ERROR ||
        s_last_status == KK_UI_DISPLAY_TIMEOUT) {
        if ((now_ms - s_last_recover_ms) >= 500u) {
            s_last_recover_ms = now_ms;
            (void)KK_UI_RecoverDisplay();
        }
    }

    /*
     * Drain input before drawing. In EC11 mode SysTick samples the contacts
     * every millisecond while OLED refresh blocks this foreground. Legacy
     * keys are still read once per foreground pass.
     */
    input = read_keys();

#if APP_UI_METRICS
    /* Loop gap: how often the keys are sampled at all. */
    if (m_step_seen) {
        uint32_t gap = now_ms - m_last_step_ms;
        if (gap < m_gap_min) m_gap_min = gap;
        if (gap > m_gap_max) m_gap_max = gap;
        m_gap_sum += gap;
        m_gap_n++;
    }
    m_last_step_ms = now_ms;
    m_step_seen = true;

    /* Key edges: counted on the raw combined value, so both-keys (= OK) is
     * distinguishable from a single key. Bounce would inflate this number;
     * with a wire to GND there is essentially none. */
    if (input.keys != m_prev_keys) {
        /* Rising edge per bit, so "OK held while pressing UP" counts as one of
         * each rather than as one combined transition. */
        uint8_t rising = (uint8_t)(input.keys & ~m_prev_keys);
        if (rising & KK_UI_KEY_OK)   m_key_ok++;
        if (rising & KK_UI_KEY_UP)   m_key_up++;
        if (rising & KK_UI_KEY_DOWN) m_key_down++;
        m_prev_keys = input.keys;
    }
#if APP_INPUT_EC11
    /* Count detents AFTER read_keys() drained them: a nonzero delta here means
     * the decoder emitted a step the UI is about to consume. */
    if (input.encoder_delta > 0)      m_enc_steps += (uint32_t)input.encoder_delta;
    else if (input.encoder_delta < 0) m_enc_steps += (uint32_t)(-input.encoder_delta);
#endif
#endif

#if APP_UI_METRICS
    {
        uint32_t t0 = cycles_now();
        s_last_status = KK_UI_Update(now_ms, input);
        {
            uint32_t dt = cycles_now() - t0;
            /* Anything over 5 ms means a frame actually went out over I2C;
             * the idle path returns in microseconds. */
            if (dt > (CORE_CLOCK_HZ / 200u)) {
                m_frm_n++;
                m_frm_sum += dt;
                if (dt > m_frm_max) m_frm_max = dt;
            }
        }
    }
#else
    s_last_status = KK_UI_Update(now_ms, input);
#endif
    /*
     * 把 kk_ui 的事件队列交给上层翻译成业务命令。放在 UI 更新之后,
     * 这样本帧产生的动作下一帧就能被业务层取到。
     *
     * 用回调而不是直接调 hp_ui_process_events():本文件在 Bsp 层,
     * 不允许引用 App 的用户界面模块。
     */
    if (s_event_sink) s_event_sink();
}

#if APP_UI_METRICS
/** Print avg/max in microseconds from a cycle sum and count. */
static void put_us(uint32_t cycles) {
    console_put_u32(cycles / (CORE_CLOCK_HZ / 1000000u));
}

void ui_port_metrics_report(void) {
    console_puts("--- UI metrics ---\r\n");

    console_puts("loop gap ms: min=");
    console_put_u32(m_gap_n ? m_gap_min : 0u);
    console_puts(" avg=");
    console_put_u32(m_gap_n ? (m_gap_sum / m_gap_n) : 0u);
    console_puts(" max=");
    console_put_u32(m_gap_max);
    console_puts(" n=");
    console_put_u32(m_gap_n);
    console_puts("\r\n");

    console_puts("frame us: avg=");
    put_us(m_frm_n ? (m_frm_sum / m_frm_n) : 0u);
    console_puts(" max=");
    put_us(m_frm_max);
    console_puts(" frames=");
    console_put_u32(m_frm_n);
    console_puts("\r\n");

    console_puts("key edges: up=");
    console_put_u32(m_key_up);
    console_puts(" down=");
    console_put_u32(m_key_down);
    console_puts(" ok=");
    console_put_u32(m_key_ok);
    console_puts(" total=");
    console_put_u32(m_key_up + m_key_down + m_key_ok);
    console_puts("\r\n");

#if APP_INPUT_EC11
    /*
     * Read this as a pair, never as one number:
     *   ab_edges=0                        -> the pins never change level.
     *                                        Wiring, common not grounded, or a
     *                                        dead contact. Firmware cannot help.
     *   ab_edges>0, detents=0             -> motion arrives but never completes a
     *                                        detent. Either the wrong
     *                                        EC11_STEPS (try 2), or the 100 nF on
     *                                        PA1/PA2/PA3 slows the edge past the
     *                                        next sample.
     *   detents>0 but the UI does not move -> input is fine, the page mapping
     *                                        is not.
     * Note detents counts only steps the UI consumed; kk_ui drains encoder_delta
     * through read_keys(), so this is post-decode, not post-draw.
     */
    console_puts("ec11: ab_edges=");
    console_put_u32(m_enc_edges);
    console_puts(" detents=");
    console_put_u32(m_enc_steps);
    console_puts(" steps/cfg=");
    console_put_u32(EC11_TRANSITIONS_PER_STEP);
    console_puts(" dir=");
    console_put_u32(EC11_DIRECTION);
    console_puts("\r\n");
#endif

    console_puts("ui status=");
    console_put_u32((uint32_t)s_last_status);
    console_puts(" i2c_errors=");
    console_put_u32(i2c1_error_count());
    console_puts("\r\n");
}
#endif

KK_UI_Status ui_port_last_status(void)
{
    return s_last_status;
}

uint32_t ui_port_i2c_errors(void)
{
    return i2c1_error_count();
}

/**
 * Build-time self test. Uses kk_oled (not raw I2C) so the whole stack is
 * exercised: geometry, clipping, font rendering and the blocking transfer.
 */
bool ui_port_selftest(uint32_t now_ms)
{
    (void)now_ms;
    if (s_selftest_drawn) {
        return true;
    }

    keys_init();
    if (i2c1_init(36000000u, 400000u) != I2C1_OK) {
        return false;
    }

    /*
     * OLED_Init() sends the controller initialisation sequence, clears every
     * page and only then turns the panel on. Running it first is what makes
     * the two frames below meaningful: without it the panel is still in its
     * power-on (display-off) state and "nothing lights up" proves nothing.
     */
    if (OLED_Init() != OLED_OK) {
        return false;
    }

#if APP_OLED_SELFTEST == 1
    /*
     * Step 1 frame: uniform white, no geometry at all.
     * What it proves: wiring, I2C address, controller init sequence.
     * What it cannot prove: column offset - a wrong offset still shows a
     * uniformly lit panel. That is what step 2 is for.
     */
    if (panel_fill_white() != 0) {
        return false;
    }
#else
    /*
     * Step 2 frame: geometry. The border is drawn with the same primitives the
     * acceptance criteria count, so "left/right = 64 px, top/bottom = 128 px"
     * is checkable by eye. A wrong OLED_COLUMN_OFFSET shows up here as the
     * border's left edge being clipped or floating.
     */
    {
        uint16_t width = OLED_GetWidth();
        uint16_t height = OLED_GetHeight();
        int16_t text_x = (int16_t)((width - OLED_GetUTF8Width("KK-OLED OK")) / 2);
        int16_t text_y = (int16_t)((height - 14) / 2);

        OLED_Clear();
        /* Full-panel frame plus centre cross: a wrong column offset or a wrong
         * panel height shows up immediately as a clipped / offset border. */
        OLED_DrawFrame(0, 0, width, height);
        OLED_DrawHLine(0, (int16_t)(height / 2), width);
        OLED_DrawVLine((int16_t)(width / 2), 0, height);
        OLED_SetFont(kk_font_ui_body);
        OLED_DrawUTF8(text_x, text_y, "KK-OLED OK");
    }
    if (OLED_Update() != OLED_OK) {
        return false;
    }
#endif

    s_selftest_drawn = true;
    return true;
}

#if defined(APP_OLED_SELFTEST) && (APP_OLED_SELFTEST > 0)
void ui_port_report(void)
{
    uint8_t addr;
    bool found = false;

    console_puts("\r\n--- OLED bring-up ---\r\n");
    console_puts("pclk1=36000000 ccr=");
    console_put_u32(i2c1_ccr());
    console_puts(i2c1_ccr_fast_mode() ? " (FS=1)" : " (FS=0)");
    console_puts(" trise=");
    console_put_u32(i2c1_trise());
    console_puts("\r\n");

    console_puts("scan(7bit ACK): ");
    i2c1_reset_error_count();   /* do not let the scan pollute the fault count */
    for (addr = 0x08u; addr <= 0x77u; ++addr) {
        if (i2c1_probe(addr) == I2C1_OK) {
            console_put_hex8(addr);
            console_puts(" ");
            found = true;
        }
    }
    if (!found) {
        console_puts("none");
    }
    console_puts("\r\n");

    console_puts("configured addr=0x");
    console_put_hex8((uint8_t)OLED_I2C_ADDR7);
    console_puts(" col_offset=");
    console_put_u32((uint32_t)OLED_COLUMN_OFFSET);
    console_puts(" -> ");
    console_puts((i2c1_probe((uint8_t)OLED_I2C_ADDR7) == I2C1_OK)
                     ? "ACK" : "NO ACK");
    console_puts("\r\n");

    console_puts("selftest=");
    console_put_u32((uint32_t)APP_OLED_SELFTEST);
    console_puts(" drawn=");
    console_puts(s_selftest_drawn ? "yes" : "no");
    console_puts(" i2c_errors=");
    console_put_u32(i2c1_error_count());
    console_puts("\r\n");
}
#endif
