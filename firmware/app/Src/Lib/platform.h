/**
 * platform.h - The two things the UI/OLED layer is allowed to borrow from the
 * application core: the 1 ms tick and a millisecond delay.
 *
 * Kept as a separate header so kk_oled's driver does not have to include
 * main.c's internals, and so the coupling is visible in one place instead of
 * being an implicit extern in two files.
 */
#ifndef PLATFORM_H
#define PLATFORM_H

#include <stdint.h>

/** Milliseconds since boot, incremented by SysTick_Handler in main.c. */
extern volatile uint32_t g_ticks;

/** Busy-wait for `ms` milliseconds, based on g_ticks. */
void delay_ms(uint32_t ms);

/**
 * Raw ASCII on the console UART (USART1). Used only by the bring-up self
 * test, which runs before any host session exists; the binary protocol frames
 * are still produced exclusively by send_frame().
 */
void console_puts(const char *text);

/** Unsigned decimal, for the bring-up report. */
void console_put_u32(uint32_t value);

/** Two-digit uppercase hex, for the I2C address scan. */
void console_put_hex8(uint8_t value);

/*
 * Cycle counter (DWT->CYCCNT, 72 MHz core clock).
 *
 * Used instead of g_ticks for the acceptance measurements: a full frame is
 * ~24 ms, and 1 ms tick resolution would put a +-4% error on every single
 * reading. CYCCNT gives 13.9 ns, which turns that into noise.
 */
void     cycles_init(void);
uint32_t cycles_now(void);

/** Core clock in Hz, for converting a cycle delta to microseconds. */
#define CORE_CLOCK_HZ 72000000u

#endif /* PLATFORM_H */
