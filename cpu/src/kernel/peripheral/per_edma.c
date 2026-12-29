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
 * @file    per_edma.c
 *
 * @brief   EDMA3 peripheral driver, channel controller 0.
 *
 * Peripheral registers must be accessed with increasing addresses and a zero
 * index. Constant addressing (SAM and DAM) only works with peripherals which
 * support it, and none that we use is documented to (TRM 14.2.3.7.1).
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "csl_interrupt.h"
#include "csl_psc.h"
#include "hw_edma3cc.h"
#include "hw_psc_AM1808.h"
#include "hw_types.h"
#include "soc_AM1808.h"

#include "ft_arm.h"

#include "per_edma.h"

/*----- Macros -------------------------------------------------------*/

#define EDMA_BASE SOC_EDMA30CC_0_REGS

// Completion interrupt of ARM is wired to shadow region 0.
#define EDMA_REGION 0

/// TODO: Centralised header for interrupt priorities.
#define EDMA_INT_CHANNEL 4

#define EDMA_REG(name) HWREG(EDMA_BASE + (name))

#define EDMA_PARAM_WORDS (sizeof(t_edma_param) / sizeof(uint32_t))

/*----- Typedefs -----------------------------------------------------*/

typedef struct {
    t_edma_callback callback;
    void *context;
} t_edma_channel;

typedef struct {
    uint8_t *dest;
    const uint8_t *src;
    size_t length;
    t_edma_callback callback;
    void *context;
    volatile bool busy;
} t_edma_copy;

/*----- Static variable definitions ----------------------------------*/

static t_edma_channel g_channels[EDMA_CHANNELS];

static t_edma_copy g_copy;

static bool g_edma_ready = false;

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static void _edma_isr(void);
static void _edma_error_isr(void);
static void _edma_finish(uint32_t channel, t_status status);

static void _copy_next(void);
static void _copy_callback(void *context, t_status status);

/*----- Extern function implementations ------------------------------*/

void per_edma_init(void) {

    if (g_edma_ready) {
        return;
    }

    // Loader only enables what it needs. No effect if already enabled.
    PSCModuleControl(SOC_PSC_0_REGS, HW_PSC_CC0, 0, PSC_MDCTL_NEXT_ENABLE);
    PSCModuleControl(SOC_PSC_0_REGS, HW_PSC_TC0, 0, PSC_MDCTL_NEXT_ENABLE);
    PSCModuleControl(SOC_PSC_0_REGS, HW_PSC_TC1, 0, PSC_MDCTL_NEXT_ENABLE);

    // Forget events and errors left by whatever ran before.
    EDMA_REG(EDMA3CC_DRAE(EDMA_REGION)) = 0xffffffff;
    EDMA_REG(EDMA3CC_S_EECR(EDMA_REGION)) = 0xffffffff;
    EDMA_REG(EDMA3CC_S_IECR(EDMA_REGION)) = 0xffffffff;
    EDMA_REG(EDMA3CC_S_ECR(EDMA_REGION)) = 0xffffffff;
    EDMA_REG(EDMA3CC_S_SECR(EDMA_REGION)) = 0xffffffff;
    EDMA_REG(EDMA3CC_S_ICR(EDMA_REGION)) = 0xffffffff;
    EDMA_REG(EDMA3CC_EMCR) = 0xffffffff;
    EDMA_REG(EDMA3CC_CCERRCLR) = 0xffffffff;

    // Peripherals in queue 0. Copies wait in queue 1, which has its own
    // transfer controller, so a long copy never delays a peripheral.
    for (uint32_t i = 0; i < EDMA_CHANNELS / 8; i++) {
        EDMA_REG(EDMA3CC_DMAQNUM(i)) = 0;
    }

    EDMA_REG(EDMA3CC_DMAQNUM(EDMA_CHANNEL_COPY / 8)) =
        1 << (4 * (EDMA_CHANNEL_COPY % 8));

    // A set with only some of its counts at 0 is a legal transfer of nothing,
    // while all of them at 0 is an error (TRM 14.2.3.5). Static, so it stays.
    for (uint32_t i = 0; i < EDMA_PARAM_WORDS; i++) {
        EDMA_REG(EDMA_LINK_DUMMY + 4 * i) = 0;
    }
    EDMA_REG(EDMA_LINK_DUMMY) = EDMA3CC_OPT_STATIC;
    EDMA_REG(EDMA_LINK_DUMMY + offsetof(t_edma_param, a_count)) = 4;
    EDMA_REG(EDMA_LINK_DUMMY + offsetof(t_edma_param, link)) = EDMA_LINK_NONE;

    IntRegister(SYS_INT_CCINT0, _edma_isr);
    IntChannelSet(SYS_INT_CCINT0, EDMA_INT_CHANNEL);
    IntSystemEnable(SYS_INT_CCINT0);

    IntRegister(SYS_INT_CCERRINT, _edma_error_isr);
    IntChannelSet(SYS_INT_CCERRINT, EDMA_INT_CHANNEL);
    IntSystemEnable(SYS_INT_CCERRINT);

    g_edma_ready = true;

    per_edma_open(EDMA_CHANNEL_COPY, _copy_callback, NULL);
}

/// Channel stays stopped until it is triggered or its event is enabled.
void per_edma_open(uint8_t channel, t_edma_callback callback, void *context) {

    per_edma_init();

    per_edma_stop(channel);

    g_channels[channel].context = context;
    g_channels[channel].callback = callback;

    EDMA_REG(EDMA3CC_S_IESR(EDMA_REGION)) = 1u << channel;
}

/// Completion code is always the channel number.
void per_edma_set_param(uint8_t channel, const t_edma_param *param) {

    const uint32_t *word = (const uint32_t *)param;
    uint32_t address = EDMA_BASE + EDMA3CC_OPT(channel);

    HWREG(address) = param->options | EDMA3CC_OPT_TCINTEN |
                     ((uint32_t)channel << EDMA3CC_OPT_TCC_SHIFT);

    for (uint32_t i = 1; i < EDMA_PARAM_WORDS; i++) {
        HWREG(address + 4 * i) = word[i];
    }
}

void per_edma_event_enable(uint8_t channel) {

    EDMA_REG(EDMA3CC_S_EESR(EDMA_REGION)) = 1u << channel;
}

void per_edma_trigger(uint8_t channel) {

    // Buffers may still be in write buffer.
    arm_dwb();

    EDMA_REG(EDMA3CC_S_ESR(EDMA_REGION)) = 1u << channel;
}

void per_edma_stop(uint8_t channel) {

    uint32_t mask = 1u << channel;

    EDMA_REG(EDMA3CC_S_EECR(EDMA_REGION)) = mask;
    EDMA_REG(EDMA3CC_S_ECR(EDMA_REGION)) = mask;
    EDMA_REG(EDMA3CC_S_SECR(EDMA_REGION)) = mask;
    EDMA_REG(EDMA3CC_EMCR) = mask;
    EDMA_REG(EDMA3CC_S_ICR(EDMA_REGION)) = mask;
}

uint32_t per_edma_remaining(uint8_t channel) {

    volatile t_edma_param *param =
        (volatile t_edma_param *)(EDMA_BASE + EDMA3CC_OPT(channel));

    return (uint32_t)param->a_count * param->b_count * param->c_count;
}

t_status per_edma_copy_start(void *dest, const void *src, size_t length,
                             t_edma_callback callback, void *context) {

    uintptr_t alignment = (uintptr_t)dest | (uintptr_t)src | length;

    if (length == 0 || alignment & (ARM_CACHE_LINE - 1)) {
        return ERROR;
    }

    per_edma_init();

    uint32_t state = arm_irq_save();

    bool busy = g_copy.busy;
    g_copy.busy = true;

    arm_irq_restore(state);

    if (busy) {
        return WARNING;
    }

    // Lines of destination are dropped before the transfer. Nobody may touch
    // them until it ends, or old data would come back to the cache.
    arm_dcache_clean(src, length);
    arm_dcache_clean_inv(dest, length);

    g_copy.dest = dest;
    g_copy.src = src;
    g_copy.length = length;
    g_copy.callback = callback;
    g_copy.context = context;

    _copy_next();

    return SUCCESS;
}

/*----- Static function implementations ------------------------------*/

static void _edma_finish(uint32_t channel, t_status status) {

    t_edma_channel *p = &g_channels[channel];

    if (p->callback != NULL) {
        p->callback(p->context, status);
    }
}

/*
 * A single pulse is sent when the first of the pending bits is set, so all of
 * them must be handled before leaving (TRM 14.2.9.2).
 */
static void _edma_isr(void) {

    uint32_t pending;

#if NESTED_INTERRUPTS
    // System interrupt already cleared in IRQHandler.
#else
    IntSystemStatusClear(SYS_INT_CCINT0);
#endif

    while ((pending = EDMA_REG(EDMA3CC_S_IPR(EDMA_REGION)) &
                      EDMA_REG(EDMA3CC_S_IER(EDMA_REGION)))) {

        uint32_t channel = 31 - arm_clz(pending);

        // Clear first, the callback can start the next transfer.
        EDMA_REG(EDMA3CC_S_ICR(EDMA_REGION)) = 1u << channel;

        _edma_finish(channel, SUCCESS);
    }
}

/// Event arrived for a channel with nothing left to transfer.
static void _edma_error_isr(void) {

    uint32_t missed;

#if NESTED_INTERRUPTS
    // System interrupt already cleared in IRQHandler.
#else
    IntSystemStatusClear(SYS_INT_CCERRINT);
#endif

    while ((missed = EDMA_REG(EDMA3CC_EMR))) {

        uint32_t channel = 31 - arm_clz(missed);

        per_edma_stop(channel);

        _edma_finish(channel, ERROR);
    }

    EDMA_REG(EDMA3CC_CCERRCLR) = EDMA_REG(EDMA3CC_CCERR);
}

static void _copy_next(void) {

    uint32_t length =
        g_copy.length < EDMA_COPY_MAX ? g_copy.length : EDMA_COPY_MAX;

    t_edma_param param = {
        .source = (uint32_t)g_copy.src,
        .destination = (uint32_t)g_copy.dest,
        .a_count = length,
        .b_count = 1,
        .c_count = 1,
        .link = EDMA_LINK_NONE,
    };

    g_copy.src += length;
    g_copy.dest += length;
    g_copy.length -= length;

    per_edma_set_param(EDMA_CHANNEL_COPY, &param);
    per_edma_trigger(EDMA_CHANNEL_COPY);
}

static void _copy_callback(void *context, t_status status) {

    if (status == SUCCESS && g_copy.length) {
        _copy_next();
        return;
    }

    t_edma_callback callback = g_copy.callback;
    void *callback_context = g_copy.context;

    g_copy.busy = false;

    if (callback != NULL) {
        callback(callback_context, status);
    }
}

/*----- End of file --------------------------------------------------*/
