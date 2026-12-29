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
 * @file    svc_midi.c
 *
 * @brief   Functions to transmit and receive MIDI messages.
 */

/*----- Includes -----------------------------------------------------*/

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "knl_sched.h"

#include "dev_trs.h"

#include "ft_error.h"
#include "svc_event.h"
#include "svc_midi.h"

#include "midi_fsm.h"

/*----- Macros -------------------------------------------------------*/

/*----- Typedefs -----------------------------------------------------*/

typedef enum { STATE_INIT, STATE_RUN, STATE_ERROR } t_midi_task_state;

/*----- Static variable definitions ----------------------------------*/

/*----- Extern variable definitions ----------------------------------*/

/*----- Static function prototypes -----------------------------------*/

static t_status _midi_init(void);
static void _midi_out(uint8_t midi_byte);
static void _message(uint8_t status, uint8_t first, uint8_t second);
static void _cc_monitor(char chan, char index, char value);

/*----- Extern function implementations ------------------------------*/

void svc_midi_task(void) {

    static t_midi_task_state state = STATE_INIT;

    uint8_t midi_byte = 0;

    switch (state) {

    // Initialise MIDI task.
    case STATE_INIT:
        if (error_check(_midi_init()) == SUCCESS) {
            state = STATE_RUN;
        }
        // Remain in INIT state until initialisation successful.
        break;

    case STATE_RUN:
        // Parse everything received since last time.
        while (dev_trs_rx_dequeue(&midi_byte) == SUCCESS) {

            // Raw stream, for listeners which do not speak MIDI.
            if (svc_event_has_listener(SVC_EVENT_TRS_DATA_RX)) {

                t_event event = {.id = SVC_EVENT_TRS_DATA_RX,
                                 .len = sizeof(midi_byte),
                                 .data = &midi_byte};

                svc_event_publish(&event);
            }

            midi_receive_byte(midi_byte);
        }
        // No error if MIDI message not available.
        break;

    case STATE_ERROR:
        error_check(UNRECOVERABLE_ERROR);
        break;

    default:
        // TODO: Record unhandled state.
        if (error_check(UNHANDLED_STATE_ERROR) != SUCCESS) {
            state = STATE_ERROR;
        }
        break;
    }
}

/// TODO: Abstract this to separate library.
///          Functions returning messages.
/// TODO: Running status, only send changes.
void svc_midi_send_note_on(char chan, char note, char vel) {
    _message(0x90 | chan, note, vel);
}

void svc_midi_send_note_off(char chan, char note, char vel) {
    _message(0x80 | chan, note, vel);
}

void svc_midi_send_cc(uint8_t chan, uint8_t idx, uint8_t val) {

    _message(0xb0 | chan, idx, val);
}

void svc_midi_send_string(char *text) {

    knl_suspend();

    // Drop whole message if it does not fit. Losing part of it would leave
    // an open SysEx, and everything that follows is ignored by receiver.
    if (strlen(text) + 2 <= dev_trs_tx_free()) {

        _midi_out(0xf0);

        while (*text) {
            _midi_out(*text++ & 0x7f);
        }
        _midi_out(0xf7);
    }

    knl_resume();
}

/// TODO: Refactor svc_midi_send_sysex.
//
void sysex_response(uint8_t msg_id) {
    _message(0xf0, msg_id, 0xf7);
}

void svc_midi_send_byte(uint8_t byte) { _midi_out(byte); }

/*----- Static function implementations ------------------------------*/

static t_status _midi_init(void) {

    t_status result = TASK_INIT_ERROR;

    if (error_check(midi_init_fsm()) == SUCCESS) {

        dev_trs_init();

        midi_register_sysex_handler((t_midi_sysex_callback)sysex_parse);

        midi_register_cc_monitor(_cc_monitor);

        // Do any other initialisation.
        result = SUCCESS;
    }

    return result;
}

static void _cc_monitor(char chan, char index, char value) {

    if (svc_event_has_listener(SVC_EVENT_MIDI_CC_RX)) {

        uint8_t data[] = {chan, index, value};

        t_event event = {
            .id = SVC_EVENT_MIDI_CC_RX, .len = sizeof(data), .data = data};

        svc_event_publish(&event);
    }
}

/// Messages of other tasks go before or after.
static void _message(uint8_t status, uint8_t first, uint8_t second) {

    knl_suspend();
    _midi_out(status);
    _midi_out(first);
    _midi_out(second);
    knl_resume();
}

static void _midi_out(uint8_t midi_byte) {

    /// TODO: Refactor to use returned error code.
    //
    dev_trs_tx_enqueue(&midi_byte);
}

/*----- End of file --------------------------------------------------*/
