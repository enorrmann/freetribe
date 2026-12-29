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
 * @file    dev_dsp_host.c
 *
 * @brief   Direct access to DSP memory, through EMIFA and its Host DMA Port.
 *
 * Sequence is the one in figure 8-11 of the BF52x HRM, also used by factory
 * firmware. Factory code waits for FRDY (GP6[1]). The same state can be read
 * from HOST_STATUS, and that read can not overtake our writes because both use
 * the same bus.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "csl_psc.h"
#include "hw_psc_AM1808.h"
#include "hw_types.h"
#include "soc_AM1808.h"

#include "ft_audio_link.h"

#include "dev_dsp_host.h"

#include "svc_delay.h"

/*----- Macros -------------------------------------------------------*/

#define EMIFA_CE2CFG (SOC_EMIFA_0_REGS + 0x10)

// 16 bits, setup 1, strobe 3 and hold 1 cycles. Same as factory firmware.
#define HOST_PORT_TIMING 0x00200101

#define HOST_PORT_DATA (*(volatile uint16_t *)SOC_EMIFA_CS2_ADDR)
#define HOST_PORT_COMMAND (*(volatile uint16_t *)(SOC_EMIFA_CS2_ADDR + 2))

// HOST_STATUS bits.
#define HOST_DMA_READY (1 << 0)
#define HOST_FIFO_FULL (1 << 1)
#define HOST_FIFO_EMPTY (1 << 2)
#define HOST_DMA_COMPLETE (1 << 3)
#define HOST_ALLOW_CONFIG (1 << 7)

// Nothing else will come, what is in the FIFO is the end of the transfer. It is
// not full then, one word is already at the output. Seen on the device.
#define HOST_READ_LAST (1 << 15)

// Manual only asks for ALLOW_CNFG before a new transfer. DMA_RDY and the FIFO
// flags still belong to the previous one until the DSP sets DMA_CMPLT, so a
// read which follows a write could take its data for ours.
#define HOST_IDLE (HOST_ALLOW_CONFIG | HOST_DMA_COMPLETE)

// Not used. Read as 1 if nothing drives the bus.
#define HOST_RESERVED 0x7c00

// HOST_CONFIG word.
#define HOST_CONFIG_READ 0x00a9
#define HOST_CONFIG_WRITE 0x00ab

#define HOST_BURST_WORDS (HOST_PORT_BURST / sizeof(uint16_t))

// XCOUNT has 16 bits.
#define HOST_TRANSFER_MAX (0xfff0 * sizeof(uint16_t))

// A burst takes about 1 us. Audio of the DSP can delay it by a few.
#define HOST_TIMEOUT_US 200

/*----- Typedefs -----------------------------------------------------*/

/*----- Static variable definitions ----------------------------------*/

static uint32_t g_errors;

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static bool _host_test(uint32_t mask, uint32_t other);
static bool _host_wait(uint32_t mask, uint32_t other);
static t_status _host_configure(uint16_t config, uint32_t dsp_address,
                                uint32_t length);
static t_status _host_check(const void *buffer, uint32_t length);
static t_status _host_failed(void);

/*----- Extern function implementations ------------------------------*/

void dev_dsp_host_init(void) {

    PSCModuleControl(SOC_PSC_0_REGS, HW_PSC_EMIFA, 0, PSC_MDCTL_NEXT_ENABLE);

    HWREG(EMIFA_CE2CFG) = HOST_PORT_TIMING;
}

bool dev_dsp_host_ready(void) {

    uint32_t status = HOST_PORT_COMMAND;

    return (status & (HOST_RESERVED | HOST_IDLE)) == HOST_IDLE;
}

t_status dev_dsp_host_write(uint32_t dsp_address, const void *src,
                            uint32_t length) {

    const uint16_t *p = src;

    if (_host_check(src, length) != SUCCESS) {
        return ERROR;
    }

    while (length) {

        uint32_t part = length < HOST_TRANSFER_MAX ? length : HOST_TRANSFER_MAX;

        if (_host_configure(HOST_CONFIG_WRITE, dsp_address, part) != SUCCESS) {
            return _host_failed();
        }

        dsp_address += part;
        length -= part;

        for (; part; part -= HOST_PORT_BURST) {

            if (!_host_wait(HOST_FIFO_EMPTY, 0)) {
                return _host_failed();
            }

            for (uint32_t i = 0; i < HOST_BURST_WORDS; i++) {
                HOST_PORT_DATA = *p++;
            }
        }
    }

    return SUCCESS;
}

t_status dev_dsp_host_read(uint32_t dsp_address, void *dest, uint32_t length) {

    uint16_t *p = dest;

    if (_host_check(dest, length) != SUCCESS) {
        return ERROR;
    }

    while (length) {

        uint32_t part = length < HOST_TRANSFER_MAX ? length : HOST_TRANSFER_MAX;

        if (_host_configure(HOST_CONFIG_READ, dsp_address, part) != SUCCESS) {
            return _host_failed();
        }

        dsp_address += part;
        length -= part;

        for (; part; part -= HOST_PORT_BURST) {

            if (!_host_wait(HOST_FIFO_FULL, HOST_READ_LAST)) {
                return _host_failed();
            }

            for (uint32_t i = 0; i < HOST_BURST_WORDS; i++) {
                *p++ = HOST_PORT_DATA;
            }
        }
    }

    return SUCCESS;
}

uint32_t dev_dsp_host_errors(void) { return g_errors; }

/*----- Static function implementations ------------------------------*/

static bool _host_test(uint32_t mask, uint32_t other) {

    uint32_t status = HOST_PORT_COMMAND;

    return !(status & HOST_RESERVED) &&
           ((status & mask) == mask || status & other);
}

/// Wait until all bits in mask are set, or any of the others.
static bool _host_wait(uint32_t mask, uint32_t other) {

    t_delay_state timeout;
    bool expired;

    // Usually true the first time, do not pay for the timer.
    for (uint32_t i = 0; i < 16; i++) {
        if (_host_test(mask, other)) {
            return true;
        }
    }

    delay_start(&timeout, HOST_TIMEOUT_US);

    do {
        // Looks once more after the time ends, as another task could have used
        // all of it.
        expired = delay_us(&timeout);

        if (_host_test(mask, other)) {
            return true;
        }
    } while (!expired);

    return false;
}

static t_status _host_configure(uint16_t config, uint32_t dsp_address,
                                uint32_t length) {

    if (!_host_wait(HOST_IDLE, 0)) {
        return ERROR;
    }

    HOST_PORT_COMMAND = config;
    HOST_PORT_COMMAND = dsp_address;
    HOST_PORT_COMMAND = dsp_address >> 16;
    HOST_PORT_COMMAND = length / sizeof(uint16_t);
    HOST_PORT_COMMAND = sizeof(uint16_t);
    HOST_PORT_COMMAND = 0;
    HOST_PORT_COMMAND = 0;

    return _host_wait(HOST_DMA_READY, 0) ? SUCCESS : ERROR;
}

static t_status _host_check(const void *buffer, uint32_t length) {

    if ((uintptr_t)buffer & 1 || length % HOST_PORT_BURST) {
        return ERROR;
    }

    return SUCCESS;
}

static t_status _host_failed(void) {

    g_errors++;

    return ERROR;
}

/*----- End of file --------------------------------------------------*/
