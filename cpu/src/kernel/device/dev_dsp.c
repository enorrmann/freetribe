/*----------------------------------------------------------------------

                     This file is part of Freetribe

                https://github.com/bangcorrupt/freetribe

                                License

                   GNU AFFERO GENERAL PUBLIC LICENSE
                      Version 3, 19 November 2007

                           AGPL-3.0-or-later

 Freetribe is free software: you can redistribute it and/or modify it
under the terms of the GNU Affero General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
                  (at your option) any later version.

     Freetribe is distributed in the hope that it will be useful,
      but WITHOUT ANY WARRANTY; without even the implied warranty
        of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
          See the GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
 along with this program. If not, see <https://www.gnu.org/licenses/>.

                       Copyright bangcorrupt 2023

----------------------------------------------------------------------*/

/**
 * @file    dev_dsp.c
 *
 * @brief   Device driver for communicating with Blackfin DSP.
 */

/// TODO: Separate modules for SPI and EMIFA.

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "per_gpio.h"
#include "per_spi.h"

#include "dev_dsp.h"

#include "ft_arm.h"
#include "ft_error.h"
#include "ring_buffer.h"

/*----- Macros -------------------------------------------------------*/

#define DSP_SPI SPI_1
#define DSP_SPI_BOOT_DATA_FORMAT 1
#define DSP_SPI_COMMAND_DATA_FORMAT 2
#define DSP_SPI_CHIP_SELECT 2

/// TODO: Centralised header for interrupt priorities.
//          This should probably be lower priority than UART control input.
#define DSP_SPI_INT_CHANNEL 5

#define DSP_SPI_INT_LEVEL SPI_INT_LEVEL_TX_RX_TIMEOUT_DESYNC

#define DSP_SPI_PIN_FUNC                                                       \
    SPI_PIN_SOMI | SPI_PIN_SIMO | SPI_PIN_CLK | SPI_PIN_ENA | SPI_PIN_CS0 |    \
        SPI_PIN_CS1

// SPI slave clock must not exceed SCLK / 4 (BF523 data sheet, tSPICLK).
//
// Boot ROM runs with default PLL settings, SCLK is 24.576 * 5 / 4 = 30.72 MHz
// and the limit is 7.68 MHz. Factory firmware also boots the DSP at 6 MHz.
#define DSP_SPI_BOOT_FREQ SPI_FREQ_6_MHZ

// Kernel sets SCLK to 129.024 MHz, the limit is 32.26 MHz.
#ifndef DSP_SPI_COMMAND_FREQ
#define DSP_SPI_COMMAND_FREQ SPI_FREQ_30_MHZ
#endif
#define DSP_SPI_CHAR_LENGTH 8
#define DSP_SPI_ENA_TIMEOUT 0xff

#define DSP_SPI_CSHOLD false
#define DSP_SPI_COMMAND_CSHOLD false

/// TODO: Centralised header for queue lengths.
#define DSP_SPI_TX_BUF_LEN 0x1000
#define DSP_SPI_RX_BUF_LEN 0x400

/// TODO: Use indexed GPIO functions for single pin id.
#define DSP_RESET_BANK 6
#define DSP_RESET_PIN 10

#define DSP_SPI_ENA_BANK 2
#define DSP_SPI_ENA_PIN 12

/*----- Typedefs -----------------------------------------------------*/

/*----- Static variable definitions ----------------------------------*/

// DSP SPI RX ring buffer.
static rbd_t dsp_spi_rx_rbd;
static char dsp_spi_rx_rbmem[DSP_SPI_RX_BUF_LEN];

// DSP SPI TX ring buffer.
static rbd_t dsp_spi_tx_rbd;
static char dsp_spi_tx_rbmem[DSP_SPI_TX_BUF_LEN];

static uint8_t g_dsp_spi_tx_byte;
static uint8_t g_dsp_spi_rx_byte;

// True while a byte is on the wire, or while the flash owns the bus.
volatile static bool g_dsp_spi_busy = false;

static bool g_dsp_queue_ready = false;

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static void _dsp_spi_init(void);
static void _dsp_spi_bus_init(void);
static void _dsp_spi_start(uint8_t byte);
static void _dsp_spi_callback(void);

/*----- Extern function implementations ------------------------------*/

void dev_dsp_init(void) {
    //
    _dsp_spi_init();

    /// TODO: EMIFA driver.
    //
    // _dsp_emifa_init();
}

void dev_dsp_spi_tx_enqueue(uint8_t *p_byte) {

    uint8_t byte;

    // More than one task can send.
    uint32_t state = arm_irq_save();

    // Callers check for space first, see `dev_dsp_spi_tx_free`.
    ring_buffer_put(dsp_spi_tx_rbd, p_byte);

    // Interrupt handler takes over once the first byte is sent.
    if (!g_dsp_spi_busy && ring_buffer_get(dsp_spi_tx_rbd, &byte) == SUCCESS) {
        _dsp_spi_start(byte);
    }

    arm_irq_restore(state);
}

int dev_dsp_spi_rx_dequeue(uint8_t *p_byte) {

    return ring_buffer_get(dsp_spi_rx_rbd, p_byte);
}

/// Bytes which can be queued without overflow.
uint32_t dev_dsp_spi_tx_free(void) {

    return DSP_SPI_TX_BUF_LEN - ring_buffer_count(dsp_spi_tx_rbd);
}

/// Clock a byte out of the DSP, unless a transfer is already doing so.
void dev_dsp_spi_poll(void) {

    uint32_t state = arm_irq_save();

    if (!g_dsp_spi_busy) {
        _dsp_spi_start(0x00);
    }

    arm_irq_restore(state);
}

/**
 * @brief   Take SPI1 away from the DSP.
 *
 * Flash is on the same bus. Messages for the DSP are still accepted while
 * the bus is taken, and leave when it is released.
 *
 * Keep it short, the DSP can not answer meanwhile.
 */
void dev_dsp_spi_acquire(void) {

    _dsp_spi_bus_init();

    while (true) {

        uint32_t state = arm_irq_save();

        bool taken = !g_dsp_spi_busy;

        if (taken) {
            g_dsp_spi_busy = true;
        }

        arm_irq_restore(state);

        if (taken) {
            return;
        }
    }
}

/// Give SPI1 back to the DSP, send what was queued.
void dev_dsp_spi_release(void) {

    uint8_t byte;
    uint32_t state = arm_irq_save();

    if (g_dsp_queue_ready &&
        ring_buffer_get(dsp_spi_tx_rbd, &byte) == SUCCESS) {

        _dsp_spi_start(byte);

    } else {
        g_dsp_spi_busy = false;
    }

    arm_irq_restore(state);
}

void dev_dsp_spi_tx_boot(const uint8_t *buffer, uint32_t length) {

    dev_dsp_spi_acquire();

    per_spi_chip_format(DSP_SPI, DSP_SPI_BOOT_DATA_FORMAT, DSP_SPI_CHIP_SELECT,
                        DSP_SPI_CSHOLD);

    per_spi1_tx_wait(buffer, length);

    dev_dsp_spi_release();
}

// True puts DSP in reset.
void dev_dsp_reset(bool state) {
    //
    per_gpio_set(DSP_RESET_BANK, DSP_RESET_PIN, !state);
}

/*----- Static function implementations ------------------------------*/

// SPI 1 is also used for flash, whoever comes first sets it up.
static void _dsp_spi_bus_init(void) {

    if (!per_spi_initialised(DSP_SPI)) {

        t_spi_config config = {
            .instance = DSP_SPI,
            .int_channel = DSP_SPI_INT_CHANNEL,
            .int_level = DSP_SPI_INT_LEVEL,
            .pin_func = DSP_SPI_PIN_FUNC,
            .int_enable = true,
        };

        per_spi_init(&config);
    }
}

static void _dsp_spi_init(void) {

    _dsp_spi_bus_init();

    t_spi_format boot_format = {
        .instance = DSP_SPI,
        .index = DSP_SPI_BOOT_DATA_FORMAT,
        .freq = DSP_SPI_BOOT_FREQ,
        .char_length = DSP_SPI_CHAR_LENGTH,
    };

    per_spi_set_data_format(&boot_format);

    t_spi_format command_format = {
        .instance = DSP_SPI,
        .index = DSP_SPI_COMMAND_DATA_FORMAT,
        .freq = DSP_SPI_COMMAND_FREQ,
        .char_length = DSP_SPI_CHAR_LENGTH,
        // DSP raises HWAIT until it has read the last byte.
        .wait_enable = true,
    };

    per_spi_set_data_format(&command_format);

    // Tx ring buffer attributes.
    rb_attr_t tx_attr = {sizeof(dsp_spi_tx_rbmem[0]),
                         ARRAY_SIZE(dsp_spi_tx_rbmem), dsp_spi_tx_rbmem};

    // Rx ring buffer attributes.
    rb_attr_t rx_attr = {sizeof(dsp_spi_rx_rbmem[0]),
                         ARRAY_SIZE(dsp_spi_rx_rbmem), dsp_spi_rx_rbmem};

    // Initialise DSP SPI message ring buffers.
    if (ring_buffer_init(&dsp_spi_tx_rbd, &tx_attr) == SUCCESS &&
        ring_buffer_init(&dsp_spi_rx_rbd, &rx_attr) == SUCCESS) {

        // A byte is always received for each byte sent,
        // so receive is the only event we need.
        per_spi_register_callback(DSP_SPI, SPI_RX_COMPLETE, _dsp_spi_callback);

        g_dsp_queue_ready = true;
    }
}

static void _dsp_spi_start(uint8_t byte) {

    g_dsp_spi_busy = true;
    g_dsp_spi_tx_byte = byte;

    per_spi_chip_format(DSP_SPI, DSP_SPI_COMMAND_DATA_FORMAT,
                        DSP_SPI_CHIP_SELECT, DSP_SPI_COMMAND_CSHOLD);

    per_spi_trx_int(DSP_SPI, &g_dsp_spi_tx_byte, &g_dsp_spi_rx_byte, 1);
}

// Runs in interrupt context when a byte was exchanged.
static void _dsp_spi_callback(void) {

    ring_buffer_put(dsp_spi_rx_rbd, &g_dsp_spi_rx_byte);

    // Send next queued byte. Chip format is already set.
    if (ring_buffer_get(dsp_spi_tx_rbd, &g_dsp_spi_tx_byte) == SUCCESS) {

        per_spi_trx_int(DSP_SPI, &g_dsp_spi_tx_byte, &g_dsp_spi_rx_byte, 1);

    } else {
        g_dsp_spi_busy = false;
    }
}

/*----- End of file --------------------------------------------------*/
