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
 * @file    per_mmcsd.c
 *
 * @brief   MMC/SD controller driver.
 *
 * EDMA moves the data and interrupts tell when it ends. Nothing here waits,
 * except the functions used to identify the card.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "csl_interrupt.h"
#include "csl_psc.h"
#include "hw_mmcsd.h"
#include "hw_psc_AM1808.h"
#include "hw_types.h"
#include "soc_AM1808.h"

#include "ft_arm.h"

#include "per_edma.h"
#include "per_mmcsd.h"

#include "svc_delay.h"

/*----- Macros -------------------------------------------------------*/

#define MMCSD_BASE SOC_MMCSD_0_REGS
#define MMCSD_REG(name) HWREG(MMCSD_BASE + (name))

// PLL0_SYSCLK2.
#define MMCSD_INPUT_FREQ 150000000

/// TODO: Centralised header for interrupt priorities.
#define MMCSD_INT_CHANNEL 7

// MMCCTL
#define CTL_DATRST (1 << 0)
#define CTL_CMDRST (1 << 1)
#define CTL_WIDTH_4 (1 << 2)

// MMCCLK
#define CLK_CLKEN (1 << 8)
#define CLK_CLKRT_MAX 0xff

// MMCST0 and MMCIM
#define ST_DATDNE (1 << 0)
#define ST_BSYDNE (1 << 1)
#define ST_RSPDNE (1 << 2)
#define ST_TOUTRD (1 << 3)
#define ST_TOUTRS (1 << 4)
#define ST_CRCWR (1 << 5)
#define ST_CRCRD (1 << 6)
#define ST_CRCRS (1 << 7)
#define ST_TRNDNE (1 << 12)

#define ST_COMMAND_ERRORS (ST_TOUTRS | ST_CRCRS)
#define ST_DATA_ERRORS (ST_TOUTRD | ST_CRCWR | ST_CRCRD)

// MMCST1
#define ST1_BUSY (1 << 0)

// MMCCMD, response types are in `t_mmcsd_response`.
#define CMD_INDEX 0x3f
#define CMD_PPLEN (1 << 7)
#define CMD_BSYEXP (1 << 8)
#define CMD_DTRW (1 << 11)
#define CMD_WDATX (1 << 13)
#define CMD_INITCK (1 << 14)
#define CMD_DCLR (1 << 15)
#define CMD_DMATRIG (1 << 16)

// MMCFIFOCTL, access width of 4 bytes is 0.
#define FIFO_RESET (1 << 0)
#define FIFO_WRITE (1 << 1)
#define FIFO_LEVEL_64 (1 << 2)

// An event is generated each time this many bytes can be moved.
#define FIFO_LEVEL 64

// Response time out, in clock cycles. SD allows 64, the maximum is safe.
#define RESPONSE_TIMEOUT 0xff

// Controller has its own time outs, except for busy cards. This one is for
// functions which wait.
#define WAIT_TIMEOUT_US 1000000

/*----- Typedefs -----------------------------------------------------*/

/*----- Static variable definitions ----------------------------------*/

// Reading MMCST0 clears it, so everything seen is collected here.
static volatile uint32_t g_status;

// Operation in progress finishes when all of the first ones have been seen, or
// any of the others.
static uint32_t g_expected;
static uint32_t g_errors;

static volatile uint32_t g_busy_events = 0;
static volatile bool g_dma_pending;
static volatile bool g_dma_failed;

static volatile bool g_active = false;
static volatile t_mmcsd_status g_result;
static t_mmcsd_callback g_callback;

static uint32_t g_wake;

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static void _mmcsd_isr(void);
static void _dma_callback(void *context, t_status status);

static void _start(uint32_t command, uint32_t argument, uint32_t expected,
                   t_mmcsd_callback callback);
static void _advance(void);
static t_mmcsd_status _wait(void);

/*----- Extern function implementations ------------------------------*/

void per_mmcsd_init(void) {

    PSCModuleControl(SOC_PSC_0_REGS, HW_PSC_MMCSD0, 0, PSC_MDCTL_NEXT_ENABLE);

    // Hold in reset while it is configured.
    MMCSD_REG(MMCSD_MMCCTL) = CTL_DATRST | CTL_CMDRST;

    MMCSD_REG(MMCSD_MMCCLK) = CLK_CLKRT_MAX;
    MMCSD_REG(MMCSD_MMCIM) = 0;
    MMCSD_REG(MMCSD_MMCFIFOCTL) = FIFO_RESET;
    MMCSD_REG(MMCSD_MMCFIFOCTL) = 0;
    MMCSD_REG(MMCSD_MMCBLEN) = MMCSD_BLOCK_SIZE;

    MMCSD_REG(MMCSD_MMCCTL) = 0;

    // Read to clear.
    (void)MMCSD_REG(MMCSD_MMCST0);

    per_edma_open(EDMA_CHANNEL_MMCSD0_RX, _dma_callback, NULL);
    per_edma_open(EDMA_CHANNEL_MMCSD0_TX, _dma_callback, NULL);

    IntRegister(SYS_INT_MMCSDINT0, _mmcsd_isr);
    IntChannelSet(SYS_INT_MMCSDINT0, MMCSD_INT_CHANNEL);
    IntSystemEnable(SYS_INT_MMCSDINT0);
}

uint32_t per_mmcsd_set_clock(uint32_t freq) {

    // Round up, divided clock must not exceed what was asked.
    uint32_t divider = (MMCSD_INPUT_FREQ + 2 * freq - 1) / (2 * freq);

    if (divider == 0) {
        divider = 1;
    } else if (divider > CLK_CLKRT_MAX + 1) {
        divider = CLK_CLKRT_MAX + 1;
    }

    freq = MMCSD_INPUT_FREQ / (2 * divider);

    // Stop the clock before changing its rate.
    MMCSD_REG(MMCSD_MMCCLK) &= ~CLK_CLKEN;
    MMCSD_REG(MMCSD_MMCCLK) = divider - 1;
    MMCSD_REG(MMCSD_MMCCLK) |= CLK_CLKEN;

    // Card has up to 100 ms to send data. Allow 250, slow cards exceed it.
    uint32_t data_timeout = freq / 4;

    MMCSD_REG(MMCSD_MMCTOD) = data_timeout & 0xffff;
    MMCSD_REG(MMCSD_MMCTOR) = (data_timeout >> 16) << 8 | RESPONSE_TIMEOUT;

    return freq;
}

void per_mmcsd_set_width(bool four_bits) {

    if (four_bits) {
        MMCSD_REG(MMCSD_MMCCTL) |= CTL_WIDTH_4;
    } else {
        MMCSD_REG(MMCSD_MMCCTL) &= ~CTL_WIDTH_4;
    }
}

void per_mmcsd_wake(void) { g_wake = CMD_INITCK; }

void per_mmcsd_command_start(uint8_t index, uint32_t argument,
                             t_mmcsd_response type,
                             t_mmcsd_callback callback) {

    uint32_t command = index | type | g_wake;
    uint32_t expected = ST_RSPDNE;

    if (type == MMCSD_RESPONSE_R1B) {
        expected |= ST_BSYDNE;
    }

    g_wake = 0;
    g_dma_pending = false;
    g_dma_failed = false;

    _start(command, argument, expected, callback);
}

t_status per_mmcsd_data_start(const t_mmcsd_data *data,
                              t_mmcsd_callback callback) {

    uint32_t length = data->block_size * data->blocks;
    uint32_t alignment = data->write ? sizeof(uint32_t) : ARM_CACHE_LINE;
    uint8_t channel =
        data->write ? EDMA_CHANNEL_MMCSD0_TX : EDMA_CHANNEL_MMCSD0_RX;

    if ((uintptr_t)data->buffer & (alignment - 1) || length % FIFO_LEVEL ||
        length == 0 || data->blocks > MMCSD_BLOCKS_MAX) {

        return ERROR;
    }

    t_edma_param param = {
        .options = EDMA_OPT_AB_SYNC,
        .a_count = sizeof(uint32_t),
        .b_count = FIFO_LEVEL / sizeof(uint32_t),
        .c_count = length / FIFO_LEVEL,
    };

    if (data->write) {
        param.source = (uint32_t)data->buffer;
        param.source_b_index = sizeof(uint32_t);
        param.source_c_index = FIFO_LEVEL;
        param.destination = MMCSD_BASE + MMCSD_MMCDXR;

        // FIFO asks for more after the last block, there is nothing to send.
        param.link = EDMA_LINK_DUMMY;
    } else {
        param.source = MMCSD_BASE + MMCSD_MMCDRR;
        param.destination = (uint32_t)data->buffer;
        param.destination_b_index = sizeof(uint32_t);
        param.destination_c_index = FIFO_LEVEL;
        param.link = EDMA_LINK_NONE;
    }

    if (!data->coherent) {
        if (data->write) {
            arm_dcache_clean(data->buffer, length);
        } else {
            // Nothing in cache may be written over the data which arrives.
            arm_dcache_clean_inv(data->buffer, length);
        }
    }

    uint32_t fifo = FIFO_LEVEL_64 | (data->write ? FIFO_WRITE : 0);

    MMCSD_REG(MMCSD_MMCFIFOCTL) = fifo | FIFO_RESET;
    MMCSD_REG(MMCSD_MMCFIFOCTL) = fifo;

    MMCSD_REG(MMCSD_MMCBLEN) = data->block_size;
    MMCSD_REG(MMCSD_MMCNBLK) = data->blocks;

    per_edma_stop(channel);
    per_edma_set_param(channel, &param);

    g_dma_failed = false;
    g_dma_pending = true;

    per_edma_event_enable(channel);

    _start(data->index | MMCSD_RESPONSE_R1 | CMD_WDATX | CMD_DCLR |
               CMD_DMATRIG | (data->write ? CMD_DTRW : 0),
           data->argument, data->early_stop ? ST_TRNDNE : ST_DATDNE, callback);

    return SUCCESS;
}

// First bits received are in the highest register.
uint32_t per_mmcsd_response(void) { return MMCSD_REG(MMCSD_MMCRSP67); }

/*
 * Not clear in the manual that BSYDNE is always set for commands with busy,
 * and other drivers do not trust it. BUSY can still be 0 just before the card
 * starts, so callers must also ask the card for its state.
 */
void per_mmcsd_poll(void) {

    uint32_t state = arm_irq_save();

    if (g_active && (g_expected & ST_BSYDNE) && (g_status & ST_RSPDNE) &&
        !(MMCSD_REG(MMCSD_MMCST1) & ST1_BUSY)) {

        g_status |= ST_BSYDNE;
    }

    arm_irq_restore(state);

    _advance();
}

uint32_t per_mmcsd_busy_events(void) { return g_busy_events; }

/// Leaves data logic as after reset, keeping bus width.
void per_mmcsd_abort(void) {

    uint32_t state = arm_irq_save();

    MMCSD_REG(MMCSD_MMCIM) = 0;
    g_active = false;

    arm_irq_restore(state);

    per_edma_stop(EDMA_CHANNEL_MMCSD0_RX);
    per_edma_stop(EDMA_CHANNEL_MMCSD0_TX);

    MMCSD_REG(MMCSD_MMCCTL) |= CTL_DATRST | CTL_CMDRST;
    delay_block_us(10);
    MMCSD_REG(MMCSD_MMCCTL) &= ~(CTL_DATRST | CTL_CMDRST);

    MMCSD_REG(MMCSD_MMCFIFOCTL) = FIFO_RESET;
    MMCSD_REG(MMCSD_MMCFIFOCTL) = 0;
}

void per_mmcsd_details(t_mmcsd_details *details) {

    details->events = g_status;
    details->left = MMCSD_REG(MMCSD_MMCNBLC);
    details->command = MMCSD_REG(MMCSD_MMCCMD) & CMD_INDEX;
}

bool per_mmcsd_data_sent(void) {

    // Its interrupt is not enabled, so nobody has read it yet.
    uint32_t state = arm_irq_save();
    g_status |= MMCSD_REG(MMCSD_MMCST0);
    arm_irq_restore(state);

    return (g_status & (ST_TRNDNE | ST_DATDNE)) == ST_TRNDNE;
}

t_mmcsd_status per_mmcsd_command(uint8_t index, uint32_t argument,
                                 t_mmcsd_response type, uint32_t *response) {

    per_mmcsd_command_start(index, argument, type, NULL);

    t_mmcsd_status result = _wait();

    if (response != NULL) {

        response[0] = MMCSD_REG(MMCSD_MMCRSP67);

        if (type == MMCSD_RESPONSE_R2) {
            response[1] = MMCSD_REG(MMCSD_MMCRSP45);
            response[2] = MMCSD_REG(MMCSD_MMCRSP23);
            response[3] = MMCSD_REG(MMCSD_MMCRSP01);
        }
    }

    return result;
}

t_mmcsd_status per_mmcsd_data(const t_mmcsd_data *data) {

    if (per_mmcsd_data_start(data, NULL) != SUCCESS) {
        return MMCSD_FAILED;
    }

    t_mmcsd_status result = _wait();

    if (result != MMCSD_OK) {
        per_mmcsd_abort();
    }

    return result;
}

/*----- Static function implementations ------------------------------*/

static void _mmcsd_isr(void) {

#if NESTED_INTERRUPTS
    // System interrupt already cleared in IRQHandler.
#else
    IntSystemStatusClear(SYS_INT_MMCSDINT0);
#endif

    uint32_t state = arm_irq_save();
    uint32_t status = MMCSD_REG(MMCSD_MMCST0);
    g_status |= status;
    arm_irq_restore(state);

    if (status & ST_BSYDNE) {
        g_busy_events++;
    }

    _advance();
}

static void _dma_callback(void *context, t_status status) {

    if (status != SUCCESS) {
        g_dma_failed = true;
    }
    g_dma_pending = false;

    _advance();
}

static void _start(uint32_t command, uint32_t argument, uint32_t expected,
                   t_mmcsd_callback callback) {

    uint32_t errors = ST_COMMAND_ERRORS;

    if (command & CMD_WDATX) {
        // Response is not waited for, data can not finish without it.
        errors |= ST_DATA_ERRORS;

    } else if (expected & ST_BSYDNE) {
        // Last block of a write which was stopped before its confirmation.
        errors |= ST_CRCWR;
    }

    uint32_t state = arm_irq_save();

    // Forget results of previous operations.
    (void)MMCSD_REG(MMCSD_MMCST0);
    g_status = 0;

    g_expected = expected;
    g_errors = errors;
    g_callback = callback;
    g_active = true;

    MMCSD_REG(MMCSD_MMCIM) = expected | errors;
    MMCSD_REG(MMCSD_MMCARGHL) = argument;
    MMCSD_REG(MMCSD_MMCCMD) = command | CMD_PPLEN;

    arm_irq_restore(state);
}

/// Finish operation if everything it needs has happened.
static void _advance(void) {

    t_mmcsd_callback callback = NULL;
    t_mmcsd_status result = MMCSD_OK;

    uint32_t state = arm_irq_save();

    if (g_active) {

        bool finished = true;

        uint32_t errors = g_status & g_errors;

        if (errors & (ST_TOUTRS | ST_TOUTRD)) {
            result = MMCSD_TIMEOUT;

        } else if (errors) {
            result = MMCSD_CRC;

        } else if (g_dma_pending) {
            finished = false;

        } else if (g_dma_failed) {
            result = MMCSD_FAILED;

        } else {
            finished = (g_status & g_expected) == g_expected;
        }

        if (finished) {
            MMCSD_REG(MMCSD_MMCIM) = 0;

            g_result = result;
            g_active = false;
            callback = g_callback;
        }
    }

    arm_irq_restore(state);

    if (callback != NULL) {
        callback(result);
    }
}

static t_mmcsd_status _wait(void) {

    t_delay_state timeout;
    delay_start(&timeout, WAIT_TIMEOUT_US);

    while (g_active) {

        per_mmcsd_poll();

        if (delay_us(&timeout)) {
            per_mmcsd_abort();
            return MMCSD_FAILED;
        }
    }

    return g_result;
}

/*----- End of file --------------------------------------------------*/
