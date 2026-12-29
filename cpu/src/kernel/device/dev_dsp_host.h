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
 * @file    dev_dsp_host.h
 *
 * @brief   Public API for direct access to DSP memory.
 */

#ifndef DEV_DSP_HOST_H
#define DEV_DSP_HOST_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "ft_error.h"

/*----- Macros -------------------------------------------------------*/

/*----- Typedefs -----------------------------------------------------*/

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

void dev_dsp_host_init(void);

/// True if DSP has enabled the port and it is idle.
bool dev_dsp_host_ready(void);

/// Length must be a multiple of `HOST_PORT_BURST`, and `src` aligned to 2.
t_status dev_dsp_host_write(uint32_t dsp_address, const void *src,
                            uint32_t length);

/// Length must be a multiple of `HOST_PORT_BURST`, and `dest` aligned to 2.
t_status dev_dsp_host_read(uint32_t dsp_address, void *dest, uint32_t length);

/// Transfers abandoned because the DSP did not answer.
uint32_t dev_dsp_host_errors(void);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
