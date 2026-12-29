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
 * @file    svc_usb_audio.h
 *
 * @brief   Sound card for a computer: 2 inputs and 2 outputs of 24 bits at
 *          48 kHz, without drivers (USB Audio Class 1).
 *
 * What the computer plays is added to the output of the module, and it records
 * the output of the module before that addition. Goes through the audio link,
 * where each direction has one user: while a file is being played, what the
 * computer sends is ignored, and the same for recording.
 *
 * Clock is that of the codec. The computer sends more or less frames when we
 * ask for it, so nothing is lost nor resampled.
 */

#ifndef SVC_USB_AUDIO_H
#define SVC_USB_AUDIO_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "ft_error.h"

/*----- Macros -------------------------------------------------------*/

// In frames. Low values need that the kernel runs at least every ms, use them
// with tasks, or if `app_run` is short.
#define USB_AUDIO_LATENCY_MIN 128
#define USB_AUDIO_LATENCY_DEFAULT 256 // 5.3 ms
#define USB_AUDIO_LATENCY_MAX 384

/*----- Typedefs -----------------------------------------------------*/

typedef struct {
    bool connected; ///< Computer has recognised it.
    bool playing;   ///< Computer sends, and it goes to the DSP.
    bool recording;

    uint32_t play_level; ///< Frames waiting, should stay close to latency.
    uint32_t record_level;

    uint32_t play_gaps; ///< Times that audio was not continuous.
    uint32_t record_gaps;

    uint32_t errors; ///< Packets damaged or lost.
} t_usb_audio_status;

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

/// Connect to the computer. Latency is for each direction, in frames.
t_status svc_usb_audio_start(uint32_t latency);
void svc_usb_audio_stop(void);

void svc_usb_audio_status(t_usb_audio_status *status);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
