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
 * @file    svc_ipc.c
 *
 * @brief   Fast access to the memory of the DSP, through its Host DMA Port.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ft_arm.h"
#include "ft_audio_link.h"

#include "knl_sched.h"

#include "dev_dsp_host.h"

#include "svc_background.h"
#include "svc_ipc.h"

/*----- Macros -------------------------------------------------------*/

// The port is free for others after each part, which takes about 50 us.
#define PART_SIZE 1024

// Of the queue, each time that the background runs.
#define RUN_SIZE (8 * PART_SIZE)

#define MIN(a, b) ((a) < (b) ? (a) : (b))

/*----- Typedefs -----------------------------------------------------*/

typedef char t_ipc_burst_check[IPC_BURST == HOST_PORT_BURST ? 1 : -1];

/*----- Static variable definitions ----------------------------------*/

static t_knl_lock g_lock;
static bool g_started = false;

// Requests are taken only from the background.
static t_ipc_request *volatile g_head = NULL;
static t_ipc_request *g_tail = NULL;

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static t_status _check(const void *buffer, uint32_t length);
static t_status _part(uint32_t dsp_address, void *buffer, uint32_t length,
                      bool write);
static t_status _transfer(uint32_t dsp_address, void *buffer, uint32_t length,
                          bool write);
static void _task(void);
static void _finish(t_ipc_request *request, t_status status);

/*----- Extern function implementations ------------------------------*/

t_status svc_ipc_open(void) {

    knl_lock(&g_lock);

    if (!g_started) {
        dev_dsp_host_init();
        g_started = true;
    }
    bool ready = dev_dsp_host_ready();

    knl_unlock(&g_lock);

    return ready ? SUCCESS : ERROR;
}

t_status svc_ipc_read(uint32_t dsp_address, void *dest, uint32_t length) {

    return _transfer(dsp_address, dest, length, false);
}

t_status svc_ipc_write(uint32_t dsp_address, const void *src, uint32_t length) {

    return _transfer(dsp_address, (void *)src, length, true);
}

t_status svc_ipc_submit(t_ipc_request *request) {

    if (_check(request->buffer, request->length) != SUCCESS ||
        svc_background_add(_task) != SUCCESS) {
        return ERROR;
    }

    request->position = 0;
    request->next = NULL;
    request->done = false;

    uint32_t state = arm_irq_save();

    if (g_head == NULL) {
        g_head = request;
    } else {
        g_tail->next = request;
    }
    g_tail = request;

    arm_irq_restore(state);

    return SUCCESS;
}

uint32_t svc_ipc_errors(void) { return dev_dsp_host_errors(); }

/*----- Static function implementations ------------------------------*/

static t_status _check(const void *buffer, uint32_t length) {

    return g_started && ((uintptr_t)buffer & 1) == 0 && length % IPC_BURST == 0
               ? SUCCESS
               : ERROR;
}

static t_status _part(uint32_t dsp_address, void *buffer, uint32_t length,
                      bool write) {

    knl_lock(&g_lock);

    t_status status = write ? dev_dsp_host_write(dsp_address, buffer, length)
                            : dev_dsp_host_read(dsp_address, buffer, length);

    knl_unlock(&g_lock);

    return status;
}

static t_status _transfer(uint32_t dsp_address, void *buffer, uint32_t length,
                          bool write) {

    uint8_t *p = buffer;

    if (_check(buffer, length) != SUCCESS) {
        return ERROR;
    }

    while (length) {

        uint32_t part = MIN(length, PART_SIZE);

        if (_part(dsp_address, p, part, write) != SUCCESS) {
            return ERROR;
        }

        dsp_address += part;
        p += part;
        length -= part;
    }

    return SUCCESS;
}

static void _task(void) {

    t_ipc_request *request;

    for (uint32_t room = RUN_SIZE; room && (request = g_head) != NULL;) {

        uint32_t position = request->position;
        uint32_t part = MIN(request->length - position, PART_SIZE);

        if (part) {
            if (_part(request->dsp_address + position,
                      (uint8_t *)request->buffer + position, part,
                      request->write) != SUCCESS) {

                _finish(request, ERROR);
                return;
            }
            request->position = position + part;
            room -= part;
        }

        if (request->position == request->length) {
            _finish(request, SUCCESS);
        }
    }
}

static void _finish(t_ipc_request *request, t_status status) {

    // Owner can reuse the request as soon as it is done.
    void (*callback)(void *, t_status) = request->callback;
    void *context = request->context;

    uint32_t state = arm_irq_save();

    g_head = request->next;
    request->status = status;
    request->done = true;

    arm_irq_restore(state);

    if (callback != NULL) {
        callback(context, status);
    }
}

/*----- End of file --------------------------------------------------*/
