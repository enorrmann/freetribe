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
 * @file    per_edma.h
 *
 * @brief   Public API for EDMA3 peripheral driver.
 */

#ifndef PER_EDMA_H
#define PER_EDMA_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ft_error.h"

/*----- Macros -------------------------------------------------------*/

// Channel numbers are fixed by the event which starts them (AM1802 data
// sheet, table 6-12).
#define EDMA_CHANNEL_MMCSD0_RX 16
#define EDMA_CHANNEL_MMCSD0_TX 17

// Event 20 is reserved, so nothing else can start this channel.
#define EDMA_CHANNEL_COPY 20

#define EDMA_CHANNELS 32

#define EDMA_LINK_NONE 0xffff

// Ignore events after the last transfer, instead of reporting an error. For
// peripherals which ask for more data when they have sent everything.
#define EDMA_LINK_DUMMY (0x4000 + 32 * EDMA_CHANNELS)

// Transfer B arrays for each event, instead of a single one.
#define EDMA_OPT_AB_SYNC (1 << 2)

// Largest copy in one transfer, whole cache lines in a 16 bit count.
#define EDMA_COPY_MAX 0xffe0

/*----- Typedefs -----------------------------------------------------*/

/// Hardware layout of a PaRAM set.
typedef struct {
    uint32_t options;
    uint32_t source;
    uint16_t a_count;
    uint16_t b_count;
    uint32_t destination;
    int16_t source_b_index;
    int16_t destination_b_index;
    uint16_t link;
    uint16_t b_count_reload;
    int16_t source_c_index;
    int16_t destination_c_index;
    uint16_t c_count;
    uint16_t reserved;
} t_edma_param;

/// Called from interrupt when transfer ends, or if an event was missed.
typedef void (*t_edma_callback)(void *context, t_status status);

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

void per_edma_init(void);

void per_edma_open(uint8_t channel, t_edma_callback callback, void *context);

void per_edma_set_param(uint8_t channel, const t_edma_param *param);

/// Transfer on each event from peripheral.
void per_edma_event_enable(uint8_t channel);

/// Transfer now.
void per_edma_trigger(uint8_t channel);

/// Ignore events, forget anything pending.
void per_edma_stop(uint8_t channel);

/// Bytes not yet requested, 0 when complete.
uint32_t per_edma_remaining(uint8_t channel);

/// Copy whole cache lines in memory. Buffers must be aligned to 32 bytes.
t_status per_edma_copy_start(void *dest, const void *src, size_t length,
                             t_edma_callback callback, void *context);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
