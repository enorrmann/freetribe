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
 * @file    svc_event.c
 *
 * @brief   Central event queue.
 */

/*----- Includes -----------------------------------------------------*/

#include <stddef.h>
#include <string.h>

#include "svc_event.h"
#include "svc_system.h"

/*----- Macros -------------------------------------------------------*/

/*----- Typedefs -----------------------------------------------------*/

typedef struct {
    uint8_t id;
    uint8_t len;
    // Aligned so that listeners can cast payload to their own struct.
    uint8_t data[SVC_EVENT_DATA_MAX] __attribute__((aligned(4)));

} t_event_slot;

/*----- Static variable definitions ----------------------------------*/

static t_listener g_listener[SVC_EVENT_COUNT][SVC_EVENT_MAX_LISTENERS];

static t_event_slot g_queue[SVC_EVENT_QUEUE_LEN];

// Free running, wrapped by mask when used.
static volatile uint32_t g_head;
static volatile uint32_t g_tail;

static t_event_stats g_stats;

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static bool _event_dequeue(t_event_slot *slot);
static void _event_dispatch(t_event_slot *slot);

/*----- Extern function implementations ------------------------------*/

void svc_event_task(void) {

    t_event_slot slot;

    // Only handle events already queued, so that a listener which
    // publishes cannot starve the rest of the kernel.
    uint32_t count = g_head - g_tail;

    while (count-- && _event_dequeue(&slot)) {
        _event_dispatch(&slot);
    }
}

t_status svc_event_publish(const t_event *event) {

    t_status result = ERROR;

    if (event == NULL || event->id >= SVC_EVENT_COUNT) {
        return result;
    }

    uint32_t irq = svc_system_enter_critical();

    uint32_t used = g_head - g_tail;

    if (event->len <= SVC_EVENT_DATA_MAX && used < SVC_EVENT_QUEUE_LEN) {

        t_event_slot *slot = &g_queue[g_head & (SVC_EVENT_QUEUE_LEN - 1)];

        slot->id = event->id;
        slot->len = event->data != NULL ? event->len : 0;

        memcpy(slot->data, event->data, slot->len);

        g_head++;
        g_stats.published++;

        if (used + 1 > g_stats.peak) {
            g_stats.peak = used + 1;
        }

        result = SUCCESS;

    } else {
        g_stats.dropped++;
        result = WARNING;
    }

    svc_system_exit_critical(irq);

    return result;
}

t_status svc_event_subscribe(e_event_id id, t_listener listener) {

    int free = -1;

    if (id >= SVC_EVENT_COUNT || listener == NULL) {
        return ERROR;
    }

    for (int i = 0; i < SVC_EVENT_MAX_LISTENERS; i++) {

        // Already subscribed.
        if (g_listener[id][i] == listener) {
            return SUCCESS;
        }

        if (g_listener[id][i] == NULL && free < 0) {
            free = i;
        }
    }

    if (free < 0) {
        return ERROR;
    }

    g_listener[id][free] = listener;

    return SUCCESS;
}

t_status svc_event_unsubscribe(e_event_id id, t_listener listener) {

    if (id >= SVC_EVENT_COUNT || listener == NULL) {
        return ERROR;
    }

    for (int i = 0; i < SVC_EVENT_MAX_LISTENERS; i++) {

        if (g_listener[id][i] == listener) {
            g_listener[id][i] = NULL;
            return SUCCESS;
        }
    }

    return WARNING;
}

bool svc_event_has_listener(e_event_id id) {

    if (id < SVC_EVENT_COUNT) {
        for (int i = 0; i < SVC_EVENT_MAX_LISTENERS; i++) {
            if (g_listener[id][i] != NULL) {
                return true;
            }
        }
    }
    return false;
}

void svc_event_get_stats(t_event_stats *stats) { *stats = g_stats; }

/*----- Static function implementations ------------------------------*/

static bool _event_dequeue(t_event_slot *slot) {

    bool result = false;

    uint32_t irq = svc_system_enter_critical();

    if (g_head != g_tail) {
        *slot = g_queue[g_tail & (SVC_EVENT_QUEUE_LEN - 1)];
        g_tail++;
        result = true;
    }

    svc_system_exit_critical(irq);

    return result;
}

static void _event_dispatch(t_event_slot *slot) {

    t_event event = {
        .id = slot->id,
        .len = slot->len,
        .data = slot->len ? slot->data : NULL,
    };

    g_stats.dispatched++;

    for (int i = 0; i < SVC_EVENT_MAX_LISTENERS; i++) {

        // Read once, listener may unsubscribe itself.
        t_listener listener = g_listener[slot->id][i];

        if (listener != NULL) {
            listener(&event);
        }
    }
}

/*----- End of file --------------------------------------------------*/
