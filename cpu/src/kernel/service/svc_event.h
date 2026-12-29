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
 * @file    svc_event.h
 *
 * @brief   Public API for kernel event queue.
 *
 * Events are copied into a statically allocated queue, so they may be
 * published from interrupt context and from the stack. Listeners always
 * run from `svc_event_task`, never from an interrupt.
 */

#ifndef SVC_EVENT_H
#define SVC_EVENT_H

#ifdef __cplusplus
extern "C" {
#endif

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>

#include "ft_error.h"

/*----- Macros -------------------------------------------------------*/

/// Largest payload stored in the queue, in bytes.
#define SVC_EVENT_DATA_MAX 12

/// Queue length, must be a power of 2.
#define SVC_EVENT_QUEUE_LEN 0x100

/// Listeners available to each event.
#define SVC_EVENT_MAX_LISTENERS 4

/*----- Typedefs -----------------------------------------------------*/

typedef struct {
    uint8_t id;
    uint16_t len;
    uint8_t *data;

} t_event;

typedef enum {
    SVC_EVENT_TRS_DATA_RX,
    SVC_EVENT_TRS_DATA_TX,

    SVC_EVENT_MCU_DATA_RX,
    SVC_EVENT_MCU_DATA_TX,

    SVC_EVENT_PANEL_ACK,
    SVC_EVENT_PANEL_HELD_BUTTONS,
    SVC_EVENT_PANEL_BUTTON,
    SVC_EVENT_PANEL_ENCODER,
    SVC_EVENT_PANEL_TRIGGER,
    SVC_EVENT_PANEL_KNOB,
    SVC_EVENT_PANEL_TOUCHPAD,
    SVC_EVENT_PANEL_LED,
    SVC_EVENT_PANEL_TRIGGER_MODE,

    SVC_EVENT_MIDI_CC_RX,
    SVC_EVENT_MIDI_CC_TX,

    SVC_EVENT_PUT_PIXEL,
    SVC_EVENT_FILL_FRAME,

    SVC_EVENT_SYSTEM_PRINT,

    SVC_EVENT_COUNT,
} e_event_id;

typedef void (*t_listener)(const t_event *);

typedef struct {
    uint32_t published;
    uint32_t dispatched;
    uint32_t dropped; ///< Queue full or payload too large.
    uint32_t peak;    ///< Highest number of queued events.
} t_event_stats;

/*----- Extern variable declarations ---------------------------------*/

/*----- Extern function prototypes -----------------------------------*/

void svc_event_task(void);

t_status svc_event_publish(const t_event *event);

t_status svc_event_subscribe(e_event_id id, t_listener listener);
t_status svc_event_unsubscribe(e_event_id id, t_listener listener);

/// True if anything listens to event, lets publishers skip the queue.
bool svc_event_has_listener(e_event_id id);

void svc_event_get_stats(t_event_stats *stats);

#ifdef __cplusplus
}
#endif
#endif

/*----- End of file --------------------------------------------------*/
