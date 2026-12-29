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
 * @file    svc_audio_file.h
 *
 * @brief   Play and record WAV files, between SD card and DSP.
 *
 * Files are 48 kHz, 1 or 2 channels, 16, 24 or 32 bits. What is played is
 * added to the output of the DSP module, and what is recorded is the output of
 * the module. Both can be active at the same time.
 *
 * Uses `svc_audio_link`, which can not be used directly while this is active.
 */

#ifndef SVC_AUDIO_FILE_H
#define SVC_AUDIO_FILE_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stdint.h>

#include "ft_error.h"

/*----- Macros -------------------------------------------------------*/

/*----- Typedefs -----------------------------------------------------*/

typedef enum {
    AUDIO_FILE_STOPPED,
    AUDIO_FILE_STARTING, ///< Waiting for the card and the DSP.
    AUDIO_FILE_RUNNING,
    AUDIO_FILE_ENDING, ///< Everything was read, not all has been heard.
    AUDIO_FILE_FAILED,
} t_audio_file_state;

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

/// Start and return. Card must be mounted. Returns ERROR if something else is
/// playing, as USB audio.
t_status svc_audio_file_play(const char *path);

/// Start and return. Space for `seconds` is reserved, and what is not used is
/// given back at the end. Stops by itself when it is full.
t_status svc_audio_file_record(const char *path, uint8_t bits,
                               uint32_t seconds);

void svc_audio_file_play_stop(void);

/// Complete the file. Can take some milliseconds.
t_status svc_audio_file_record_stop(void);

t_audio_file_state svc_audio_file_play_state(void);
t_audio_file_state svc_audio_file_record_state(void);

/// Frames since the start of the file.
uint32_t svc_audio_file_play_position(void);
uint32_t svc_audio_file_record_position(void);

/// Frames of the current recording which were lost.
uint32_t svc_audio_file_record_lost(void);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
