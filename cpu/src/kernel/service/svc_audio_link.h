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
 * @file    svc_audio_link.h
 *
 * @brief   Public API for audio exchange with DSP.
 *
 * Samples are signed 32 bits, interleaved, at the rate of the codec. The DSP
 * adds what it receives to the output of its module, and sends the output of
 * the module before that addition.
 */

#ifndef SVC_AUDIO_LINK_H
#define SVC_AUDIO_LINK_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "ft_audio_link.h"
#include "ft_error.h"

/*----- Macros -------------------------------------------------------*/

/*----- Typedefs -----------------------------------------------------*/

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

/// Find the DSP side. Call until it returns SUCCESS, never blocks for long.
t_status svc_audio_link_open(void);

/// Read counters of the DSP. Call before the functions below.
t_status svc_audio_link_update(void);

/// Reserve AUDIO_LINK_PLAY or AUDIO_LINK_CAPTURE. Each one has only one user at
/// a time, returns ERROR if there is another. Does not need the DSP.
t_status svc_audio_link_claim(uint16_t flag);

/// Queue some frames before starting AUDIO_LINK_PLAY, they are the latency.
t_status svc_audio_link_start(uint16_t flag);

/// Stop, and let others use it.
void svc_audio_link_release(uint16_t flag);

/// Frames sent and not yet played.
uint32_t svc_audio_link_play_level(void);

/// Queue frames. Returns how many fit, a multiple of AUDIO_LINK_BURST_FRAMES.
uint32_t svc_audio_link_play(const int32_t *frames, uint32_t count);

/// Get frames. Returns how many, a multiple of AUDIO_LINK_BURST_FRAMES.
uint32_t svc_audio_link_capture(int32_t *frames, uint32_t count);

/// Frames which nobody took in time since it started.
uint32_t svc_audio_link_lost(void);

/// Blocks which the DSP could not fill since it started.
uint16_t svc_audio_link_underruns(void);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
