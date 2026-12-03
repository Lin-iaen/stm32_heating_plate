#include "lib_ec11.h"

void ec11_init(volatile EC11_State *s, uint8_t ab, uint8_t pressed)
{
    s->previous_ab = ab & 3u;
    /* Do not count a partial turn when powered up between detents. */
    s->synchronized = (ab == 3u) ? 1u : 0u;
    s->quarter_steps = 0;
    s->pending = 0;
    s->switch_candidate = pressed ? 1u : 0u;
    s->switch_stable = s->switch_candidate;
    s->switch_ms = 0u;
}

void ec11_sample_1ms(volatile EC11_State *s, uint8_t ab, uint8_t pressed)
{
    /* 11 -> 01 -> 00 -> 10 -> 11 is positive (CLK leads DT).
     * Adjacent bounce cancels instead of creating another click. A diagonal
     * jump is ambiguous: drop the partial turn and re-sync at the idle 11.
     * Do not guess a direction from a missed sample. */
    static const int8_t transitions[16] = {
         0, -1,  1,  0,
         1,  0,  0, -1,
        -1,  0,  0,  1,
         0,  1, -1,  0
    };
    uint8_t previous = s->previous_ab;
    ab &= 3u;
    s->previous_ab = ab;
    if (!s->synchronized) {
        if (ab == 3u) s->synchronized = 1u;
    } else if ((previous ^ ab) == 3u) {
        s->quarter_steps = 0;
        s->synchronized = (ab == 3u) ? 1u : 0u;
    } else {
        int8_t delta = transitions[(previous << 2u) | ab];
        int8_t sum = (int8_t)(s->quarter_steps + delta);
        /* Emit only at a detent state, never at an intermediate bounce.
         * Full-step devices idle at 11; half-step devices idle at 11/00. */
        uint8_t detent = (ab == 3u) ||
            ((EC11_TRANSITIONS_PER_STEP == 2) && (ab == 0u));
        if (detent && (sum >= EC11_TRANSITIONS_PER_STEP ||
                       sum <= -EC11_TRANSITIONS_PER_STEP)) {
            int8_t step = (sum > 0 ? 1 : -1) * EC11_DIRECTION;
            if ((step > 0 && s->pending < 32767) ||
                (step < 0 && s->pending > -32767)) s->pending += step;
            sum = 0;
        } else if (detent) {
            /* An incomplete excursion returned to a detent: no click. */
            sum = 0;
        }
        s->quarter_steps = sum;
    }

    pressed = pressed ? 1u : 0u;
    if (pressed != s->switch_candidate) {
        s->switch_candidate = pressed;
        s->switch_ms = 0u;
    } else if (s->switch_ms < EC11_SWITCH_DEBOUNCE_MS) {
        s->switch_ms++;
        if (s->switch_ms == EC11_SWITCH_DEBOUNCE_MS)
            s->switch_stable = pressed;
    }
}
