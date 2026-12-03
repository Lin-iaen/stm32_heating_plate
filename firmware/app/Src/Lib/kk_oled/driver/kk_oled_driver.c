/**
 * kk_oled_driver.c - kk_oled hardware adaptation for this project.
 *
 * Derived from the kk-oled-port asset (driver/kk_oled_driver.c). The ONLY
 * things changed here are the hardware boundary: STM32 HAL I2C calls are
 * replaced by the register-level i2c1_* API, and HAL_Delay by the project's
 * own delay_ms(). graphics/ is untouched (driver-contract: protected
 * boundary).
 *
 * Refresh model: BLOCKING only.
 *   This build has no I2C interrupt and no DMA (the app is a bare-metal
 *   super-loop that must stay responsive to the console). OLED_DriverWriteIT
 *   and OLED_DriverWriteDMA therefore return OLED_UNSUPPORTED. They must NOT
 *   fake success by running the blocking path inside an async entry point:
 *   kk_ui would then wait for a completion event that never arrives and the
 *   display state machine would deadlock.
 *
 * Three hardware facts are compile-time parameters, not runtime guesses.
 * The defaults below are the vendor's verified CH1116 values; they are
 * overridable from the Makefile so a module that turns out to be an SSD1306
 * (offset 0, address 0x3C) needs no source edit:
 *   -DOLED_I2C_ADDR7=0x3C -DOLED_COLUMN_OFFSET=0
 */
#include "kk_oled_driver.h"

#include "drv_i2c1.h"
#include "kk_oled_internal.h"
#include "platform.h"

#include <string.h>

#ifndef OLED_I2C_ADDR7
/** 7-bit device address. Written left-shifted on the wire by i2c1_write_mem. */
#define OLED_I2C_ADDR7 0x3DU
#endif

#ifndef OLED_COLUMN_OFFSET
/** Visible column 0 relative to the controller's internal RAM (132-col parts). */
#define OLED_COLUMN_OFFSET 2U
#endif

/* Multiplex ratio and COM-pin configuration follow the physical row count.
 * A 128x32 SSD1306 needs MUX 1/32 and sequential COM pins (0x02); using the
 * 128x64 values gives a picture that is doubled, shifted or blank depending
 * on the module. The COM value stays overridable because a few 32-row
 * modules are wired for the alternative configuration. */
#define OLED_MUX_RATIO ((uint8_t)(OLED_PHYSICAL_HEIGHT - 1U))
#ifndef OLED_COM_PINS
#if OLED_PHYSICAL_HEIGHT <= 32U
#define OLED_COM_PINS 0x02U
#else
#define OLED_COM_PINS 0x12U
#endif
#endif

/** Control byte: following bytes are commands. */
#define OLED_CONTROL_COMMAND 0x00U
/** Control byte: following bytes are display data. */
#define OLED_CONTROL_DATA 0x40U

/** Map the register-level I2C result onto the library's status enum. */
static OLED_Status oled_map_status(I2C1_Status status)
{
    switch (status) {
    case I2C1_OK:
        return OLED_OK;
    case I2C1_ERR_NACK:
        return OLED_ERROR;   /* nobody at this address: wiring or address */
    case I2C1_ERR_TIMEOUT:
        return OLED_ERROR;   /* bus stuck: module unpowered or SDA shorted  */
    case I2C1_ERR_ARG:
    default:
        return OLED_ERROR;
    }
}

/** Blocking send of a group of controller commands (control byte 0x00). */
static OLED_Status oled_send_command_blocking(const uint8_t *command,
                                              uint16_t length)
{
    return oled_map_status(i2c1_write_mem((uint8_t)OLED_I2C_ADDR7,
                                          OLED_CONTROL_COMMAND, command,
                                          length));
}

/** Blocking send of continuous display RAM (control byte 0x40). */
static OLED_Status oled_send_data_blocking(const uint8_t *data,
                                           uint16_t length)
{
    return oled_map_status(i2c1_write_mem((uint8_t)OLED_I2C_ADDR7,
                                          OLED_CONTROL_DATA, data, length));
}

/** Build and send the three-byte page addressing command.
 *  Returns the transfer status: a silently ignored failure here would leave the
 *  following 128 data bytes pointing at the previous page, i.e. a garbled
 *  screen with no error reported. */
static OLED_Status oled_prepare_page_command(uint8_t page)
{
    uint8_t visible_column = (uint8_t)(OLED_InternalGetTransferMinX(page) +
                                       OLED_COLUMN_OFFSET);
    uint8_t command[3];

    /* Page addressing mode: page number, then column low / high nibbles. */
    command[0] = (uint8_t)(0xB0U | page);
    command[1] = (uint8_t)(visible_column & 0x0FU);
    command[2] = (uint8_t)(0x10U | (visible_column >> 4U));
    return oled_send_command_blocking(command, sizeof(command));
}

/**
 * Power-up settle, verified initialisation sequence, clear every page, then
 * turn the display on. Blocking on purpose: when this returns the panel is in
 * a known state.
 */
OLED_Status OLED_DriverInit(void)
{
    /*
     * Initialisation sequence, selectable at build time.
     *
     * This is not cosmetic: the two families disagree about the bytes that
     * turn the panel ON. A module can ACK every single byte and still show
     * nothing at all if the charge pump is never enabled, which is the most
     * misleading failure mode on this bus ("everything works except the
     * picture"). -DOLED_INIT_VARIANT picks which family to initialise:
     *
     *   1 = CH1116/SH1106 (vendor asset, verified on their module)
     *         0xAD 0x8B turns the internal DC-DC converter ON
     *   2 = SSD1306
     *         0x8D 0x14 turns the charge pump ON; 0xAD means "IREF setting"
     *         and must not be sent
     *   3 = SH1106 explicit (132-column RAM, page addressing is implicit)
     *         same DC-DC command as 1, but no 0x20 addressing-mode command
     */
#ifndef OLED_INIT_VARIANT
#define OLED_INIT_VARIANT 1
#endif

#if OLED_INIT_VARIANT == 2
    /* SSD1306: charge pump on (0x8D 0x14), page addressing mode (0x20 0x02). */
    static const uint8_t init_commands[] = {
        0xAEU,                  /* display off until the RAM is cleared */
        0xD5U, 0x80U,           /* clock divide / oscillator frequency   */
        0xA8U, OLED_MUX_RATIO,           /* multiplex ratio: 1/(panel rows)        */
        0xD3U, 0x00U,           /* display offset 0                      */
        0x40U,                  /* start line 0                          */
        0x8DU, 0x14U,           /* CHARGE PUMP ON - the critical byte    */
        0x20U, 0x02U,           /* memory mode: page addressing          */
        0xA1U,                  /* segment remap (column 127 -> SEG0)    */
        0xC8U,                  /* COM scan direction remapped           */
        0xDAU, OLED_COM_PINS,           /* COM pins: selected for the row count   */
        0x81U, 0xCFU,           /* contrast                              */
        0xD9U, 0xF1U,           /* pre-charge period                     */
        0xDBU, 0x40U,           /* VCOMH deselect level                  */
        0xA4U,                  /* display follows RAM (not all-on)      */
        0xA6U,                  /* normal (not inverted)                 */
        0xAFU                   /* display ON                            */
    };
#elif OLED_INIT_VARIANT == 3
    /* SH1106: 132-column RAM, no 0x20 command. DC-DC on via 0xAD 0x8B. */
    static const uint8_t init_commands[] = {
        0xAEU,
        0x02U, 0x10U,           /* column address low/high (offset applied) */
        0x40U,
        0xB0U,
        0x81U, 0xCFU,
        0xA1U,
        0xA6U,
        0xA8U, OLED_MUX_RATIO,
        0xADU, 0x8BU,           /* DC-DC converter ON                    */
        0x33U,
        0xC8U,
        0xD3U, 0x00U,
        0xD5U, 0xC0U,
        0xD9U, 0x1FU,
        0xDAU, OLED_COM_PINS,
        0xDBU, 0x40U,
        0xAFU
    };
#else
    /* CH1116, as verified by the vendor asset. 0xAD 0x8B = DC-DC on. */
    static const uint8_t init_commands[] = {
        0xAEU,
        0x02U, 0x10U,
        0x40U,
        0xB0U,
        0x81U, 0xCFU,
        0xA1U,
        0xA6U,
        0xA8U, OLED_MUX_RATIO,
        0xADU, 0x8BU,
        0x33U,
        0xC8U,
        0xD3U, 0x00U,
        0xD5U, 0xC0U,
        0xD9U, 0x1FU,
        0xDAU, OLED_COM_PINS,
        0xDBU, 0x40U,
        0xAFU
    };
#endif

    static const uint8_t zeros[OLED_PHYSICAL_WIDTH] = {0};
    uint8_t page;

    delay_ms(20U);   /* panel power-up settle (was HAL_Delay(20U)) */

    if (oled_send_command_blocking(init_commands, sizeof(init_commands)) != OLED_OK) {
        return OLED_ERROR;
    }
    /* The DC-DC / charge pump needs a moment to reach its output voltage.
     * Writing pixels before it does leaves them dim or invisible; 100 ms is
     * the datasheet-order-of-magnitude figure and costs nothing once. */
    delay_ms(100U);
    /* Page addressing: each page needs its own address set before its data. */
    for (page = 0U; page < OLED_PHYSICAL_PAGES; ++page) {
        uint8_t command[3] = {
            (uint8_t)(0xB0U | page),
            (uint8_t)(OLED_COLUMN_OFFSET & 0x0FU),
            (uint8_t)(0x10U | (OLED_COLUMN_OFFSET >> 4U))
        };
        if (oled_send_command_blocking(command, sizeof(command)) != OLED_OK ||
            oled_send_data_blocking(zeros, sizeof(zeros)) != OLED_OK) {
            return OLED_ERROR;
        }
    }
    {
        const uint8_t display_on = 0xAFU;
        if (oled_send_command_blocking(&display_on, 1U) != OLED_OK) {
            return OLED_ERROR;
        }
    }
    return OLED_OK;
}

/** Blocking send of the continuous dirty range of every dirty page. */
OLED_Status OLED_DriverWriteBlocking(void)
{
    const uint8_t *buffer = OLED_InternalGetTransferBuffer();
    uint8_t page;

    for (page = 0U; page < OLED_PHYSICAL_PAGES; ++page) {
        uint8_t min_x = OLED_InternalGetTransferMinX(page);
        uint8_t max_x = OLED_InternalGetTransferMaxX(page);
        uint16_t length;

        if (min_x >= OLED_PHYSICAL_WIDTH) {
            continue;
        }
        /* Re-address the page, then stream min_x..max_x in one transfer. */
        if (oled_prepare_page_command(page) != OLED_OK) {
            return OLED_ERROR;
        }
        length = (uint16_t)((uint16_t)max_x - min_x + 1U);
        if (oled_send_data_blocking(buffer + (uint16_t)page * OLED_PHYSICAL_WIDTH + min_x,
                                    length) != OLED_OK) {
            return OLED_ERROR;
        }
    }
    return OLED_OK;
}

/**
 * No interrupt-driven transfer exists in this build.
 * Returning OLED_UNSUPPORTED is the contract: the core will not start an
 * async transfer it can never complete.
 */
OLED_Status OLED_DriverWriteIT(void)
{
    return OLED_UNSUPPORTED;
}

/** No DMA transfer exists in this build; see OLED_DriverWriteIT(). */
OLED_Status OLED_DriverWriteDMA(void)
{
    return OLED_UNSUPPORTED;
}

/** Blocking transfers never leave the driver busy between calls. */
bool OLED_DriverIsBusy(void)
{
    return false;
}

OLED_Status OLED_DriverSetContrast(uint8_t value)
{
    const uint8_t command[2] = {0x81U, value};

    return oled_send_command_blocking(command, sizeof(command));
}

OLED_Status OLED_DriverSetPowerSave(bool enable)
{
    uint8_t command = enable ? 0xAEU : 0xAFU;

    return oled_send_command_blocking(&command, 1U);
}

/**
 * Async completion entry. Unreachable while IT/DMA are unsupported, but kept
 * so the public surface still matches driver-contract.md.
 */
void OLED_DriverHandleMemTxComplete(void)
{
}

/** Async error entry. Unreachable while IT/DMA are unsupported. */
void OLED_DriverHandleError(void)
{
}
