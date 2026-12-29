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
 * @file    svc_ipc.h
 *
 * @brief   Fast access to the memory of the DSP, through its Host DMA Port.
 *
 * CPU reads and writes any address of the DSP, which does not spend time on it.
 * The DSP tells where its buffers are with a parameter of the module, or they
 * are at a place known by both.
 *
 * Lengths are multiples of `IPC_BURST` bytes, and buffers of the CPU are
 * aligned to 2. Can be used from several tasks, but not from interrupts.
 */

#ifndef SVC_IPC_H
#define SVC_IPC_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "ft_error.h"

/*----- Macros -------------------------------------------------------*/

#define IPC_BURST 32

/*----- Typedefs -----------------------------------------------------*/

/// Must stay in place until it is done.
typedef struct t_ipc_request {

    uint32_t dsp_address;
    void *buffer; ///< Only read if `write` is true.
    uint32_t length;
    bool write; ///< From CPU to DSP.

    /// Called from the background, can be NULL. It can submit again.
    void (*callback)(void *context, t_status status);
    void *context;

    volatile t_status status;
    volatile bool done;

    // Used by the service.
    uint32_t position;
    struct t_ipc_request *next;

} t_ipc_request;

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

/// Returns ERROR until the DSP has started its side.
t_status svc_ipc_open(void);

/// Return when all the data has been transferred.
t_status svc_ipc_read(uint32_t dsp_address, void *dest, uint32_t length);
t_status svc_ipc_write(uint32_t dsp_address, const void *src, uint32_t length);

/// Queue a transfer and return. They are done in order, some KB each time, so
/// a long one does not delay audio.
t_status svc_ipc_submit(t_ipc_request *request);

/// Transfers abandoned because the DSP did not answer.
uint32_t svc_ipc_errors(void);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
