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
 * @file    per_spi.c.
 *
 * @brief   Configuration and handling for SPI peripherals.
 */

/// TODO: SPI_1 needs mutex to prevent DSP and flash access collision.

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "startup.h"

#include "csl_cp15.h"
#include "csl_interrupt.h"
#include "csl_spi.h"

#include "per_gpio.h"
#include "per_spi.h"

#include "csl_gpio.h"

#include "ring_buffer.h"

/*----- Macros -------------------------------------------------------*/

/*----- Typedefs -----------------------------------------------------*/

typedef struct {
    uint32_t address;
    uint32_t system_int;
    void (*isr)(void);

    uint8_t *tx_buffer;
    uint32_t tx_length;

    uint8_t *rx_buffer;
    uint32_t rx_length;

    void (*tx_callback)(void);
    void (*rx_callback)(void);

    volatile uint32_t errors;

    bool initialised;

} t_spi;

/*----- Static function prototypes -----------------------------------*/

static void _spi0_isr(void);
static void _spi1_isr(void);

/*----- Static variable definitions ----------------------------------*/

static const uint32_t g_base_address[SPI_INSTANCES] = {SPI0_BASE, SPI1_BASE};

static const uint32_t g_system_interrupt[SPI_INSTANCES] = {SYS_INT_SPIINT0,
                                                           SYS_INT_SPIINT1};

static const void *g_isr_address[SPI_INSTANCES] = {&_spi0_isr, &_spi1_isr};

static t_spi g_spi[SPI_INSTANCES];

/*----- Extern variable definitions ----------------------------------*/

/*----- Extern function implementations ------------------------------*/

void per_spi_init(t_spi_config *config) {

    t_spi *spi = &g_spi[config->instance];

    spi->address = g_base_address[config->instance];
    spi->system_int = g_system_interrupt[config->instance];
    spi->isr = g_isr_address[config->instance];
    spi->tx_buffer = NULL;
    spi->tx_length = 0;
    spi->rx_buffer = NULL;
    spi->rx_length = 0;
    spi->tx_callback = NULL;
    spi->rx_callback = NULL;
    spi->initialised = false;

    // SPI in reset
    SPIReset(spi->address);

    // SPI out of reset
    SPIOutOfReset(spi->address);

    // SPI is Master
    SPIModeConfigure(spi->address, SPI_MASTER_MODE);

    SPISetPinControl(spi->address, SPI_PIN_CTL_FUNC, config->pin_func);

    // Set valid defaults here, customise for each data format below.
    SPIClkConfigure(spi->address, SPI_MODULE_FREQ, SPI_DEFAULT_FREQ,
                    SPI_DEFAULT_DATA_FORMAT);

    // Set valid defaults here, customise for each data format below.
    SPIConfigClkFormat(spi->address, SPI_DEFAULT_PHASE,
                       SPI_DEFAULT_DATA_FORMAT);

    SPICharLengthSet(spi->address, SPI_DEFAULT_CHAR_LENGTH,
                     SPI_DEFAULT_DATA_FORMAT);

    // Enable SPI.
    SPIEnable(spi->address);

    if (config->int_enable) {
        // Set interrupt channel.
        IntChannelSet(spi->system_int, config->int_channel);

        // Register the SPI Isr in the Interrupt Vector Table of AINTC.
        IntRegister(spi->system_int, spi->isr);

        // Enable system interrupt in AINTC.
        IntSystemEnable(spi->system_int);

        // Set interrupt level for transmit and receive.
        SPIIntLevelSet(spi->address, config->int_level);
    }

    spi->initialised = true;
}

void per_spi_set_data_format(t_spi_format *format) {

    SPIClkConfigure(g_base_address[format->instance], SPI_MODULE_FREQ,
                    format->freq, format->index);

    SPIConfigClkFormat(g_base_address[format->instance], SPI_DEFAULT_PHASE,
                       format->index);

    SPICharLengthSet(g_base_address[format->instance], format->char_length,
                     format->index);

    // ENA is ignored unless this is set, even if the pin is configured.
    // Timeout (C2EDELAY) is left at 0, which waits for as long as it takes.
    if (format->wait_enable) {
        SPIWaitEnable(g_base_address[format->instance], format->index);
    }

    /// TODO: Investigate SPI timings using logic analyser.
}

bool per_spi_initialised(uint8_t instance) {

    return g_spi[instance].initialised;
}

// Select data format, set chip select value and hold.
void per_spi_chip_format(uint8_t instance, uint8_t data_format,
                         uint8_t chip_select, bool cshold) {

    /// TODO: Tidy this up.
    //
    if (cshold) {
        SPIDat1Config(g_spi[instance].address,
                      (uint32_t)data_format | SPI_CSHOLD, chip_select);
    } else {
        SPIDat1Config(g_spi[instance].address, data_format, chip_select);
    }
}

/// TODO: Non-blocking implementation would be better.
///         Not a big problem as this function is
///         only used to boot the DSP.
///             This could be a single byte write,
///             with GPIO tested in device layer above.
///
//
void per_spi1_tx_wait(const uint8_t *buffer, uint32_t length) {

    if (buffer != NULL) {

        // Drop anything left by previous transfers.
        if (SPIIntStatus(SPI1_BASE, SPI_RECV_INT)) {
            SPIDataReceive(SPI1_BASE);
        }

        while (length--) {
            /// TODO: SPI ENA timeout/error?

            // Boot ROM must be ready before every byte.
            while (per_gpio_get(2, 12))
                ;

            SPITransmitData1(SPI1_BASE, *buffer++);

            // Byte is received when its last bit has left. The transmitter is
            // ready much earlier, HWAIT would be tested with a byte on the
            // wire. This also leaves the receiver empty after the last byte.
            while (!SPIIntStatus(SPI1_BASE, SPI_RECV_INT))
                ;

            SPIDataReceive(SPI1_BASE);
        }
    }
}

void per_spi_tx_int(uint8_t instance, uint8_t *buffer, uint32_t length) {

    if (buffer != NULL && length != 0) {

        g_spi[instance].tx_buffer = buffer;
        g_spi[instance].tx_length = length;

        // Enable TX interrupt.
        SPIIntEnable(g_spi[instance].address, SPI_TRANSMIT_INT);
    }
}

/*
 * Full duplex transfer, a single interrupt for each byte.
 *
 * Next byte is only written after the previous one was received, so it is
 * not possible to overrun the receiver. Buffers must remain valid until
 * the receive callback.
 */
void per_spi_trx_int(uint8_t instance, uint8_t *tx_buffer, uint8_t *rx_buffer,
                     uint32_t length) {

    t_spi *spi = &g_spi[instance];

    if (tx_buffer != NULL && rx_buffer != NULL && length != 0) {

        uint8_t byte = *tx_buffer++;

        spi->tx_buffer = tx_buffer;
        spi->rx_buffer = rx_buffer;
        spi->tx_length = length - 1;
        spi->rx_length = length;

        SPIIntEnable(spi->address,
                     SPI_RECV_INT | SPI_TIMEOUT_INT | SPI_DESYNC_SLAVE_INT);

        // Transmitter is always empty here.
        SPITransmitData1(spi->address, byte);
    }
}

/*
 * Blocking transmit, returns after the last bit left the shift register.
 *
 * At LCD speed this takes less CPU time than one interrupt for each byte.
 */
void per_spi_tx_poll(uint8_t instance, const uint8_t *buffer,
                     uint32_t length) {

    uint32_t address = g_spi[instance].address;

    // Drop anything left by previous transfers.
    if (SPIIntStatus(address, SPI_RECV_INT)) {
        SPIDataReceive(address);
    }

    while (length--) {

        SPITransmitData1(address, *buffer++);

        while (!SPIIntStatus(address, SPI_RECV_INT))
            ;

        SPIDataReceive(address);
    }
}

/*
 * Blocking transaction, chip select is held from first to last byte.
 *
 * Command is sent, then `length` bytes are exchanged. Either data buffer can
 * be NULL. Must not be used while an interrupt driven transfer is active.
 *
 * Chip select is released by the last byte, sent with CSHOLD clear. Writing
 * the control field on its own does not start a transfer, so it is not
 * documented to release a chip select that is held (TRM 22.3.13).
 */
void per_spi_transaction(uint8_t instance, uint8_t data_format,
                         uint8_t chip_select, const uint8_t *command,
                         uint32_t command_length, const uint8_t *tx_buffer,
                         uint8_t *rx_buffer, uint32_t length) {

    uint32_t address = g_spi[instance].address;

    uint32_t total = command_length + length;

    // Chip selects idle high, a zero in CSNR drives the pin low.
    uint32_t control = ((uint32_t)data_format << SPI_SPIDAT1_DFSEL_SHIFT) |
                       ((uint32_t)(chip_select ^ 0xff) << 16);

    // Drop anything left by previous transfers.
    if (SPIIntStatus(address, SPI_RECV_INT)) {
        SPIDataReceive(address);
    }

    for (uint32_t i = 0; i < total; i++) {

        uint8_t byte = 0;

        if (i < command_length) {
            byte = command[i];
        } else if (tx_buffer != NULL) {
            byte = tx_buffer[i - command_length];
        }

        HWREG(address + SPI_SPIDAT1) =
            control | byte | (i + 1 < total ? SPI_SPIDAT1_CSHOLD : 0);

        while (!SPIIntStatus(address, SPI_RECV_INT))
            ;

        byte = SPIDataReceive(address);

        if (i >= command_length && rx_buffer != NULL) {
            rx_buffer[i - command_length] = byte;
        }
    }
}

uint32_t per_spi_errors(uint8_t instance) { return g_spi[instance].errors; }

/// TODO: Do these non-interrupt functions work
///       if interrupts are not enabled?

/// TODO: Update to use g_spi structs.
//
void per_spi_tx(uint32_t spi_base, uint8_t *p_tx, uint32_t len) {

    int i;

    // Drop anything left by previous transfers, waiting would never end.
    if (SPIIntStatus(spi_base, SPI_RECV_INT)) {
        SPIDataReceive(spi_base);
    }

    for (i = 0; i < len; i++) {
        while (!SPIIntStatus(spi_base, SPI_TRANSMIT_INT))
            ;
        SPITransmitData1(spi_base, p_tx[i]);

        while (!SPIIntStatus(spi_base, SPI_RECV_INT))
            ;
        SPIDataReceive(spi_base);
    }
}

/// TODO: Update to use g_spi structs.
//
void per_spi_rx(uint32_t spi_base, uint8_t *p_rx, uint32_t len) {

    int i;
    uint8_t tx = 0;

    // Drop anything left by previous transfers, waiting would never end.
    if (SPIIntStatus(spi_base, SPI_RECV_INT)) {
        SPIDataReceive(spi_base);
    }

    for (i = 0; i < len; i++) {
        while (!SPIIntStatus(spi_base, SPI_TRANSMIT_INT))
            ;

        SPITransmitData1(spi_base, tx);

        while (!SPIIntStatus(spi_base, SPI_RECV_INT))
            ;

        p_rx[i] = SPIDataReceive(spi_base);
    }
}

void per_spi_register_callback(uint8_t instance, t_spi_event event,
                               void (*callback)()) {

    switch (event) {

    case SPI_TX_COMPLETE:
        g_spi[instance].tx_callback = callback;
        break;

    case SPI_RX_COMPLETE:
        g_spi[instance].rx_callback = callback;
        break;

        // case SPI_ERROR:

    default:
        break;
    }
}

/*----- Static function implementations ------------------------------*/

static inline void _spi_isr(t_spi *spi) {

    // Cause of SPI interrupt.
    uint8_t int_id = 0;

#if NESTED_INTERRUPTS
    // System interrupt already cleared in IRQHandler.
#else
    // Clears the system interrupt status of SPI1 in AINTC.
    IntSystemStatusClear(spi->system_int);
#endif

    // Handle all pending interrupts.
    while ((int_id = SPIInterruptVectorGet(spi->address))) {

        switch (int_id) {

        // Tx interrupt.
        case SPI_TX_BUF_EMPTY:

            if (spi->tx_length) {

                // Write byte to SPI
                SPITransmitData1(spi->address, *spi->tx_buffer++);
                spi->tx_length--;

                if (spi->tx_length == 0) {
                    // Disable the Tx interrupt if buffer is empty.
                    SPIIntDisable(spi->address, SPI_TRANSMIT_INT);

                    if (spi->tx_callback != NULL) {
                        spi->tx_callback();
                    }
                }
            }
            break;

        // Rx interrupt.
        case SPI_RECV_FULL: {

            // Reading buffer also clears interrupt.
            uint8_t byte = SPIDataReceive(spi->address);

            if (spi->rx_length) {

                *spi->rx_buffer++ = byte;
                spi->rx_length--;

                if (spi->rx_length == 0) {

                    if (spi->rx_callback != NULL) {
                        spi->rx_callback();
                    }

                    if (spi->rx_length == 0) {
                        // Callback did not start another transfer.
                        SPIIntDisable(spi->address, SPI_RECV_INT);
                    }

                } else if (spi->tx_length) {

                    SPITransmitData1(spi->address, *spi->tx_buffer++);
                    spi->tx_length--;
                }
            }
            break;
        }

        case SPI_ERR: {
            // Count and clear, this used to hang the kernel.
            uint32_t flags =
                SPIIntStatus(spi->address, SPI_TIMEOUT_INT | SPI_DESYNC_SLAVE_INT |
                                               SPI_PARITY_ERR_INT |
                                               SPI_BIT_ERR_INT |
                                               SPI_DATALEN_ERR_INT |
                                               SPI_RECV_OVERRUN_INT);

            SPIIntStatusClear(spi->address, flags);
            spi->errors++;
            break;
        }

        default:
            break;
        }
    }

    return;
}

static void _spi0_isr(void) { _spi_isr(&g_spi[0]); }

static void _spi1_isr(void) { _spi_isr(&g_spi[1]); }

/*----- End of file --------------------------------------------------*/
