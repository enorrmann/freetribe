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
 * @file    svc_audio_link.c
 *
 * @brief   Audio exchange with CPU, for USB audio.
 *
 * Costs a single test for each block until CPU enables it.
 */

/*----- Includes -----------------------------------------------------*/

#include <builtins.h>
#include <stdint.h>
#include <string.h>

#include "ft_audio_link.h"

#include "per_sport.h"
#include "svc_audio_link.h"

/*----- Macros -------------------------------------------------------*/

#define RING_MASK (AUDIO_LINK_FRAMES - 1)

// Away from the memory bank used by modules, same as audio DMA buffers.
#define LINK_BUFFER __attribute__((section(".bss.l1b"), aligned(4)))

/*----- Typedefs -----------------------------------------------------*/

/*----- Static variable definitions ----------------------------------*/

LINK_BUFFER static fract32 g_play[AUDIO_LINK_FRAMES][AUDIO_LINK_CHANNELS];
LINK_BUFFER static fract32 g_capture[AUDIO_LINK_FRAMES][AUDIO_LINK_CHANNELS];

LINK_BUFFER static volatile t_audio_link_status g_status;
LINK_BUFFER static volatile t_audio_link_control g_control;

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

/*----- Extern function implementations ------------------------------*/

void svc_audio_link_init(void) {

    // Startup code does not clear this section.
    memset((void *)&g_status, 0, sizeof(g_status));
    memset((void *)&g_control, 0, sizeof(g_control));

    g_status.version = AUDIO_LINK_VERSION;
    g_status.frames = AUDIO_LINK_FRAMES;
    g_status.play_address = (uint32_t)g_play;
    g_status.capture_address = (uint32_t)g_capture;
    g_status.control_address = (uint32_t)&g_control;
    g_status.magic = AUDIO_LINK_MAGIC;
}

uint32_t svc_audio_link_address(void) { return (uint32_t)&g_status; }

void svc_audio_link_process(fract32 *block) {

    uint32_t flags = g_control.flags;
    uint32_t i;

    fract32 *left = block;
    fract32 *right = block + DSP_BLOCK_SIZE;

    g_status.blocks++;

    if (flags & AUDIO_LINK_CAPTURE) {

        // Before adding what we play, or it would be sent back to the host.
        uint16_t write = g_status.capture_write;
        fract32 *ring = g_capture[write & RING_MASK];

        for (i = 0; i < DSP_BLOCK_SIZE; i++) {
            *ring++ = left[i];
            *ring++ = right[i];
        }

        // Counter moves by whole blocks from 0, so a block never wraps.
        g_status.capture_write = write + DSP_BLOCK_SIZE;
    }

    if (flags & AUDIO_LINK_PLAY) {

        uint16_t read = g_status.play_read;
        uint16_t available = g_control.play_write - read;

        // More than the ring holds means that counters do not agree.
        if (available >= DSP_BLOCK_SIZE && available <= AUDIO_LINK_FRAMES) {

            fract32 *ring = g_play[read & RING_MASK];

            for (i = 0; i < DSP_BLOCK_SIZE; i++) {
                left[i] = __builtin_bfin_add_fr1x32(left[i], *ring++);
                right[i] = __builtin_bfin_add_fr1x32(right[i], *ring++);
            }

            g_status.play_read = read + DSP_BLOCK_SIZE;

        } else {
            g_status.underruns++;
        }
    }
}

/*----- Static function implementations ------------------------------*/

/*----- End of file --------------------------------------------------*/
