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
 * @brief   Public API for audio exchange with CPU.
 */

#ifndef SVC_AUDIO_LINK_H
#define SVC_AUDIO_LINK_H

/*----- Includes -----------------------------------------------------*/

#include <stdint.h>

#include "types.h"

/*----- Macros -------------------------------------------------------*/

/*----- Typedefs -----------------------------------------------------*/

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

void svc_audio_link_init(void);

/// Send block to CPU, then add audio from CPU to it.
void svc_audio_link_process(fract32 *block);

/// Location of `t_audio_link_status`, for the CPU.
uint32_t svc_audio_link_address(void);

#endif

/*----- End of file --------------------------------------------------*/
