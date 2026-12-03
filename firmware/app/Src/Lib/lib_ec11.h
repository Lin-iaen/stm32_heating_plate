#ifndef APP_EC11_H
#define APP_EC11_H

#include <stdint.h>

#ifndef EC11_TRANSITIONS_PER_STEP
#define EC11_TRANSITIONS_PER_STEP 4
#endif
#if EC11_TRANSITIONS_PER_STEP != 2 && EC11_TRANSITIONS_PER_STEP != 4
#error "EC11_TRANSITIONS_PER_STEP must be 2 or 4"
#endif
#ifndef EC11_DIRECTION
#define EC11_DIRECTION 1
#endif
#if EC11_DIRECTION != 1 && EC11_DIRECTION != -1
#error "EC11_DIRECTION must be 1 or -1"
#endif
/*
 * 这是第一级消抖。产出的 switch_stable 还会被 kk_ui 再消抖一次
 * (KK_UI_KEY_DEBOUNCE_MS),两级串联,总门槛接近两者之和 ——
 * 原来是 20+20≈40ms,按 40ms 才认,轻点基本没反应。
 *
 * 降到 4ms:EC11 触点抖动 1~5ms,4ms 刚好卡在典型值上沿;第二级
 * 8ms 负责兜底。两级相加约 12ms,既够快又不会误触。
 */
#define EC11_SWITCH_DEBOUNCE_MS 4u

/* Sampled ONLY by the 1 ms ISR; foreground drains pending with IRQs masked.
 * ab bit1 = CLK, bit0 = DT. Positive steps mean UI DOWN. No MCU dependency,
 * so the exact firmware decoder is also exercised by native regression tests. */
typedef struct {
    uint8_t previous_ab;
    uint8_t synchronized;
    int8_t quarter_steps;
    int16_t pending;
    uint8_t switch_candidate;
    uint8_t switch_stable;
    uint8_t switch_ms;
} EC11_State;

void ec11_init(volatile EC11_State *state, uint8_t ab, uint8_t pressed);
void ec11_sample_1ms(volatile EC11_State *state, uint8_t ab, uint8_t pressed);

#endif
