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
 * @file    per_hostdp.c
 *
 * @brief   Host DMA Port driver.
 *
 * CPU reads and writes our memory without help from the core. Our only job is
 * to acknowledge the end of each transfer (BF52x HRM, figures 8-8 and 8-9).
 */

/*----- Includes -----------------------------------------------------*/

#include <blackfin.h>
#include <builtins.h>
#include <stdint.h>

#include "per_hostdp.h"

/*----- Macros -------------------------------------------------------*/

// After audio, before SPI messages.
#define HOSTDP_IVG 10

// Same settings as factory firmware.
#define HOSTDP_CONTROL (HOSTDP_DATA_SIZE | INT_MODE | EHW | EHR)

/*----- Typedefs -----------------------------------------------------*/

/*----- Static variable definitions ----------------------------------*/

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static void _hostdp_isr(void) __attribute__((interrupt_handler));

/*----- Extern function implementations ------------------------------*/

void per_hostdp_init(void) {

    uint32_t imask;

    // End of write is reported by DMA1, end of read by the port.
    *pSIC_IAR3 |= P28_IVG(HOSTDP_IVG);
    *pSIC_IAR6 |= P50_IVG(HOSTDP_IVG);
    ssync();

    *pEVT10 = _hostdp_isr;
    ssync();

    *pSIC_IMASK0 |= IRQ_DMA1;
    *pSIC_IMASK1 |= IRQ_HOSTRD_DONE;
    ssync();

    asm volatile("cli %0; bitset(%0, 10); sti %0; csync;" : "=d"(imask));

    *pHOST_STATUS = 0;
    ssync();

    // Configure first, then enable.
    *pHOST_CONTROL = HOSTDP_CONTROL;
    ssync();
    *pHOST_CONTROL = HOSTDP_CONTROL | HOSTDP_EN;
    ssync();
}

/*----- Static function implementations ------------------------------*/

__attribute__((interrupt_handler)) static void _hostdp_isr(void) {

    if (*pDMA1_IRQ_STATUS & (DMA_DONE | DMA_ERR)) {

        *pDMA1_IRQ_STATUS = DMA_DONE | DMA_ERR;

        // A read ends later, when the host has emptied the FIFO.
        if (*pHOST_STATUS & DMA_DIR) {
            *pHOST_STATUS = DMA_CMPLT;
        }
    }

    if (*pHOST_STATUS & HOSTRD_DONE) {
        *pHOST_STATUS = HOSTRD_DONE | DMA_CMPLT;
    }

    // Ensure interrupt is cleared before return.
    ssync();
}

/*----- End of file --------------------------------------------------*/
