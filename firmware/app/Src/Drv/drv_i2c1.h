/**
 * i2c1.h - Register-level I2C1 master (PB6 = SCL, PB7 = SDA).
 *
 * Why hardware I2C1 and not bit-bang: the upstream app already spends its
 * loop budget on comm_feed() and the watchdog, and a 1024-byte full-frame
 * refresh at 400 kHz is 23.6 ms. A bit-banged 400 kHz master would need the
 * whole loop to be cycle-accurate; the peripheral does it in hardware and
 * leaves the CPU free to keep the RX ring drained.
 *
 * Every wait is bounded. A dead bus (missing module, shorted SDA) must return
 * an error to the caller, never spin: a blocked main loop also stops feeding
 * the 1 s IWDG, which turns "OLED unplugged" into "device bricked".
 */
#ifndef I2C1_H
#define I2C1_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    I2C1_OK = 0,
    I2C1_ERR_TIMEOUT,   /* a bus event never arrived inside I2C1_TIMEOUT_MS */
    I2C1_ERR_NACK,      /* address or data byte was not acknowledged         */
    I2C1_ERR_ARG        /* bad speed / pclk, nothing was touched            */
} I2C1_Status;

/** Upper bound for any single bus wait. RM0008 worst case at 100 kHz is well
 *  under 1 ms for one byte; 10 ms is two orders of magnitude of margin and
 *  still far below the 1 s watchdog. */
#define I2C1_TIMEOUT_MS 10u

/**
 * Configure PB6/PB7 as AF open-drain and bring I2C1 up.
 * @param pclk1_hz APB1 clock (36 MHz in this build: 72 MHz / PPRE1=2)
 * @param speed_hz 100000 or 400000
 * @return I2C1_OK, or I2C1_ERR_ARG if the requested combination is invalid
 */
I2C1_Status i2c1_init(uint32_t pclk1_hz, uint32_t speed_hz);

/**
 * Master transmit of one control byte followed by `len` data bytes, then STOP.
 * This is the shape an SSD1306/CH1116 wants: control byte 0x00 for commands,
 * 0x40 for display RAM. Streamed straight out of `data` so a 128-byte page
 * never costs a second buffer.
 */
I2C1_Status i2c1_write_mem(uint8_t addr7, uint8_t control,
                           const uint8_t *data, uint16_t len);

/**
 * Address-only probe: START, address+W, STOP. Returns I2C1_OK only if the
 * device acknowledged. Used by the bring-up self test; a response proves the
 * wiring and address are right, NOT which controller is fitted.
 */
I2C1_Status i2c1_probe(uint8_t addr7);

/** Real bus failures since boot: timeouts, arbitration/bus errors, and NACKs
 *  on the address of a device we expect to be there. An address *scan* that
 *  finds nothing does NOT count - that would drown the real faults. */
uint32_t i2c1_error_count(void);

/** Clear the counter (used around the bring-up self test). */
void i2c1_reset_error_count(void);

/** Actual CCR/TRISE values written by i2c1_init, for the acceptance receipt.
 *  CCR is returned as the 12-bit divider only: bit 15 (FS) is a mode flag, not
 *  part of the divider, and printing the raw register (32798 instead of 30)
 *  reads like a wildly wrong value. Use i2c1_ccr_fast_mode() for the flag. */
uint32_t i2c1_ccr(void);
uint32_t i2c1_trise(void);
bool i2c1_ccr_fast_mode(void);

#endif /* I2C1_H */
