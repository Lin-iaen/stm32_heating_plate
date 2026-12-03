/**
 * i2c1.c - Register-level I2C1 master for the OLED bus (PB6 = SCL, PB7 = SDA).
 *
 * Clocking in this build: HSE 8 MHz -> PLL x9 = 72 MHz SYSCLK, PPRE1 = /2,
 * so PCLK1 = 36 MHz. The numbers below follow RM0008 §26.6.9 and are
 * recomputable by hand:
 *
 *   100 kHz: CCR = PCLK1 / (2 * 100e3) = 180,  TRISE = 1000 ns * PCLK1 + 1 = 37
 *   400 kHz: CCR = PCLK1 / (3 * 400e3) =  30,  TRISE =  300 ns * PCLK1 + 1 = 12
 *
 * (400 kHz uses DUTY = 0, i.e. the 1:2 Tlow:Thigh ratio.)
 *
 * The pins MUST be alternate-function open-drain. Push-pull on an I2C bus
 * shorts the line whenever the slave pulls it low while the master drives
 * high - that damages the module, not just the waveform.
 *
 * No interrupt and no DMA are used. A 1024-byte frame at 400 kHz is ~24 ms of
 * pure bus time, and every wait below is bounded by I2C1_TIMEOUT_MS so a dead
 * bus reports an error instead of stalling the watchdog.
 */
#include "drv_i2c1.h"

#include "stm32f1_reg.h"

/* SR1 bits (RM0008 §26.6.1) */
#define I2C_SR1_SB      (1u << 0)
#define I2C_SR1_ADDR    (1u << 1)
#define I2C_SR1_BTF     (1u << 2)
#define I2C_SR1_TXE     (1u << 7)
#define I2C_SR1_BERR    (1u << 8)
#define I2C_SR1_ARLO    (1u << 9)
#define I2C_SR1_AF      (1u << 10)
#define I2C_SR1_OVR     (1u << 11)
#define I2C_SR1_TIMEOUT (1u << 14)

/* SR2 bits */
#define I2C_SR2_BUSY    (1u << 1)

/* CR1 bits */
#define I2C_CR1_PE      (1u << 0)
#define I2C_CR1_START   (1u << 8)
#define I2C_CR1_STOP    (1u << 9)
#define I2C_CR1_SWRST   (1u << 15)

/* CCR bits */
#define I2C_CCR_FS      (1u << 15)

/* The 1 ms SysTick counter lives in main.c. Using it here keeps every bus wait
 * bounded by real time instead of a cycle-count guess. */
extern volatile uint32_t g_ticks;

static uint32_t s_pclk1_hz = 0u;
static uint32_t s_speed_hz = 0u;
static uint32_t s_ccr = 0u;
static uint32_t s_trise = 0u;
static uint32_t s_errors = 0u;

/** Milliseconds elapsed since `start`, wrap-safe. */
static int elapsed_ms(uint32_t start) {
    return (int)(g_ticks - start);
}

/** Read and clear the bus error flags. Non-zero means "abort now". */
static uint32_t i2c_take_errors(void) {
    uint32_t sr1 = I2C1->SR1;
    uint32_t errs = sr1 & (I2C_SR1_BERR | I2C_SR1_ARLO | I2C_SR1_OVR |
                           I2C_SR1_TIMEOUT);
    if (errs != 0u) {
        I2C1->SR1 = (uint16_t)~errs;   /* write 0 to clear */
    }
    return errs;
}

/**
 * Same, but a NACK counts as fatal too. Used once the address phase is over:
 * from that point on a missing ACK means the slave dropped out mid-transfer,
 * and continuing would either hang on BTF or stream bytes into nothing.
 */
static uint32_t i2c_take_fatal(void) {
    uint32_t sr1 = I2C1->SR1;
    uint32_t errs = sr1 & (I2C_SR1_BERR | I2C_SR1_ARLO | I2C_SR1_OVR |
                           I2C_SR1_TIMEOUT | I2C_SR1_AF);
    if (errs != 0u) {
        I2C1->SR1 = (uint16_t)~errs;
    }
    return errs;
}

/** Clear AF (NACK) separately: it is an expected answer, not a fault. */
static void i2c_clear_af(void) {
    I2C1->SR1 = (uint16_t)~I2C_SR1_AF;
}

/**
 * Ceiling of (rise_ns * pclk1_hz / 1e9), i.e. the bus rise time expressed in
 * PCLK1 cycles rounded up, so TRISE never understates the real rise:
 *   100 kHz: 1000 ns * 36 MHz = 36.0  -> 36 + 1 = 37
 *   400 kHz:  300 ns * 36 MHz = 10.8  -> 11 + 1 = 12
 *
 * Scaled by kHz so no 64-bit maths is needed: ns * kHz == 1e-6 cycles.
 * (An earlier revision forgot the /1000 and produced 10800 -> clamped to 63,
 * which is a valid-looking register value and a wrong bus. Hence
 * tests/test_i2c_timing.py on the host side.)
 */
static uint32_t rise_cycles(uint32_t rise_ns) {
    uint32_t pclk_khz = s_pclk1_hz / 1000u;
    uint32_t numer = rise_ns * pclk_khz;     /* unit: 1e-6 cycles */
    uint32_t cycles = numer / 1000000u;
    if ((numer % 1000000u) != 0u) cycles += 1u;
    return cycles;
}

/** Write the timing registers and enable the peripheral. */
static void i2c1_program(void) {
    uint32_t ccr;
    uint32_t trise;

    if (s_speed_hz <= 100000u) {
        ccr = s_pclk1_hz / (2u * s_speed_hz);
        trise = rise_cycles(1000u) + 1u;
    } else {
        ccr = s_pclk1_hz / (3u * s_speed_hz);   /* DUTY = 0 -> 1:2 ratio */
        ccr |= I2C_CCR_FS;
        trise = rise_cycles(300u) + 1u;
    }
    if ((ccr & 0xFFFu) == 0u) ccr |= 1u;
    if (trise > 0x3Fu) trise = 0x3Fu;

    s_ccr = ccr;
    s_trise = trise;

    I2C1->CR1 = 0u;
    I2C1->CR2 = s_pclk1_hz / 1000000u;          /* FREQ in MHz */
    I2C1->CCR = (uint16_t)ccr;
    I2C1->TRISE = (uint16_t)trise;
    I2C1->CR1 = I2C_CR1_PE;
}

/** Software-reset the peripheral and re-program it. Used after a timeout. */
static void i2c1_recover(void) {
    I2C1->CR1 |= I2C_CR1_SWRST;
    for (volatile uint32_t i = 0u; i < 200u; ++i) { }
    I2C1->CR1 &= ~I2C_CR1_SWRST;
    for (volatile uint32_t i = 0u; i < 200u; ++i) { }
    i2c1_program();
}

I2C1_Status i2c1_init(uint32_t pclk1_hz, uint32_t speed_hz) {
    if (pclk1_hz < 2000000u || pclk1_hz > 50000000u) return I2C1_ERR_ARG;
    if (speed_hz != 100000u && speed_hz != 400000u) return I2C1_ERR_ARG;

    s_pclk1_hz = pclk1_hz;
    s_speed_hz = speed_hz;

    RCC->APB2ENR |= RCC_APB2ENR_IOPBEN;
    RCC->APB1ENR |= RCC_APB1ENR_I2C1EN;

    /* PB6/PB7 = alternate function open drain, 50 MHz -> CRL nibble 0xE.
     * PB6 occupies bits 27:24, PB7 bits 31:28. */
    {
        uint32_t crl = GPIOB->CRL;
        crl &= ~((0xFu << 24) | (0xFu << 28));
        crl |=  ((0xEu << 24) | (0xEu << 28));
        GPIOB->CRL = crl;
    }

    i2c1_recover();
    return I2C1_OK;
}

/**
 * START + address (write direction) + optional payload + STOP.
 * `data` may be NULL when only the address phase is wanted.
 */
static I2C1_Status i2c1_xfer(uint8_t addr7, const uint8_t *control,
                             const uint8_t *data, uint16_t len,
                             bool nack_is_answer) {
    uint32_t start;
    uint16_t i;

    if (s_pclk1_hz == 0u) return I2C1_ERR_ARG;
    if (addr7 > 0x7Fu) return I2C1_ERR_ARG;
    if (control == 0 && data != 0 && len == 0u) return I2C1_ERR_ARG;

    /* 1. Wait for an idle bus. A slave holding SDA low shows up here. */
    start = g_ticks;
    while ((I2C1->SR2 & I2C_SR2_BUSY) != 0u) {
        if (elapsed_ms(start) > (int)I2C1_TIMEOUT_MS) {
            s_errors++;
            i2c1_recover();
            return I2C1_ERR_TIMEOUT;
        }
    }

    (void)i2c_take_errors();          /* drop stale flags before starting */

    /* 2. START */
    I2C1->CR1 |= I2C_CR1_START;
    start = g_ticks;
    while ((I2C1->SR1 & I2C_SR1_SB) == 0u) {
        if (i2c_take_errors() != 0u || elapsed_ms(start) > (int)I2C1_TIMEOUT_MS) {
            s_errors++;
            I2C1->CR1 |= I2C_CR1_STOP;
            i2c1_recover();
            return I2C1_ERR_TIMEOUT;
        }
    }

    /* 3. Address + write bit. A missing module answers here with AF. */
    I2C1->DR = (uint8_t)(addr7 << 1);
    start = g_ticks;
    for (;;) {
        uint32_t sr1 = I2C1->SR1;
        if ((sr1 & I2C_SR1_ADDR) != 0u) {
            (void)I2C1->SR1;          /* reading SR1 then SR2 clears ADDR */
            (void)I2C1->SR2;
            break;
        }
        if ((sr1 & I2C_SR1_AF) != 0u) {
            i2c_clear_af();
            I2C1->CR1 |= I2C_CR1_STOP;
            /* A probe asking "is anything at this address?" gets a legitimate
             * "no". Counting that as a bus error made i2c_errors grow by 111
             * per address scan, which buried the real faults. */
            if (!nack_is_answer) s_errors++;
            return I2C1_ERR_NACK;
        }
        if (i2c_take_errors() != 0u || elapsed_ms(start) > (int)I2C1_TIMEOUT_MS) {
            s_errors++;
            I2C1->CR1 |= I2C_CR1_STOP;
            i2c1_recover();
            return I2C1_ERR_TIMEOUT;
        }
    }

    /* 4. Control byte (0x00 command / 0x40 data), if the caller wants one. */
    if (control != 0) {
        start = g_ticks;
        while ((I2C1->SR1 & I2C_SR1_TXE) == 0u) {
            if (i2c_take_fatal() != 0u || elapsed_ms(start) > (int)I2C1_TIMEOUT_MS) {
                s_errors++;
                I2C1->CR1 |= I2C_CR1_STOP;
                i2c1_recover();
                return I2C1_ERR_TIMEOUT;
            }
        }
        I2C1->DR = *control;
    }

    /* 5. Payload, one byte at a time, waiting for TXE before each store. */
    for (i = 0u; i < len; ++i) {
        start = g_ticks;
        while ((I2C1->SR1 & I2C_SR1_TXE) == 0u) {
            if (i2c_take_fatal() != 0u || elapsed_ms(start) > (int)I2C1_TIMEOUT_MS) {
                s_errors++;
                I2C1->CR1 |= I2C_CR1_STOP;
                i2c1_recover();
                return I2C1_ERR_TIMEOUT;
            }
        }
        I2C1->DR = data[i];
    }

    /* 6. Wait for the last byte to leave the shift register, then STOP. */
    if (control != 0 || len != 0u) {
        start = g_ticks;
        while ((I2C1->SR1 & I2C_SR1_BTF) == 0u) {
            if (i2c_take_fatal() != 0u || elapsed_ms(start) > (int)I2C1_TIMEOUT_MS) {
                s_errors++;
                I2C1->CR1 |= I2C_CR1_STOP;
                i2c1_recover();
                return I2C1_ERR_TIMEOUT;
            }
        }
    }
    I2C1->CR1 |= I2C_CR1_STOP;
    return I2C1_OK;
}

I2C1_Status i2c1_write_mem(uint8_t addr7, uint8_t control,
                           const uint8_t *data, uint16_t len) {
    if (data == 0 || len == 0u) return I2C1_ERR_ARG;
    return i2c1_xfer(addr7, &control, data, len, false);
}

I2C1_Status i2c1_probe(uint8_t addr7) {
    return i2c1_xfer(addr7, 0, 0, 0u, true);
}

uint32_t i2c1_error_count(void) {
    return s_errors;
}

void i2c1_reset_error_count(void) {
    s_errors = 0u;
}

uint32_t i2c1_ccr(void) {
    return s_ccr & 0xFFFu;          /* divider only, without the FS flag */
}

bool i2c1_ccr_fast_mode(void) {
    return (s_ccr & I2C_CCR_FS) != 0u;
}

uint32_t i2c1_trise(void) {
    return s_trise;
}
