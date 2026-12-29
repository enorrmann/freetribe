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
 * @file    per_timer.c
 *
 * @brief   Driver for timer peripheral.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdint.h>

#include "csl_interrupt.h"
#include "csl_timer.h"

#include "per_timer.h"

/*----- Macros -------------------------------------------------------*/

// Missing in library, T64P3_ALL in TRM table 11-1.
#ifndef SYS_INT_TIMR3_ALL
#define SYS_INT_TIMR3_ALL 96
#endif

/*----- Typedefs -----------------------------------------------------*/

/*----- Static variable definitions ----------------------------------*/

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

/*----- Extern function implementations ------------------------------*/

/// TODO: This only supports interrupts for Timer12,
///       which is fine for our use case.
//
/// TODO: ISR should be part of this peripheral driver,
///         Register callback from device driver above.
//
void timer_init(t_timer_config config) {

    // Set emulation mode FREE.
    TimerEmulationModeSet(config.base_addr, TMR_EMUMGT_FREE);

    // Set timer mode.
    TimerConfigure(config.base_addr, config.mode);

    // Set period.
    TimerPeriodSet(config.base_addr, TMR_TIMER12, config.period);

    // Clear all interrupts.
    TimerIntStatusClear(config.base_addr, TMR_INTSTAT12_TIMER_NON_CAPT |
                                              TMR_INTSTAT12_TIMER_CAPT |
                                              TMR_INTSTAT34_TIMER_NON_CAPT |
                                              TMR_INTSTAT34_TIMER_CAPT);

    // Enable specified interrupts.
    TimerIntEnable(config.base_addr, config.int_flags);

    // Configure interrupt in AINTC.
    if (config.p_isr) {

        uint32_t system_int = timer_system_int(config.base_addr);

        // Register interrupt service routine.
        IntRegister(system_int, config.p_isr);

        // Set interrupt channel
        IntChannelSet(system_int, config.int_chan);

        // Enable system interrupts for timer.
        IntSystemEnable(system_int);
    }

    // Enable continuous timer, last so the first period is complete.
    TimerEnable(config.base_addr, TMR_TIMER12, TMR_ENABLE_CONT);
}

/// AINTC event of the lower half of each timer (TRM table 11-1).
uint32_t timer_system_int(uint32_t base_addr) {

    switch (base_addr) {

    case SOC_TMR_1_REGS:
        return SYS_INT_TINT12_1;

    case SOC_TMR_2_REGS:
        return SYS_INT_TIMR2_ALL;

    case SOC_TMR_3_REGS:
        return SYS_INT_TIMR3_ALL;

    default:
        return SYS_INT_TINT12_0;
    }
}

uint32_t timer_count_get(uint32_t base_addr) {

    return TimerCounterGet(base_addr, TMR_TIMER12);
}

/*----- Static function implementations ------------------------------*/

/*----- End of file --------------------------------------------------*/
