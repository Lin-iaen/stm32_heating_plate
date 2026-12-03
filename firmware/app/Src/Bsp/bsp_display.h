/**
 * bsp_display.h - Glue between the application core and kk_ui + kk_oled.
 *
 * This is the only file that knows both sides exist. main.c calls three
 * functions; the UI layer never sees the console protocol and the console
 * never sees the display.
 *
 * Wiring (3.3 V module supply; remove the old direction switch):
 *   OLED SCL = PB6, SDA = PB7 (unchanged)
 *   EC11 CLK = PB5, DT = PB4, SW = PB3, + = 3.3 V, GND = GND
 *   Legacy INPUT=keys: UP=PB5, DOWN=PB4, OK=PB3, active low.
 *
 * PB3/PB4 start as JTAG pins. keys_init() disables JTAG but preserves SWD.
 * EC11 is sampled in SysTick, not at the OLED frame rate.
 */
#ifndef UI_PORT_H
#define UI_PORT_H

#include <stdbool.h>
#include <stdint.h>

#include "kk_ui.h"

/**
 * 初始化输入 GPIO 与 OLED 面板。返回 0 成功,-1 I2C 失败,-2 面板无应答。
 *
 * 只碰硬件,**不加载任何业务页面** —— 页面表由 ui_port_bind_app() 注入。
 */
int ui_port_init(void);

/**
 * 把业务层构造好的 App 交给导航框架并绘制第一帧。
 *
 * 由 main.c 调用,而不是让 Bsp 自己去引用 App:
 *
 *     hp_ui_init();                       // App 层:构造页面与状态
 *     ui_port_bind_app(hp_ui_app());      // Bsp 层:接管绘制
 *
 * 这样 Bsp 不认识业务,Business 也不认识面板。返回 0 成功,-3 UI 初始化失败。
 */
int ui_port_bind_app(const KK_UI_App *app);

/**
 * 注册"每帧画完后"的事件出口。
 *
 * 上层通常传 hp_ui_process_events:它把 kk_ui 的事件队列翻译成业务命令。
 * 传 NULL 表示不需要(纯面板测试)。
 */
void ui_port_set_event_sink(void (*sink)(void));

/** Sampled from SysTick; bounded GPIO/decoder work only, no bus transfers. */
void ui_port_tick_1ms(void);

/** Read queued input and drive one UI frame. Call once per main-loop pass. */
void ui_port_step(uint32_t now_ms);

/** True once ui_port_init() has succeeded; the loop skips UI work otherwise. */
bool ui_port_ready(void);

/**
 * Build-time self-test (APP_OLED_SELFTEST):
 *   1 = fill the whole panel white   (task card step 1)
 *   2 = 1 px border + centre cross + "KK-OLED OK"  (task card step 2)
 * Returns true if a self-test frame was drawn, in which case the caller should
 * not expect the normal UI to run.
 */
bool ui_port_selftest(uint32_t now_ms);

/** Last UI error code, or KK_UI_OK. Readable over the console. */
KK_UI_Status ui_port_last_status(void);

/** I2C transaction error count since boot. Readable over the console. */
uint32_t ui_port_i2c_errors(void);

#if APP_UI_METRICS
/**
 * Plain-text acceptance measurements on USART1: key-sampling gap (the real
 * bound on detection latency), frame transfer time from DWT->CYCCNT, and raw
 * key-edge counts. Enabled by -DAPP_UI_METRICS=1.
 */
void ui_port_metrics_report(void);
#endif

#if defined(APP_OLED_SELFTEST) && (APP_OLED_SELFTEST > 0)
/**
 * Plain-text bring-up report on USART1: CCR/TRISE actually programmed, a full
 * 7-bit address scan, whether the configured address answers, and the I2C
 * error count. This is what makes the three hardware facts (controller,
 * column offset, address) evidence instead of assumption.
 */
void ui_port_report(void);
#endif

#endif /* UI_PORT_H */
